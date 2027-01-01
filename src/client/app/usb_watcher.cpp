#include "usb_watcher.h"

#include <dbt.h>

#include <algorithm>

#include "copy_engine.h"
#include "volume.h"
#include "win_util.h"

namespace usbcopy::app {

namespace {

constexpr const wchar_t* kWindowClass = L"UsbCopyDeviceWatcher";
constexpr unsigned kIdlePollMs = 5;

// GUID_DEVINTERFACE_VOLUME 的本地定义。
// 不引 uuid.lib（避免多一个链接依赖），值来自 Windows SDK 的 guiddevclass.h。
const GUID kVolumeInterfaceGuid = {
    0x53F5630D,
    0xB6BF,
    0x11D0,
    {0x94, 0xF2, 0x00, 0xA0, 0xC9, 0x1E, 0xFB, 0x8B}};

std::wstring DriveRootOf(wchar_t letter) {
    std::wstring root;
    root.push_back(letter);
    root += L":\\";
    return root;
}

} // namespace

std::vector<std::wstring> DrivesFromUnitMask(unsigned long mask) {
    std::vector<std::wstring> drives;
    for (int bit = 0; bit < 26; ++bit) {
        if ((mask & (1UL << bit)) != 0) {
            drives.push_back(DriveRootOf(static_cast<wchar_t>(L'A' + bit)));
        }
    }
    return drives;
}

UsbWatcher::~UsbWatcher() {
    Stop();
}

bool UsbWatcher::Start(HINSTANCE instance, const WatcherCallbacks& callbacks, std::wstring* error,
                       bool registerNotifications) {
    if (hwnd_ != nullptr) {
        return true; // 已启动
    }
    instance_ = instance;
    callbacks_ = callbacks;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &UsbWatcher::WndProcThunk;
    wc.hInstance = instance;
    wc.lpszClassName = kWindowClass;
    if (RegisterClassExW(&wc) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        if (error != nullptr) {
            *error = L"注册窗口类失败：" + util::Win32Message(GetLastError());
        }
        return false;
    }

    // 用「隐藏的顶层窗口」而不是 HWND_MESSAGE：后者收不到 WM_DEVICECHANGE 广播。
    hwnd_ = CreateWindowExW(0, kWindowClass, L"UsbCopyDeviceWatcher", 0, 0, 0, 0, 0, nullptr,
                            nullptr, instance, this);
    if (hwnd_ == nullptr) {
        if (error != nullptr) {
            *error = L"创建设备监听窗口失败：" + util::Win32Message(GetLastError());
        }
        return false;
    }

    if (registerNotifications) {
        DEV_BROADCAST_DEVICEINTERFACE_W filter{};
        filter.dbcc_size = sizeof(filter);
        filter.dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
        filter.dbcc_classguid = kVolumeInterfaceGuid;
        notification_ = RegisterDeviceNotificationW(hwnd_, &filter, DEVICE_NOTIFY_WINDOW_HANDLE);
        if (notification_ == nullptr) {
            // 注册失败不致命：顶层窗口仍可能收到卷广播；但记一条错误便于排障
            Log(L"注册设备通知失败：" + util::Win32Message(GetLastError()), true);
        }
    }

    stopping_ = false;
    worker_ = std::thread(&UsbWatcher::WorkerLoop, this);
    return true;
}

void UsbWatcher::Stop() {
    if (hwnd_ == nullptr && !worker_.joinable()) {
        return;
    }
    {
        const std::lock_guard<std::mutex> guard(mutex_);
        stopping_ = true;
        queue_.clear();
    }
    workCv_.notify_all();
    idleCv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
    if (notification_ != nullptr) {
        (void)UnregisterDeviceNotification(notification_);
        notification_ = nullptr;
    }
    if (hwnd_ != nullptr) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    (void)UnregisterClassW(kWindowClass, instance_);
}

std::vector<std::wstring> UsbWatcher::Snapshot() const {
    std::vector<std::wstring> drives;
    const DWORD mask = GetLogicalDrives();
    for (int bit = 0; bit < 26; ++bit) {
        if ((mask & (1UL << bit)) == 0) {
            continue;
        }
        const wchar_t letter = static_cast<wchar_t>(L'A' + bit);
        const std::wstring root = DriveRootOf(letter);
        // 统一走 volume::IsRemovableDrive（唯一判据；测试构建的 VHD 模拟也在这里放行）
        if (!volume::IsRemovableDrive(root)) {
            continue;
        }
        // 快照**不要求就绪**：开机早期卷可能还在挂载（与 C# GetPresentRemovableDriveNames 一致）
        drives.push_back(root);
    }
    return drives;
}

bool UsbWatcher::Enqueue(const std::wstring& driveRoot) {
    if (driveRoot.empty() || stopping_) {
        return false;
    }
    {
        const std::lock_guard<std::mutex> guard(mutex_);
        if (driveRoot == running_) {
            return false; // 正在处理同一盘
        }
        if (std::find(queue_.begin(), queue_.end(), driveRoot) != queue_.end()) {
            return false; // 已在队列
        }
        queue_.push_back(driveRoot);
    }
    Log(L"已加入复制队列：" + driveRoot, false); // 锁外回调（避免重入死锁）
    workCv_.notify_one();
    return true;
}

size_t UsbWatcher::PendingCount() const {
    const std::lock_guard<std::mutex> guard(mutex_);
    return queue_.size() + (running_.empty() ? 0U : 1U);
}

bool UsbWatcher::WaitIdle(unsigned timeoutMs) const {
    std::unique_lock<std::mutex> lock(mutex_);
    return idleCv_.wait_for(lock, std::chrono::milliseconds(timeoutMs),
                            [this] { return queue_.empty() && running_.empty(); });
}

void UsbWatcher::SetValidityCheckForTesting(std::function<bool(const std::wstring&)> check) {
    const std::lock_guard<std::mutex> guard(mutex_);
    validityCheck_ = std::move(check);
}

void UsbWatcher::Log(const std::wstring& message, bool isError) const {
    if (callbacks_.onLog) {
        callbacks_.onLog(message, isError);
    }
}

void UsbWatcher::WorkerLoop() {
    for (;;) {
        std::wstring drive;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            workCv_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
            if (stopping_) {
                return;
            }
            drive = queue_.front();
            queue_.pop_front();
            running_ = drive;
        }

        bool valid = true;
        {
            const std::lock_guard<std::mutex> guard(mutex_);
            if (validityCheck_) {
                valid = validityCheck_(drive);
            } else {
                valid = volume::IsDriveReady(drive);
            }
        }
        if (!valid) {
            // §17.34：出队时重新校验；用户拔盘不是错误
            Log(L"盘已移除，跳过排队项：" + drive, false);
        } else if (callbacks_.onDriveArrived) {
            callbacks_.onDriveArrived(drive);
        }

        {
            const std::lock_guard<std::mutex> guard(mutex_);
            running_.clear();
            if (queue_.empty()) {
                idleCv_.notify_all();
            }
        }
        if (stopping_) {
            return;
        }
    }
}

