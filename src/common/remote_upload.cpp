#include "remote_upload.h"

#include <windows.h>

#include <algorithm>
#include <string>
#include <vector>

#include "path_util.h"
#include "volume.h"
#include "win_util.h"

namespace usbcopy::remote {
namespace {

http::Config ToHttp(const Config& config) {
    http::Config c;
    c.baseUrl = config.baseUrl;
    c.apiBasePath = config.apiBasePath;
    c.apiToken = config.apiToken;
    c.password = config.password;
    c.validateCertificate = config.validateCertificate;
    c.timeoutSeconds = config.timeoutSeconds;
    return c;
}

std::wstring NormalizeRemotePath(const std::wstring& path) {
    std::wstring out = path;
    std::replace(out.begin(), out.end(), L'\\', L'/');
    while (!out.empty() && out.front() == L'/') {
        out.erase(out.begin());
    }
    return out;
}

std::wstring ShortError(const http::Response& response) {
    if (!response.error.empty()) {
        return response.error;
    }
    wchar_t buffer[64]{};
    swprintf_s(buffer, L"HTTP %d", response.status);
    std::wstring message = buffer;
    if (!response.body.empty()) {
        std::string body = response.body.substr(0, 220);
        message += L" " + std::wstring(body.begin(), body.end());
    }
    return message;
}

// 解析 chunk-status 的 JSON 数组（只认整数，别的字符一律跳过）
std::vector<int> ParseIndices(const std::string& body) {
    std::vector<int> indices;
    int value = 0;
    bool inNumber = false;
    for (char ch : body) {
        if (ch >= '0' && ch <= '9') {
            value = value * 10 + (ch - '0');
            inNumber = true;
        } else {
            if (inNumber) {
                indices.push_back(value);
                value = 0;
                inNumber = false;
            }
        }
    }
    if (inNumber) {
        indices.push_back(value);
    }
    return indices;
}

Result UploadWhole(const Config& config, const std::wstring& remotePath,
                   const std::wstring& localPath) {
    Result result;
    std::string data;
    {
        util::HandleGuard file(CreateFileW(path::ToExtended(localPath).c_str(), GENERIC_READ,
                                           FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                           FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!file) {
            result.error = L"无法打开源文件：" + localPath;
            return result;
        }
        LARGE_INTEGER size{};
        if (!GetFileSizeEx(file.get(), &size)) {
            result.error = L"无法读取文件大小：" + localPath;
            return result;
        }
        data.resize(static_cast<size_t>(size.QuadPart));
        size_t offset = 0;
        while (offset < data.size()) {
            DWORD read = 0;
            const DWORD want = static_cast<DWORD>(
                (std::min)(static_cast<size_t>(1 << 20), data.size() - offset));
            if (!ReadFile(file.get(), data.data() + offset, want, &read, nullptr) || read == 0) {
                result.error = L"读取源文件失败：" + localPath;
                return result;
            }
            offset += read;
        }
    }

    http::Client client(ToHttp(config));
    const std::wstring url = http::ApiBaseUrl(client.config()) + L"/file?path=" +
                             http::PercentEncode(remotePath);
    const http::Response response = client.Put(url, data.data(), data.size());
    result.ok = response.ok();
    if (!result.ok) {
        result.error = ShortError(response);
    }
    return result;
}

Result UploadChunked(const Config& config, const std::wstring& remotePath,
                     const std::wstring& localPath, long long size) {
    Result result;
    const long long chunkSize = (config.chunkSizeBytes > 0) ? config.chunkSizeBytes : (1024 * 1024);
    const int total = static_cast<int>((size + chunkSize - 1) / chunkSize);
    if (total <= 0) {
        result.ok = true;
        return result;
    }

    http::Client client(ToHttp(config));
    const std::wstring base = http::ApiBaseUrl(client.config());
    const std::wstring enc = http::PercentEncode(remotePath);

    // 断点续传：先查已上传分块
    std::vector<bool> uploaded(static_cast<size_t>(total), false);
    {
        const http::Response status = client.Get(base + L"/chunk-status?path=" + enc);
        if (status.ok()) {
            for (int index : ParseIndices(status.body)) {
                if (index >= 0 && index < total) {
                    uploaded[static_cast<size_t>(index)] = true;
                }
            }
        }
    }

    util::HandleGuard file(CreateFileW(path::ToExtended(localPath).c_str(), GENERIC_READ,
                                       FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                       FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file) {
        result.error = L"无法打开源文件：" + localPath;
        return result;
    }

    std::string buffer(static_cast<size_t>(chunkSize), '\0');
    for (int index = 0; index < total; ++index) {
        if (uploaded[static_cast<size_t>(index)]) {
            continue;
        }
        const long long offset = static_cast<long long>(index) * chunkSize;
        const DWORD want = static_cast<DWORD>((std::min)(chunkSize, size - offset));
        LARGE_INTEGER position{};
        position.QuadPart = offset;
        if (!SetFilePointerEx(file.get(), position, nullptr, FILE_BEGIN)) {
            result.error = L"定位源文件失败：" + localPath;
            return result;
        }
        size_t got = 0;
        while (got < want) {
            DWORD read = 0;
            if (!ReadFile(file.get(), buffer.data() + got, want - static_cast<DWORD>(got), &read,
                          nullptr) || read == 0) {
                result.error = L"读取源文件失败：" + localPath;
                return result;
            }
            got += read;
        }
        const std::wstring url = base + L"/chunk?path=" + enc + L"&index=" +
                                 std::to_wstring(index) + L"&total=" + std::to_wstring(total);
        const http::Response response = client.Put(url, buffer.data(), got);
        if (!response.ok()) {
            result.error = L"分块 " + std::to_wstring(index) + L" 上传失败：" + ShortError(response);
            return result;
        }
    }

    const std::wstring mergeUrl =
        base + L"/merge?path=" + enc + L"&total=" + std::to_wstring(total);
    const http::Response merge = client.Post(mergeUrl);
    result.ok = merge.ok();
    if (!result.ok) {
        result.error = L"合并失败：" + ShortError(merge);
    }
    return result;
}

Result UploadOnce(const Config& config, const std::wstring& remotePath,
                  const std::wstring& localPath) {
    volume::FileStat stat;
    if (!volume::StatFile(localPath, stat)) {
        Result failed;
        failed.error = L"无法读取源文件信息：" + localPath;
        return failed;
    }
    if (config.useChunked && stat.size > config.chunkSizeBytes) {
        return UploadChunked(config, remotePath, localPath, stat.size);
    }
    return UploadWhole(config, remotePath, localPath);
}

} // namespace

Result TestConnection(const Config& config) {
    Result result;
    http::Config httpConfig = ToHttp(config);
    httpConfig.apiToken.clear();
    httpConfig.password.clear();   // 健康检查免认证
    http::Client client(httpConfig);
    const http::Response response = client.Get(http::HealthUrl(httpConfig));
    result.ok = response.ok();
    if (!result.ok) {
        result.error = ShortError(response);
    }
    return result;
}

bool RemoteExists(const Config& config, const std::wstring& remoteRelativePath) {
    http::Client client(ToHttp(config));
    const std::wstring path = NormalizeRemotePath(remoteRelativePath);
    const http::Response response =
        client.Head(http::ApiBaseUrl(client.config()) + L"/file?path=" + http::PercentEncode(path));
    return response.ok();
}

Result DeleteRemote(const Config& config, const std::wstring& remoteRelativePath) {
    Result result;
    http::Client client(ToHttp(config));
    const std::wstring path = NormalizeRemotePath(remoteRelativePath);
    const http::Response response =
        client.Delete(http::ApiBaseUrl(client.config()) + L"/file?path=" + http::PercentEncode(path));
    result.ok = response.ok();
    if (!result.ok) {
        result.error = ShortError(response);
    }
    return result;
}

Result UploadFile(const Config& config, const std::wstring& remoteRelativePath,
                  const std::wstring& localFullPath) {
    const std::wstring path = NormalizeRemotePath(remoteRelativePath);
    Result last;
    const int retries = (config.maxRetries < 0) ? 0 : config.maxRetries;
    for (int attempt = 0; attempt <= retries; ++attempt) {
        last = UploadOnce(config, path, localFullPath);
        if (last.ok) {
            return last;
        }
        if (attempt < retries) {
            Sleep(static_cast<DWORD>(1000 * (attempt + 1)));   // C#: Delay(1000 * retryCount)
        }
    }
    return last;
}

} // namespace usbcopy::remote
