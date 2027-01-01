#pragma once

#include <windows.h>
#include <shellapi.h>   // NOTIFYICONDATAW

#include <atomic>
#include <deque>
#include <mutex>
#include <string>
#include <utility>
#include <thread>
#include <vector>

#include "copy_options.h"
#include "hotkeys.h"
#include "remote_upload.h"
#include "settings.h"
#include "ui_settings.h"
#include "usb_watcher.h"

// ---- 控件 ID（MainWindow.cpp 建控件、MainWindow.Backend.cpp 读写控件值，两边共用）----
enum ControlId : int {
    ID_TAB = 1000,

    // ---- 主界面 ----
    ID_TARGET_EDIT = 1101,
    ID_BROWSE_TARGET = 1102,
    ID_SAVE_LOCAL = 1103,
    ID_SAVE_SERVER = 1104,

    ID_TYPE_WORD = 1110,
    ID_TYPE_PPT = 1111,
    ID_TYPE_EXCEL = 1112,
    ID_TYPE_PDF = 1113,
    ID_TYPE_IMAGE = 1114,
    ID_TYPE_VIDEO = 1115,
    ID_TYPE_AUDIO = 1116,
    ID_TYPE_ARCHIVE = 1117,
    ID_TYPE_ALL = 1118,
    ID_TYPE_CUSTOM = 1119,
    ID_CUSTOM_EXT_EDIT = 1120,

    ID_DUP_SKIP = 1130,
    ID_DUP_OVERWRITE = 1131,
    ID_DUP_KEEP_BOTH = 1132,
    ID_DUP_NEWER = 1133,

    ID_LIMIT_SIZE = 1140,
    ID_MAX_SIZE_EDIT = 1141,

    ID_LIMIT_SPEED = 1150,
    ID_SPEED_MIN_EDIT = 1151,
    ID_SPEED_COMBO = 1152,

    ID_LOG_EDIT = 1160,
    ID_CLEAR_LOG = 1161,
    ID_RUN_BACKGROUND = 1162,
    ID_SAVE_SETTINGS = 1170,
    ID_COPY_NOW = 1171,

    // ---- 高级 ----
    ID_FILTER_NAME = 1200,
    ID_NAME_KEYWORDS = 1201,
    ID_FILTER_FOLDER = 1202,
    ID_FOLDER_KEYWORDS = 1203,

    ID_CREATE_TREE = 1210,
    ID_LIMIT_DEPTH = 1211,
    ID_DEPTH_EDIT = 1212,

    ID_LOG_SUCCESS = 1220,
    ID_LOG_ERROR = 1221,
    ID_LOG_NEUTRAL = 1222,
    ID_LOG_TO_FILE = 1223,
    ID_LOG_TO_WINDOW = 1224,

    ID_STOP_FILE = 1230,
    ID_STOP_FILE_EDIT = 1231,
    ID_REVERSE_FILE = 1232,
    ID_REVERSE_FILE_EDIT = 1233,

    ID_WHITELIST = 1240,
    ID_WHITELIST_EDIT = 1241,

    ID_AUTOSTART = 1250,
    ID_AUTOSTART_HIDDEN = 1251,
    ID_TRAY_ICON = 1252,
    ID_NOTIFY_COMPLETE = 1253,

    // ---- 服务器（仅完整版）----
    ID_SRV_LOCAL = 1300,
    ID_SRV_SERVER = 1301,
    ID_SRV_ADDRESS = 1302,
    ID_SRV_PORT = 1303,
    ID_SRV_TOKEN = 1304,
    ID_SRV_PASSWORD = 1305,
    ID_SRV_HTTPS = 1306,
    ID_SRV_CHUNKED = 1307,
    ID_SRV_CHUNK_SIZE = 1308,
    ID_SRV_TEST = 1309,
    ID_SRV_BROWSE = 1310,
    ID_SRV_STATUS = 1311,

    // ---- 关于 ----
    ID_LINK_GITHUB = 1400,
    ID_LINK_BILIBILI = 1401,

    // ---- 托盘菜单 ----
    ID_TRAY_SHOW = 1500,
    ID_TRAY_EXIT = 1501,
    ID_TRAY_COPY = 1502,
};

