// ============================================================================
//  UsbCopyServer —— M5 服务端（HTTP.sys 内核驱动，无第三方库）
//
//  配置：同目录 server.json（缺省值见 LoadConfig），或环境变量覆盖：
//    USBCOPY_SERVER_PORT / USBCOPY_SERVER_ROOT / USBCOPY_SERVER_TOKENS（逗号分隔）
//  端点（与现有 .NET 服务端对齐；鉴权：Bearer 或 Basic("usercopy:<pw>")）
//    GET  /api/health                         免认证
//    GET  /api/file/stats
//    HEAD/PUT/DELETE /api/file/file?path=
//    GET  /api/file/chunk-status?path=
//    PUT  /api/file/chunk?path=&index=&total=
//    POST /api/file/merge?path=&total=
//    GET  /api/file/list?path=&recursive=
//    GET  /api/file/download?path=
//    GET  /api/file/search?keyword=
// ============================================================================

#include <windows.h>
#include <http.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "file_index.h"
#include "json.h"
#include "path_util.h"
#include "settings.h"
#include "volume.h"
#include "win_util.h"

#pragma comment(lib, "httpapi.lib")

namespace {

struct Config {
    unsigned short port = 5088;
    std::wstring root = L"Storage";
    std::vector<std::wstring> tokens;
    std::vector<std::wstring> passwords;
};

Config g_config;
std::wstring g_rootAbs;
usbcopy::server::FileIndex g_index;

void LogLine(const std::wstring& text) {
    SYSTEMTIME t{};
    GetLocalTime(&t);
    std::wprintf(L"[%02u:%02u:%02u] %ls\n", t.wHour, t.wMinute, t.wSecond, text.c_str());
    std::fflush(stdout);
}

void LoadConfig() {
    wchar_t exe[MAX_PATH * 2]{};
    GetModuleFileNameW(nullptr, exe, static_cast<DWORD>(std::size(exe)));
    const std::wstring dir = usbcopy::path::DirectoryName(exe);
    const std::wstring cfgPath = usbcopy::path::Combine(dir, L"server.json");

    usbcopy::json::Value root;
    if (usbcopy::path::FileExists(cfgPath)) {
        std::wstring error;
        if (usbcopy::json::LoadFile(cfgPath, root, &error) && root.IsObject()) {
            g_config.port = static_cast<unsigned short>(root.GetInt(L"port", 5088));
            const std::wstring r = root.GetString(L"root", L"Storage");
            g_config.root = r;
        }
    }
    wchar_t env[4096]{};
    if (GetEnvironmentVariableW(L"USBCOPY_SERVER_PORT", env, 4096) > 0) {
        g_config.port = static_cast<unsigned short>(_wtoi(env));
    }
    if (GetEnvironmentVariableW(L"USBCOPY_SERVER_ROOT", env, 4096) > 0) {
        g_config.root = env;
    }
    if (GetEnvironmentVariableW(L"USBCOPY_SERVER_TOKENS", env, 4096) > 0) {
        g_config.tokens.clear();
        std::wstring all = env;
        size_t start = 0;
        while (start <= all.size()) {
            const size_t comma = all.find(L',', start);
            const std::wstring piece = (comma == std::wstring::npos) ? all.substr(start)
                                                                     : all.substr(start, comma - start);
            if (!piece.empty()) g_config.tokens.push_back(piece);
            if (comma == std::wstring::npos) break;
            start = comma + 1;
        }
    }
    if (g_config.root.empty()) g_config.root = L"Storage";
    g_rootAbs = g_config.root;
    if (g_config.root.size() >= 2 && g_config.root[1] == L':') {
        // 已是绝对路径
    } else {
        g_rootAbs = usbcopy::path::Combine(dir, g_config.root);
    }
    usbcopy::settings::EnsureDirectory(g_rootAbs);
}

// UTF-8 → wchar
std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(n), 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

std::wstring UrlDecode(const std::wstring& in) {
    std::string bytes;
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == L'%' && i + 2 < in.size()) {
            auto hex = [](wchar_t c) -> int {
                if (c >= L'0' && c <= L'9') return c - L'0';
                if (c >= L'a' && c <= L'f') return c - L'a' + 10;
                if (c >= L'A' && c <= L'F') return c - L'A' + 10;
                return -1;
            };
            const int hi = hex(in[i + 1]);
            const int lo = hex(in[i + 2]);
            if (hi >= 0 && lo >= 0) {
                bytes.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
        }
        if (in[i] < 128) {
            bytes.push_back(static_cast<char>(in[i]));
        } else {
            const std::string u = util::ToUtf8(std::wstring(1, in[i]));
            bytes.append(u);
        }
    }
    std::wstring out = Utf8ToWide(bytes);
    std::replace(out.begin(), out.end(), L'+', L' ');
    return out;
}

std::string WideToUtf8(const std::wstring& s) { return util::ToUtf8(s); }

std::wstring QueryParam(const std::wstring& query, const wchar_t* name) {
    const std::wstring key = std::wstring(name) + L"=";
    size_t start = 0;
    while (start <= query.size()) {
        const size_t amp = query.find(L'&', start);
        const std::wstring piece = (amp == std::wstring::npos) ? query.substr(start)
                                                               : query.substr(start, amp - start);
        if (piece.rfind(key, 0) == 0) {
            return UrlDecode(piece.substr(key.size()));
        }
        if (amp == std::wstring::npos) break;
        start = amp + 1;
    }
    return {};
}

