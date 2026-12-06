#include "copy_engine.h"

// ============================================================================
//  copy_engine 实现（M2-A：遍历 + CopyFileExW + SetFileTime + 计数 + FileReport）
//
//  行为契约逐条对应 兼容性基线.md：
//    · 先本目录文件、再子目录递归（C# CopyDirectoryAsync:320-338）
//    · 同一目录内模式集取并集去重（D37 / §17.28）
//    · 深度 guard 在「要不要递归」处（§17.24）；根目录 depth=0
//    · 取消：cancelAfterMs 截止时间由 CopyProgressRoutine / 循环检查点打断（§17.4/D38）
//    · 复制：CopyFileExW + SetFileTime 写回源 mtime（D8）；失败重试 1s/2s/3s（§17.6）
//    · 计数：Counters，total == success + failure（§17.31）
//    · FileReport 的 dst* 一律是「处理完那一刻」目标盘真实值（§17.48）
//    · dryRun：不建目录 / 不写文件 / 不设时间，dst* 保持运行前状态（§17.41）
//
//  不抛异常、不继承；所有路径都用扩展长路径（path::ToExtended）交给 Win32。
// ============================================================================

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "file_filter.h"
#include "name_util.h"
#include "path_util.h"
#include "settings.h"
#include "volume.h"
#include "win_util.h"

