#include "http_client.h"

#include <windows.h>
#include <winhttp.h>

#include <cstdio>
#include <string>
#include <vector>

#include "win_util.h"

namespace usbcopy::http {
namespace {

const wchar_t* const kWinHttpDll = L"winhttp.dll";

std::wstring Utf8ToWide(const std::string& text) {
    if (text.empty()) {
        return std::wstring();
    }
    const int count = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                          nullptr, 0);
    std::wstring out(static_cast<size_t>(count), 0);
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), count);
    return out;
}

std::string Base64(const std::string& input) {
    static const char* kTable =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    size_t i = 0;
    while (i + 2 < input.size()) {
        const unsigned char a = static_cast<unsigned char>(input[i]);
        const unsigned char b = static_cast<unsigned char>(input[i + 1]);
        const unsigned char c = static_cast<unsigned char>(input[i + 2]);
        out.push_back(kTable[a >> 2]);
        out.push_back(kTable[((a & 3) << 4) | (b >> 4)]);
        out.push_back(kTable[((b & 15) << 2) | (c >> 6)]);
        out.push_back(kTable[c & 63]);
        i += 3;
    }
    if (i < input.size()) {
        const unsigned char a = static_cast<unsigned char>(input[i]);
        const unsigned char b = (i + 1 < input.size()) ? static_cast<unsigned char>(input[i + 1]) : 0;
        out.push_back(kTable[a >> 2]);
        out.push_back(kTable[((a & 3) << 4) | (b >> 4)]);
        out.push_back(i + 1 < input.size() ? kTable[(b & 15) << 2] : '=');
        out.push_back('=');
    }
    return out;
}

struct ParsedUrl {
    std::wstring host;
    unsigned short port = 0;
    std::wstring path;   // 以 / 开头，含查询串
    bool secure = false;
    bool valid = false;
};

ParsedUrl ParseUrl(const std::wstring& url) {
    ParsedUrl parsed;
    const size_t schemeEnd = url.find(L"://");
    if (schemeEnd == std::wstring::npos) {
        return parsed;
    }
    const std::wstring scheme = url.substr(0, schemeEnd);
    parsed.secure = (_wcsicmp(scheme.c_str(), L"https") == 0);
    if (!parsed.secure && _wcsicmp(scheme.c_str(), L"http") != 0) {
        return parsed;
    }
    const size_t hostStart = schemeEnd + 3;
    size_t hostEnd = url.find(L'/', hostStart);
    if (hostEnd == std::wstring::npos) {
        hostEnd = url.size();
        parsed.path = L"/";
    } else {
        parsed.path = url.substr(hostEnd);
    }
    std::wstring hostPort = url.substr(hostStart, hostEnd - hostStart);
    // 去掉 userinfo（理论上不会出现）
    const size_t at = hostPort.find_last_of(L'@');
    if (at != std::wstring::npos) {
        hostPort.erase(0, at + 1);
    }
    if (!hostPort.empty() && hostPort.front() == L'[') {   // IPv6 字面量
        const size_t close = hostPort.find(L']');
        if (close == std::wstring::npos) {
            return parsed;
        }
        parsed.host = hostPort.substr(0, close + 1);
        if (close + 1 < hostPort.size() && hostPort[close + 1] == L':') {
            parsed.port = static_cast<unsigned short>(_wtoi(hostPort.c_str() + close + 2));
        }
    } else {
        const size_t colon = hostPort.find_last_of(L':');
        if (colon != std::wstring::npos) {
            parsed.host = hostPort.substr(0, colon);
            parsed.port = static_cast<unsigned short>(_wtoi(hostPort.c_str() + colon + 1));
        } else {
            parsed.host = hostPort;
        }
    }
    if (parsed.host.empty()) {
        return parsed;
    }
    if (parsed.port == 0) {
        parsed.port = parsed.secure ? INTERNET_DEFAULT_HTTPS_PORT : INTERNET_DEFAULT_HTTP_PORT;
    }
    parsed.valid = true;
    return parsed;
}

std::wstring TrimTrailingSlash(std::wstring text) {
    while (!text.empty() && (text.back() == L'/' || text.back() == L'\\')) {
        text.pop_back();
    }
    return text;
}

} // namespace

std::wstring PercentEncode(const std::wstring& text) {
    const std::string utf8 = util::ToUtf8(text);
    std::wstring out;
    static const wchar_t* kHex = L"0123456789ABCDEF";
    for (unsigned char ch : utf8) {
        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
            ch == '-' || ch == '_' || ch == '.' || ch == '~') {
            out.push_back(static_cast<wchar_t>(ch));
        } else {
            out.push_back(L'%');
            out.push_back(kHex[ch >> 4]);
            out.push_back(kHex[ch & 15]);
        }
    }
    return out;
}

std::wstring ApiBaseUrl(const Config& config) {
    std::wstring base = TrimTrailingSlash(config.baseUrl);
    std::wstring path = config.apiBasePath.empty() ? L"/api/file" : config.apiBasePath;
    if (path.front() != L'/') {
        path.insert(path.begin(), L'/');
    }
    while (!path.empty() && path.back() == L'/') {
        path.pop_back();
    }
    return base + path;
}

