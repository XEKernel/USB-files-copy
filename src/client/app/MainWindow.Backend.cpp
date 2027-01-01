// ============================================================================
//  MainWindow.Backend.cpp —— 主窗口的「设置 / 复制 / 监听 / 托盘通知」接线（M3）
//
//  为什么单独成文件：MainWindow.cpp 已经 1100 行，全是控件与布局；接线逻辑
//  与界面构建是两类关注点，混在一起改一处控件就要重读全文。
//
//  线程模型（基线 §17.44）：
//    · 引擎回调、watcher 回调都在**后台线程**上执行
//    · 它们只允许 PostMessageW / 写 settings、log 这类线程安全的模块；
//      任何控件操作都在窗口线程的消息处理里（HandleCopyLog 等）
//    · 复制期间界面仍可编辑：worker 拿到的是**CopyOptions 快照**，不读 appSettings_
// ============================================================================

#include "MainWindow.h"

#include <commctrl.h>
#include <shlobj.h>
#include <windows.h>

#include <algorithm>
#include <functional>
#include <utility>
#include <string>
#include <vector>

#include "copy_engine.h"
#include "file_filter.h"
#include "log.h"
#include "name_util.h"
#include "remote_upload.h"
#include "path_util.h"
#include "settings.h"
#include "settings_bridge.h"
#include "usb_watcher.h"
#include "volume.h"
#include "win_util.h"

// MainWindow 是全局类（不是 usbcopy::app 的成员），这里用 using 声明让
// `copy::` / `settings::` / `usbcopy::log::` 等写法在本文件内成立，和 headless.cpp 保持同一种读法。
namespace app = usbcopy::app;
namespace copy = usbcopy::copy;
namespace http = usbcopy::http;
namespace remote = usbcopy::remote;
namespace path = usbcopy::path;
namespace settings = usbcopy::settings;
namespace volume = usbcopy::volume;

namespace {

constexpr UINT_PTR kSaveTimerId = 1;
constexpr UINT kSaveDebounceMs = 600;   // 与 C# _settingsSaveTimer.Interval 一致
constexpr int kMaxLogLines = 900;       // 与 C# LogEngine.MaxLogLines 一致

constexpr const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr const wchar_t* kRunValueName = L"U盘文件复制器";

std::wstring ControlText(HWND control) {
    if (control == nullptr) {
        return std::wstring();
    }
    const int length = GetWindowTextLengthW(control);
    std::wstring text(static_cast<size_t>(length) + 1, L'\0');
    GetWindowTextW(control, text.data(), length + 1);
    text.resize(static_cast<size_t>(length));
    return text;
}

void SetControlText(HWND control, const std::wstring& text) {
    if (control != nullptr) {
        SetWindowTextW(control, text.c_str());
    }
}

bool IsChecked(HWND control) {
    return control != nullptr && SendMessageW(control, BM_GETCHECK, 0, 0) == BST_CHECKED;
}

void SetChecked(HWND control, bool checked) {
    if (control != nullptr) {
        SendMessageW(control, BM_SETCHECK, checked ? BST_CHECKED : BST_UNCHECKED, 0);
    }
}

int ComboIndex(HWND control) {
    if (control == nullptr) {
        return -1;
    }
    return static_cast<int>(SendMessageW(control, CB_GETCURSEL, 0, 0));
}

long long IntegerOf(HWND control, long long fallback) {
    const std::wstring text = ControlText(control);
    if (text.empty()) {
        return fallback;
    }
    wchar_t* end = nullptr;
    const long long value = wcstoll(text.c_str(), &end, 10);
    if (end == text.c_str()) {
        return fallback;
    }
    return value;
}

std::wstring ExePath() {
    wchar_t path[MAX_PATH * 2]{};
    const DWORD length = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
    if (length == 0) {
        return std::wstring();
    }
    return std::wstring(path, length);
}

std::wstring DefaultTargetDir() {
    PWSTR desktop = nullptr;
    std::wstring path;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &desktop)) && desktop != nullptr) {
        path = desktop;
        path += L"\\U盘文件备份";
        CoTaskMemFree(desktop);
    }
    return path;
}

// 绝对路径判定：有盘符（`D:\`）或以 UNC 前缀（`\\`）开头。
// 与 C# `Path.IsPathRooted` 的使用场景一致（只用来拦明显的相对路径）。
// 去掉尾部分隔符（保留盘根 `D:\` 与 UNC 根）；C# 用 Path.GetFullPath 顺带做了这件事
std::wstring NormalizeDirectory(const std::wstring& path) {
    std::wstring result = path;
    while (result.size() > 3 && (result.back() == L'\\' || result.back() == L'/')) {
        result.pop_back();
    }
    return result;
}

bool IsAbsolutePath(const std::wstring& path) {
    if (path.size() >= 2 && path[1] == L':' && iswalpha(path[0])) {
        return true;
    }
    return path.size() >= 2 && path[0] == L'\\' && path[1] == L'\\';
}

