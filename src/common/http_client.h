#pragma once

// ============================================================================
//  http_client —— WinHTTP 薄封装（M4，客户端上传用）
//
//  只做三件事：拼 URL、加认证头、发请求/收响应。
//  协议细节（哪些端点、什么方法、路径语义）在 remote_upload，不在这一层。
//
//  认证（1:1 复刻 NetworkHelper.GetClient）：
//    · ApiToken 非空 → `Authorization: Bearer <token>`
//    · 否则 Password 非空 → `Authorization: Basic base64("usercopy:<password>")`
//  证书：`validateCertificate=false` 时忽略证书错误（对应 C# 的
//        HttpClientHandler.ServerCertificateCustomValidationCallback = ... Always）
// ============================================================================

#include <string>

namespace usbcopy::http {

struct Config {
    std::wstring baseUrl;                    // http(s)://host[:port][/prefix]（不含 /api）
    std::wstring apiBasePath = L"/api/file"; // 与 C# ServerConfig.ApiBasePath 默认值一致
    std::wstring apiToken;                   // 明文（由调用方从设置解密）
    std::wstring password;
    bool validateCertificate = true;
    int timeoutSeconds = 30;
};

struct Response {
    int status = 0;       // HTTP 状态码；0 = 连接失败/超时（见 error）
    std::string body;
    std::wstring error;   // Win32 错误描述（status==0 时非空）
    bool ok() const { return status >= 200 && status < 300; }
};

// UTF-8 百分号编码（除 A-Z a-z 0-9 - _ . ~ 外全部 %XX；空格编码为 %20）
std::wstring PercentEncode(const std::wstring& text);

// baseUrl 去尾斜杠 + apiBasePath（统一成不带尾斜杠）
std::wstring ApiBaseUrl(const Config& config);
// 健康检查地址：baseUrl + "/api/health"（不在 apiBasePath 下，免认证）
std::wstring HealthUrl(const Config& config);

class Client {
public:
    explicit Client(const Config& config) : config_(config) {}

    Response Get(const std::wstring& url);
    Response Head(const std::wstring& url);
    Response Delete(const std::wstring& url);
    Response Post(const std::wstring& url);
    Response Put(const std::wstring& url, const void* data, size_t size);

    const Config& config() const { return config_; }

private:
    Response Send(const wchar_t* verb, const std::wstring& url, const void* data, size_t size);

    Config config_;
};

} // namespace usbcopy::http