LRESULT CALLBACK UsbWatcher::WndProcThunk(HWND hwnd, UINT message, WPARAM wParam,
                                          LPARAM lParam) {
    if (message == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                          reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    auto* self = reinterpret_cast<UsbWatcher*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (self != nullptr && message != WM_NCCREATE) {
        return self->HandleMessage(message, wParam, lParam);
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

LRESULT UsbWatcher::HandleMessage(UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_DEVICECHANGE) {
        HandleVolumeChange(wParam, lParam);
        return TRUE;
    }
    return DefWindowProcW(hwnd_, message, wParam, lParam);
}

void UsbWatcher::HandleVolumeChange(WPARAM wParam, LPARAM lParam) {
    auto* header = reinterpret_cast<DEV_BROADCAST_HDR*>(lParam);
    if (header == nullptr || header->dbch_devicetype != DBT_DEVTYP_VOLUME) {
        return;
    }
    auto* volume = reinterpret_cast<DEV_BROADCAST_VOLUME*>(lParam);

    if (wParam == DBT_DEVICEARRIVAL) {
        for (const std::wstring& root : DrivesFromUnitMask(volume->dbcv_unitmask)) {
            Enqueue(root);
        }
    } else if (wParam == DBT_DEVICEREMOVECOMPLETE) {
        for (const std::wstring& root : DrivesFromUnitMask(volume->dbcv_unitmask)) {
            const std::wstring driveId = volume::GetDriveId(root);
            if (!driveId.empty()) {
                // D36：拔出后清掉插入时间，再插回时限速窗口从新插入算起
                copy::ForgetDriveInsertion(driveId);
            }
            if (callbacks_.onDriveRemoved) {
                callbacks_.onDriveRemoved(root);
            }
        }
    }
}

} // namespace usbcopy::app
