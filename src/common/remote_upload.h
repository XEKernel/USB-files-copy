#pragma once

// ============================================================================
//  remote_upload —— 服务端协议层（M4，对应 C# NetworkHelper / HttpFileDestination）
//
//  端点（与现有 .NET 服务端对齐，§3）：
//    GET  {base}/api/health                          健康检查（免认证）
//    HEAD {api}/file?path=                           文件存在？
//    PUT  {api}/file?path=                           整文件上传
//    DELETE {api}/file?path=                         删除
//    GET  {api}/chunk-status?path=                   已上传分块 index 列表（JSON 数组）
//    PUT  {api}/chunk?path=&index=&total=            上传单个分块
//    POST {api}/merge?path=&total=                   合并
//
//  上传策略（1:1 复刻 HttpFileDestination.WriteFileAsync）：
//    · useChunked && size > chunkSize → 分块（含断点续传：先查 chunk-status 跳过已有分块）
//    · 否则整文件 PUT
//    · 失败重试 maxRetries 次，间隔 1s×attempt（C# 同样）
// ============================================================================

#include <string>

#include "http_client.h"

namespace usbcopy::remote {

struct Config {
    std::wstring baseUrl;
    std::wstring apiBasePath = L"/api/file";
    std::wstring apiToken;
    std::wstring password;
    bool validateCertificate = true;
    int timeoutSeconds = 30;
    int chunkSizeBytes = 1024 * 1024;
    int maxRetries = 3;
    bool useChunked = true;
};

struct Result {
    bool ok = false;
    std::wstring error;
};

// GET /api/health（只说明服务在线；令牌错误也会 200 —— 与 C# 注释一致）
Result TestConnection(const Config& config);

// 远程是否存在该路径（HEAD 返回 2xx）
bool RemoteExists(const Config& config, const std::wstring& remoteRelativePath);

Result DeleteRemote(const Config& config, const std::wstring& remoteRelativePath);

// 上传单个文件。remoteRelativePath 用 '/' 分隔、相对远程根。
Result UploadFile(const Config& config, const std::wstring& remoteRelativePath,
                  const std::wstring& localFullPath);

} // namespace usbcopy::remote
