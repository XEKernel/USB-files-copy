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
    HFONT font = nullptr;
    struct Entry {
        std::wstring name;
        std::wstring relPath;   // 相对存储根的路径（进入子目录 / 下载都用它）
        bool isDir = false;
        long long size = 0;
    };
    std::vector<Entry> entries;
};

http::Config MakeHttpConfig(const remote::Config& config, int timeoutSeconds) {
    http::Config c;
    c.baseUrl = config.baseUrl;
    c.apiBasePath = config.apiBasePath;
    c.apiToken = config.apiToken;
    c.validateCertificate = config.validateCertificate;
    c.timeoutSeconds = timeoutSeconds;
    return c;
}

void SetStatus(BrowserState* s, const std::wstring& text) {
    if (s->status != nullptr) SetWindowTextW(s->status, text.c_str());
}

void LoadDirectory(BrowserState* s) {
    s->entries.clear();
    if (s->list != nullptr) SendMessageW(s->list, LB_RESETCONTENT, 0, 0);
    const http::Config c = MakeHttpConfig(s->config, 30);
    http::Client client(c);
    const std::wstring url = http::ApiBaseUrl(c) + L"/list?path=" +
                             http::PercentEncode(s->path) +
                             L"&recursive=false&page=1&pageSize=1000";
    const http::Response r = client.Get(url);
    if (!r.ok()) {
        // status==0 = 连接失败/超时，r.error 带 Win32 原因；一并显示，避免只看到「HTTP 0」
        std::wstring message = L"列出失败：HTTP " + std::to_wstring(r.status);
        if (!r.error.empty()) message += L"（" + r.error + L"）";
        SetStatus(s, message);
        return;
    }
    json::Value root;
    const json::Value* items = nullptr;
    if (json::ParseUtf8(r.body, root, nullptr) && root.IsObject()) {
        items = root.Find(L"items");
    }
    if (items == nullptr || !items->IsArray()) {
        SetStatus(s, L"列出失败：响应格式不符（需要 {total, items:[...]}）");
        return;
    }
    for (size_t i = 0; i < items->Size(); ++i) {
        const json::Value& item = items->At(i);
        if (!item.IsObject()) continue;
        BrowserState::Entry e;
        e.name = item.GetString(L"name");
        e.isDir = item.GetBool(L"isDirectory", false);
        e.size = item.GetInt64(L"sizeBytes", 0);
        e.relPath = item.GetString(L"path");
        // 旧服务端给目录的 path 带尾 '/'，这里统一去掉
        while (!e.relPath.empty() && e.relPath.back() == L'/') e.relPath.pop_back();
        if (e.name.empty()) continue;
        if (e.relPath.empty()) {
            e.relPath = s->path.empty() ? e.name : (s->path + L"/" + e.name);
        }
        s->entries.push_back(e);
        const std::wstring text = e.isDir
            ? (L"[" + e.name + L"]")
            : (e.name + L"   " + std::to_wstring(e.size) + L" 字节");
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

    const http::Config c = MakeHttpConfig(s->config, 60);
    http::Client client(c);
    const std::wstring url = http::ApiBaseUrl(c) + L"/download?path=" +
                             http::PercentEncode(e.relPath);
    const http::Response r = client.Get(url);
    if (!r.ok()) {
        std::wstring message = L"下载失败：HTTP " + std::to_wstring(r.status);
        if (!r.error.empty()) message += L"（" + r.error + L"）";
        SetStatus(s, message);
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
            const UINT dpi = util::DpiOf(hwnd);
            auto S = [dpi](int value) { return MulDiv(value, static_cast<int>(dpi), 96); };
            s->font = util::CreateUiFont(dpi, 9, false);
            HINSTANCE inst = cs->hInstance;
            s->pathLabel = CreateWindowExW(0, L"STATIC", L"远程目录：/", WS_CHILD | WS_VISIBLE,
                                           S(12), S(12), S(590), S(20), hwnd,
                                           reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdPath)),
                                           inst, nullptr);
            s->list = CreateWindowExW(WS_EX_CLIENTEDGE, L"LISTBOX", L"",
                                      WS_CHILD | WS_VISIBLE | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
                                      S(12), S(38), S(616), S(300), hwnd,
                                      reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdList)), inst, nullptr);
            CreateWindowExW(0, L"BUTTON", L"上级", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                            S(12), S(348), S(80), S(26), hwnd,
                            reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdUp)), inst, nullptr);
            CreateWindowExW(0, L"BUTTON", L"下载所选", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                            S(100), S(348), S(100), S(26), hwnd,
                            reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdDownload)), inst, nullptr);
            CreateWindowExW(0, L"BUTTON", L"关闭", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                            S(530), S(348), S(98), S(26), hwnd,
                            reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdClose)), inst, nullptr);
            s->status = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE,
                                        S(12), S(380), S(616), S(20), hwnd, nullptr, inst, nullptr);
            // 所有子控件（含按钮/列表框）统一用界面字体，避免按钮退回系统旧字体
            util::SetFontForChildren(hwnd, s->font);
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
                    s->path = s->entries[static_cast<size_t>(sel)].relPath;
                    LoadDirectory(s);
                }
            }
            return 0;
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        case WM_NCDESTROY:
            if (s != nullptr) {
                if (s->font != nullptr) DeleteObject(s->font);
                delete s;
            }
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
    AdjustWindowRectEx(&rect, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_VISIBLE, FALSE,
                       WS_EX_DLGMODALFRAME);
    const UINT dpi = owner != nullptr ? util::DpiOf(owner) : 96;
    const int width = MulDiv(rect.right - rect.left, static_cast<int>(dpi), 96);
    const int height = MulDiv(rect.bottom - rect.top, static_cast<int>(dpi), 96);
    HWND hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME, kClass, L"远程目录浏览",
                                WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
                                CW_USEDEFAULT, CW_USEDEFAULT, width, height,
                                owner, nullptr, instance, state);
    if (hwnd == nullptr) delete state;
}

} // namespace usbcopy::app