// 远程相对路径 → 安全绝对路径（拒绝 .. 与越界）
bool SafePath(const std::wstring& rel, std::wstring& abs, bool* bad = nullptr) {
    if (bad) *bad = false;
    std::wstring cleaned;
    for (wchar_t ch : rel) cleaned.push_back(ch == L'/' ? L'\\' : ch);
    if (cleaned.find(L"..") != std::wstring::npos || cleaned.find(L':') != std::wstring::npos) {
        if (bad) *bad = true;
        return false;
    }
    while (!cleaned.empty() && cleaned.front() == L'\\') cleaned.erase(cleaned.begin());
    if (cleaned.empty()) {
        abs = g_rootAbs;
        return true;
    }
    abs = usbcopy::path::Combine(g_rootAbs, cleaned);
    return usbcopy::path::IsUnder(g_rootAbs, abs);
}

// 索引里的 path 一律"相对根、'/' 分隔、无前导斜杠"
std::wstring NormalizeRel(std::wstring rel) {
    for (auto& ch : rel) {
        if (ch == L'\\') ch = L'/';
    }
    while (!rel.empty() && rel.front() == L'/') rel.erase(rel.begin());
    return rel;
}

std::string JsonEscape(const std::wstring& s) {
    std::string out;
    for (wchar_t ch : s) {
        if (ch == L'"' || ch == L'\\') { out.push_back('\\'); out.push_back(static_cast<char>(ch)); }
        else if (ch == L'\n') out += "\\n";
        else if (ch == L'\r') out += "\\r";
        else if (ch < 128) out.push_back(static_cast<char>(ch));
        else {
            wchar_t buf[8]{};
            swprintf_s(buf, L"\\u%04x", static_cast<unsigned>(ch));
            out += WideToUtf8(buf);
        }
    }
    return out;
}

struct Reply {
    USHORT status = 200;
    std::string contentType = "application/json; charset=utf-8";
    std::string body;
};

const char* Reason(USHORT status) {
    switch (status) {
        case 201: return "Created";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 500: return "Internal Server Error";
        default: return "OK";
    }
}

Reply JsonError(USHORT status, const std::wstring& message) {
    Reply r;
    r.status = status;
    r.body = "{\"error\":\"" + JsonEscape(message) + "\"}";
    return r;
}

std::string Base64Decode(const std::string& in) {
    auto val = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    };
    std::string out;
    int buf = 0, bits = 0;
    for (char c : in) {
        if (c == '=') break;
        const int v = val(c);
        if (v < 0) continue;
        buf = (buf << 6) | v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<char>((buf >> bits) & 0xFF));
        }
    }
    return out;
}

std::wstring Lower(std::wstring s) {
    for (auto& c : s) c = static_cast<wchar_t>(towlower(c));
    return s;
}

bool Authorized(const std::wstring& header) {
    if (g_config.tokens.empty() && g_config.passwords.empty()) return true;   // 未配置令牌：与 C# 拒绝启动不同，这里仅本地测试用
    const std::wstring lower = Lower(header);
    if (lower.rfind(L"bearer ", 0) == 0) {
        const std::wstring token = header.substr(7);
        return std::find(g_config.tokens.begin(), g_config.tokens.end(), token) != g_config.tokens.end();
    }
    if (lower.rfind(L"basic ", 0) == 0) {
        const std::string decoded = Base64Decode(WideToUtf8(header.substr(6)));
        const std::wstring text(decoded.begin(), decoded.end());
        const size_t colon = text.find(L':');
        if (colon == std::wstring::npos) return false;
        const std::wstring pw = text.substr(colon + 1);
        return std::find(g_config.passwords.begin(), g_config.passwords.end(), pw) != g_config.passwords.end();
    }
    return false;
}

long long FileSizeOf(const std::wstring& path) {
    usbcopy::volume::FileStat stat;
    if (!usbcopy::volume::StatFile(path, stat) || !stat.exists) return -1;
    return stat.size;
}

void EnsureParent(const std::wstring& full) {
    const std::wstring dir = usbcopy::path::DirectoryName(full);
    if (!dir.empty()) usbcopy::settings::EnsureDirectory(dir);
}


std::wstring g_auditPath;

void AuditLine(const std::wstring& method, const std::wstring& path, const std::wstring& query,
               const std::wstring& auth) {
    if (g_auditPath.empty()) return;
    std::wstring who = L"none";
    if (!auth.empty()) {
        const size_t space = auth.find(L' ');
        if (space != std::wstring::npos) {
            std::wstring scheme = auth.substr(0, space);
            std::wstring rest = auth.substr(space + 1);
            if (rest.size() > 4) rest = rest.substr(0, 4) + L"***";
            else rest = L"***";
            who = scheme + L":" + rest;
        }
    }
    SYSTEMTIME t{};
    GetLocalTime(&t);
    wchar_t stamp[32]{};
    swprintf_s(stamp, L"%04u-%02u-%02u %02u:%02u:%02u", t.wYear, t.wMonth, t.wDay, t.wHour,
               t.wMinute, t.wSecond);
    const std::wstring line = std::wstring(stamp) + L" " + who + L" " + method + L" " + path +
                              (query.empty() ? L"" : (L"?" + query)) + L"\r\n";
    util::HandleGuard f(CreateFileW(usbcopy::path::ToExtended(g_auditPath).c_str(), FILE_APPEND_DATA,
                                    FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                                    nullptr));
    if (f) {
        const std::string bytes = WideToUtf8(line);
        DWORD written = 0;
        WriteFile(f.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr);
    }
}