// D28：反向复制成功后写 `.reverse_copied`（失败/取消都不写）
void WriteReverseMarker(const std::wstring& markerPath) {
    if (markerPath.empty()) {
        return;
    }
    SYSTEMTIME now{};
    GetLocalTime(&now);
    wchar_t stamp[128]{};
    swprintf_s(stamp, L"反向复制完成于: %04u-%02u-%02u %02u:%02u:%02u",
               static_cast<unsigned>(now.wYear), static_cast<unsigned>(now.wMonth),
               static_cast<unsigned>(now.wDay), static_cast<unsigned>(now.wHour),
               static_cast<unsigned>(now.wMinute), static_cast<unsigned>(now.wSecond));
    const std::string text = util::ToUtf8(std::wstring(stamp));
    util::HandleGuard marker(CreateFileW(path::ToExtended(markerPath).c_str(), GENERIC_WRITE, 0,
                                         nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (marker) {
        DWORD written = 0;
        (void)WriteFile(marker.get(), text.data(), static_cast<DWORD>(text.size()), &written,
                        nullptr);
    }
}

} // namespace

// ============================================================================
// 设置：加载 / 同步到控件 / 从控件读回 / 防抖保存
// ============================================================================

void MainWindow::LoadSettingsFromDisk() {
    settings::SetDefaults(appSettings_);

    std::wstring error;
    bool imported = false;
    if (!settings::Store::Instance().ImportLegacyXml(appSettings_, &imported, &error)) {
        usbcopy::log::Engine::Instance().Write(L"导入 C# 版配置失败：" + error, true);
    }

    if (!settings::Store::Instance().Load(appSettings_, &error)) {
        // 损坏的配置已在 Store 内部改名 .corrupt，这里只负责让用户知道
        usbcopy::log::Engine::Instance().Write(
            L"加载设置失败：" + error + L"（配置文件：" +
                settings::Store::Instance().FilePath() + L"）", true);
        if (!loadErrorShown_) {
            loadErrorShown_ = true;
            const std::wstring message =
                L"读取设置失败，本次以默认值启动。\n\n配置文件：\n" +
                settings::Store::Instance().FilePath() + L"\n\n失败原因：\n" + error;
            MessageBoxW(hwnd_, message.c_str(), L"读取设置失败", MB_ICONWARNING);
        }
    }

    if (appSettings_.targetDirectory.empty()) {
        appSettings_.targetDirectory = DefaultTargetDir();
    }

    // 同步到控件期间必须屏蔽保存请求（否则加载过程中触发的 EN_CHANGE 会反写默认值，
    // 正是 C# v1.6.0 之前「设置无法保存」的根因）
    const bool previous = settingsLoaded_;
    settingsLoaded_ = false;
    ApplySettingsToControls();
    settingsLoaded_ = true;
    (void)previous;

    if (imported) {
        usbcopy::log::Engine::Instance().Write(L"已导入 C# 版配置（settings.xml 已改名为 .imported）",
                                      false);
    }
    usbcopy::log::Engine::Instance().Write(L"配置文件：" + settings::Store::Instance().FilePath(), false);
}

void MainWindow::ApplySettingsToControls() {
    const auto& s = appSettings_;

    SetControlText(Control(ID_TARGET_EDIT), s.targetDirectory);

    SetChecked(Control(ID_TYPE_WORD), s.copyWord);
    SetChecked(Control(ID_TYPE_PPT), s.copyPpt);
    SetChecked(Control(ID_TYPE_EXCEL), s.copyExcel);
    SetChecked(Control(ID_TYPE_PDF), s.copyPdf);
    SetChecked(Control(ID_TYPE_IMAGE), s.copyImage);
    SetChecked(Control(ID_TYPE_VIDEO), s.copyVideo);
    SetChecked(Control(ID_TYPE_AUDIO), s.copyAudio);
    SetChecked(Control(ID_TYPE_ARCHIVE), s.copyCompressed);
    SetChecked(Control(ID_TYPE_ALL), s.copyAllFiles);
    SetChecked(Control(ID_TYPE_CUSTOM), s.useCustomExtensions);
    SetControlText(Control(ID_CUSTOM_EXT_EDIT), s.customExtensions);

    switch (s.duplicateFileAction) {
        case 1:
            SetChecked(Control(ID_DUP_OVERWRITE), true);
            break;
        case 2:
            SetChecked(Control(ID_DUP_KEEP_BOTH), true);
            break;
        case 3:
            SetChecked(Control(ID_DUP_NEWER), true);
            break;
        default:
            SetChecked(Control(ID_DUP_SKIP), true);
            break;
    }

    SetChecked(Control(ID_LIMIT_SIZE), s.enableFileSizeLimit);
    SetControlText(Control(ID_MAX_SIZE_EDIT), std::to_wstring(s.maxFileSizeMb));

    SetChecked(Control(ID_LIMIT_SPEED), s.enableSpeedLimit);
    SetControlText(Control(ID_SPEED_MIN_EDIT), std::to_wstring(s.speedLimitMinutes));
    if (HWND combo = Control(ID_SPEED_COMBO)) {
        const int index = (s.speedLimitIndex >= 0 && s.speedLimitIndex < 4) ? s.speedLimitIndex : 1;
        SendMessageW(combo, CB_SETCURSEL, index, 0);
    }

    SetChecked(Control(ID_FILTER_NAME), s.enableFileNameFilter);
    SetControlText(Control(ID_NAME_KEYWORDS), s.fileNameKeywords);
    SetChecked(Control(ID_FILTER_FOLDER), s.enableFolderNameFilter);
    SetControlText(Control(ID_FOLDER_KEYWORDS), s.folderNameKeywords);

    SetChecked(Control(ID_CREATE_TREE), s.createDirectoryTree);
    SetChecked(Control(ID_LIMIT_DEPTH), s.limitDirectoryDepth);
    SetControlText(Control(ID_DEPTH_EDIT), std::to_wstring(s.maxDirectoryDepth));

    SetChecked(Control(ID_LOG_SUCCESS), s.logSuccess);
    SetChecked(Control(ID_LOG_ERROR), s.logErrors);
    SetChecked(Control(ID_LOG_NEUTRAL), s.logNeutral);
    SetChecked(Control(ID_LOG_TO_FILE), s.saveLogToFile);
    SetChecked(Control(ID_LOG_TO_WINDOW), s.showLogInWindow);

    SetChecked(Control(ID_STOP_FILE), s.enableStopCopyFile);
    SetControlText(Control(ID_STOP_FILE_EDIT), s.stopCopyFileName);
    SetChecked(Control(ID_REVERSE_FILE), s.enableReverseCopyFile);
    SetControlText(Control(ID_REVERSE_FILE_EDIT), s.reverseCopyFileName);

    SetChecked(Control(ID_WHITELIST), s.enableWhitelist);
    SetControlText(Control(ID_WHITELIST_EDIT), s.whitelistDriveIds);

    SetChecked(Control(ID_AUTOSTART), s.autoStart);
    SetChecked(Control(ID_AUTOSTART_HIDDEN), s.autoStartHidden);
    SetChecked(Control(ID_TRAY_ICON), s.showTrayIcon);
    SetChecked(Control(ID_NOTIFY_COMPLETE), s.showCompletionNotify);

#if !defined(LOCAL_ONLY)
    SetChecked(Control(ID_SRV_LOCAL), s.saveLocation == 0);
    SetChecked(Control(ID_SRV_SERVER), s.saveLocation != 0);
    SetControlText(Control(ID_SRV_ADDRESS), s.server.serverAddress);
    SetControlText(Control(ID_SRV_PORT), std::to_wstring(s.server.port));
    SetChecked(Control(ID_SRV_HTTPS), s.server.useHttps);
    SetControlText(Control(ID_SRV_TOKEN), s.server.apiToken);
    SetControlText(Control(ID_SRV_PASSWORD), s.server.password);
    SetChecked(Control(ID_SRV_CHUNKED), s.useChunkedUpload);
    SetControlText(Control(ID_SRV_CHUNK_SIZE),
                   std::to_wstring(s.server.chunkSizeBytes / (1024 * 1024)));
    const BOOL enableServer = s.saveLocation != 0;
    for (HWND control : serverConfigCtrls_) {
        if (control != nullptr) {
            EnableWindow(control, enableServer);
        }
    }
    if (serverStatus_ != nullptr) {
        SetWindowTextW(serverStatus_, enableServer ? L"状态：未测试" : L"状态：本地模式");
    }
#endif
}

void MainWindow::ReadSettingsFromControls() {
    auto& s = appSettings_;

    s.targetDirectory = ControlText(Control(ID_TARGET_EDIT));

    s.copyWord = IsChecked(Control(ID_TYPE_WORD));
    s.copyPpt = IsChecked(Control(ID_TYPE_PPT));
    s.copyExcel = IsChecked(Control(ID_TYPE_EXCEL));
    s.copyPdf = IsChecked(Control(ID_TYPE_PDF));
    s.copyImage = IsChecked(Control(ID_TYPE_IMAGE));
    s.copyVideo = IsChecked(Control(ID_TYPE_VIDEO));
    s.copyAudio = IsChecked(Control(ID_TYPE_AUDIO));
    s.copyCompressed = IsChecked(Control(ID_TYPE_ARCHIVE));
    s.copyAllFiles = IsChecked(Control(ID_TYPE_ALL));
    s.useCustomExtensions = IsChecked(Control(ID_TYPE_CUSTOM));
    s.customExtensions = ControlText(Control(ID_CUSTOM_EXT_EDIT));

    if (IsChecked(Control(ID_DUP_OVERWRITE))) {
        s.duplicateFileAction = 1;
    } else if (IsChecked(Control(ID_DUP_KEEP_BOTH))) {
        s.duplicateFileAction = 2;
    } else if (IsChecked(Control(ID_DUP_NEWER))) {
        s.duplicateFileAction = 3;
    } else {
        s.duplicateFileAction = 0;
    }

    s.enableFileSizeLimit = IsChecked(Control(ID_LIMIT_SIZE));
    s.maxFileSizeMb = IntegerOf(Control(ID_MAX_SIZE_EDIT), 100);

    s.enableSpeedLimit = IsChecked(Control(ID_LIMIT_SPEED));
    s.speedLimitMinutes = static_cast<int>(IntegerOf(Control(ID_SPEED_MIN_EDIT), 5));
    const int speedIndex = ComboIndex(Control(ID_SPEED_COMBO));
    s.speedLimitIndex = (speedIndex >= 0) ? speedIndex : 1;

    s.enableFileNameFilter = IsChecked(Control(ID_FILTER_NAME));
    s.fileNameKeywords = ControlText(Control(ID_NAME_KEYWORDS));
    s.enableFolderNameFilter = IsChecked(Control(ID_FILTER_FOLDER));
    s.folderNameKeywords = ControlText(Control(ID_FOLDER_KEYWORDS));

    s.createDirectoryTree = IsChecked(Control(ID_CREATE_TREE));
    s.limitDirectoryDepth = IsChecked(Control(ID_LIMIT_DEPTH));
    s.maxDirectoryDepth = static_cast<int>(IntegerOf(Control(ID_DEPTH_EDIT), 3));

    s.logSuccess = IsChecked(Control(ID_LOG_SUCCESS));
    s.logErrors = IsChecked(Control(ID_LOG_ERROR));
    s.logNeutral = IsChecked(Control(ID_LOG_NEUTRAL));
    s.saveLogToFile = IsChecked(Control(ID_LOG_TO_FILE));
    s.showLogInWindow = IsChecked(Control(ID_LOG_TO_WINDOW));

    s.enableStopCopyFile = IsChecked(Control(ID_STOP_FILE));
    s.stopCopyFileName = ControlText(Control(ID_STOP_FILE_EDIT));
    s.enableReverseCopyFile = IsChecked(Control(ID_REVERSE_FILE));
    s.reverseCopyFileName = ControlText(Control(ID_REVERSE_FILE_EDIT));

    s.enableWhitelist = IsChecked(Control(ID_WHITELIST));
    s.whitelistDriveIds = ControlText(Control(ID_WHITELIST_EDIT));

    s.autoStart = IsChecked(Control(ID_AUTOSTART));
    s.autoStartHidden = IsChecked(Control(ID_AUTOSTART_HIDDEN));
    s.showTrayIcon = IsChecked(Control(ID_TRAY_ICON));
    s.showCompletionNotify = IsChecked(Control(ID_NOTIFY_COMPLETE));

#if !defined(LOCAL_ONLY)
    s.saveLocation = IsChecked(Control(ID_SRV_SERVER)) ? 1 : 0;
    s.server.serverAddress = ControlText(Control(ID_SRV_ADDRESS));
    s.server.port = static_cast<int>(IntegerOf(Control(ID_SRV_PORT), 443));
    s.server.useHttps = IsChecked(Control(ID_SRV_HTTPS));
    s.server.apiToken = ControlText(Control(ID_SRV_TOKEN));
    s.server.password = ControlText(Control(ID_SRV_PASSWORD));
    s.useChunkedUpload = IsChecked(Control(ID_SRV_CHUNKED));
    const long long chunkMb = IntegerOf(Control(ID_SRV_CHUNK_SIZE), 1);
    const long long chunkBytes = (chunkMb > 0 ? chunkMb : 1) * 1024 * 1024;
    s.server.chunkSizeBytes = static_cast<int>(
        (chunkBytes < 64 * 1024) ? 64 * 1024 : (chunkBytes > 512LL * 1024 * 1024 ? 512LL * 1024 * 1024
                                                                              : chunkBytes));
#else
    s.saveLocation = 0;
    s.useChunkedUpload = false;
#endif
}

void MainWindow::RequestDelayedSave() {
    if (!settingsLoaded_) {
        return;
    }
    SetTimer(hwnd_, kSaveTimerId, kSaveDebounceMs, nullptr);
}

void MainWindow::OnSaveTimer() {
    KillTimer(hwnd_, kSaveTimerId);
    if (!settingsLoaded_) {
        return;
    }
    SaveNow(false);
}

bool MainWindow::SaveNow(bool showMessageBox) {
    if (!settingsLoaded_) {
        return false;
    }
    KillTimer(hwnd_, kSaveTimerId);

    ReadSettingsFromControls();

    std::wstring error;
    if (!settings::Store::Instance().Save(appSettings_, &error)) {
        const std::wstring filePath = settings::Store::Instance().FilePath();
        usbcopy::log::Engine::Instance().Write(L"保存设置失败：" + error + L"（配置文件：" + filePath + L"）",
                                      true);
        if (!saveErrorShown_) {
            saveErrorShown_ = true;
            const std::wstring message =
                L"设置保存失败，关闭程序后这些设置会丢失。\n\n配置文件：\n" + filePath +
                L"\n\n失败原因：\n" + error +
                L"\n\n若程序安装在 Program Files 等受保护目录，请把程序移到有写入权限的目录"
                L"（如 D:\\U盘文件复制器），或以管理员身份运行。";
            MessageBoxW(hwnd_, message.c_str(), L"无法保存设置", MB_ICONWARNING);
        }
        return false;
    }
    saveErrorShown_ = false;

    ApplyRuntimeSettings();

    const std::wstring filePath = settings::Store::Instance().FilePath();
    // 自动保存（600ms 防抖、退出时）**不写日志**：否则每改一个字符就多一行噪音
    // （C# 的 SaveSettingsCore 同样不打日志，只有「保存设置」按钮才提示）
    if (showMessageBox) {
        usbcopy::log::Engine::Instance().Write(L"设置已保存并应用：" + filePath, false);
        const std::wstring message = L"设置已保存，下次启动会直接应用。\n\n配置文件：\n" + filePath;
        MessageBoxW(hwnd_, message.c_str(), L"保存成功", MB_ICONINFORMATION);
    }
    return true;
}

void MainWindow::ApplyRuntimeSettings() {
    // 日志：五开关 + 文件路径（本地存储 = 目标目录\CopyLog.txt）
    usbcopy::log::Engine& engine = usbcopy::log::Engine::Instance();
    engine.SetSwitches(appSettings_.logSuccess, appSettings_.logErrors, appSettings_.logNeutral,
                       appSettings_.saveLogToFile, appSettings_.showLogInWindow);
    engine.SetFilePath(logFilePath());

    SyncAutostartRegistry();

    // 托盘可见性（C# chkTrayIcon.CheckedChanged）
    if (appSettings_.showTrayIcon) {
        if (!trayAdded_) {
            AddTrayIcon();
        }
    } else if (trayAdded_) {
        RemoveTrayIcon();
    }

    UpdateCopyButton();
}

std::wstring MainWindow::logFilePath() const {
    std::wstring directory = appSettings_.targetDirectory;
#if !defined(LOCAL_ONLY)
    // C#：本地存储 → 目标目录；远程存储 → 程序目录
    if (appSettings_.saveLocation != 0) {
        directory.clear();
    }
#endif
    if (directory.empty()) {
        directory = path::ExeDirectory();
    }
    return path::Combine(directory, L"CopyLog.txt");
}

void MainWindow::SyncAutostartRegistry() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS) {
        return;
    }

    if (appSettings_.autoStart) {
        const std::wstring exe = ExePath();
        if (!exe.empty()) {
            std::wstring command = L"\"" + exe + L"\"";
            if (appSettings_.autoStartHidden) {
                command += L" --hidden";
            }
            RegSetValueExW(key, kRunValueName, 0, REG_SZ,
                           reinterpret_cast<const BYTE*>(command.c_str()),
                           static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
        }
    } else {
        RegDeleteValueW(key, kRunValueName);
    }
    RegCloseKey(key);
}

