#include "RemoteBrowser.h"

#include <commctrl.h>
#include <commdlg.h>
#include <windows.h>

#include <string>
#include <vector>

#include "http_client.h"
#include "json.h"
#include "path_util.h"
#include "win_util.h"

namespace usbcopy::app {
namespace {

constexpr const wchar_t* kClass = L"UsbCopyRemoteBrowser";
constexpr int kIdList = 2001;
constexpr int kIdUp = 2002;
constexpr int kIdDownload = 2003;
constexpr int kIdClose = 2004;
constexpr int kIdPath = 2005;

struct BrowserState {
    remote::Config config;
    std::wstring path;   // 当前远程目录（相对根，'/' 分隔）
    HWND list = nullptr;
    HWND pathLabel = nullptr;
    HWND status = nullptr;
    struct Entry { std::wstring name; bool isDir; long long size; };
    std::vector<Entry> entries;
};

void SetStatus(BrowserState* s, const std::wstring& text) {
    if (s->status) SetWindowTextW(s->status, text.c_str());
}

void LoadDirectory(BrowserState* s) {
    s->entries.clear();
    SendMessageW(s->list, LB_RESETCONTENT, 0, 0);
    http::Config c;
    c.baseUrl = s->config.baseUrl;
    c.apiBasePath = s->config.apiBasePath;
    c.apiToken = s->config.apiToken;
    c.password = s->config.password;
    c.validateCertificate = s->config.validateCertificate;
    c.timeoutSeconds = s->config.timeoutSeconds > 0 ? s->config.timeoutSeconds : 30;
    http::Client client(c);
    const std::wstring url = http::ApiBaseUrl(c) + L"/list?path=" + http::PercentEncode(s->path);
    const http::Response r = client.Get(url);
    if (!r.ok()) {
        SetStatus(s, L"列出失败：HTTP " + std::to_wstring(r.status));
        return;
    }
    json::Value root;
    if (!json::ParseUtf8(r.body, root, nullptr) || !root.IsArray()) {
        SetStatus(s, L"列出失败：响应不是 JSON 数组");
        return;
    }
    for (size_t i = 0; i < root.Size(); ++i) {
        const json::Value& item = root.At(i);
        if (!item.IsObject()) continue;
        BrowserState::Entry e;
        e.name = item.GetString(L"name");
        e.isDir = item.GetBool(L"isDirectory", false);
        e.size = item.GetInt64(L"size", 0);
        if (e.name.empty()) continue;
        s->entries.push_back(e);
        const std::wstring text = e.isDir ? (L"[" + e.name + L"]") : (e.name + L"   " + std::to_wstring(e.size) + L" 字节");
        SendMessageW(s->list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text.c_str()));
    }
    SetWindowTextW(s->pathLabel, (L"远程目录：/" + s->path).c_str());
    SetStatus(s, L"共 " + std::to_wstring(s->entries.size()) + L" 项");
}

void DownloadSelected(BrowserState* s) {
    const int sel = static_cast<int>(SendMessageW(s->list, LB_GETCURSEL, 0, 0));
    if (sel < 0 || static_cast<size_t>(sel) >= s->entries.size()) {
        SetStatus(s, L"请先选中一个文件");
        return;
    }
    const auto& e = s->entries[static_cast<size_t>(sel)];
    if (e.isDir) {
        SetStatus(s, L"选中的是目录，不是文件");
        return;
    }
    wchar_t fileBuffer[MAX_PATH * 2]{};
    wcsncpy_s(fileBuffer, e.name.c_str(), _TRUNCATE);
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = GetParent(s->list);
    ofn.lpstrFile = fileBuffer;
    ofn.nMaxFile = static_cast<DWORD>(std::size(fileBuffer));
    ofn.lpstrFilter = L"所有文件\0*.*\0";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
    if (!GetSaveFileNameW(&ofn)) return;

    http::Config c;
    c.baseUrl = s->config.baseUrl;
    c.apiBasePath = s->config.apiBasePath;
    c.apiToken = s->config.apiToken;
    c.password = s->config.password;
    c.validateCertificate = s->config.validateCertificate;
    c.timeoutSeconds = 60;
    http::Client client(c);
    const std::wstring remotePath = s->path.empty() ? e.name : (s->path + L"/" + e.name);
    const std::wstring url = http::ApiBaseUrl(c) + L"/download?path=" + http::PercentEncode(remotePath);
    const http::Response r = client.Get(url);
    if (!r.ok()) {
        SetStatus(s, L"下载失败：HTTP " + std::to_wstring(r.status));
        return;
    }
    HANDLE f = CreateFileW(fileBuffer, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        SetStatus(s, L"无法写入本地文件");
        return;
    }
    DWORD written = 0;
    if (!r.body.empty()) WriteFile(f, r.body.data(), static_cast<DWORD>(r.body.size()), &written, nullptr);
    CloseHandle(f);
    SetStatus(s, L"已下载：" + std::wstring(fileBuffer));
}

void GoUp(BrowserState* s) {
    const size_t slash = s->path.find_last_of(L'/');
    s->path = (slash == std::wstring::npos) ? std::wstring() : s->path.substr(0, slash);
    LoadDirectory(s);
}

LRESULT CALLBACK Proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* s = reinterpret_cast<BrowserState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            s = static_cast<BrowserState*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(s));
            const HFONT font = util::CreateUiFont(util::DpiOf(hwnd), 9, false);
            HINSTANCE inst = cs->hInstance;
            s->pathLabel = CreateWindowExW(0, L"STATIC", L"远程目录：/", WS_CHILD | WS_VISIBLE,
                                           12, 12, 590, 20, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdPath)), inst, nullptr);
            s->list = CreateWindowExW(WS_EX_CLIENTEDGE, L"LISTBOX", L"",
                                      WS_CHILD | WS_VISIBLE | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
                                      12, 38, 616, 300, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdList)), inst, nullptr);
            CreateWindowExW(0, L"BUTTON", L"上级", WS_CHILD | WS_VISIBLE, 12, 348, 80, 26, hwnd,
                            reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdUp)), inst, nullptr);
            CreateWindowExW(0, L"BUTTON", L"下载所选", WS_CHILD | WS_VISIBLE, 100, 348, 100, 26, hwnd,
                            reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdDownload)), inst, nullptr);
            CreateWindowExW(0, L"BUTTON", L"关闭", WS_CHILD | WS_VISIBLE, 530, 348, 98, 26, hwnd,
                            reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdClose)), inst, nullptr);
            s->status = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE, 12, 380, 616, 20,
                                        hwnd, nullptr, inst, nullptr);
            SendMessageW(s->list, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
            SendMessageW(s->pathLabel, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
            SendMessageW(s->status, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
            LoadDirectory(s);
            return 0;
        }
        case WM_COMMAND:
            if (!s) return 0;
            if (LOWORD(wParam) == kIdUp) GoUp(s);
            else if (LOWORD(wParam) == kIdDownload) DownloadSelected(s);
            else if (LOWORD(wParam) == kIdClose) DestroyWindow(hwnd);
            else if (LOWORD(wParam) == kIdList && HIWORD(wParam) == LBN_DBLCLK) {
                const int sel = static_cast<int>(SendMessageW(s->list, LB_GETCURSEL, 0, 0));
                if (sel >= 0 && static_cast<size_t>(sel) < s->entries.size() &&
                    s->entries[static_cast<size_t>(sel)].isDir) {
                    s->path = s->path.empty() ? s->entries[static_cast<size_t>(sel)].name
                                              : (s->path + L"/" + s->entries[static_cast<size_t>(sel)].name);
                    LoadDirectory(s);
                }
            }
            return 0;
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        case WM_NCDESTROY:
            delete s;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

void EnsureClass(HINSTANCE instance) {
    static bool registered = false;
    if (registered) return;
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &Proc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
    wc.lpszClassName = kClass;
    registered = RegisterClassExW(&wc) != 0;
}

} // namespace

void ShowRemoteBrowser(HWND owner, HINSTANCE instance, const remote::Config& config) {
    EnsureClass(instance);
    auto* state = new BrowserState();
    state->config = config;
    RECT rect{ 0, 0, 640, 410 };
    AdjustWindowRectEx(&rect, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_VISIBLE, FALSE, WS_EX_DLGMODALFRAME);
    HWND hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME, kClass, L"远程目录浏览",
                                WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
                                CW_USEDEFAULT, CW_USEDEFAULT, rect.right - rect.left,
                                rect.bottom - rect.top, owner, nullptr, instance, state);
    if (hwnd == nullptr) delete state;
}

} // namespace usbcopy::app