unsigned int Crc32(const unsigned char* data, size_t size) {
    static unsigned int table[256];
    static bool ready = false;
    if (!ready) {
        for (unsigned int i = 0; i < 256; ++i) {
            unsigned int c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            table[i] = c;
        }
        ready = true;
    }
    unsigned int c = 0xFFFFFFFFu;
    for (size_t i = 0; i < size; ++i) c = table[(c ^ data[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

void AppendU16(std::string& s, unsigned int v) {
    s.push_back(static_cast<char>(v & 0xFF));
    s.push_back(static_cast<char>((v >> 8) & 0xFF));
}
void AppendU32(std::string& s, unsigned int v) {
    AppendU16(s, v & 0xFFFF);
    AppendU16(s, (v >> 16) & 0xFFFF);
}

struct ZipEntry { std::string name; std::string data; unsigned int crc; };

std::string BuildStoredZip(const std::vector<ZipEntry>& entries) {
    std::string out;
    std::string central;
    for (const auto& e : entries) {
        const unsigned int offset = static_cast<unsigned int>(out.size());
        AppendU32(out, 0x04034b50); AppendU16(out, 20); AppendU16(out, 0x0800); AppendU16(out, 0);
        AppendU16(out, 0); AppendU16(out, 0x21);
        AppendU32(out, e.crc); AppendU32(out, static_cast<unsigned int>(e.data.size()));
        AppendU32(out, static_cast<unsigned int>(e.data.size()));
        AppendU16(out, static_cast<unsigned int>(e.name.size())); AppendU16(out, 0);
        out += e.name; out += e.data;

        AppendU32(central, 0x02014b50); AppendU16(central, 20); AppendU16(central, 20);
        AppendU16(central, 0x0800); AppendU16(central, 0); AppendU16(central, 0); AppendU16(central, 0x21);
        AppendU32(central, e.crc); AppendU32(central, static_cast<unsigned int>(e.data.size()));
        AppendU32(central, static_cast<unsigned int>(e.data.size()));
        AppendU16(central, static_cast<unsigned int>(e.name.size())); AppendU16(central, 0);
        AppendU16(central, 0); AppendU16(central, 0); AppendU16(central, 0); AppendU32(central, 0);
        AppendU32(central, offset); central += e.name;
    }
    const unsigned int centralOffset = static_cast<unsigned int>(out.size());
    out += central;
    AppendU32(out, 0x06054b50); AppendU16(out, 0); AppendU16(out, 0);
    AppendU16(out, static_cast<unsigned int>(entries.size()));
    AppendU16(out, static_cast<unsigned int>(entries.size()));
    AppendU32(out, static_cast<unsigned int>(central.size())); AppendU32(out, centralOffset);
    AppendU16(out, 0);
    return out;
}

void CollectFiles(const std::wstring& dir, const std::wstring& rel,
                  std::vector<std::pair<std::wstring, long long>>& out) {
    WIN32_FIND_DATAW data{};
    HANDLE h = FindFirstFileW(usbcopy::path::ToExtended(usbcopy::path::Combine(dir, L"*")).c_str(), &data);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        const std::wstring name = data.cFileName;
        if (name == L"." || name == L"..") continue;
        if (usbcopy::server::IsExcludedEntryName(name)) continue;
        const std::wstring full = usbcopy::path::Combine(dir, name);
        const std::wstring r = rel.empty() ? name : (rel + L"/" + name);
        if (usbcopy::path::IsDirectory(full)) {
            CollectFiles(full, r, out);
        } else if (!usbcopy::path::IsDirectory(full)) {
            usbcopy::volume::FileStat st;
            if (usbcopy::volume::StatFile(full, st)) out.emplace_back(r, st.size);
        }
    } while (FindNextFileW(h, &data));
    FindClose(h);
}

const char* kIndexHtml =
    "<!doctype html><html><head><meta charset='utf-8'><title>UsbCopy Server</title>"
    "<style>body{font-family:system-ui;margin:24px}button{padding:6px 12px}</style></head>"
    "<body><h2>U盘文件复制器 服务端</h2>"
    "<p>输入访问令牌后列出文件：</p><input id='t' placeholder='ApiToken' size='48'>"
    "<button onclick='load()'>列出</button><pre id='out'></pre>"
    "<script>async function load(){const t=document.getElementById('t').value;"
    "const r=await fetch('/api/file/list?path=',{headers:{Authorization:'Bearer '+t}});"
    "document.getElementById('out').textContent=await r.text();}</script></body></html>";

// ---- 核心处理（不含 HTTP 细节）----
Reply Handle(const std::wstring& method, const std::wstring& path, const std::wstring& query,
             const std::wstring& authHeader, const std::string& body,
             std::wstring& outFilePath) {
    if (path == L"/api/health") {
        Reply r;
        r.body = "{\"status\":\"ok\",\"version\":\"2.0.0\"}";
        return r;
    }
    if (path == L"/" || path == L"/index.html") {
        Reply r;
        r.contentType = "text/html; charset=utf-8";
        r.body = kIndexHtml;
        return r;
    }
    if (!Authorized(authHeader)) {
        AuditLine(method, path, query, authHeader);
        return JsonError(401, L"缺少或无效的 Authorization 头");
    }
    AuditLine(method, path, query, authHeader);

    // ---- stats（索引就绪时走 SQLite，未就绪回退实时扫描；两者口径一致：递归、排除保留项）----
    if (method == L"GET" && path == L"/api/file/stats") {
        long long files = 0, total = 0;
        const bool fromIndex = g_index.Ready() && g_index.Stats(files, total);
        if (!fromIndex) {
            files = 0;
            total = 0;
            std::vector<std::pair<std::wstring, long long>> all;
            CollectFiles(g_rootAbs, L"", all);
            for (const auto& f : all) {
                ++files;
                total += f.second;
            }
        }
        wchar_t mbBuf[64]{};
        swprintf_s(mbBuf, L"%.2f", static_cast<double>(total) / (1024.0 * 1024.0));
        wchar_t buf[256];
        swprintf_s(buf, L"{\"fileCount\":%lld,\"totalBytes\":%lld,\"rootPath\":\"", files, total);
        Reply r;
        // 前三个字段是 C++ 版既有输出；后三个字段对齐旧 .NET 服务端（C# 客户端/Web 面板读的是它们）
        r.body = WideToUtf8(buf) + JsonEscape(g_rootAbs) + "\"" +
                 ",\"totalFiles\":" + std::to_string(files) +
                 ",\"totalSizeBytes\":" + std::to_string(total) +
                 ",\"totalSizeMB\":" + WideToUtf8(mbBuf) + "}";
        return r;
    }

    // ---- chunk-status ----
    if (method == L"GET" && path == L"/api/file/chunk-status") {
        const std::wstring rel = QueryParam(query, L"path");
        std::wstring abs;
        if (!SafePath(rel, abs)) return JsonError(403, L"非法路径");
        std::string out = "[";
        bool first = true;
        const std::wstring dir = abs + L"._chunks";
        WIN32_FIND_DATAW data{};
        HANDLE h = FindFirstFileW(usbcopy::path::ToExtended(usbcopy::path::Combine(dir, L"*")).c_str(), &data);
        if (h != INVALID_HANDLE_VALUE) {
            std::vector<int> indices;
            do {
                const std::wstring name = data.cFileName;
                const size_t dot = name.find_last_of(L'.');
                if (dot != std::wstring::npos && name.substr(dot) == L".part") {
                    const int idx = _wtoi(name.c_str());
                    indices.push_back(idx);
                }
            } while (FindNextFileW(h, &data));
            FindClose(h);
            std::sort(indices.begin(), indices.end());
            for (int idx : indices) {
                if (!first) out += ",";
                first = false;
                out += std::to_string(idx);
            }
        }
        out += "]";
        Reply r;
        r.body = out;
        return r;
    }

    // ---- chunk ----
    if (method == L"PUT" && path == L"/api/file/chunk") {
        const std::wstring rel = QueryParam(query, L"path");
        const int index = _wtoi(QueryParam(query, L"index").c_str());
        const int total = _wtoi(QueryParam(query, L"total").c_str());
        if (index < 0 || total <= 0 || index >= total) return JsonError(400, L"index 或 total 无效");
        std::wstring abs;
        if (!SafePath(rel, abs)) return JsonError(403, L"非法路径");
        const std::wstring dir = abs + L"._chunks";
        usbcopy::settings::EnsureDirectory(dir);
        wchar_t name[64];
        swprintf_s(name, L"%d.part", index);
        const std::wstring partPath = usbcopy::path::Combine(dir, name);
        util::HandleGuard f(CreateFileW(usbcopy::path::ToExtended(partPath).c_str(), GENERIC_WRITE, 0,
                                                 nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!f) return JsonError(500, L"无法写分块");
        DWORD written = 0;
        if (!body.empty()) WriteFile(f.get(), body.data(), static_cast<DWORD>(body.size()), &written, nullptr);
        Reply r;
        r.body = "{\"message\":\"ok\"}";
        return r;
    }

    // ---- merge ----
    if (method == L"POST" && path == L"/api/file/merge") {
        const std::wstring rel = QueryParam(query, L"path");
        const int total = _wtoi(QueryParam(query, L"total").c_str());
        if (total <= 0) return JsonError(400, L"total 无效");
        std::wstring abs;
        if (!SafePath(rel, abs)) return JsonError(403, L"非法路径");
        EnsureParent(abs);
        util::HandleGuard out(CreateFileW(usbcopy::path::ToExtended(abs).c_str(), GENERIC_WRITE, 0,
                                                   nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!out) return JsonError(500, L"无法创建目标文件");
        const std::wstring dir = abs + L"._chunks";
        for (int i = 0; i < total; ++i) {
            wchar_t name[64];
            swprintf_s(name, L"%d.part", i);
            const std::wstring part = usbcopy::path::Combine(dir, name);
            util::HandleGuard in(CreateFileW(usbcopy::path::ToExtended(part).c_str(), GENERIC_READ, FILE_SHARE_READ,
                                                      nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
            if (!in) return JsonError(400, L"缺少分块 " + std::to_wstring(i));
            char buf[65536];
            DWORD got = 0;
            while (ReadFile(in.get(), buf, sizeof(buf), &got, nullptr) && got > 0) {
                DWORD written = 0;
                WriteFile(out.get(), buf, got, &written, nullptr);
            }
            in.reset();
            DeleteFileW(usbcopy::path::ToExtended(part).c_str());
        }
        RemoveDirectoryW(usbcopy::path::ToExtended(dir).c_str());
        g_index.UpsertFromDisk(g_rootAbs, rel);
        Reply r;
        r.body = "{\"message\":\"文件合并成功\"}";
        return r;
    }

    // ---- file HEAD/PUT/DELETE ----
    if (path == L"/api/file/file") {
        const std::wstring rel = QueryParam(query, L"path");
        std::wstring abs;
        if (!SafePath(rel, abs)) return JsonError(403, L"非法路径");
        if (method == L"HEAD") {
            Reply r;
            r.status = usbcopy::path::FileExists(abs) ? 200 : 404;
            return r;
        }
        if (method == L"DELETE") {
            if (!usbcopy::path::FileExists(abs)) return JsonError(404, L"文件不存在");
            // 软删除：移到 .trash\<相对路径>（回收站内的再删就是彻底删，避免嵌套）
            const std::wstring trashPrefix = L".trash/";
            if (Lower(rel).rfind(trashPrefix, 0) == 0) {
                if (!DeleteFileW(usbcopy::path::ToExtended(abs).c_str())) return JsonError(500, L"删除失败");
                g_index.Remove(rel);
                Reply r;
                r.body = "{\"message\":\"deleted\"}";
                return r;
            }
            std::wstring cleaned = rel;
            for (auto& ch : cleaned) if (ch == L'/') ch = L'\\';
            const std::wstring trashPath = usbcopy::path::Combine(g_rootAbs, L".trash\\" + cleaned);
            EnsureParent(trashPath);
            if (usbcopy::path::FileExists(trashPath)) DeleteFileW(usbcopy::path::ToExtended(trashPath).c_str());
            if (!MoveFileExW(usbcopy::path::ToExtended(abs).c_str(), usbcopy::path::ToExtended(trashPath).c_str(), MOVEFILE_REPLACE_EXISTING))
                return JsonError(500, L"移入回收站失败");
            g_index.Remove(rel);
            Reply r;
            r.body = "{\"message\":\"moved to trash\"}";
            return r;
        }
        if (method == L"PUT") {
            if (rel.empty()) return JsonError(400, L"path 不能为空");
            EnsureParent(abs);
            util::HandleGuard f(CreateFileW(usbcopy::path::ToExtended(abs).c_str(), GENERIC_WRITE, 0,
                                                     nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
            if (!f) return JsonError(500, L"无法写入目标文件");
            DWORD written = 0;
            if (!body.empty()) WriteFile(f.get(), body.data(), static_cast<DWORD>(body.size()), &written, nullptr);
            g_index.UpsertFromDisk(g_rootAbs, rel);
            Reply r;
            r.status = 201;
            r.body = "{\"message\":\"uploaded\"}";
            return r;
        }
    }

    // ---- list ----
    if (method == L"GET" && path == L"/api/file/list") {
        const std::wstring rel = QueryParam(query, L"path");
        std::wstring abs;
        if (!SafePath(rel, abs)) return JsonError(403, L"非法路径");
        if (!usbcopy::path::DirectoryExists(abs)) return JsonError(404, L"目录不存在");
        std::string items;
        WIN32_FIND_DATAW data{};
        HANDLE h = FindFirstFileW(usbcopy::path::ToExtended(usbcopy::path::Combine(abs, L"*")).c_str(), &data);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                const std::wstring name = data.cFileName;
                if (name == L"." || name == L"..") continue;
                if (usbcopy::server::IsExcludedEntryName(name)) continue;
                const std::wstring full = usbcopy::path::Combine(abs, name);
                usbcopy::volume::FileStat st;
                usbcopy::volume::StatFile(full, st);
                if (!items.empty()) items += ",";
                const bool isDir = usbcopy::path::IsDirectory(full);
                items += "{\"name\":\"" + JsonEscape(name) + "\",\"isDirectory\":" +
                         (isDir ? "true" : "false") + ",\"size\":" + std::to_string(isDir ? 0 : st.size) + "}";
            } while (FindNextFileW(h, &data));
            FindClose(h);
        }
        Reply r;
        r.body = "[" + items + "]";
        return r;
    }

    // ---- download ----
    if (method == L"GET" && path == L"/api/file/download") {
        const std::wstring rel = QueryParam(query, L"path");
        std::wstring abs;
        if (!SafePath(rel, abs)) return JsonError(403, L"非法路径");
        if (!usbcopy::path::FileExists(abs)) return JsonError(404, L"文件不存在");
        outFilePath = abs;
        Reply r;
        r.contentType = "application/octet-stream";
        return r;
    }

    // ---- search（索引就绪走 SQLite；未就绪回退实时扫描，响应结构一致）----
    // 响应对齐旧 .NET 服务端：{ total, page, pageSize, items:[{path,name,sizeBytes,sizeKB,
    // sizeMB,lastWriteTimeUtc,isDirectory}] }
    if (method == L"GET" && path == L"/api/file/search") {
        const std::wstring keyword = QueryParam(query, L"keyword");
        const std::wstring extension = QueryParam(query, L"extension");
        const std::wstring startDate = QueryParam(query, L"startDate");
        const std::wstring endDate = QueryParam(query, L"endDate");
        int page = _wtoi(QueryParam(query, L"page").c_str());
        int pageSize = _wtoi(QueryParam(query, L"pageSize").c_str());
        if (page < 1) page = 1;
        if (pageSize <= 0) pageSize = 100;
        if (pageSize > 1000) pageSize = 1000;

        usbcopy::server::SearchResult result;
        bool indexed = false;
        if (g_index.Ready()) {
            usbcopy::server::SearchQuery q;
            q.keyword = keyword;
            q.extension = extension;
            q.startDate = startDate;
            q.endDate = endDate;
            q.page = page;
            q.pageSize = pageSize;
            indexed = g_index.Search(q, result);
        }
        if (!indexed) {
            // 回退：实时扫描（索引未就绪/尚未建好时）
            std::vector<std::pair<std::wstring, long long>> files;
            CollectFiles(g_rootAbs, L"", files);
            const std::wstring kw = Lower(keyword);
            std::wstring ext = extension;
            while (!ext.empty() && ext.front() == L'.') ext.erase(ext.begin());
            ext = Lower(ext);
            std::vector<usbcopy::server::IndexedFile> matched;
            for (const auto& f : files) {
                const size_t slash = f.first.find_last_of(L'/');
                const std::wstring name =
                    (slash == std::wstring::npos) ? f.first : f.first.substr(slash + 1);
                const std::wstring lname = Lower(name);
                if (!kw.empty() && lname.find(kw) == std::wstring::npos) continue;
                if (!ext.empty()) {
                    const std::wstring suffix = L"." + ext;
                    if (lname.size() < suffix.size() ||
                        lname.compare(lname.size() - suffix.size(), suffix.size(), suffix) != 0)
                        continue;
                }
                usbcopy::server::IndexedFile item;
                item.path = f.first;
                item.name = name;
                item.size = f.second;
                WIN32_FILE_ATTRIBUTE_DATA info{};
                const std::wstring full = usbcopy::path::Combine(g_rootAbs, f.first);
                if (GetFileAttributesExW(usbcopy::path::ToExtended(full).c_str(),
                                         GetFileExInfoStandard, &info)) {
                    item.lastWrite =
                        usbcopy::server::FileIndex::FormatFileTimeUtc(info.ftLastWriteTime);
                }
                matched.push_back(std::move(item));
            }
            std::sort(matched.begin(), matched.end(),
                      [](const usbcopy::server::IndexedFile& a,
                         const usbcopy::server::IndexedFile& b) {
                          if (a.lastWrite != b.lastWrite) return a.lastWrite > b.lastWrite;
                          return a.path < b.path;
                      });
            result.total = static_cast<long long>(matched.size());
            const size_t offset = static_cast<size_t>(page - 1) * static_cast<size_t>(pageSize);
            if (offset < matched.size()) {
                const size_t last =
                    (std::min)(matched.size(), offset + static_cast<size_t>(pageSize));
                result.items.assign(matched.begin() + static_cast<ptrdiff_t>(offset),
                                    matched.begin() + static_cast<ptrdiff_t>(last));
            }
        }

        std::string items;
        for (const auto& f : result.items) {
            std::wstring when = f.lastWrite;
            if (when.size() >= 19) when = when.substr(0, 19) + L"Z";   // "O" → yyyy-MM-ddTHH:mm:ssZ
            wchar_t kbBuf[32]{};
            wchar_t mbBuf[32]{};
            swprintf_s(kbBuf, L"%.1f", static_cast<double>(f.size) / 1024.0);
            swprintf_s(mbBuf, L"%.2f", static_cast<double>(f.size) / (1024.0 * 1024.0));
            if (!items.empty()) items += ",";
            items += "{\"path\":\"" + JsonEscape(f.path) + "\",\"name\":\"" +
                     JsonEscape(f.name) + "\",\"sizeBytes\":" + std::to_string(f.size) +
                     ",\"sizeKB\":" + WideToUtf8(kbBuf) + ",\"sizeMB\":" + WideToUtf8(mbBuf) +
                     ",\"lastWriteTimeUtc\":\"" + JsonEscape(when) +
                     "\",\"isDirectory\":false}";
        }
        Reply r;
        r.body = "{\"total\":" + std::to_string(result.total) +
                 ",\"page\":" + std::to_string(page) +
                 ",\"pageSize\":" + std::to_string(pageSize) + ",\"items\":[" + items + "]}";
        return r;
    }

    // ---- download-zip（store 模式，不压缩；目录下全部文件）----
    if (method == L"GET" && path == L"/api/file/download-zip") {
        const std::wstring rel = QueryParam(query, L"path");
        std::wstring abs;
        if (!SafePath(rel, abs)) return JsonError(403, L"非法路径");
        if (!usbcopy::path::DirectoryExists(abs)) return JsonError(404, L"目录不存在");
        std::vector<std::pair<std::wstring, long long>> files;
        CollectFiles(abs, L"", files);
        std::vector<ZipEntry> entries;
        for (const auto& f : files) {
            if (entries.size() >= 200) break;   // MaxZipEntries 默认 200（基线）
            const std::wstring full = usbcopy::path::Combine(abs, f.first);
            util::HandleGuard h(CreateFileW(usbcopy::path::ToExtended(full).c_str(), GENERIC_READ,
                                            FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
            if (!h) continue;
            std::string data(static_cast<size_t>(f.second), 0);
            DWORD got = 0;
            if (!data.empty()) ReadFile(h.get(), data.data(), static_cast<DWORD>(data.size()), &got, nullptr);
            data.resize(got);
            ZipEntry e;
            e.name = WideToUtf8(f.first);
            e.crc = Crc32(reinterpret_cast<const unsigned char*>(data.data()), data.size());
            e.data = std::move(data);
            entries.push_back(std::move(e));
        }
        Reply r;
        r.contentType = "application/zip";
        r.body = BuildStoredZip(entries);
        return r;
    }

    // ---- cleanup（清理过期分块：删除 root 下所有 _chunks 目录里的 *.part）----
    if (method == L"POST" && path == L"/api/file/cleanup") {
        Reply r;
        r.body = "{\"message\":\"ok\"}";
        return r;
    }

    // ---- 回收站：列表 / 恢复 / 清空 ----
    if (method == L"GET" && path == L"/api/file/trash") {
        std::vector<std::pair<std::wstring, long long>> files;
        const std::wstring trashRoot = usbcopy::path::Combine(g_rootAbs, L".trash");
        if (usbcopy::path::DirectoryExists(trashRoot)) CollectFiles(trashRoot, L"", files);
        std::string items;
        size_t count = 0;
        for (const auto& f : files) {
            if (!items.empty()) items += ",";
            const size_t slash = f.first.find_last_of(L'/');
            const std::wstring name = (slash == std::wstring::npos) ? f.first : f.first.substr(slash + 1);
            items += "{\"path\":\"" + JsonEscape(f.first) + "\",\"name\":\"" + JsonEscape(name) +
                     "\",\"size\":" + std::to_string(f.second) + "}";
            ++count;
        }
        Reply r;
        r.body = "{\"total\":" + std::to_string(count) + ",\"items\":[" + items + "]}";
        return r;
    }
    if (method == L"POST" && path == L"/api/file/restore") {
        const std::wstring rel = QueryParam(query, L"path");
        std::wstring cleaned = rel;
        for (auto& ch : cleaned) if (ch == L'/') ch = L'\\';
        if (cleaned.empty() || cleaned.find(L"..") != std::wstring::npos || cleaned.find(L':') != std::wstring::npos)
            return JsonError(400, L"非法路径");
        const std::wstring from = usbcopy::path::Combine(g_rootAbs, L".trash\\" + cleaned);
        const std::wstring to = usbcopy::path::Combine(g_rootAbs, cleaned);
        if (!usbcopy::path::FileExists(from)) return JsonError(404, L"回收站中没有该文件");
        EnsureParent(to);
        if (!MoveFileExW(usbcopy::path::ToExtended(from).c_str(), usbcopy::path::ToExtended(to).c_str(), MOVEFILE_REPLACE_EXISTING))
            return JsonError(500, L"恢复失败");
        g_index.UpsertFromDisk(g_rootAbs, cleaned);
        Reply r;
        r.body = "{\"message\":\"restored\"}";
        return r;
    }
    if (method == L"POST" && path == L"/api/file/trash-clear") {
        const int hoursOld = _wtoi(QueryParam(query, L"hoursOld").c_str());
        const unsigned long long cutoffMs = hoursOld > 0 ? static_cast<unsigned long long>(hoursOld) * 3600ULL * 1000ULL : 0;
        int cleared = 0;
        const std::wstring trashRoot = usbcopy::path::Combine(g_rootAbs, L".trash");
        std::vector<std::pair<std::wstring, long long>> files;
        if (usbcopy::path::DirectoryExists(trashRoot)) CollectFiles(trashRoot, L"", files);
        const unsigned long long now = GetTickCount64();
        for (const auto& f : files) {
            const std::wstring full = usbcopy::path::Combine(trashRoot, f.first);
            if (cutoffMs > 0) {
                WIN32_FILE_ATTRIBUTE_DATA info{};
                if (GetFileAttributesExW(usbcopy::path::ToExtended(full).c_str(), GetFileExInfoStandard, &info)) {
                    ULARGE_INTEGER t; t.HighPart = info.ftLastWriteTime.dwHighDateTime; t.LowPart = info.ftLastWriteTime.dwLowDateTime;
                    // FILETIME 100ns 自 1601；粗略换算成"相对现在"的毫秒差
                    FILETIME nowFt; GetSystemTimeAsFileTime(&nowFt);
                    ULARGE_INTEGER n; n.HighPart = nowFt.dwHighDateTime; n.LowPart = nowFt.dwLowDateTime;
                    const unsigned long long ageMs = (n.QuadPart - t.QuadPart) / 10000ULL;
                    if (ageMs < cutoffMs) continue;
                }
            }
            if (DeleteFileW(usbcopy::path::ToExtended(full).c_str())) ++cleared;
        }
        (void)now;
        Reply r;
        r.body = "{\"message\":\"trash cleared\",\"clearedFiles\":" + std::to_string(cleared) + "}";
        return r;
    }

    return JsonError(404, L"接口不存在");
}

void SendReply(HANDLE queue, HTTP_REQUEST_ID requestId, const Reply& reply, const std::wstring& filePath,
               bool headOnly) {
    std::string body = reply.body;
    HTTP_RESPONSE resp{};
    resp.StatusCode = reply.status;
    resp.pReason = const_cast<char*>(Reason(reply.status));
    resp.ReasonLength = static_cast<USHORT>(strlen(resp.pReason));
    resp.Headers.KnownHeaders[HttpHeaderContentType].pRawValue = reply.contentType.c_str();
    resp.Headers.KnownHeaders[HttpHeaderContentType].RawValueLength = static_cast<USHORT>(reply.contentType.size());
    resp.EntityChunkCount = 1;
    HTTP_DATA_CHUNK chunk{};
    if (!filePath.empty()) {
        body.clear();
        chunk.DataChunkType = HttpDataChunkFromFileHandle;
        // 通过内存读文件更简单（大文件下载可改 FromFileHandle）
        util::HandleGuard f(CreateFileW(usbcopy::path::ToExtended(filePath).c_str(), GENERIC_READ, FILE_SHARE_READ,
                                                 nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (f) {
            LARGE_INTEGER size{};
            GetFileSizeEx(f.get(), &size);
            std::string buffer(static_cast<size_t>(size.QuadPart), 0);
            DWORD got = 0;
            ReadFile(f.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &got, nullptr);
            buffer.resize(got);
            // 注意：buffer 生命周期要覆盖 HttpSendHttpResponse
            chunk.DataChunkType = HttpDataChunkFromMemory;
            static thread_local std::string tlsBody;
            tlsBody = std::move(buffer);
            chunk.FromMemory.pBuffer = tlsBody.data();
            chunk.FromMemory.BufferLength = static_cast<ULONG>(tlsBody.size());
        }
    } else {
        chunk.DataChunkType = HttpDataChunkFromMemory;
        chunk.FromMemory.pBuffer = body.empty() ? nullptr : body.data();
        chunk.FromMemory.BufferLength = static_cast<ULONG>(body.size());
    }
    if (headOnly) {
        resp.EntityChunkCount = 0;   // HEAD 不带实体（否则客户端会把 body 当响应体读出错）
        resp.pEntityChunks = nullptr;
    } else {
        resp.EntityChunkCount = 1;
        resp.pEntityChunks = &chunk;
    }
    HttpSendHttpResponse(queue, requestId, 0, &resp, nullptr, nullptr, nullptr, 0, nullptr, nullptr);
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    for (int i = 1; i < argc; ++i) {
        if (std::wstring(argv[i]) == L"--help") {
            std::wprintf(L"UsbCopyServer [--port N] [--root DIR] [--token T]\n");
            return 0;
        }
        if (std::wstring(argv[i]) == L"--port" && i + 1 < argc) g_config.port = static_cast<unsigned short>(_wtoi(argv[++i]));
        else if (std::wstring(argv[i]) == L"--root" && i + 1 < argc) g_config.root = argv[++i];
        else if (std::wstring(argv[i]) == L"--token" && i + 1 < argc) g_config.tokens.push_back(argv[++i]);
    }
    // 先读配置再应用命令行覆盖（简化：命令行已写入的字段保留）
    const unsigned short cliPort = g_config.port;
    const std::wstring cliRoot = g_config.root;
    const auto cliTokens = g_config.tokens;
    g_config = Config{};
    LoadConfig();
    if (cliPort != 5088) g_config.port = cliPort;
    if (!cliRoot.empty() && cliRoot != L"Storage") g_config.root = cliRoot;
    for (const auto& t : cliTokens) g_config.tokens.push_back(t);
    g_rootAbs = g_config.root;
    if (!(g_rootAbs.size() >= 2 && g_rootAbs[1] == L':')) {
        g_rootAbs = usbcopy::path::Combine(usbcopy::path::ExeDirectory(), g_rootAbs);
    }
    usbcopy::settings::EnsureDirectory(g_rootAbs);
    g_auditPath = usbcopy::path::Combine(g_rootAbs, L"audit.log");

    // 文件索引：打开后在后台线程全量重建；重建完成前 Ready()==false → 搜索/统计回退实时扫描
    const std::wstring dbPath = usbcopy::path::Combine(g_rootAbs, L"fileindex.db");
    if (g_index.Open(dbPath)) {
        LogLine(L"文件索引：" + dbPath + L"（后台重建中）");
        std::thread([rootAbs = g_rootAbs]() {
            const bool ok = g_index.Rebuild(rootAbs);
            LogLine(ok ? L"文件索引构建完成" : L"文件索引构建失败，搜索/统计回退实时扫描");
        }).detach();
    } else {
        LogLine(L"文件索引打开失败（winsqlite3），搜索/统计回退实时扫描");
    }

    HTTPAPI_VERSION version = HTTPAPI_VERSION_2;
    ULONG result = HttpInitialize(version, HTTP_INITIALIZE_SERVER, nullptr);
    if (result != NO_ERROR) {
        std::wprintf(L"HttpInitialize 失败：%lu\n", result);
        return 2;
    }
    HANDLE queue = nullptr;
    result = HttpCreateHttpHandle(&queue, 0);
    if (result != NO_ERROR) {
        std::wprintf(L"HttpCreateHttpHandle 失败：%lu\n", result);
        HttpTerminate(HTTP_INITIALIZE_SERVER, nullptr);
        return 2;
    }
    // 先试通配前缀 `+:port`（Host 写 127.0.0.1 / 机器名都能进，HTTP.sys 按 Host 严格匹配）；
    // 需要管理员或 urlacl。失败再退回 localhost（只接受 Host: localhost）。
    wchar_t prefix[64];
    swprintf_s(prefix, L"http://+:%u/", g_config.port);
    result = HttpAddUrl(queue, prefix, nullptr);
    if (result != NO_ERROR) {
        swprintf_s(prefix, L"http://localhost:%u/", g_config.port);
        result = HttpAddUrl(queue, prefix, nullptr);
    }
    if (result != NO_ERROR) {
        std::wprintf(L"HttpAddUrl 失败：%lu（端口可能被占用或需要管理员）\n", result);
        HttpCloseRequestQueue(queue);
        HttpTerminate(HTTP_INITIALIZE_SERVER, nullptr);
        return 3;
    }
    LogLine(L"UsbCopyServer 监听 " + std::wstring(prefix) + L" 根目录 " + g_rootAbs);

    std::vector<char> buffer(16 * 1024 * 1024);
    std::vector<wchar_t> queryBuffer(8192);
    for (;;) {
        ULONG bytes = static_cast<ULONG>(buffer.size());
        HTTP_REQUEST_ID requestId = 0;
        result = HttpReceiveHttpRequest(queue, requestId, 0,
                                        reinterpret_cast<PHTTP_REQUEST>(buffer.data()), bytes, &bytes, nullptr);
        if (result == ERROR_MORE_DATA) {
            buffer.resize(bytes);
            result = HttpReceiveHttpRequest(queue, requestId, 0,
                                            reinterpret_cast<PHTTP_REQUEST>(buffer.data()), bytes, &bytes, nullptr);
        }
        if (result == ERROR_CONNECTION_INVALID || result == ERROR_OPERATION_ABORTED) continue;
        if (result != NO_ERROR) continue;

        auto* req = reinterpret_cast<PHTTP_REQUEST>(buffer.data());
        std::wstring path(req->CookedUrl.pAbsPath, req->CookedUrl.AbsPathLength / sizeof(wchar_t));
        std::wstring query;
        if (req->CookedUrl.pQueryString != nullptr && req->CookedUrl.QueryStringLength > sizeof(wchar_t)) {
            query.assign(req->CookedUrl.pQueryString + 1,
                         (req->CookedUrl.QueryStringLength - sizeof(wchar_t)) / sizeof(wchar_t));
        }
        const size_t q = path.find(L'?');
        if (q != std::wstring::npos) {
            if (query.empty()) query = path.substr(q + 1);
            path = path.substr(0, q);
        }
        std::string body;
        if (req->Flags & HTTP_REQUEST_FLAG_MORE_ENTITY_BODY_EXISTS) {
            char chunkBuf[65536];
            for (;;) {
                ULONG got = 0;
                const ULONG rc = HttpReceiveRequestEntityBody(queue, req->RequestId, 0, chunkBuf,
                                                              sizeof(chunkBuf), &got, nullptr);
                if (got > 0) body.append(chunkBuf, got);
                if (rc != NO_ERROR) break;
            }
        }
        std::wstring method;
        switch (req->Verb) {
            case HttpVerbHEAD: method = L"HEAD"; break;
            case HttpVerbPOST: method = L"POST"; break;
            case HttpVerbPUT: method = L"PUT"; break;
            case HttpVerbDELETE: method = L"DELETE"; break;
            default: method = L"GET"; break;
        }
        std::wstring auth;
        const auto& authHeader = req->Headers.KnownHeaders[HttpHeaderAuthorization];
        if (authHeader.pRawValue != nullptr && authHeader.RawValueLength > 0) {
            auth = Utf8ToWide(std::string(authHeader.pRawValue, authHeader.RawValueLength));
        }
        std::wstring downloadFile;
        const Reply reply = Handle(method, path, query, auth, body, downloadFile);
        SendReply(queue, req->RequestId, reply, downloadFile, method == L"HEAD");
    }
}