// 主窗口（纯 Win32，无框架）。
//
// M3：界面 + 后端接线
//   · 设置：settings.json 加载 / 600ms 防抖保存 / 「保存设置」按钮；日志开关即时生效
//   · 复制：立即复制（全部可移动盘）、托盘「立即复制所有U盘」、取消
//   · 监听：usb_watcher 插入即复制（盘级串行），拔盘 ForgetDriveInsertion（D36）
//   · 托盘：完成通知（可开关）
// 线程模型（§17.44）：引擎回调全在复制线程，GUI 只 PostMessage，不碰控件。
class MainWindow {
public:
    static constexpr const wchar_t* kClassName = L"UsbCopyMainWindow";
    static constexpr UINT kMsgShowExisting = WM_APP + 1;   // 第二个实例请求显示窗口
    static constexpr UINT kMsgTray = WM_APP + 2;           // 托盘图标回调
    static constexpr UINT kMsgCopyLog = WM_APP + 11;       // 复制线程 → 窗口：日志（wstring*）
    static constexpr UINT kMsgCopyCounts = WM_APP + 12;    // 复制线程 → 窗口：计数
    static constexpr UINT kMsgCopyDone = WM_APP + 13;      // 复制线程 → 窗口：批次结束
    static constexpr UINT kMsgDriveArrived = WM_APP + 14;  // 监听线程 → 窗口：有盘可用
    static constexpr UINT kMsgHotkeyShow = WM_APP + 15;    // 热键 U→S→B：唤回窗口
    static constexpr UINT kMsgHotkeyExit = WM_APP + 16;    // 热键 5×ESC：退出

    // 复制线程 → 窗口的批次结果（PostMessage 传指针，窗口线程 delete）
    struct CopyDoneInfo {
        int total = 0;
        int success = 0;
        int failure = 0;
        bool cancelled = false;
    };

    static bool Register(HINSTANCE instance);
    static MainWindow* Create(HINSTANCE instance, int showCommand, int initialTab = 0);

    HWND handle() const { return hwnd_; }
    void ShowFromSecondInstance();

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK PageHostProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT Handle(UINT msg, WPARAM wParam, LPARAM lParam);

    // ---- 构建 ----
    void CreateControls();
    void CreateGeneralPage();
    void CreateAdvancedPage();
#if !defined(LOCAL_ONLY)
    void CreateServerPage();
#endif
    void CreateAboutPage();
    void RecreateFonts();
    void Layout();

    // ---- 行为 ----
    void ApplyPageVisibility(int index);
    void OnCommand(int id, int code);
    void AppendLog(const std::wstring& text, bool isError = false);
    void ClearLog();
    void BrowseTargetFolder();
    void SetCounters(int total, int success, int failed);

    // ---- 设置（M3）----
    void LoadSettingsFromDisk();
    void ApplySettingsToControls();
    void ReadSettingsFromControls();
    void RequestDelayedSave();
    void OnSaveTimer();
    bool SaveNow(bool showMessageBox);
    void ApplyRuntimeSettings();     // 日志开关/文件路径、自启动、托盘可见性
    void SyncAutostartRegistry();
    std::wstring logFilePath() const;

    // ---- 复制（M3）----
    void StartManualCopy();                                   // 全部可移动盘
    void EnqueueDrives(const std::vector<std::wstring>& drives);
    void StartNextBatch();
    // options 按值传入：复制期间用户可能继续改界面，worker 不许读 appSettings_
    void CopyWorker(std::vector<std::wstring> drives, usbcopy::copy::CopyOptions options,
                    bool serverMode, usbcopy::remote::Config remoteConfig);
    void UploadDriveRemote(const std::wstring& driveRoot, const std::wstring& folderName,
                           const usbcopy::copy::CopyOptions& options,
                           const usbcopy::remote::Config& remoteConfig, int& totalAll,
                           int& successAll, int& failureAll, bool& cancelledAny);
    void CancelCopy();
    void UpdateCopyButton();
    void HandleCopyLog(const std::wstring& line);
    void HandleCopyCounts(int total, int success, int failure);
    void HandleCopyDone(const CopyDoneInfo& info);
    void HandleDriveArrived(const std::wstring& driveRoot);
    void PostCopyLog(const std::wstring& message, bool isError);
    void AddTrayNotification(const wchar_t* title, const wchar_t* text);