// ============================================================================
// 复制：队列 / 工作线程 / 取消
// ============================================================================

void MainWindow::StartManualCopy() {
    if (copying_.load() || !pendingDrives_.empty()) {
        usbcopy::log::Engine::Instance().Write(L"已有复制任务进行中，忽略本次请求", true);
        return;
    }

    std::vector<std::wstring> drives;
    const DWORD mask = GetLogicalDrives();
    for (int index = 0; index < 26; ++index) {
        if ((mask & (1u << index)) == 0) {
            continue;
        }
        std::wstring root;
        root += static_cast<wchar_t>(L'A' + index);
        root += L":\\";
        if (volume::IsRemovableDrive(root)) {
            drives.push_back(root);
        }
    }

    if (drives.empty()) {
        usbcopy::log::Engine::Instance().Write(L"未检测到可移动磁盘", true);
        MessageBoxW(hwnd_, L"当前没有插入 U 盘（或可移动磁盘）。\n请插入后再试。", L"立即复制",
                    MB_ICONINFORMATION);
        return;
    }
    usbcopy::log::Engine::Instance().Write(L"==== 手动复制开始 ====", true);
    EnqueueDrives(drives);
}

void MainWindow::EnqueueDrives(const std::vector<std::wstring>& drives) {
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        for (const std::wstring& drive : drives) {
            if (std::find(pendingDrives_.begin(), pendingDrives_.end(), drive) ==
                pendingDrives_.end()) {
                pendingDrives_.push_back(drive);
            }
        }
    }
    StartNextBatch();
}