std::wstring HealthUrl(const Config& config) {
    return TrimTrailingSlash(config.baseUrl) + L"/api/health";
}

Response Client::Get(const std::wstring& url) { return Send(L"GET", url, nullptr, 0); }
Response Client::Head(const std::wstring& url) { return Send(L"HEAD", url, nullptr, 0); }
Response Client::Delete(const std::wstring& url) { return Send(L"DELETE", url, nullptr, 0); }
Response Client::Post(const std::wstring& url) { return Send(L"POST", url, nullptr, 0); }

Response Client::Put(const std::wstring& url, const void* data, size_t size) {
    return Send(L"PUT", url, data, size);
}

Response Client::Send(const wchar_t* verb, const std::wstring& url, const void* data, size_t size) {
    Response response;
    const ParsedUrl parsed = ParseUrl(url);
    if (!parsed.valid) {
        response.error = L"无效的服务器地址：" + url;
        return response;
    }

    HINTERNET session = WinHttpOpen(L"UsbCopy/1.8", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (session == nullptr) {
        session = WinHttpOpen(L"UsbCopy/1.8", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    }
    if (session == nullptr) {
        response.error = L"WinHttpOpen 失败：" + util::Win32Message(GetLastError());
        return response;
    }
    const int timeoutMs = (config_.timeoutSeconds > 0 ? config_.timeoutSeconds : 30) * 1000;
    WinHttpSetTimeouts(session, timeoutMs, timeoutMs, timeoutMs, timeoutMs);
    if (parsed.secure && !config_.validateCertificate) {
        DWORD flags = SECURITY_FLAG_IGNORE_UNKNOWN_CA | SECURITY_FLAG_IGNORE_CERT_DATE_INVALID |
                      SECURITY_FLAG_IGNORE_CERT_CN_INVALID |
                      SECURITY_FLAG_IGNORE_CERT_WRONG_USAGE;
        WinHttpSetOption(session, WINHTTP_OPTION_SECURITY_FLAGS, &flags, sizeof(flags));
    }

    HINTERNET connection = WinHttpConnect(session, parsed.host.c_str(), parsed.port, 0);
    if (connection == nullptr) {
        response.error = L"WinHttpConnect 失败：" + util::Win32Message(GetLastError());
        WinHttpCloseHandle(session);
        return response;
    }

    HINTERNET request = WinHttpOpenRequest(
        connection, verb, parsed.path.c_str(), nullptr, WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES, parsed.secure ? WINHTTP_FLAG_SECURE : 0);
    if (request == nullptr) {
        response.error = L"WinHttpOpenRequest 失败：" + util::Win32Message(GetLastError());
        WinHttpCloseHandle(connection);
        WinHttpCloseHandle(session);
        return response;
    }

    // ---- 认证头（与 NetworkHelper.GetClient 一致：Bearer 优先，否则 Basic）----
    std::wstring headers;
    if (!config_.apiToken.empty()) {
        headers += L"Authorization: Bearer " + config_.apiToken + L"\r\n";
    } else if (!config_.password.empty()) {
        const std::string raw = "usercopy:" + util::ToUtf8(config_.password);
        headers += L"Authorization: Basic " + Utf8ToWide(Base64(raw)) + L"\r\n";
    }
    if (size > 0 || wcscmp(verb, L"PUT") == 0 || wcscmp(verb, L"POST") == 0) {
        headers += L"Content-Type: application/octet-stream\r\n";
    }
    if (!headers.empty()) {
        WinHttpAddRequestHeaders(request, headers.c_str(), static_cast<DWORD>(headers.size()),
                                 WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    }

    if (size > 0) {
        wchar_t contentLength[32]{};
        swprintf_s(contentLength, L"Content-Length: %zu\r\n", size);
        WinHttpAddRequestHeaders(request, contentLength,
                                 static_cast<DWORD>(wcslen(contentLength)),
                                 WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    }

    const BOOL sent = WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                         size > 0 ? const_cast<void*>(data) : WINHTTP_NO_REQUEST_DATA,
                                         static_cast<DWORD>(size), static_cast<DWORD>(size), 0);
    if (!sent || !WinHttpReceiveResponse(request, nullptr)) {
        response.error = L"请求失败：" + util::Win32Message(GetLastError());
        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connection);
        WinHttpCloseHandle(session);
        return response;
    }

    DWORD status = 0;
    DWORD statusSize = sizeof(status);
    if (WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize,
                            WINHTTP_NO_HEADER_INDEX)) {
        response.status = static_cast<int>(status);
    }

    for (;;) {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request, &available) || available == 0) {
            break;
        }
        std::string chunk(available, '\0');
        DWORD read = 0;
        if (!WinHttpReadData(request, chunk.data(), available, &read) || read == 0) {
            break;
        }
        response.body.append(chunk.data(), read);
    }

    WinHttpCloseHandle(request);
    WinHttpCloseHandle(connection);
    WinHttpCloseHandle(session);
    return response;
}

} // namespace usbcopy::http