    // ---- 服务器（M4）----
    void TestServerConnection();

    // ---- 监听（M3）----
    void StartWatcher();
    void RememberDriveId(const std::wstring& driveRoot, const std::wstring& driveId);
    void ForgetDriveId(const std::wstring& driveRoot);

    // ---- 托盘 ----
    void AddTrayIcon();
    void RemoveTrayIcon();
    void ShowTrayMenu();
    void ShowAboutLinks(int id);

    // ---- 控件工厂（自动登记到当前页 + 布局表）----
    HWND Control(int id) const;   // 按 ID 取控件（优先页容器）
    HWND NewControl(const wchar_t* className, const wchar_t* text, DWORD style, int id,
                    int x, int y, int w, int h, DWORD exStyle = 0);
    HWND AddGroup(const wchar_t* title, int x, int y, int w, int h);
    HWND AddLabel(const wchar_t* text, int x, int y, int w, int h, DWORD style = SS_LEFT | SS_NOPREFIX);
    HWND AddCheck(const wchar_t* text, int id, bool checked, int x, int y, int w, int h);
    HWND AddRadio(const wchar_t* text, int id, bool checked, bool groupStart,
                  int x, int y, int w, int h);
    HWND AddEdit(int id, const wchar_t* text, int x, int y, int w, int h, DWORD extraStyle = 0);
    HWND AddButton(const wchar_t* text, int id, int x, int y, int w, int h);
    HWND AddCombo(int id, const wchar_t* const* items, int count, int selected,
                  int x, int y, int w, int h);

    struct LayoutItem {
        HWND hwnd = nullptr;
        RECT design{};   // 96dpi 设计坐标（left/top/right/bottom）
    };

    HINSTANCE instance_ = nullptr;
    HWND hwnd_ = nullptr;
    HWND tab_ = nullptr;
    HWND pageHost_ = nullptr;   // 页内容容器（覆盖页签客户区，统一背景色）
    HWND logEdit_ = nullptr;
    HWND counterLabel_ = nullptr;
    HWND serverStatus_ = nullptr;

    HFONT font_ = nullptr;
    HFONT fontBold_ = nullptr;
    HICON iconLarge_ = nullptr;
    HICON iconSmall_ = nullptr;

    UINT dpi_ = 96;
    int initialTab_ = 0;   // 启动时选中哪个页签（--tab=N，便于截图/调试）
    NOTIFYICONDATAW tray_{};
    bool trayAdded_ = false;

    UiSettings settings_{};

    // ---- 设置状态（M3）----
    usbcopy::settings::AppSettings appSettings_{};
    bool settingsLoaded_ = false;
    bool saveErrorShown_ = false;
    bool loadErrorShown_ = false;

    // ---- 复制状态（M3）----
    std::thread copyThread_;
    std::atomic<bool> copying_{ false };
    std::atomic<bool> cancelRequested_{ false };
    std::mutex queueMutex_;
    std::deque<std::wstring> pendingDrives_;
    int batchTotal_ = 0;
    int batchSuccess_ = 0;
    int batchFailure_ = 0;
    bool batchCancelled_ = false;
    HWND copyButton_ = nullptr;

    // ---- 监听（M3）----
    usbcopy::app::UsbWatcher watcher_;
    bool watcherStarted_ = false;
    usbcopy::app::GlobalHotkeys hotkeys_;   // U→S→B 唤回 / 3 秒内 5×ESC 退出
    // 盘根 → 卷序列号：拔盘后 GetDriveId 取不到，只能靠插入时记下的这份（D36）
    std::mutex driveIdMutex_;
    std::vector<std::pair<std::wstring, std::wstring>> driveIds_;

    std::vector<std::vector<HWND>> pages_;
    std::vector<HWND>* currentPage_ = nullptr;
    std::vector<LayoutItem> layout_;
    std::vector<HWND> serverConfigCtrls_;   // 服务器参数控件（切到本地模式时禁用）
    int logLines_ = 0;
};