void MainWindow::StartNextBatch() {
    if (copying_.load()) {
        return;
    }

    std::vector<std::wstring> batch;
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (pendingDrives_.empty()) {
            UpdateCopyButton();
            return;
        }
        batch.assign(pendingDrives_.begin(), pendingDrives_.end());
        pendingDrives_.clear();
    }

    if (copyThread_.joinable()) {
        copyThread_.join();
    }

    // 界面上的当前值（未必已保存）
    ReadSettingsFromControls();

    bool serverMode = false;
    remote::Config remoteConfig;
#if !defined(LOCAL_ONLY)
    serverMode = appSettings_.saveLocation != 0;
    if (serverMode) {
        remoteConfig.baseUrl = appSettings_.server.BaseUrl();
        remoteConfig.apiBasePath = appSettings_.server.apiBasePath;
        remoteConfig.apiToken = appSettings_.server.apiToken;
        remoteConfig.password = appSettings_.server.password;
        remoteConfig.validateCertificate = appSettings_.server.validateCertificate;
        remoteConfig.timeoutSeconds = appSettings_.server.timeoutSeconds;
        remoteConfig.chunkSizeBytes = appSettings_.server.chunkSizeBytes;
        remoteConfig.maxRetries = appSettings_.server.maxRetries;
        remoteConfig.useChunked = appSettings_.useChunkedUpload;
    }
