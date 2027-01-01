#include "settings_bridge.h"

#include <algorithm>
#include <cwctype>
#include <initializer_list>
#include <limits>

namespace usbcopy::app {
namespace {

bool IsWhiteSpaceChar(wchar_t ch) {
    // C# char.IsWhiteSpace 的等价集：空白 + 分隔符（\u00A0 等由 iswspace 在 C locale 下
    // 不一定覆盖，这里显式列出常见项，足够覆盖配置输入）
    return ch == L' ' || ch == L'\t' || ch == L'\r' || ch == L'\n' || ch == L'\f' ||
           ch == L'\v' || ch == 0x00A0 || ch == 0x3000;
}

std::wstring TrimWhitespace(const std::wstring& text) {
    size_t begin = 0;
    size_t end = text.size();
    while (begin < end && IsWhiteSpaceChar(text[begin])) {
        ++begin;
    }
    while (end > begin && IsWhiteSpaceChar(text[end - 1])) {
        --end;
    }
    return text.substr(begin, end - begin);
}

bool IsBlank(const std::wstring& text) {
    for (wchar_t ch : text) {
        if (!IsWhiteSpaceChar(ch)) {
            return false;
        }
    }
    return true;
}

// C# AddCustomExtensions：按英文逗号切分 → Trim → TrimStart('.') → 拼 `*.ext`
void AppendCustomPatterns(const std::wstring& raw, std::vector<std::wstring>& patterns) {
    size_t start = 0;
    while (start <= raw.size()) {
        const size_t comma = raw.find(L',', start);
        const std::wstring piece =
            (comma == std::wstring::npos) ? raw.substr(start) : raw.substr(start, comma - start);
        std::wstring extension = TrimWhitespace(piece);
        size_t firstNonDot = 0;
        while (firstNonDot < extension.size() && extension[firstNonDot] == L'.') {
            ++firstNonDot;
        }
        extension.erase(0, firstNonDot);
        if (!extension.empty()) {
            patterns.push_back(L"*." + extension);
        }
        if (comma == std::wstring::npos) {
            break;
        }
        start = comma + 1;
    }
}

// C# `.Distinct()` 默认是**区分大小写**的字符串比较（基线 §2.3），保序去重
std::vector<std::wstring> DeduplicateCaseSensitive(const std::vector<std::wstring>& values) {
    std::vector<std::wstring> result;
    result.reserve(values.size());
    for (const std::wstring& value : values) {
        if (std::find(result.begin(), result.end(), value) == result.end()) {
            result.push_back(value);
        }
    }
    return result;
}

} // namespace

std::vector<std::wstring> BuildSearchPatterns(const settings::AppSettings& appSettings) {
    if (appSettings.copyAllFiles) {
        return { L"*.*" };
    }
    std::vector<std::wstring> patterns;
    const auto append = [&patterns](std::initializer_list<const wchar_t*> group) {
        patterns.reserve(patterns.size() + group.size());
        for (const wchar_t* pattern : group) {
            patterns.emplace_back(pattern);
        }
    };
    if (appSettings.copyPpt) {
        append({ L"*.ppt", L"*.pptx" });
    }
    if (appSettings.copyWord) {
        append({ L"*.doc", L"*.docx", L"*.txt" });
    }
    if (appSettings.copyExcel) {
        append({ L"*.xlsx", L"*.xls" });
    }
    if (appSettings.copyPdf) {
        append({ L"*.pdf" });
    }
    if (appSettings.copyImage) {
        append({ L"*.jpg", L"*.jpeg", L"*.png", L"*.gif", L"*.bmp", L"*.webp" });
    }
    if (appSettings.copyVideo) {
        append({ L"*.mp4", L"*.avi", L"*.mov", L"*.mkv", L"*.wmv", L"*.flv" });
    }
    if (appSettings.copyCompressed) {
        append({ L"*.zip", L"*.rar", L"*.7z",  L"*.tar", L"*.gz", L"*.bz2",
                 L"*.xz",  L"*.zst", L"*.001", L"*.iso", L"*.wim", L"*.cab" });
    }
    if (appSettings.useCustomExtensions && !IsBlank(appSettings.customExtensions)) {
        AppendCustomPatterns(appSettings.customExtensions, patterns);
    }
    if (appSettings.copyAudio) {
        append({ L"*.mp3", L"*.wma", L"*.wav", L"*.ape", L"*.ogg", L"*.flac", L"*.aac" });
    }
    return DeduplicateCaseSensitive(patterns);
}

int SpeedLimitBytesPerSecond(int speedLimitIndex) {
    switch (speedLimitIndex) {
        case 0:
            return 1 * 1024 * 1024;
        case 1:
            return 2 * 1024 * 1024;
        case 2:
            return 5 * 1024 * 1024;
        case 3:
            return 10 * 1024 * 1024;
        default:
            return 2 * 1024 * 1024;
    }
}

long long MegabytesToBytes(long long megabytes) {
    constexpr long long kBytesPerMegabyte = 1024LL * 1024LL;
    const long long maxValue = (std::numeric_limits<long long>::max)();
    const long long minValue = (std::numeric_limits<long long>::min)();
    if (megabytes > maxValue / kBytesPerMegabyte) {
        return maxValue;
    }
    if (megabytes < minValue / kBytesPerMegabyte) {
        return minValue;
    }
    return megabytes * kBytesPerMegabyte;
}

void ApplyAppSettings(const settings::AppSettings& appSettings, copy::CopyOptions& options) {
    options.targetDirectory = appSettings.targetDirectory;
    options.searchPatterns = BuildSearchPatterns(appSettings);
    options.createDirectoryTree = appSettings.createDirectoryTree;
    options.limitDirectoryDepth = appSettings.limitDirectoryDepth;
    options.maxDirectoryDepth = appSettings.limitDirectoryDepth
                                    ? appSettings.maxDirectoryDepth
                                    : (std::numeric_limits<int>::max)();
    options.filterByFolderName = appSettings.enableFolderNameFilter;
    options.folderNameKeywords = copy::ParseKeywords(appSettings.folderNameKeywords);
    options.filterByFileName = appSettings.enableFileNameFilter;
    options.fileNameKeywords = copy::ParseKeywords(appSettings.fileNameKeywords);
    options.enableSizeLimit = appSettings.enableFileSizeLimit;
    options.maxSizeBytes = MegabytesToBytes(appSettings.maxFileSizeMb);
    options.enableSpeedLimit = appSettings.enableSpeedLimit;
    options.speedLimitMinutes = appSettings.speedLimitMinutes;
    options.speedLimitBytesPerSecond = SpeedLimitBytesPerSecond(appSettings.speedLimitIndex);
    // Form1.BuildCopyOptions 不设置 CheckFreeSpace / CompareContent / ReverseCopyMarker /
    // ReverseCopyIndicator → 全部保持 CopyOptions 默认值（与 C# 默认构造一致）
    options.checkFreeSpace = true;
    options.stopCopyWhenFileExists = appSettings.enableStopCopyFile;
    options.stopCopyFileName = TrimWhitespace(appSettings.stopCopyFileName);
    options.reverseCopyWhenFileExists = appSettings.enableReverseCopyFile;
    options.reverseCopyFileName = TrimWhitespace(appSettings.reverseCopyFileName);
    options.duplicateAction = static_cast<copy::DuplicateAction>(appSettings.duplicateFileAction);
    options.compareContent = true;
    options.enableWhitelist = appSettings.enableWhitelist;
    options.whitelistedDriveIds = copy::ParseKeywords(appSettings.whitelistDriveIds);
}

} // namespace usbcopy::app