namespace usbcopy::copy {

namespace {

// ---------------------------------------------------------------------------
//  小工具
// ---------------------------------------------------------------------------

std::wstring ToForwardSlashes(const std::wstring& text) {
    std::wstring result = text;
    for (wchar_t& c : result) {
        if (c == L'\\') {
            c = L'/';
        }
    }
    return result;
}

std::wstring ToBackslashes(const std::wstring& text) {
    std::wstring result = text;
    for (wchar_t& c : result) {
        if (c == L'/') {
            c = L'\\';
        }
    }
    return result;
}

// 相对路径拼接：输出一律 '/' 分隔（§13 通则 2）；空父目录时不留前导 '/'
std::wstring JoinRelative(const std::wstring& relativeDir, const std::wstring& name) {
    if (relativeDir.empty()) {
        return name;
    }
    return relativeDir + L"/" + name;
}

long long FileTimeValue(const FILETIME& time) {
    return static_cast<long long>((static_cast<unsigned long long>(time.dwHighDateTime) << 32) |
                                  static_cast<unsigned long long>(time.dwLowDateTime));
}

FILETIME MakeFileTime(long long value) {
    FILETIME time{};
    const unsigned long long raw = static_cast<unsigned long long>(value);
    time.dwLowDateTime = static_cast<DWORD>(raw & 0xFFFFFFFFULL);
    time.dwHighDateTime = static_cast<DWORD>(raw >> 32);
    return time;
}

// §17.6 的简化：C# 只对 IOException / UnauthorizedAccessException 重试，
// 这里映射成「共享冲突 / 锁冲突 / 拒绝访问」三类 Win32 错误。
bool ContainsNoCase(const std::wstring& haystack, const std::wstring& needle) {
    if (needle.empty() || haystack.size() < needle.size()) {
        return false;
    }
    const int needleLength = static_cast<int>(needle.size());
    for (size_t i = 0; i + needle.size() <= haystack.size(); ++i) {
        if (CompareStringOrdinal(haystack.c_str() + i, needleLength, needle.c_str(), needleLength,
                                 TRUE) == CSTR_EQUAL) {
            return true;
        }
    }
    return false;
}

// 目录树 txt 的换行：C# 用 CRLF（§17.8）
constexpr const wchar_t* kCrLf = L"\r\n";

// 逐块比较两个文件内容（C# 用 SHA256 比哈希；逐字节等价、更快、无加密依赖）
bool SameFileContent(const std::wstring& left, const std::wstring& right, long long leftSize) {
    if (leftSize < 0) {
        return false;
    }
    util::HandleGuard a(CreateFileW(path::ToExtended(left).c_str(), GENERIC_READ, FILE_SHARE_READ,
                                    nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    util::HandleGuard b(CreateFileW(path::ToExtended(right).c_str(), GENERIC_READ, FILE_SHARE_READ,
                                    nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!a || !b) {
        return false;
    }
    constexpr DWORD kChunk = 65536;
    std::vector<char> bufferA(kChunk);
    std::vector<char> bufferB(kChunk);
    long long remaining = leftSize;
    while (remaining > 0) {
        const DWORD want =
            static_cast<DWORD>((std::min)(remaining, static_cast<long long>(kChunk)));
        DWORD gotA = 0;
        DWORD gotB = 0;
        if (!ReadFile(a.get(), bufferA.data(), want, &gotA, nullptr) || gotA != want) {
            return false;
        }
        if (!ReadFile(b.get(), bufferB.data(), want, &gotB, nullptr) || gotB != want) {
            return false;
        }
        if (std::memcmp(bufferA.data(), bufferB.data(), want) != 0) {
            return false;
        }
        remaining -= static_cast<long long>(want);
    }
    // 大小已先比过；再确认目标没有多出的尾巴（防止比较期间被改写）
    char extra = 0;
    DWORD got = 0;
    return !(ReadFile(b.get(), &extra, 1, &got, nullptr) && got > 0);
}

// KeepBoth 的候选名：stem (n)ext，n 从 1 开始（C# 的 name (1).ext）
std::wstring UniqueTargetPath(const std::wstring& directory, const std::wstring& fileName) {
    const size_t dot = fileName.find_last_of(L'.');
    const std::wstring stem = dot == std::wstring::npos ? fileName : fileName.substr(0, dot);
    const std::wstring extension =
        dot == std::wstring::npos ? std::wstring() : fileName.substr(dot);
    for (int counter = 1; counter <= 9999; ++counter) {
        const std::wstring candidate =
            stem + L" (" + std::to_wstring(counter) + L")" + extension;
        const std::wstring full = path::Combine(directory, candidate);
        if (!path::FileExists(full)) {
            return full;
        }
    }
    return path::Combine(directory, fileName);
}

bool IsTransientError(DWORD error) {
    return error == ERROR_SHARING_VIOLATION || error == ERROR_LOCK_VIOLATION ||
           error == ERROR_ACCESS_DENIED;
}

// ---------------------------------------------------------------------------
//  限速窗口（§17.49 / D36）：进程级表，供 headless/GUI 与 M2-C 共用
// ---------------------------------------------------------------------------

std::mutex& DriveInsertionMutex() {
    static std::mutex mutex;
    return mutex;
}

std::map<std::wstring, unsigned long long>& DriveInsertionTable() {
    static std::map<std::wstring, unsigned long long> table;
    return table;
}

// ---------------------------------------------------------------------------
//  Engine：一次 RunCopyEngine 的全部状态（同步、单线程）
// ---------------------------------------------------------------------------

struct Engine {
    Engine(const EngineParams& parameters, const CopyOptions& options,
           const CopyCallbacks& callbacks)
        : params_(parameters),
          options_(options),
          callbacks_(callbacks),
          counters_(&callbacks),
          stopEvent_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}

    EngineStats Run();

    // ---- 复制进度回调（取消检查点之一：文件写盘途中）----
    static DWORD CALLBACK ProgressThunk(LARGE_INTEGER totalFileSize,
                                        LARGE_INTEGER totalBytesTransferred,
                                        LARGE_INTEGER /*streamSize*/,
                                        LARGE_INTEGER /*streamBytesTransferred*/,
                                        DWORD /*streamNumber*/, DWORD /*callbackReason*/,
                                        HANDLE /*sourceFile*/, HANDLE /*destinationFile*/,
                                        LPVOID data) {
        Engine* engine = static_cast<Engine*>(data);
        if (engine == nullptr) {
            return PROGRESS_CONTINUE;
        }
        return engine->OnCopyProgress(totalBytesTransferred.QuadPart, totalFileSize.QuadPart);
    }

    DWORD OnCopyProgress(long long transferred, long long total) {
        if (CancelDue()) {
            cancelPending_ = true;
            return PROGRESS_CANCEL;
        }
        if (callbacks_.onProgress) {
            callbacks_.onProgress(currentRelativePath_, transferred, total);
        }
        return PROGRESS_CONTINUE;
    }

    // ---- 日志（同时累计 stats.logLines）----
    void Log(const std::wstring& message, bool isError) {
        ++stats_.logLines;
        if (callbacks_.onLog) {
            callbacks_.onLog(message, isError);
        }
    }

    bool CancelDue() const {
        if (deadlineTick_ != 0 && GetTickCount64() >= deadlineTick_) {
            return true;
        }
        // M3：GUI 的「取消复制」与 headless 的 --cancel-after 走同一批检查点
        return params_.userCancel != nullptr && params_.userCancel->load(std::memory_order_relaxed);
    }

    // 取消检查点：已到截止时间就置 cancelled 并返回 true（调用方停止后续处理）
    bool CheckCancelled() {
        if (!cancelled_ && CancelDue()) {
            cancelled_ = true;
        }
        return cancelled_;
    }

    // 可被取消打断的等待（§17.6：不用 Sleep；stopEvent 由截止时间模拟）
    bool WaitInterruptible(unsigned long long totalMs) {
        const unsigned long long start = GetTickCount64();
        for (;;) {
            if (CancelDue()) {
                return false;
            }
            const unsigned long long elapsed = GetTickCount64() - start;
            if (elapsed >= totalMs) {
                return true;
            }
            const unsigned long long remain = totalMs - elapsed;
            const DWORD slice = static_cast<DWORD>(remain > 100ULL ? 100ULL : remain);
            if (stopEvent_.get() == nullptr) {
                WaitForSingleObject(GetCurrentProcess(), slice);
            } else if (WaitForSingleObject(stopEvent_.get(), slice) == WAIT_OBJECT_0) {
                return false;
            }
        }
    }

    // ---- 目标路径 ----
    std::wstring BuildTargetDir(const std::wstring& relativeDir) const {
        if (relativeDir.empty()) {
            return targetBase_;
        }
        return path::Combine(targetBase_, ToBackslashes(relativeDir));
    }

    // ---- 目标真实状态（§17.48）----
    void ReadTargetState(const std::wstring& targetPath, bool& exists, long long& bytes,
                         long long& ft) const {
        exists = false;
        bytes = 0;
        ft = 0;
        volume::FileStat target{};
        if (!volume::StatFile(targetPath, target) || !target.exists) {
            return;
        }
        // 同名目录不算「目标文件存在」（C# 用 File.Exists，目录返回 false）
        if ((target.attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            return;
        }
        exists = true;
        bytes = target.size;
        ft = target.lastWriteFt;
    }

    void EmitFileReport(const std::wstring& relativePath, DecisionKind kind, const wchar_t* reason,
                        const volume::FileStat& sourceStat, const std::wstring& targetPath,
                        const std::wstring& error) {
        FileReport report;
        report.path = relativePath;
        report.kind = kind;
        report.reason = reason == nullptr ? reason::kNone : reason;
        report.bytes = sourceStat.size;
        report.srcFt = sourceStat.lastWriteFt;
        ReadTargetState(targetPath, report.dstExists, report.dstBytes, report.dstFt);
        report.attempts = 1; // §17.61：C++ 恒为 1
        report.error = error;
        if (callbacks_.onFileHandled) {
            callbacks_.onFileHandled(report);
        }
        ++stats_.filesDecided;
    }

    void EmitDirectorySkipped(const std::wstring& relativePath, const wchar_t* reason) {
        if (callbacks_.onDirectorySkipped) {
            callbacks_.onDirectorySkipped(relativePath, reason == nullptr ? reason::kNone : reason);
        }
    }

    // ---- 日志文案（§17.11 映射表，便于与 C# harness 对读）----
    void LogSkipReason(const wchar_t* reason, const std::wstring& fullPath) {
        const std::wstring text = reason == nullptr ? std::wstring() : std::wstring(reason);
        if (text == reason::kSizeLimit) {
            Log(L"文件过大已跳过：" + fullPath, true); // C# 走 isError
        } else if (text == reason::kNameFilter) {
            Log(L"文件名不包含关键词：" + fullPath, false);
        } else if (text == reason::kDuplicateSkip) {
            Log(L"跳过已存在文件：" + fullPath, false);
        } else {
            // system-file / marker-file / system-attr / hidden-attr / reparse-point
            Log(L"跳过文件：" + fullPath, false);
        }
    }

    // 写回源 mtime（D8）。失败只记日志、不推翻已经成功的字节复制。
    void SetSourceLastWrite(const std::wstring& targetPath, long long sourceFt) {
        util::HandleGuard handle(CreateFileW(path::ToExtended(targetPath).c_str(), GENERIC_WRITE,
                                            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!handle) {
            Log(L"设置文件时间失败：" + targetPath + L" | 错误：" + util::Win32Message(GetLastError()),
                true);
            return;
        }
        FILETIME fileTime = MakeFileTime(sourceFt);
        if (!SetFileTime(handle.get(), nullptr, nullptr, &fileTime)) {
            Log(L"设置文件时间失败：" + targetPath + L" | 错误：" + util::Win32Message(GetLastError()),
                true);
        }
    }

    void ReportCancelled(const std::wstring& fullSource, const std::wstring& relativePath,
                         const volume::FileStat& sourceStat, const std::wstring& targetPath) {
        cancelled_ = true;
        Log(L"复制已取消：" + fullSource, false);
        counters_.Cancel(relativePath);
        EmitFileReport(relativePath, DecisionKind::Cancelled, reason::kCancelled, sourceStat,
                       targetPath, L"已取消");
    }

    // ---- 限速（§17.14 / §17.21 / §17.23 / §17.31）----
    // 每个文件判一次（不在重试循环里重判）；表里没该盘 = 不限速
    // （D31：反向复制源是本地盘，不在插入表里，所以永不限速）
    bool SpeedLimitActive() const {
        if (!options_.enableSpeedLimit) {
            return false;
        }
        const std::wstring driveId = volume::GetDriveId(volume::VolumeRootOf(sourceRoot_));
        if (driveId.empty()) {
            return false;
        }
        const std::lock_guard<std::mutex> guard(DriveInsertionMutex());
        const auto& table = DriveInsertionTable();
        const auto it = table.find(driveId);
        if (it == table.end()) {
            return false;
        }
        const unsigned long long elapsedMs = GetTickCount64() - it->second;
        // 严格小于：SpeedLimitMinutes = 0 → 恒 false（§17.23）
        return elapsedMs < static_cast<unsigned long long>(options_.speedLimitMinutes) * 60000ULL;
    }

    enum class ThrottledResult { Ok, Cancelled, Failed };

    // 限速复制：手动读写 + 1s 固定窗口（无令牌桶）；重试会重新进入本函数，窗口自然重置
    // （§17.21：C# 每个 attempt 都 new 一个 ThrottledStream）
    ThrottledResult CopyThrottledFile(const std::wstring& source, const std::wstring& target,
                                      long long total, DWORD& error) {
        util::HandleGuard srcHandle(
            CreateFileW(path::ToExtended(source).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                        OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
        if (!srcHandle) {
            error = GetLastError();
            return ThrottledResult::Failed;
        }
        util::HandleGuard dstHandle(
            CreateFileW(path::ToExtended(target).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                        FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!dstHandle) {
            error = GetLastError();
            return ThrottledResult::Failed;
        }

        const int rate = options_.speedLimitBytesPerSecond > 0 ? options_.speedLimitBytesPerSecond : 1;
        // 单次读 = min(缓冲区, 限速值)（§17.21 的更正：不是固定 4KB）
        const DWORD bufferSize = static_cast<DWORD>((std::min)(4096, rate));
        std::vector<char> buffer(bufferSize);
        unsigned long long windowStart = 0; // 0 = 还没开始；第一次读才起算（§17.22）
        long long bytesInWindow = 0;
        long long transferred = 0;

        for (;;) {
            if (CancelDue()) {
                error = ERROR_REQUEST_ABORTED;
                return ThrottledResult::Cancelled;
            }
            const unsigned long long now = GetTickCount64();
            if (windowStart == 0) {
                windowStart = now;
            } else {
                const unsigned long long elapsed = now - windowStart;
                if (elapsed >= 1000) {
                    windowStart = now;
                    bytesInWindow = 0;
                } else if (bytesInWindow >= rate) {
                    // 超配额 → 先睡到窗口结束，再执行本次读（§17.14 ②）
                    if (!WaitInterruptible(1000 - elapsed)) {
                        error = ERROR_REQUEST_ABORTED;
                        return ThrottledResult::Cancelled;
                    }
                    windowStart = GetTickCount64();
                    bytesInWindow = 0;
                }
            }

            DWORD got = 0;
            if (!ReadFile(srcHandle.get(), buffer.data(), bufferSize, &got, nullptr)) {
                error = GetLastError();
                return ThrottledResult::Failed;
            }
            if (got == 0) {
                break; // EOF
            }
            DWORD written = 0;
            if (!WriteFile(dstHandle.get(), buffer.data(), got, &written, nullptr) || written != got) {
                error = GetLastError();
                if (error == ERROR_SUCCESS) {
                    error = ERROR_WRITE_FAULT;
                }
                return ThrottledResult::Failed;
            }
            bytesInWindow += static_cast<long long>(got);
            transferred += static_cast<long long>(got);
            if (callbacks_.onProgress) {
                callbacks_.onProgress(currentRelativePath_, transferred, total);
            }
        }
        return ThrottledResult::Ok;
    }

    // ---- 目录树 txt（§17.8）----
    void AppendTreeLines(std::wstring& out, const std::wstring& dirFull, int level) const {
        if (level > options_.maxDirectoryDepth) {
            return; // 注意：这里**不**判 LimitDirectoryDepth（§17.24 的 D35）
        }
        const std::wstring indent(static_cast<size_t>(level) * 2, L' ');
        std::wstring dirName = path::FileName(dirFull);
        if (dirName.empty()) {
            dirName = dirFull;
        }
        out += indent + L"├── " + dirName + L"/" + kCrLf;

        // 关键词过滤在**打印之后**判：被过滤目录出现在树里、子项不出现（§17.8）
        if (options_.filterByFolderName && !options_.folderNameKeywords.empty()) {
            bool matched = false;
            for (const std::wstring& keyword : options_.folderNameKeywords) {
                if (ContainsNoCase(dirName, keyword)) {
                    matched = true;
                    break;
                }
            }
            if (!matched) {
                return;
            }
        }

        for (const std::wstring& name : CollectSubdirectories(dirFull)) {
            if (IsSystemDirectory(name)) {
                continue;
            }
            AppendTreeLines(out, path::Combine(dirFull, name), level + 1);
        }
        for (const std::wstring& name : CollectMatchesForPattern(dirFull, L"*.*")) {
            if (IsSystemFile(name)) {
                continue;
            }
            volume::FileStat stat{};
            if (!volume::StatFile(path::Combine(dirFull, name), stat) || !stat.exists) {
                continue;
            }
            wchar_t sizeText[32]{};
            swprintf_s(sizeText, L"%.1f", static_cast<double>(stat.size) / 1024.0);
            out += indent + L"│   ├── " + name + L" (" + sizeText + L" KB)" + kCrLf;
        }
    }

    void GenerateDirectoryTree() {
        const std::wstring volumeRoot = volume::VolumeRootOf(sourceRoot_);
        std::wstring label =
            volumeRoot.empty() ? std::wstring() : volume::GetVolumeLabel(volumeRoot);
        if (label.empty()) {
            label = volumeRoot.empty() ? path::FileName(sourceRoot_)
                                       : volume::DriveLetterOf(volumeRoot);
        }

        SYSTEMTIME localTime{};
        GetLocalTime(&localTime);
        const std::wstring fileName = BuildDirectoryTreeFileName(label, localTime);
        if (!settings::EnsureDirectory(params_.targetRoot)) {
            Log(L"生成目录树失败: 无法创建目标目录 " + params_.targetRoot, true);
            return;
        }
        const std::wstring treePath = path::Combine(params_.targetRoot, fileName);

        ULARGE_INTEGER totalBytes{};
        ULARGE_INTEGER freeBytes{};
        if (!volumeRoot.empty()) {
            (void)GetDiskFreeSpaceExW(volumeRoot.c_str(), nullptr, &totalBytes, &freeBytes);
        }

        wchar_t head[256]{};
        swprintf_s(head, L"%04u-%02u-%02u %02u:%02u:%02u", static_cast<unsigned>(localTime.wYear),
                   static_cast<unsigned>(localTime.wMonth), static_cast<unsigned>(localTime.wDay),
                   static_cast<unsigned>(localTime.wHour), static_cast<unsigned>(localTime.wMinute),
                   static_cast<unsigned>(localTime.wSecond));

        std::wstring text = L"U盘目录树 - " + std::wstring(head) + kCrLf;
        text += L"驱动器: " + (volumeRoot.empty() ? sourceRoot_ : volumeRoot) + kCrLf;
        text += L"卷标: " + (label.empty() ? std::wstring(L"无") : label) + kCrLf;
        {
            wchar_t line[64]{};
            swprintf_s(line, L"%.2f",
                       static_cast<double>(totalBytes.QuadPart) / (1024.0 * 1024.0 * 1024.0));
            text += L"总空间: " + std::wstring(line) + L" GB" + kCrLf;
            swprintf_s(line, L"%.2f",
                       static_cast<double>(freeBytes.QuadPart) / (1024.0 * 1024.0 * 1024.0));
            text += L"可用空间: " + std::wstring(line) + L" GB" + kCrLf;
        }
        text += L"目录深度限制: " +
                (options_.limitDirectoryDepth ? std::to_wstring(options_.maxDirectoryDepth)
                                              : std::wstring(L"无限制")) +
                kCrLf;
        text += std::wstring(kCrLf) + L"目录结构:" + kCrLf + kCrLf;
        AppendTreeLines(text, sourceRoot_, 0);

        const std::string utf8 = util::ToUtf8(text);
        util::HandleGuard file(CreateFileW(path::ToExtended(treePath).c_str(), GENERIC_WRITE, 0,
                                          nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!file) {
            Log(L"生成目录树失败: " + treePath + L" | 错误：" + util::Win32Message(GetLastError()),
                true);
            return;
        }
        const unsigned char bom[3] = {0xEF, 0xBB, 0xBF}; // UTF-8 BOM（§17.8）
        DWORD written = 0;
        (void)WriteFile(file.get(), bom, 3, &written, nullptr);
        if (!utf8.empty()) {
            (void)WriteFile(file.get(), utf8.data(), static_cast<DWORD>(utf8.size()), &written,
                            nullptr);
        }
        Log(L"已生成目录树文件: " + treePath, true);
    }

    // ---- 单个文件（C# CopySingleFileAsync 的等价物）----
    void ProcessFile(const std::wstring& fullSource, const std::wstring& fileName,
                     const std::wstring& relativeDir, const volume::FileStat& sourceStat) {
        const std::wstring relativePath = JoinRelative(relativeDir, fileName);
        const std::wstring targetDir = BuildTargetDir(relativeDir);
        const std::wstring targetPath = path::Combine(targetDir, fileName);

        // ① 判定（系统文件 / 标记 / 属性 / reparse / 关键词 / 大小）
        const FileEvaluation evaluation =
            EvaluateFile(fullSource, fileName, sourceStat.size, sourceStat.attributes, options_,
                         params_.reverseCopy);
        if (evaluation.decision.kind == DecisionKind::Skip) {
            LogSkipReason(evaluation.decision.reason, fullSource);
            counters_.Skip(relativePath, evaluation.decision.reason, evaluation.countedAsFailure);
            EmitFileReport(relativePath, DecisionKind::Skip, evaluation.decision.reason, sourceStat,
                           targetPath, std::wstring());
            return;
        }

        // ② 目标已存在：**先**内容去重（C# 在冲突策略之前，§17.36），再按策略处理
        std::wstring destinationPath = targetPath;
        bool targetExists = false;
        long long targetBytes = 0;
        long long targetFt = 0;
        ReadTargetState(destinationPath, targetExists, targetBytes, targetFt);

        if (targetExists && options_.compareContent && targetBytes == sourceStat.size &&
            SameFileContent(fullSource, destinationPath, sourceStat.size)) {
            Log(L"目标文件内容相同，跳过：" + fullSource, false);
            counters_.Skip(relativePath, reason::kContentIdentical);
            EmitFileReport(relativePath, DecisionKind::Skip, reason::kContentIdentical, sourceStat,
                           destinationPath, std::wstring());
            return;
        }

        if (targetExists) {
            switch (options_.duplicateAction) {
            case DuplicateAction::Skip:
                LogSkipReason(reason::kDuplicateSkip, fullSource);
                counters_.Skip(relativePath, reason::kDuplicateSkip);
                EmitFileReport(relativePath, DecisionKind::Skip, reason::kDuplicateSkip, sourceStat,
                               destinationPath, std::wstring());
                return;
            case DuplicateAction::Overwrite:
                (void)DeleteFileW(path::ToExtended(destinationPath).c_str());
                targetExists = false;
                break;
            case DuplicateAction::ReplaceWithNewer:
                // 源 <= 目标 → 跳过（C# `file.LastWriteTimeUtc <= remoteLastWrite`）
                if (sourceStat.lastWriteFt <= targetFt) {
                    Log(L"远程文件版本较新或相同，跳过：" + fullSource, false);
                    counters_.Skip(relativePath, reason::kDestNewer);
                    EmitFileReport(relativePath, DecisionKind::Skip, reason::kDestNewer,
                                   sourceStat, destinationPath, std::wstring());
                    return;
                }
                (void)DeleteFileW(path::ToExtended(destinationPath).c_str());
                targetExists = false;
                break;
            case DuplicateAction::KeepBoth:
                destinationPath = UniqueTargetPath(targetDir, fileName);
                targetExists = false;
                break;
            }
        }
        (void)targetBytes;

        // KeepBoth 时目标名变了，日志里显示真实落点名（C# 也是打印新的 relativeFilePath）
        const std::wstring destinationRelative = JoinRelative(relativeDir,
                                                               path::FileName(destinationPath));

        // ③ dry-run：只判定不落盘，dst* 保持运行前状态（§17.41）
        if (params_.dryRun) {
            Log(L"成功复制：" + fullSource + L" -> " + destinationRelative, false);
            counters_.Copy(relativePath);
            EmitFileReport(relativePath, DecisionKind::Copy, reason::kNone, sourceStat,
                           destinationPath, std::wstring());
            return;
        }

        // ④ 只有要写文件时才建父目录（D7：空目录不建）
        if (!settings::EnsureDirectory(targetDir)) {
            const std::wstring message = util::Win32Message(GetLastError());
            Log(L"复制失败：" + fullSource + L" | 错误：" + message, true);
            counters_.Fail(relativePath, reason::kCopyError);
            EmitFileReport(relativePath, DecisionKind::Fail, reason::kCopyError, sourceStat,
                           destinationPath, message);
            return;
        }

        // ⑤ 限速判定：每文件一次（重试不重判，§17.23）
        const bool limitSpeed = SpeedLimitActive();
        const std::wstring longSource = path::ToExtended(fullSource);
        const std::wstring longTarget = path::ToExtended(destinationPath);
        currentRelativePath_ = relativePath; // 进度回调用

        const int maxRetries = 3;
        DWORD lastError = ERROR_SUCCESS;
        for (int attempt = 0; attempt <= maxRetries; ++attempt) {
            cancelPending_ = false;
            bool ok = false;
            if (limitSpeed) {
                const ThrottledResult result =
                    CopyThrottledFile(fullSource, destinationPath, sourceStat.size, lastError);
                if (result == ThrottledResult::Cancelled) {
                    ReportCancelled(fullSource, relativePath, sourceStat, destinationPath);
                    return;
                }
                ok = result == ThrottledResult::Ok;
            } else {
                ok = CopyFileExW(longSource.c_str(), longTarget.c_str(), &Engine::ProgressThunk,
                                 this, nullptr, 0) != FALSE;
                if (!ok) {
                    lastError = GetLastError();
                }
            }

            if (ok) {
                // D8：写回源 mtime（C# 不写，这是有意偏离）
                SetSourceLastWrite(destinationPath, sourceStat.lastWriteFt);
                Log(L"成功复制：" + fullSource + L" -> " + destinationRelative, false);
                counters_.Copy(relativePath);
                EmitFileReport(relativePath, DecisionKind::Copy, reason::kNone, sourceStat,
                               destinationPath, std::wstring());
                return;
            }

            if (!limitSpeed && (cancelPending_ || lastError == ERROR_REQUEST_ABORTED)) {
                ReportCancelled(fullSource, relativePath, sourceStat, destinationPath);
                return;
            }
            if (attempt >= maxRetries || !IsTransientError(lastError)) {
                break;
            }

            // C# 的退避是 1s×attempt（1s、2s、3s），等待必须可被取消（§17.6）
            const int retry = attempt + 1;
            Log(L"复制失败（将重试 " + std::to_wstring(retry) + L"/" +
                    std::to_wstring(maxRetries) + L"）：" + fullSource + L" | 错误：" +
                    util::Win32Message(lastError),
                true);
            if (!WaitInterruptible(static_cast<unsigned long long>(retry) * 1000ULL)) {
                ReportCancelled(fullSource, relativePath, sourceStat, destinationPath);
                return;
            }
        }

        // ⑥ 重试耗尽 / 不可重试：残留文件保留不删（§17.4）
        const std::wstring message = util::Win32Message(lastError);
        Log(L"复制失败：" + fullSource + L" | 错误：" + message, true);
        counters_.Fail(relativePath, reason::kCopyError);
        EmitFileReport(relativePath, DecisionKind::Fail, reason::kCopyError, sourceStat,
                       destinationPath, message);
    }

    // ---- 目录遍历（先文件、再子目录；返回 false 表示已被取消）----
    bool WalkDirectory(const std::wstring& dirFull, const std::wstring& relativeDir, int depth) {
        if (CheckCancelled()) {
            return false;
        }

        // a. 本目录文件：模式集并集去重后只处理一次（D37）
        const std::vector<std::wstring> fileNames =
            CollectMatchedNames(dirFull, options_.searchPatterns);
        for (const std::wstring& name : fileNames) {
            if (CheckCancelled()) {
                return false; // 取消后剩余文件不产生任何决策（不是 not-visited）
            }
            const std::wstring fullPath = path::Combine(dirFull, name);
            volume::FileStat sourceStat{};
            if (!volume::StatFile(fullPath, sourceStat) || !sourceStat.exists) {
                Log(L"文件处理失败: " + name + L" | 错误：" + util::Win32Message(GetLastError()),
                    true);
                continue;
            }
            ProcessFile(fullPath, name, relativeDir, sourceStat);
            if (cancelled_) {
                return false;
            }
        }
        if (CheckCancelled()) {
            return false;
        }

        // b. 深度 guard：这里管的是「要不要继续递归」，本层文件已处理（§17.24）
        if (DepthExceeded(depth, options_)) {
            Log(L"达到目录深度限制(" + std::to_wstring(options_.maxDirectoryDepth) +
                    L")，停止遍历: " + dirFull,
                false);
            return true;
        }

        // c. 子目录：属性 → 目录判定 → 文件夹关键词；剪枝的目录才产生 dir 事件（§17.67）
        const std::vector<std::wstring> subdirectories = CollectSubdirectories(dirFull);
        for (const std::wstring& name : subdirectories) {
            if (CheckCancelled()) {
                return false;
            }
            const std::wstring childFull = path::Combine(dirFull, name);
            const DWORD attributes = path::Attributes(childFull);
            if (attributes == INVALID_FILE_ATTRIBUTES) {
                Log(L"目录访问被拒绝：" + childFull, true);
                continue;
            }
            const FileDecision decision = EvaluateDirectory(name, attributes);
            if (!decision.ok()) {
                Log(L"跳过系统目录：" + childFull, false);
                EmitDirectorySkipped(JoinRelative(relativeDir, name), decision.reason);
                continue;
            }
            if (!PassFolderNameFilter(name, options_)) {
                Log(L"跳过不包含关键词的文件夹：" + childFull, false);
                EmitDirectorySkipped(JoinRelative(relativeDir, name), reason::kFolderFilter);
                continue;
            }
            if (!WalkDirectory(childFull, JoinRelative(relativeDir, name), depth + 1)) {
                return false;
            }
        }
        return true;
    }

    // ---- sourceFiles：独立扫描，只跳过 reparse 目录，不做任何过滤/深度限制 ----
    void ScanSourceFiles(const std::wstring& dirFull, int& count) const {
        count += static_cast<int>(CollectMatchesForPattern(dirFull, L"*.*").size());
        for (const std::wstring& name : CollectSubdirectories(dirFull)) {
            const std::wstring childFull = path::Combine(dirFull, name);
            const DWORD attributes = path::Attributes(childFull);
            if (attributes == INVALID_FILE_ATTRIBUTES) {
                continue;
            }
            if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                continue; // 源树扫描同样不跟随 junction（比对规则第 9 条）
            }
            ScanSourceFiles(childFull, count);
        }
    }

    // ---- 成员 ----
    const EngineParams& params_;
    const CopyOptions& options_;
    const CopyCallbacks& callbacks_;
    Counters counters_;

    std::wstring sourceRoot_;
    std::wstring targetBase_; // targetRoot[\relativeTargetDir]
    std::wstring currentRelativePath_;

    unsigned long long deadlineTick_ = 0;
    bool cancelled_ = false;
    bool cancelPending_ = false;

    util::HandleGuard stopEvent_;
    EngineStats stats_;
};

EngineStats Engine::Run() {
    // ① 归一化源根 / 目标根（§13 通则 2 的前提；失败只记日志，不抛异常）
    std::wstring normalizedSource;
    if (path::Normalize(params_.sourceRoot, normalizedSource) != path::Status::Ok) {
        Log(L"源目录无效：" + params_.sourceRoot, true);
        return stats_;
    }
    sourceRoot_ = normalizedSource;

    std::wstring normalizedTarget;
    if (path::Normalize(params_.targetRoot, normalizedTarget) != path::Status::Ok) {
        Log(L"目标目录无效：" + params_.targetRoot, true);
        return stats_;
    }
    targetBase_ = normalizedTarget;

    // relativeTargetDir 的分隔符统一成 '/'（对外路径口径），内部拼盘路径时再转反斜杠
    std::wstring relativeTarget = ToForwardSlashes(params_.relativeTargetDir);
    size_t begin = 0;
    while (begin < relativeTarget.size() && relativeTarget[begin] == L'/') {
        ++begin;
    }
    while (!relativeTarget.empty() && relativeTarget.back() == L'/') {
        relativeTarget.pop_back();
    }
    if (begin != 0) {
        relativeTarget = relativeTarget.substr(begin);
    }
    if (!relativeTarget.empty()) {
        targetBase_ = path::Combine(targetBase_, ToBackslashes(relativeTarget));
    }

    // ② 取消截止时间从进入 RunCopyEngine 开始计时（§17.33）
    if (params_.cancelAfterMs > 0) {
        deadlineTick_ =
            GetTickCount64() + static_cast<unsigned long long>(params_.cancelAfterMs);
    }

    // ③ 目录树：复制**之前**独立扫描生成（§17.8 / §17.38）；dry-run 不落盘
    if (options_.createDirectoryTree && !params_.dryRun) {
        GenerateDirectoryTree();
    }

    // ④ 遍历（先文件、再子目录）
    WalkDirectory(sourceRoot_, std::wstring(), 0);

    // ④ 最后做一次独立扫描统计源树文件总数（summary.sourceFiles）
    int sourceFiles = 0;
    ScanSourceFiles(sourceRoot_, sourceFiles);
    stats_.sourceFiles = sourceFiles;

    stats_.total = counters_.total();
    stats_.success = counters_.success();
    stats_.failure = counters_.failure();
    stats_.cancelled = cancelled_;
    return stats_;
}

} // namespace

// ---------------------------------------------------------------------------
//  对外入口
// ---------------------------------------------------------------------------

EngineStats RunCopyEngine(const EngineParams& params, const CopyOptions& options,
                          const CopyCallbacks& callbacks) {
    Engine engine(params, options, callbacks);
    return engine.Run();
}

// ---------------------------------------------------------------------------
//  限速窗口（进程级；M2-C 才真正使用）
// ---------------------------------------------------------------------------

void RecordDriveInsertion(const std::wstring& driveId) {
    if (driveId.empty()) {
        return;
    }
    const std::lock_guard<std::mutex> guard(DriveInsertionMutex());
    auto& table = DriveInsertionTable();
    // D36：同一盘只记第一次（重复插入/补扫不重置窗口）
    if (!table.contains(driveId)) {
        table.emplace(driveId, GetTickCount64());
    }
}

void ForgetDriveInsertion(const std::wstring& driveId) {
    const std::lock_guard<std::mutex> guard(DriveInsertionMutex());
    DriveInsertionTable().erase(driveId);
}

bool HasDriveInsertion(const std::wstring& driveId) {
    const std::lock_guard<std::mutex> guard(DriveInsertionMutex());
    return DriveInsertionTable().contains(driveId);
}

void ResetDriveInsertions() {
    const std::lock_guard<std::mutex> guard(DriveInsertionMutex());
    DriveInsertionTable().clear();
}

} // namespace usbcopy::copy