#endif

    copy::CopyOptions options;
    app::ApplyAppSettings(appSettings_, options);

    if (!serverMode) {
        const std::wstring target = NormalizeDirectory(appSettings_.targetDirectory);
        if (target.empty()) {
            usbcopy::log::Engine::Instance().Write(L"错误：未选择目标目录", true);
            return;
        }
        if (!IsAbsolutePath(target)) {
            usbcopy::log::Engine::Instance().Write(L"错误：目标路径必须是绝对路径：" + target, true);
            return;
        }
        if (!settings::EnsureDirectory(target)) {
            usbcopy::log::Engine::Instance().Write(L"错误：无法创建目标目录：" + target, true);
            return;
        }
        appSettings_.targetDirectory = target;
        options.targetDirectory = target;
    } else {
        // 服务器模式：本地不落盘，目标目录只用于日志路径（见 logFilePath）
        if (remoteConfig.baseUrl.empty()) {
            usbcopy::log::Engine::Instance().Write(L"错误：未填写服务器地址", true);
            return;
        }
    }

    cancelRequested_.store(false);
    copying_.store(true);
    UpdateCopyButton();

    copyThread_ = std::thread(&MainWindow::CopyWorker, this, batch, options, serverMode,
                              remoteConfig);
}

// ============================================================================
//  M4：服务器模式（上传到远程服务端）。本地 CopyEngine 只写本地盘，所以远程另走
//  这套「遍历 + 上传」；判定层复用 file_filter（与本地引擎同一套顺序），
//  计数复用 Counters（D30 语义），路径 / 命名与本地一致（{卷标}_{序列号}/相对路径）。
// ============================================================================
void MainWindow::UploadDriveRemote(const std::wstring& driveRoot, const std::wstring& folderName,
                                   const copy::CopyOptions& options,
                                   const remote::Config& remoteConfig, int& totalAll,
                                   int& successAll, int& failureAll, bool& cancelledAny) {
#if defined(LOCAL_ONLY)
    (void)driveRoot; (void)folderName; (void)options; (void)remoteConfig;
    (void)totalAll; (void)successAll; (void)failureAll; (void)cancelledAny;
#else
    const int baseTotal = totalAll;
    const int baseSuccess = successAll;
    const int baseFailure = failureAll;

    copy::CopyCallbacks callbacks;
    callbacks.onLog = [this](const std::wstring& message, bool isError) { PostCopyLog(message, isError); };
    callbacks.onCounts = [this, baseTotal, baseSuccess, baseFailure](int total, int success, int failure) {
        if (hwnd_ != nullptr) {
            PostMessageW(hwnd_, kMsgCopyCounts, static_cast<WPARAM>(baseTotal + total),
                         MAKELPARAM((baseSuccess + success) & 0xFFFF, (baseFailure + failure) & 0xFFFF));
        }
    };
    copy::Counters counters(&callbacks);

    std::function<void(const std::wstring&, const std::wstring&, int)> walk;
    walk = [&](const std::wstring& dir, const std::wstring& relDir, int depth) {
        if (cancelRequested_.load()) {
            cancelledAny = true;
            return;
        }
        // 文件（模式并集去重，D37；判定顺序同本地）
        const std::vector<std::wstring> names =
            copy::CollectMatchedNames(dir, options.searchPatterns);
        for (const std::wstring& name : names) {
            if (cancelRequested_.load()) {
                cancelledAny = true;
                return;
            }
            const std::wstring full = path::Combine(dir, name);
            volume::FileStat stat;
            if (!volume::StatFile(full, stat) || stat.attributes == INVALID_FILE_ATTRIBUTES) {
                continue;
            }
            const copy::FileEvaluation eval =
                copy::EvaluateFile(full, name, stat.size, stat.attributes, options, false);
            const std::wstring rel = relDir.empty() ? name : (relDir + L"/" + name);
            if (!eval.decision.ok()) {
                counters.Skip(rel, eval.decision.reason, eval.countedAsFailure);
                continue;
            }
            std::wstring remotePath = folderName + L"/" + rel;
            if (options.duplicateAction == copy::DuplicateAction::Skip ||
                options.duplicateAction == copy::DuplicateAction::KeepBoth) {
                if (remote::RemoteExists(remoteConfig, remotePath)) {
                    if (options.duplicateAction == copy::DuplicateAction::Skip) {
                        PostCopyLog(L"远程已存在，跳过：" + remotePath, false);
                        counters.Skip(rel, copy::reason::kDuplicateSkip, false);
                        continue;
                    }
                    // KeepBoth：`stem (n).ext`
                    const size_t dot = name.find_last_of(L'.');
                    const std::wstring stem = (dot == std::wstring::npos) ? name : name.substr(0, dot);
                    const std::wstring ext = (dot == std::wstring::npos) ? std::wstring() : name.substr(dot);
                    for (int n = 1; n < 10000; ++n) {
                        const std::wstring candidate = stem + L" (" + std::to_wstring(n) + L")" + ext;
                        const std::wstring remoteCandidate =
                            folderName + L"/" + (relDir.empty() ? candidate : (relDir + L"/" + candidate));
                        if (!remote::RemoteExists(remoteConfig, remoteCandidate)) {
                            remotePath = remoteCandidate;
                            break;
                        }
                    }
                }
            }
            const remote::Result result = remote::UploadFile(remoteConfig, remotePath, full);
            if (result.ok) {
                counters.Copy(rel);
                PostCopyLog(L"成功复制：" + full + L" -> " + remotePath, false);
            } else {
                counters.Fail(rel, copy::reason::kCopyError);
                PostCopyLog(L"复制失败：" + full + L" | 错误：" + result.error, true);
            }
        }
        // 子目录
        if (copy::DepthExceeded(depth, options)) {
            return;
        }
        for (const std::wstring& sub : copy::CollectSubdirectories(dir)) {
            const std::wstring subFull = path::Combine(dir, sub);
            const DWORD attributes = path::Attributes(subFull);
            const copy::FileDecision directoryDecision = copy::EvaluateDirectory(sub, attributes);
            const std::wstring subRel = relDir.empty() ? sub : (relDir + L"/" + sub);
            if (!directoryDecision.ok()) {
                continue;
            }
            if (!copy::PassFolderNameFilter(sub, options)) {
                continue;
            }
            walk(subFull, subRel, depth + 1);
            if (cancelledAny) {
                return;
            }
        }
    };

    walk(driveRoot, std::wstring(), 0);

    totalAll = baseTotal + counters.total();
    successAll = baseSuccess + counters.success();
    failureAll = baseFailure + counters.failure();
#endif
}

