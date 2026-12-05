#pragma once

// ============================================================================
//  usb_watcher —— 设备通知 + 串行复制队列（M2-D，对应 C# UsbMonitor + Form1 的编排）
//
//  行为契约（基线 §17.16 / §17.34 / §17.26 / D33 / D36）：
//    · 监听 WM_DEVICECHANGE（DBT_DEVTYP_VOLUME）：到达 → 入队；移除 → ForgetDriveInsertion
//    · **先 Start 再快照**：启动补扫只处理"监听开始前就存在"的盘，避免与事件重复
//    · 盘级串行：std::deque + 单工作线程 FIFO；同一盘符已在队列/正在复制时不重复入队
//    · 出队时重新校验盘是否仍在（拔了直接跳过，不算失败）——判据可注入，便于单测
//    · 复制中的事件不再零超时丢弃（C# 是 WaitAsync(0)；D33 裁决改为排队）
//
//  UI 无关：所有回调都在工作线程上同步调用（与引擎回调同一线程），
//  GUI 侧只应把消息 PostMessage 给窗口，不要在回调里碰控件（§17.44）。
// ============================================================================

#include <windows.h>

#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace usbcopy::app {

struct WatcherCallbacks {
    // 该盘可以开始复制了（工作线程）。参数是盘根，形如 `E:\`
    std::function<void(const std::wstring& driveRoot)> onDriveArrived;
    // 该盘被移除（窗口线程）。GUI 用它做 ForgetDriveInsertion（D36）
    std::function<void(const std::wstring& driveRoot)> onDriveRemoved;
    // 队列/监听日志（工作线程或窗口线程）
    std::function<void(const std::wstring& message, bool isError)> onLog;
};

class UsbWatcher {
public:
    UsbWatcher() = default;
    ~UsbWatcher();

    UsbWatcher(const UsbWatcher&) = delete;
    UsbWatcher& operator=(const UsbWatcher&) = delete;

    // 启动：建隐藏窗口 + 注册设备通知 + 起工作线程。
    //   registerNotifications=false 仅用于单测（无设备环境也能验证队列语义）。
    bool Start(HINSTANCE instance, const WatcherCallbacks& callbacks,
               std::wstring* error = nullptr, bool registerNotifications = true);

    // 停止并 join 工作线程（可重复调用）
    void Stop();

    // 当前存在的可移动驱动器根（`E:\` 形式）。
    // 必须在 Start 之后调用（§17.16：先监听再快照）。
    std::vector<std::wstring> Snapshot() const;

    // 入队。同一盘在队列中或正在处理时被忽略（返回 false）。
    bool Enqueue(const std::wstring& driveRoot);

    // 队列里还有多少项（含正在处理的那项）
    size_t PendingCount() const;

    // 等待队列清空（单测用）；超时返回 false
    bool WaitIdle(unsigned timeoutMs) const;

    // 覆盖"出队时盘是否还在"的判据（默认：可移动且就绪，§17.58）。仅测试用。
    void SetValidityCheckForTesting(std::function<bool(const std::wstring&)> check);

private:
    static LRESULT CALLBACK WndProcThunk(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(UINT message, WPARAM wParam, LPARAM lParam);
    void WorkerLoop();
    void HandleVolumeChange(WPARAM wParam, LPARAM lParam);
    void Log(const std::wstring& message, bool isError) const;

    HINSTANCE instance_ = nullptr;
    HWND hwnd_ = nullptr;
    HDEVNOTIFY notification_ = nullptr;
    WatcherCallbacks callbacks_;

    mutable std::mutex mutex_;
    mutable std::condition_variable idleCv_;
    std::condition_variable workCv_;
    std::deque<std::wstring> queue_;
    std::wstring running_; // 正在处理的盘（空 = 空闲）
    bool stopping_ = false;
    std::thread worker_;

    std::function<bool(const std::wstring&)> validityCheck_;
};

// 把 WM_DEVICECHANGE 的 unitmask 展开成盘根列表（`E:\`）。
// 单测用它验证位运算（掩码第 n 位 = 'A'+n）。
std::vector<std::wstring> DrivesFromUnitMask(unsigned long mask);

} // namespace usbcopy::app