void MainWindow::CopyWorker(std::vector<std::wstring> drives, copy::CopyOptions options,
                            bool serverMode, remote::Config remoteConfig) {
#if defined(LOCAL_ONLY)
    (void)serverMode;
    (void)remoteConfig;
#endif
    int totalAll = 0;
    int successAll = 0;
    int failureAll = 0;
    bool cancelledAny = false;

    usbcopy::log::Engine::Instance().Write(L"开始复制（目标：" + options.targetDirectory + L"）", true);

    for (const std::wstring& drive : drives) {
        if (cancelRequested_.load()) {
            cancelledAny = true;
            break;
        }

        const std::wstring driveId = volume::GetDriveId(drive);
        if (driveId.empty()) {
            PostCopyLog(L"U盘未就绪，跳过：" + drive, true);
            continue;
        }
        RememberDriveId(drive, driveId);
        copy::RecordDriveInsertion(driveId);
        PostCopyLog(L"检测到U盘插入: " + drive + L" (ID: " + driveId + L")", true);

        // 白名单（§17.40：匹配卷序列号，区分大小写，1:1 照抄 C#）
        if (options.enableWhitelist && !options.whitelistedDriveIds.empty()) {
            bool matched = false;
            for (const std::wstring& allowed : options.whitelistedDriveIds) {
                if (allowed == driveId) {
                    matched = true;
                    break;
                }
            }
            if (!matched) {
                PostCopyLog(L"驱动器不在白名单中，跳过：" + drive + L"（卷序列号：" + driveId + L"）",
                            true);
                continue;
            }
        }

        const std::wstring folderName =
            copy::BuildDriveFolderName(volume::GetVolumeLabel(drive),
                                       volume::DriveLetterOf(drive), driveId);

        std::wstring markerPath;
        const copy::DriveAction driveAction =
            copy::DetectDriveAction(drive, options, &markerPath);

        if (driveAction == copy::DriveAction::StopCopy) {
            PostCopyLog(L"检测到停止复制文件，跳过该U盘：" + drive + L"（" + markerPath + L"）", true);
            continue;
        }

        if (serverMode) {
#if !defined(LOCAL_ONLY)
            UploadDriveRemote(drive, folderName, options, remoteConfig, totalAll, successAll,
                              failureAll, cancelledAny);
            if (cancelledAny) {
                break;
            }
#endif
            continue;
        }

        std::wstring sourceRoot = drive;
        std::wstring targetRoot = options.targetDirectory;
        std::wstring reverseMarker;
        const bool reverse = (driveAction == copy::DriveAction::ReverseCopy);

        if (reverse) {
            // 反向：源 = 本地备份根\卷标_序列号（名字用**这张盘**算，§17.59）
            sourceRoot = path::Combine(targetRoot, folderName);
            targetRoot = drive;
            reverseMarker = path::Combine(drive, options.reverseCopyMarker);
            if (path::FileExists(reverseMarker)) {
                PostCopyLog(L"该盘已反向复制过（存在 " + options.reverseCopyMarker +
                                L"），本次跳过：" + drive, false);
                continue;
            }
            if (!path::DirectoryExists(sourceRoot)) {
                PostCopyLog(L"反向复制的源目录不存在：" + sourceRoot +
                                L"（该盘可能没被本程序正向备份过）", true);
                continue;
            }
            PostCopyLog(L"检测到反向复制文件，开始写回：" + drive, true);
        }

        copy::EngineParams params;
        params.sourceRoot = sourceRoot;
        params.targetRoot = targetRoot;
        params.relativeTargetDir = reverse ? std::wstring() : folderName;
        params.reverseCopy = reverse;
        params.dryRun = false;
        params.cancelAfterMs = 0;
        params.userCancel = &cancelRequested_;

        const int baseTotal = totalAll;
        const int baseSuccess = successAll;
        const int baseFailure = failureAll;

        copy::CopyCallbacks callbacks;
        callbacks.onLog = [this](const std::wstring& message, bool isError) {
            PostCopyLog(message, isError);
        };
        callbacks.onCounts = [this, baseTotal, baseSuccess, baseFailure](int total, int success,
                                                                        int failure) {
            const int t = baseTotal + total;
            const int s = baseSuccess + success;
            const int f = baseFailure + failure;
            if (hwnd_ != nullptr) {
                PostMessageW(hwnd_, kMsgCopyCounts, static_cast<WPARAM>(t),
                             MAKELPARAM(s & 0xFFFF, f & 0xFFFF));
            }
        };

        const copy::EngineStats stats = copy::RunCopyEngine(params, options, callbacks);
        totalAll += stats.total;
        successAll += stats.success;
        failureAll += stats.failure;

        if (stats.cancelled) {
            cancelledAny = true;
            break;
        }
        if (reverse && stats.failure == 0) {
            WriteReverseMarker(reverseMarker);
        }
    }

    auto* info = new CopyDoneInfo();
    info->total = totalAll;
    info->success = successAll;
    info->failure = failureAll;
    info->cancelled = cancelledAny;
    if (hwnd_ == nullptr ||
        !PostMessageW(hwnd_, kMsgCopyDone, 0, reinterpret_cast<LPARAM>(info))) {
        delete info;
    }
}

void MainWindow::CancelCopy() {
    if (!copying_.load()) {
        return;
    }
    cancelRequested_.store(true);
    usbcopy::log::Engine::Instance().Write(L"正在取消复制…（当前文件完成后停止）", true);
}

void MainWindow::UpdateCopyButton() {
    if (copyButton_ == nullptr) {
        copyButton_ = Control(ID_COPY_NOW);
    }
    if (copyButton_ != nullptr) {
        SetWindowTextW(copyButton_, copying_.load() ? L"取消复制" : L"立即复制");
        EnableWindow(copyButton_, TRUE);
    }
}

void MainWindow::PostCopyLog(const std::wstring& message, bool isError) {
    // 走日志引擎：过滤开关、文件写入、窗口 sink 都由它统一负责（线程安全）
    usbcopy::log::Engine::Instance().Write(message, isError);
}

void MainWindow::HandleCopyLog(const std::wstring& line) {
    if (logEdit_ == nullptr) {
        return;
    }
    std::wstring text = line;
    text += L"\r\n";
    const int length = GetWindowTextLengthW(logEdit_);
    SendMessageW(logEdit_, EM_SETSEL, static_cast<WPARAM>(length), static_cast<LPARAM>(length));
    SendMessageW(logEdit_, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(text.c_str()));
    SendMessageW(logEdit_, EM_SCROLLCARET, 0, 0);

    ++logLines_;
    if (logLines_ > kMaxLogLines) {
        const LRESULT cut = SendMessageW(logEdit_, EM_LINEINDEX, 1, 0);
        if (cut > 0) {
            SendMessageW(logEdit_, EM_SETSEL, 0, static_cast<LPARAM>(cut));
            SendMessageW(logEdit_, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(L""));
            --logLines_;
        }
    }
}

void MainWindow::HandleCopyCounts(int total, int success, int failure) {
    SetCounters(total, success, failure);
}

void MainWindow::HandleCopyDone(const CopyDoneInfo& info) {
    if (copyThread_.joinable()) {
        copyThread_.join();
    }
    copying_.store(false);
    UpdateCopyButton();
    SetCounters(info.total, info.success, info.failure);

    if (info.cancelled) {
        usbcopy::log::Engine::Instance().Write(L"==== 复制已取消 ====", true);
    } else {
        usbcopy::log::Engine::Instance().Write(L"==== 复制完成 ====", true);
        if (appSettings_.showCompletionNotify) {
            wchar_t text[160]{};
            swprintf_s(text, L"一共复制 %d 个文件，成功 %d 个，失败 %d 个", info.total,
                       info.success, info.failure);
            AddTrayNotification(L"复制完成", text);
        }
    }

    // 复制期间排队的盘（监听事件 / 托盘连点）在这里续跑
    StartNextBatch();
}

void MainWindow::HandleDriveArrived(const std::wstring& driveRoot) {
    // 与 C# HandleUsbInsertedAsync(hideMainWindow: true) 一致：插入即复制，窗口让位
    if (IsWindowVisible(hwnd_)) {
        ShowWindow(hwnd_, SW_HIDE);
    }
    EnqueueDrives({ driveRoot });
}

void MainWindow::AddTrayNotification(const wchar_t* title, const wchar_t* text) {
    if (!trayAdded_) {
        return;
    }
    tray_.uFlags = NIF_INFO;
    wcsncpy_s(tray_.szInfo, text != nullptr ? text : L"", _TRUNCATE);
    wcsncpy_s(tray_.szInfoTitle, title != nullptr ? title : L"", _TRUNCATE);
    tray_.dwInfoFlags = NIIF_INFO;
    Shell_NotifyIconW(NIM_MODIFY, &tray_);
    tray_.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;   // 复位，下次 MODIFY 不重复弹
}

// ============================================================================
// 监听：usb_watcher 接线
// ============================================================================

void MainWindow::StartWatcher() {
    if (watcherStarted_) {
        return;
    }

    app::WatcherCallbacks callbacks;
    callbacks.onDriveArrived = [this](const std::wstring& driveRoot) {
        auto* payload = new std::wstring(driveRoot);
        if (hwnd_ == nullptr ||
            !PostMessageW(hwnd_, kMsgDriveArrived, 0, reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    };
    callbacks.onDriveRemoved = [this](const std::wstring& driveRoot) {
        // D36：拔盘即清插入时间，再插回重新计时（否则"前 N 分钟限速"会永久失效）
        ForgetDriveId(driveRoot);
    };
    callbacks.onLog = [](const std::wstring& message, bool isError) {
        usbcopy::log::Engine::Instance().Write(message, isError);
    };

    std::wstring error;
    watcherStarted_ = watcher_.Start(instance_, callbacks, &error, true);
    if (!watcherStarted_) {
        usbcopy::log::Engine::Instance().Write(L"U盘监听启动失败：" + error, true);
        return;
    }
    usbcopy::log::Engine::Instance().Write(L"U盘监听已启动", false);

    // 启动补扫：只处理"监听开始前就插着"的盘（§17.16 先监听再快照）
    const std::vector<std::wstring> present = watcher_.Snapshot();
    if (!present.empty()) {
        std::wstring list;
        for (const std::wstring& drive : present) {
            if (!list.empty()) {
                list += L"、";
            }
            list += drive;
        }
        usbcopy::log::Engine::Instance().Write(L"启动扫描：发现已插入的可移动磁盘 " + list, true);
        EnqueueDrives(present);
    }
}

void MainWindow::RememberDriveId(const std::wstring& driveRoot, const std::wstring& driveId) {
    std::lock_guard<std::mutex> lock(driveIdMutex_);
    for (auto& entry : driveIds_) {
        if (entry.first == driveRoot) {
            entry.second = driveId;
            return;
        }
    }
    driveIds_.emplace_back(driveRoot, driveId);
}

void MainWindow::ForgetDriveId(const std::wstring& driveRoot) {
    std::wstring driveId;
    {
        std::lock_guard<std::mutex> lock(driveIdMutex_);
        for (auto it = driveIds_.begin(); it != driveIds_.end(); ++it) {
            if (it->first == driveRoot) {
                driveId = it->second;
                driveIds_.erase(it);
                break;
            }
        }
    }
    if (!driveId.empty()) {
        copy::ForgetDriveInsertion(driveId);
    }
}

// ============================================================================
//  M4：测试连接（对应 Form1 的「测试连接」按钮 / HttpFileDestination.TestConnectionAsync）
//  同步调用（5s 超时），窗口线程阻塞可接受；结果写日志 + 状态标签。
// ============================================================================
void MainWindow::TestServerConnection() {
#if defined(LOCAL_ONLY)
    return;
#else
    ReadSettingsFromControls();
    remote::Config config;
    config.baseUrl = appSettings_.server.BaseUrl();
    config.apiBasePath = appSettings_.server.apiBasePath;
    config.apiToken = appSettings_.server.apiToken;
    config.password = appSettings_.server.password;
    config.validateCertificate = appSettings_.server.validateCertificate;
    config.timeoutSeconds = 5;   // 界面同步等待，别用 30s
    if (config.baseUrl.empty()) {
        usbcopy::log::Engine::Instance().Write(L"测试连接失败：未填写服务器地址", true);
        if (serverStatus_ != nullptr) {
            SetWindowTextW(serverStatus_, L"状态：未填写地址");
        }
        return;
    }
    // 1) 健康检查（免认证）：只说明服务在线
    const remote::Result health = remote::TestConnection(config);
    if (!health.ok) {
        usbcopy::log::Engine::Instance().Write(L"测试连接失败：" + health.error, true);
        if (serverStatus_ != nullptr) {
            SetWindowTextW(serverStatus_, L"状态：连接失败");
        }
        return;
    }
    // 2) 带认证访问 stats：令牌/密码错误在这里暴露（健康检查永远 200）
    http::Config httpConfig;
    httpConfig.baseUrl = config.baseUrl;
    httpConfig.apiBasePath = config.apiBasePath;
    httpConfig.apiToken = config.apiToken;
    httpConfig.password = config.password;
    httpConfig.validateCertificate = config.validateCertificate;
    httpConfig.timeoutSeconds = 5;
    http::Client client(httpConfig);
    const http::Response stats = client.Get(http::ApiBaseUrl(httpConfig) + L"/stats");
    if (stats.status == 401 || stats.status == 403) {
        usbcopy::log::Engine::Instance().Write(L"测试连接失败：认证被拒绝（HTTP " +
                                                   std::to_wstring(stats.status) + L"），请检查令牌/密码", true);
        if (serverStatus_ != nullptr) {
            SetWindowTextW(serverStatus_, L"状态：认证失败");
        }
        return;
    }
    if (!stats.ok()) {
        usbcopy::log::Engine::Instance().Write(L"测试连接失败：stats 接口返回 HTTP " +
                                                   std::to_wstring(stats.status), true);
        if (serverStatus_ != nullptr) {
            SetWindowTextW(serverStatus_, L"状态：接口异常");
        }
        return;
    }
    usbcopy::log::Engine::Instance().Write(L"测试连接成功：" + config.baseUrl, false);
    if (serverStatus_ != nullptr) {
        SetWindowTextW(serverStatus_, L"状态：连接正常");
    }
#endif
}
