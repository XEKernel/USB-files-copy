// ============================================================================
//  m1_tests —— M1 公共库验收测试（控制台程序，全绿才算通过）
//
//  覆盖：path_util（6 类）、json（往返/保序/深嵌套/非法输入/整数保真）、
//        settings（43+11 字段往返、DPAPI、XML 导入、损坏回退、加载门禁、单机版）、
//        log（行格式、900 行截断、5MB 轮转、三开关、多线程）
// ============================================================================

#include <windows.h>

#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include "copy_callbacks.h"
#include "copy_engine.h"
#include "settings_bridge.h"
#include "hotkeys.h"
#include "usb_watcher.h"
#include "file_filter.h"
#include "json.h"
#include "log.h"
#include "name_util.h"
#include "path_util.h"
#include "settings.h"
#include "volume.h"
#include "win_util.h"
#include "xml_lite.h"

using namespace usbcopy; // 测试里大量使用 path:: / json:: / settings:: / log:: / xml::

namespace {

int g_checks = 0;
int g_failures = 0;
int g_skips = 0;
const char* g_section = "";

void Section(const char* name) {
    g_section = name;
    std::printf("\n=== %s ===\n", name);
}

void Report(const char* status, const char* file, int line, const std::string& detail) {
    ++g_checks;
    if (detail.empty()) {
        std::printf("[%s] %s:%d\n", status, file, line);
    } else {
        std::printf("[%s] %s:%d  %s\n", status, file, line, detail.c_str());
    }
}

void Check(bool ok, const char* expr, const char* file, int line) {
    if (ok) {
        Report("PASS", file, line, std::string(" ") + expr);
    } else {
        ++g_failures;
        Report("FAIL", file, line, std::string(" ") + expr);
    }
}

void CheckText(const std::wstring& actual, const std::wstring& expected, const char* expr,
               const char* file, int line) {
    if (actual == expected) {
        Report("PASS", file, line, std::string(" ") + expr);
        return;
    }
    ++g_failures;
    Report("FAIL", file, line,
           std::string(" ") + expr + "  实际=[" + util::ToUtf8(actual) + "] 期望=[" +
               util::ToUtf8(expected) + "]");
}

void CheckInt(long long actual, long long expected, const char* expr, const char* file, int line) {
    if (actual == expected) {
        Report("PASS", file, line, std::string(" ") + expr);
        return;
    }
    ++g_failures;
    Report("FAIL", file, line,
           std::string(" ") + expr + "  实际=" + std::to_string(actual) + " 期望=" +
               std::to_string(expected));
}

void Skip(const char* reason, const char* file, int line) {
    ++g_skips;
    std::printf("[SKIP] %s:%d  %s\n", file, line, reason);
}

#define CHECK(expr) Check((expr), #expr, __FILE__, __LINE__)
#define CHECK_TEXT(actual, expected) \
    CheckText(std::wstring(actual), std::wstring(expected), #actual, __FILE__, __LINE__)
#define CHECK_INT(actual, expected) \
    CheckInt(static_cast<long long>(actual), static_cast<long long>(expected), #actual, __FILE__, \
             __LINE__)
#define SKIP(reason) Skip((reason), __FILE__, __LINE__)

// ---------------------------------------------------------------------------
//  文件工具
// ---------------------------------------------------------------------------

std::wstring TempRoot() {
    wchar_t buffer[MAX_PATH]{};
    GetTempPathW(MAX_PATH, buffer);
    return path::Combine(path::FromExtended(buffer),
                         L"usbcopy_m1_tests_" + std::to_wstring(GetCurrentProcessId()));
}

bool WriteBytes(const std::wstring& filePath, const std::string& bytes) {
    HANDLE handle = CreateFileW(path::ToExtended(filePath).c_str(), GENERIC_WRITE, 0, nullptr,
                                CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD written = 0;
    const BOOL ok = WriteFile(handle, bytes.data(), static_cast<DWORD>(bytes.size()), &written,
                              nullptr);
    CloseHandle(handle);
    return ok != FALSE && written == bytes.size();
}

bool WriteTextUtf8(const std::wstring& filePath, const std::wstring& text) {
    std::string bytes = util::ToUtf8(text);
    // XmlSerializer 输出带 BOM，这里一并模拟
    bytes.insert(0, "\xEF\xBB\xBF");
    return WriteBytes(filePath, bytes);
}

std::string ReadAllBytes(const std::wstring& filePath) {
    HANDLE handle = CreateFileW(path::ToExtended(filePath).c_str(), GENERIC_READ,
                                FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        return {};
    }
    std::string result;
    char buffer[8192];
    DWORD read = 0;
    while (ReadFile(handle, buffer, sizeof(buffer), &read, nullptr) && read > 0) {
        result.append(buffer, read);
    }
    CloseHandle(handle);
    return result;
}

unsigned long long FileSize(const std::wstring& filePath) {
    WIN32_FILE_ATTRIBUTE_DATA info{};
    if (!GetFileAttributesExW(path::ToExtended(filePath).c_str(), GetFileExInfoStandard, &info)) {
        return 0;
    }
    return (static_cast<unsigned long long>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
}

size_t CountLines(const std::wstring& filePath) {
    const std::string bytes = ReadAllBytes(filePath);
    size_t count = 0;
    for (char c : bytes) {
        if (c == '\n') {
            ++count;
        }
    }
    return count;
}

// 目录下所有匹配文件的行数之和（用于"轮转后总量守恒"的断言）
size_t SumLines(const std::wstring& directory, const wchar_t* pattern) {
    WIN32_FIND_DATAW data{};
    HANDLE handle =
        FindFirstFileW(path::ToExtended(path::Combine(directory, pattern)).c_str(), &data);
    if (handle == INVALID_HANDLE_VALUE) {
        return 0;
    }
    size_t total = 0;
    do {
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            total += CountLines(path::Combine(directory, data.cFileName));
        }
    } while (FindNextFileW(handle, &data));
    FindClose(handle);
    return total;
}

size_t CountMatching(const std::wstring& directory, const wchar_t* pattern) {
    WIN32_FIND_DATAW data{};
    HANDLE handle = FindFirstFileW(path::ToExtended(path::Combine(directory, pattern)).c_str(),
                                   &data);
    if (handle == INVALID_HANDLE_VALUE) {
        return 0;
    }
    size_t count = 0;
    do {
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            ++count;
        }
    } while (FindNextFileW(handle, &data));
    FindClose(handle);
    return count;
}

void RemoveTree(const std::wstring& directory) {
    WIN32_FIND_DATAW data{};
    HANDLE handle =
        FindFirstFileW(path::ToExtended(path::Combine(directory, L"*")).c_str(), &data);
    if (handle != INVALID_HANDLE_VALUE) {
        do {
            const std::wstring name = data.cFileName;
            if (name == L"." || name == L"..") {
                continue;
            }
            const std::wstring child = path::Combine(directory, name);
            if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                RemoveTree(child);
            } else {
                SetFileAttributesW(path::ToExtended(child).c_str(), FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(path::ToExtended(child).c_str());
            }
        } while (FindNextFileW(handle, &data));
        FindClose(handle);
    }
    RemoveDirectoryW(path::ToExtended(directory).c_str());
}

// ---------------------------------------------------------------------------
//  1. path_util
// ---------------------------------------------------------------------------

void TestPathUtil(const std::wstring& root) {
    Section("path_util");

    // --- 1) ".." 段拒绝（任意位置）---
    CHECK(path::HasParentSegment(L".."));
    CHECK(path::HasParentSegment(L"..\\a"));
    CHECK(path::HasParentSegment(L"a\\..\\b"));
    CHECK(path::HasParentSegment(L"a/../b"));
    CHECK(path::HasParentSegment(L"C:\\a\\..\\b"));
    CHECK(path::HasParentSegment(L"a\\..\\..\\b"));
    CHECK(path::HasParentSegment(L"..\\"));
    CHECK(!path::HasParentSegment(L"a\\..b"));
    CHECK(!path::HasParentSegment(L"a\\b..c"));
    CHECK(!path::HasParentSegment(L"..."));
    CHECK(!path::HasParentSegment(L"a\\b"));

    // --- 2) 同前缀兄弟目录边界 ---
    CHECK(!path::IsUnder(L"C:\\Storage", L"C:\\Storage_backup"));
    CHECK(!path::IsUnder(L"C:\\Storage", L"C:\\StorageX"));
    CHECK(!path::IsUnder(L"C:\\Storage\\a", L"C:\\Storage\\ab.txt"));
    CHECK(path::IsUnder(L"C:\\Storage", L"C:\\Storage\\a.txt"));
    CHECK(path::IsUnder(L"C:\\Storage", L"C:\\Storage"));
    CHECK(path::IsUnder(L"C:\\Storage", L"C:\\storage\\A.TXT")); // 大小写不敏感
    CHECK(path::IsUnder(L"C:\\Storage\\", L"C:\\Storage\\a\\b.txt"));
    CHECK(!path::IsUnder(L"C:\\Storage\\a", L"C:\\Storage")); // 父目录不在子目录之下

    // --- 3) ResolveUnder 的安全边界 ---
    std::wstring resolved;
    CHECK(path::ResolveUnder(root, L"sub\\file.txt", resolved) == path::Status::Ok);
    CHECK(path::IsUnder(root, resolved));
    CHECK(path::ResolveUnder(root, L"..\\evil.txt", resolved) == path::Status::Traversal);
    CHECK(path::ResolveUnder(root, L"a\\..\\..\\evil.txt", resolved) == path::Status::Traversal);
    CHECK(path::ResolveUnder(root, L"", resolved) == path::Status::Empty);
    CHECK(path::ResolveUnder(root, L"C:\\Windows\\evil.txt", resolved) == path::Status::Rooted);
    CHECK(path::ResolveUnder(root, L"\\\\server\\share\\x", resolved) == path::Status::Rooted);
    CHECK(path::ResolveUnder(root, L"file.txt:hidden", resolved) == path::Status::Invalid);
    CHECK(path::ResolveUnder(root, L"a*b.txt", resolved) == path::Status::Invalid);
    CHECK(path::ResolveUnder(root, L"/sub/x.txt", resolved) == path::Status::Ok);
    CHECK(path::IsUnder(root, resolved));

    // --- 3b) NTFS 备用数据流（ADS）：相对与绝对路径都要拒绝 ---
    CHECK(path::ResolveUnder(root, L"a\\b.txt:stream", resolved) == path::Status::Invalid);
    CHECK(path::Normalize(L"C:\\data:stream", resolved) == path::Status::Invalid);
    CHECK(path::Normalize(L"C:\\dir\\file.txt:ads", resolved) == path::Status::Invalid);
    CHECK(path::Normalize(L"C:\\dir\\file.txt", resolved) == path::Status::Ok);
    CHECK(path::Normalize(L"\\\\server\\share\\x", resolved) == path::Status::Ok);
    CHECK(path::Normalize(L"C:", resolved) == path::Status::Ok); // 驱动器相对路径允许

    // --- 4) \\?\ 长路径前缀 ---
    CHECK_TEXT(path::ToExtended(L"C:\\a\\b"), L"\\\\?\\C:\\a\\b");
    CHECK_TEXT(path::ToExtended(L"\\\\server\\share\\x"), L"\\\\?\\UNC\\server\\share\\x");
    CHECK_TEXT(path::ToExtended(L"\\\\?\\C:\\a"), L"\\\\?\\C:\\a");
    CHECK_TEXT(path::FromExtended(L"\\\\?\\C:\\a"), L"C:\\a");
    CHECK_TEXT(path::FromExtended(L"\\\\?\\UNC\\server\\share\\x"), L"\\\\server\\share\\x");
    CHECK(path::IsExtended(L"\\\\?\\C:\\a"));
    CHECK(!path::IsExtended(L"C:\\a"));

    // 超长路径（> MAX_PATH）用扩展前缀读写仍然可行
    std::wstring deep = root;
    for (int i = 0; i < 12; ++i) {
        deep = path::Combine(deep, L"0123456789012345678901234567890"); // 31 字符 × 12
    }
    CHECK(deep.size() > MAX_PATH);
    bool created = true;
    std::wstring cursor = root;
    for (int i = 0; i < 12; ++i) {
        cursor = path::Combine(cursor, L"0123456789012345678901234567890");
        if (!CreateDirectoryW(path::ToExtended(cursor).c_str(), nullptr) &&
            GetLastError() != ERROR_ALREADY_EXISTS) {
            created = false;
            break;
        }
    }
    CHECK(created);
    if (created) {
        const std::wstring longFile = path::Combine(deep, L"long.txt");
        CHECK(WriteBytes(longFile, "x"));
        CHECK(path::FileExists(longFile));
    }

    // --- 5) 归一化 ---
    std::wstring full;
    CHECK(path::Normalize(L"C:\\a\\b\\..\\c", full) == path::Status::Ok);
    CHECK_TEXT(full, L"C:\\a\\c");
    CHECK(path::Normalize(L"C:\\a\\b\\", full) == path::Status::Ok);
    CHECK_TEXT(full, L"C:\\a\\b");
    CHECK(path::Normalize(L"C:\\", full) == path::Status::Ok);
    CHECK_TEXT(full, L"C:\\");
    CHECK(path::Normalize(L"\\\\?\\C:\\a\\..\\b", full) == path::Status::Ok);
    CHECK_TEXT(full, L"\\\\?\\C:\\b");
    CHECK(path::Normalize(L"   ", full) == path::Status::Empty);

    // --- 6) reparse point / 属性 ---
    CHECK(path::IsDirectory(root));
    CHECK(path::IsDirectoryWritable(root));

    const std::wstring linkTarget = path::Combine(root, L"reparse_target");
    const std::wstring linkPath = path::Combine(root, L"reparse_link");
    CreateDirectoryW(path::ToExtended(linkTarget).c_str(), nullptr);
    constexpr DWORD kAllowUnprivileged = 0x2; // SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE
    if (CreateSymbolicLinkW(path::ToExtended(linkPath).c_str(), linkTarget.c_str(),
                            SYMBOLIC_LINK_FLAG_DIRECTORY | kAllowUnprivileged)) {
        CHECK(path::IsReparsePoint(linkPath));
        CHECK(path::IsDirectory(linkPath)); // 属性上仍是目录
        CHECK(!path::IsReparsePoint(linkTarget));
    } else {
        SKIP("本机不允许创建符号链接，改用系统自带 junction 验证 reparse point");
        const wchar_t* junctions[] = {L"C:\\Users\\All Users", L"C:\\Documents and Settings",
                                      L"C:\\ProgramData\\Application Data"};
        bool verified = false;
        for (const wchar_t* candidate : junctions) {
            if (path::DirectoryExists(candidate)) {
                CHECK(path::IsReparsePoint(candidate));
                verified = true;
                break;
            }
        }
        if (!verified) {
            SKIP("未找到可用的 junction，IsReparsePoint 正值未验证");
        }
    }

    // 组合与拆分
    CHECK_TEXT(path::Combine(L"C:\\a", L"b\\c"), L"C:\\a\\b\\c");
    CHECK_TEXT(path::DirectoryName(L"C:\\a\\b.txt"), L"C:\\a");
    CHECK_TEXT(path::FileName(L"C:\\a\\b.txt"), L"b.txt");
    CHECK_TEXT(path::Extension(L"C:\\a\\B.TXT"), L".txt");
    CHECK_TEXT(path::FileNameWithoutExtension(L"C:\\a\\b.tar.gz"), L"b.tar");
}

// ---------------------------------------------------------------------------
//  2. json
// ---------------------------------------------------------------------------

void TestJson() {
    Section("json");

    std::wstring error;

    json::Value root = json::Value::MakeObject();
    root.Set(L"targetDirectory", json::Value(L"C:\\Users\\徐\\桌面"));
    root.Set(L"count", json::Value(42));
    root.Set(L"big", json::Value(9007199254740993ll)); // 2^53+1，double 会丢精度
    root.Set(L"ratio", json::Value(2.5));
    root.Set(L"enabled", json::Value(true));
    root.Set(L"nothing", json::Value());
    root.Set(L"escaped", json::Value(L"引号\" 反斜杠\\ 换行\n制表\t"));

    json::Value items = json::Value::MakeArray();
    items.Push(json::Value(1));
    items.Push(json::Value(L"二"));
    json::Value nested = json::Value::MakeObject();
    nested.Set(L"inner", json::Value(false));
    items.Push(std::move(nested));
    root.Set(L"items", std::move(items));

    const std::wstring text = json::SerializeText(root);
    json::Value parsed;
    CHECK(json::Parse(text, parsed, &error));
    CHECK_TEXT(parsed.GetString(L"targetDirectory"), L"C:\\Users\\徐\\桌面");
    CHECK_INT(parsed.GetInt64(L"big"), 9007199254740993ll);
    CHECK(parsed.GetDouble(L"ratio") == 2.5);
    CHECK(parsed.GetBool(L"enabled", false));
    CHECK_TEXT(parsed.GetString(L"escaped"), L"引号\" 反斜杠\\ 换行\n制表\t");
    const json::Value* nothing = parsed.Find(L"nothing");
    CHECK(nothing != nullptr && nothing->IsNull());
    const json::Value* parsedItems = parsed.Find(L"items");
    CHECK(parsedItems != nullptr && parsedItems->Size() == 3);
    CHECK_INT(parsedItems->At(0).AsInt64(), 1);
    CHECK_TEXT(parsedItems->At(1).AsString(), L"二");
    CHECK(!parsedItems->At(2).GetBool(L"inner", true));

    // 键序保持插入顺序（不排序）
    const size_t posTarget = text.find(L"\"targetDirectory\"");
    const size_t posCount = text.find(L"\"count\"");
    const size_t posItems = text.find(L"\"items\"");
    CHECK(posTarget != std::wstring::npos && posCount != std::wstring::npos &&
          posItems != std::wstring::npos);
    CHECK(posTarget < posCount && posCount < posItems);

    // \u 转义（含代理对）
    json::Value escapeValue;
    CHECK(json::Parse(L"\"\\u4e2d\\u6587\"", escapeValue, &error));
    CHECK_TEXT(escapeValue.AsString(), L"中文");
    CHECK(json::Parse(L"\"\\ud83d\\ude00\"", escapeValue, &error));
    CHECK_INT(escapeValue.AsString().size(), 2); // 代理对 → 两个 wchar_t

    // 孤立代理：System.Text.Json 反序列化同样报错（本机 pwsh 实测 JsonException），
    // 所以 C++ 一律拒绝，不做静默替换
    json::Value loneSurrogate;
    CHECK(!json::Parse(L"\"\\ud800\"", loneSurrogate, &error));
    CHECK(!json::Parse(L"\"\\udc00\"", loneSurrogate, &error));
    CHECK(!json::Parse(L"\"\\ud800x\"", loneSurrogate, &error));
    CHECK(!json::Parse(L"\"x\\udc00\"", loneSurrogate, &error));

    // 数字形态
    json::Value number;
    CHECK(json::Parse(L"-1.5e2", number, &error));
    CHECK(number.AsDouble() == -150.0);
    CHECK(json::Parse(L"0", number, &error));
    CHECK(number.IsIntLike());
    CHECK(json::Parse(L"12345678901234", number, &error));
    CHECK_INT(number.AsInt64(), 12345678901234ll);

    // 深嵌套：拒绝而不是栈溢出
    std::wstring deep;
    for (int i = 0; i < 200; ++i) {
        deep.push_back(L'[');
    }
    for (int i = 0; i < 200; ++i) {
        deep.push_back(L']');
    }
    json::Value deepValue;
    CHECK(!json::Parse(deep, deepValue, &error));
    CHECK(!error.empty());

    // 非法输入
    const wchar_t* invalidInputs[] = {L"",
                                      L"{",
                                      L"{\"a\":}",
                                      L"[1,2",
                                      L"{\"a\" 1}",
                                      L"{}x",
                                      L"nul",
                                      L"01",
                                      L"'a'",
                                      L"{\"a\":1,}",
                                      L"[1,]",
                                      L"{a:1}",
                                      L"\"未闭合",
                                      L"tru"};
    for (const wchar_t* invalid : invalidInputs) {
        json::Value value;
        const bool ok = json::Parse(invalid, value, &error);
        if (ok) {
            std::printf("    意外接受非法输入：%s\n", util::ToUtf8(invalid).c_str());
        }
        CHECK(!ok);
    }

    // 文件往返（UTF-8）
    const std::wstring jsonPath = path::Combine(TempRoot(), L"json_roundtrip.json");
    std::wstring saveError;
    CHECK(json::SaveFile(jsonPath, root, &saveError));
    json::Value fromFile;
    CHECK(json::LoadFile(jsonPath, fromFile, &error));
    CHECK_TEXT(fromFile.GetString(L"targetDirectory"), L"C:\\Users\\徐\\桌面");
    CHECK_INT(fromFile.GetInt64(L"big"), 9007199254740993ll);
}

// ---------------------------------------------------------------------------
//  3. settings
// ---------------------------------------------------------------------------

settings::AppSettings MakeFeatureSettings() {
    settings::AppSettings s;
    settings::SetDefaults(s);

    s.targetDirectory = L"D:\\特征\\目标";
    s.copyPpt = false;
    s.copyWord = false;
    s.copyExcel = false;
    s.copyPdf = false;
    s.copyImage = false;
    s.copyVideo = false;
    s.copyAudio = false;
    s.copyCompressed = false;
    s.copyAllFiles = true;
    s.useCustomExtensions = true;
    s.customExtensions = L"abc,def";
    s.duplicateFileAction = 3;
    s.enableFileSizeLimit = true;
    s.maxFileSizeMb = 777;
    s.enableFileNameFilter = true;
    s.fileNameKeywords = L"kw1,kw2";
    s.enableFolderNameFilter = true;
    s.folderNameKeywords = L"fk1";
    s.createDirectoryTree = false;
    s.limitDirectoryDepth = true;
    s.maxDirectoryDepth = 9;
    s.logSuccess = false;
    s.logErrors = false;
    s.logNeutral = false;
    s.saveLogToFile = false;
    s.showLogInWindow = false;
    s.enableStopCopyFile = true;
    s.stopCopyFileName = L"halt.flag";
    s.enableReverseCopyFile = true;
    s.reverseCopyFileName = L"back.flag";
    s.enableSpeedLimit = true;
    s.speedLimitMinutes = 17;
    s.speedLimitIndex = 3;
    s.autoStart = true;
    s.autoStartHidden = true;
    s.server.serverAddress = L"192.0.2.10";
    s.server.port = 8443;
    s.server.useHttps = false;
    s.server.password = L"p@ss中文";
    s.server.apiToken = L"tok-abc-123";
    s.server.remoteRootPath = L"/root";
    s.server.apiBasePath = L"/api/x";
    s.server.validateCertificate = false;
    s.server.timeoutSeconds = 77;
    s.server.chunkSizeBytes = 65536;
    s.server.maxRetries = 7;
    s.saveLocation = 1;
    s.useChunkedUpload = false;
    s.showTrayIcon = false;
    s.showCompletionNotify = false;
    s.enableWhitelist = true;
    s.whitelistDriveIds = L"ABCD1234,EFGH5678";
    return s;
}

// 逐字段比对（43 顶层 + 11 server），任何一项不同都会打印字段名
// compareServer=false 时跳过 server 11 项与两个被单机版强制的字段（saveLocation/useChunkedUpload）
void CompareAllFields(const settings::AppSettings& a, const settings::AppSettings& b,
                      bool compareServer = true) {
    CHECK_TEXT(a.targetDirectory, b.targetDirectory);
    CHECK_INT(a.copyPpt, b.copyPpt);
    CHECK_INT(a.copyWord, b.copyWord);
    CHECK_INT(a.copyExcel, b.copyExcel);
    CHECK_INT(a.copyPdf, b.copyPdf);
    CHECK_INT(a.copyImage, b.copyImage);
    CHECK_INT(a.copyVideo, b.copyVideo);
    CHECK_INT(a.copyAudio, b.copyAudio);
    CHECK_INT(a.copyCompressed, b.copyCompressed);
    CHECK_INT(a.copyAllFiles, b.copyAllFiles);
    CHECK_INT(a.useCustomExtensions, b.useCustomExtensions);
    CHECK_TEXT(a.customExtensions, b.customExtensions);
    CHECK_INT(a.duplicateFileAction, b.duplicateFileAction);
    CHECK_INT(a.enableFileSizeLimit, b.enableFileSizeLimit);
    CHECK_INT(a.maxFileSizeMb, b.maxFileSizeMb);
    CHECK_INT(a.enableFileNameFilter, b.enableFileNameFilter);
    CHECK_TEXT(a.fileNameKeywords, b.fileNameKeywords);
    CHECK_INT(a.enableFolderNameFilter, b.enableFolderNameFilter);
    CHECK_TEXT(a.folderNameKeywords, b.folderNameKeywords);
    CHECK_INT(a.createDirectoryTree, b.createDirectoryTree);
    CHECK_INT(a.limitDirectoryDepth, b.limitDirectoryDepth);
    CHECK_INT(a.maxDirectoryDepth, b.maxDirectoryDepth);
    CHECK_INT(a.logSuccess, b.logSuccess);
    CHECK_INT(a.logErrors, b.logErrors);
    CHECK_INT(a.logNeutral, b.logNeutral);
    CHECK_INT(a.saveLogToFile, b.saveLogToFile);
    CHECK_INT(a.showLogInWindow, b.showLogInWindow);
    CHECK_INT(a.enableStopCopyFile, b.enableStopCopyFile);
    CHECK_TEXT(a.stopCopyFileName, b.stopCopyFileName);
    CHECK_INT(a.enableReverseCopyFile, b.enableReverseCopyFile);
    CHECK_TEXT(a.reverseCopyFileName, b.reverseCopyFileName);
    CHECK_INT(a.enableSpeedLimit, b.enableSpeedLimit);
    CHECK_INT(a.speedLimitMinutes, b.speedLimitMinutes);
    CHECK_INT(a.speedLimitIndex, b.speedLimitIndex);
    CHECK_INT(a.autoStart, b.autoStart);
    CHECK_INT(a.autoStartHidden, b.autoStartHidden);
    if (compareServer) {
        CHECK_TEXT(a.server.serverAddress, b.server.serverAddress);
        CHECK_INT(a.server.port, b.server.port);
        CHECK_INT(a.server.useHttps, b.server.useHttps);
        CHECK_TEXT(a.server.password, b.server.password);
        CHECK_TEXT(a.server.apiToken, b.server.apiToken);
        CHECK_TEXT(a.server.remoteRootPath, b.server.remoteRootPath);
        CHECK_TEXT(a.server.apiBasePath, b.server.apiBasePath);
        CHECK_INT(a.server.validateCertificate, b.server.validateCertificate);
        CHECK_INT(a.server.timeoutSeconds, b.server.timeoutSeconds);
        CHECK_INT(a.server.chunkSizeBytes, b.server.chunkSizeBytes);
        CHECK_INT(a.server.maxRetries, b.server.maxRetries);
        CHECK_INT(a.saveLocation, b.saveLocation);
        CHECK_INT(a.useChunkedUpload, b.useChunkedUpload);
    }
    CHECK_INT(a.showTrayIcon, b.showTrayIcon);
    CHECK_INT(a.showCompletionNotify, b.showCompletionNotify);
    CHECK_INT(a.enableWhitelist, b.enableWhitelist);
    CHECK_TEXT(a.whitelistDriveIds, b.whitelistDriveIds);
}

// 单机版构建要把 server / saveLocation / useChunkedUpload 强制成默认值，
// 往返比对前先把期望值也按同样的规则改一遍，否则比的是"不该保留的值"
void ApplyBuildDefaults(settings::AppSettings& settings) {
#ifdef LOCAL_ONLY
    settings::ApplyLocalOnlyDefaults(settings);
#else
    (void)settings;
#endif
}

void TestSettingsDefaults() {
    Section("settings: 默认值（基线 §1.1 / §1.2）");

    settings::AppSettings s;
    settings::SetDefaults(s);

    CHECK(s.targetDirectory.empty());
    CHECK(s.copyPpt && s.copyWord && s.copyExcel && s.copyPdf && s.copyImage && s.copyVideo &&
          s.copyAudio && s.copyCompressed);
    CHECK(!s.copyAllFiles);
    CHECK(!s.useCustomExtensions);
    CHECK(s.customExtensions.empty());
    CHECK_INT(s.duplicateFileAction, 0);
    CHECK(!s.enableFileSizeLimit);
    CHECK_INT(s.maxFileSizeMb, 100);
    CHECK(!s.enableFileNameFilter);
    CHECK(s.fileNameKeywords.empty());
    CHECK(!s.enableFolderNameFilter);
    CHECK(s.folderNameKeywords.empty());
    CHECK(s.createDirectoryTree); // 默认为 true
    CHECK(!s.limitDirectoryDepth);
    CHECK_INT(s.maxDirectoryDepth, 3);
    CHECK(s.logSuccess && s.logErrors && s.logNeutral);
    CHECK(s.saveLogToFile && s.showLogInWindow);
    CHECK(!s.enableStopCopyFile);
    CHECK_TEXT(s.stopCopyFileName, L"stop.copy");
    CHECK(!s.enableReverseCopyFile);
    CHECK_TEXT(s.reverseCopyFileName, L"reverse.copy");
    CHECK(!s.enableSpeedLimit);
    CHECK_INT(s.speedLimitMinutes, 5);
    CHECK_INT(s.speedLimitIndex, 1);
    CHECK(!s.autoStart);
    CHECK(!s.autoStartHidden);
    CHECK_INT(s.saveLocation, 0);
    CHECK(s.useChunkedUpload);
    CHECK(s.showTrayIcon);
    CHECK(s.showCompletionNotify);
    CHECK(!s.enableWhitelist);
    CHECK(s.whitelistDriveIds.empty());

    CHECK(s.server.serverAddress.empty());
    CHECK_INT(s.server.port, 443);
    CHECK(s.server.useHttps);
    CHECK(s.server.password.empty());
    CHECK(s.server.apiToken.empty());
    CHECK_TEXT(s.server.remoteRootPath, L"/");
    CHECK_TEXT(s.server.apiBasePath, L"/api/file");
    CHECK(s.server.validateCertificate);
    CHECK_INT(s.server.timeoutSeconds, 30);
    CHECK_INT(s.server.chunkSizeBytes, 1024 * 1024);
    CHECK_INT(s.server.maxRetries, 3);

    // 计算属性与 C# 同名实现一致
    settings::AppSettings url = s;
    url.server.serverAddress = L"example.com";
    url.server.port = 8443;
    url.server.useHttps = true;
    CHECK_TEXT(url.server.BaseUrl(), L"https://example.com:8443");
    CHECK_TEXT(url.server.ApiBaseUrl(), L"https://example.com:8443/api/file");
}

void TestDpapi() {
    Section("settings: DPAPI 与 entropy");

    CHECK_TEXT(settings::EntropyText(), L"U盘文件复制器_SALT_2024");

    // 与 C# 逐字节一致：UTF-8("U盘文件复制器_SALT_2024")，共 29 字节
    const std::string utf8 = util::ToUtf8(settings::EntropyText());
    const unsigned char expected[29] = {0x55, 0xE7, 0x9B, 0x98, 0xE6, 0x96, 0x87, 0xE4, 0xBB, 0xB6,
                                        0xE5, 0xA4, 0x8D, 0xE5, 0x88, 0xB6, 0xE5, 0x99, 0xA8, 0x5F,
                                        0x53, 0x41, 0x4C, 0x54, 0x5F, 0x32, 0x30, 0x32, 0x34};
    CHECK_INT(utf8.size(), 29);
    bool entroyMatches = utf8.size() == 29;
    for (size_t i = 0; entroyMatches && i < 29; ++i) {
        entroyMatches = static_cast<unsigned char>(utf8[i]) == expected[i];
    }
    CHECK(entroyMatches);

    // 往返
    const std::wstring secret = L"tok-中文-1234567890";
    const std::wstring encrypted = settings::EncryptSecret(secret);
    CHECK(!encrypted.empty());
    CHECK(encrypted != secret);
    CHECK(encrypted.find(L'-') == std::wstring::npos); // Base64 里没有 '-'

    std::wstring decrypted;
    CHECK(settings::DecryptSecret(encrypted, decrypted));
    CHECK_TEXT(decrypted, secret);

    // 每次加密结果不同（含随机盐），但都能解回同一明文
    const std::wstring encryptedAgain = settings::EncryptSecret(secret);
    std::wstring decryptedAgain;
    CHECK(settings::DecryptSecret(encryptedAgain, decryptedAgain));
    CHECK_TEXT(decryptedAgain, secret);

    // 空值语义
    CHECK(settings::EncryptSecret(L"").empty());
    std::wstring emptyDecrypted = L"x";
    CHECK(settings::DecryptSecret(L"", emptyDecrypted));
    CHECK(emptyDecrypted.empty());

    // 非法 Base64 / 篡改密文 → 失败而不是崩溃
    std::wstring broken;
    CHECK(!settings::DecryptSecret(L"!!!not-base64!!!", broken));
    std::wstring tampered = encrypted;
    tampered[0] = tampered[0] == L'A' ? L'B' : L'A';
    CHECK(!settings::DecryptSecret(tampered, broken));
}

void TestSettingsPersistence(const std::wstring& root) {
    Section("settings: 43+11 字段往返 / 原子写 / 损坏回退 / 加载门禁");

    auto& store = settings::Store::Instance();
    const std::wstring savePath = path::Combine(root, L"persist\\settings.json");
    store.SetFilePathForTesting(savePath);

    // 往返
    const settings::AppSettings features = MakeFeatureSettings();
    std::wstring error;
    CHECK(store.Save(features, &error));
    CHECK(path::FileExists(savePath));
    CHECK(!path::FileExists(savePath + L".tmp")); // 原子写不留残余

    settings::AppSettings expected = features;
    ApplyBuildDefaults(expected);
    settings::AppSettings loaded;
    CHECK(store.Load(loaded, &error));
    CompareAllFields(expected, loaded, settings::Store::IncludeServerNode());
    if (!settings::Store::IncludeServerNode()) {
        // 单机版：server 全默认 + saveLocation=0 + useChunkedUpload=false（基线 §8）
        CHECK_INT(loaded.saveLocation, 0);
        CHECK(!loaded.useChunkedUpload);
        CHECK_INT(loaded.server.port, 443);
        CHECK(loaded.server.serverAddress.empty());
    }

    // schema 元数（arity）：防止「结构体加了字段但 ToJson 忘了写」这种静默不持久化
    const json::Value full = settings::ToJson(features, true);
    CHECK_INT(full.Size(), 43); // 43 个顶层字段（含 server 容器）
    const json::Value* serverNode = full.Find(L"server");
    CHECK(serverNode != nullptr);
    if (serverNode != nullptr) {
        CHECK_INT(serverNode->Size(), 11);
    }
    // 两个 DPAPI 字段必须以密文形式出现（不是明文）
    const std::wstring storedPassword = serverNode != nullptr ? serverNode->GetString(L"password") : L"";
    CHECK(!storedPassword.empty());
    CHECK(storedPassword != L"p@ss中文");

    // 落盘为 UTF-8 camelCase
    const std::string bytes = ReadAllBytes(savePath);
    const std::string text(bytes.begin(), bytes.end());
    CHECK(text.find("\"targetDirectory\"") != std::string::npos);
    CHECK(text.find("\"maxFileSizeMB\"") != std::string::npos);
    if (settings::Store::IncludeServerNode()) {
        CHECK(text.find("\"apiToken\"") != std::string::npos);
        CHECK(text.find("\"server\"") != std::string::npos);
    } else {
        CHECK(text.find("\"server\"") == std::string::npos); // 单机版不落 server 节点
        CHECK(text.find("\"apiToken\"") == std::string::npos);
    }
    CHECK(text.find("\"TargetDirectory\"") == std::string::npos); // 不能是 PascalCase

    // 覆盖保存不残留旧值（写第二次，字段值全部不同）
    settings::AppSettings second;
    settings::SetDefaults(second);
    second.targetDirectory = L"E:\\第二次";
    second.maxFileSizeMb = 42;
    CHECK(store.Save(second, &error));
    settings::AppSettings reloaded;
    CHECK(store.Load(reloaded, &error));
    CHECK_TEXT(reloaded.targetDirectory, L"E:\\第二次");
    CHECK_INT(reloaded.maxFileSizeMb, 42);
    CHECK(reloaded.copyPpt); // 回落默认

    // 损坏 JSON → 回退默认值（返回 false，不崩溃），并把损坏文件改名 *.corrupt 保留现场
    const std::wstring corruptPath = path::Combine(root, L"persist\\corrupt.json");
    CHECK(WriteBytes(corruptPath, "{ this is not json "));
    store.SetFilePathForTesting(corruptPath);
    settings::AppSettings corrupted = MakeFeatureSettings();
    std::wstring corruptError;
    CHECK(!store.Load(corrupted, &corruptError));
    CHECK(!corruptError.empty());
    CHECK_INT(corrupted.maxFileSizeMb, 100);
    CHECK(corrupted.copyPpt);
    CHECK(!path::FileExists(corruptPath));                 // 原文件已被改名
    CHECK(path::FileExists(corruptPath + L".corrupt"));    // 现场保留
    CHECK_INT(static_cast<long long>(ReadAllBytes(corruptPath + L".corrupt").size()), 19);

    // 空文件同样回退（空内容不是合法 JSON）
    const std::wstring emptyPath = path::Combine(root, L"persist\\empty.json");
    CHECK(WriteBytes(emptyPath, ""));
    store.SetFilePathForTesting(emptyPath);
    settings::AppSettings emptySettings = MakeFeatureSettings();
    CHECK(!store.Load(emptySettings, &corruptError));
    CHECK_INT(emptySettings.maxFileSizeMb, 100);
    CHECK(path::FileExists(emptyPath + L".corrupt"));

    // 根节点是数组（结构合法但不是对象）→ 同样回退并备份
    const std::wstring arrayPath = path::Combine(root, L"persist\\array.json");
    CHECK(WriteBytes(arrayPath, "[1,2,3]"));
    store.SetFilePathForTesting(arrayPath);
    settings::AppSettings arraySettings = MakeFeatureSettings();
    CHECK(!store.Load(arraySettings, &corruptError));
    CHECK_INT(arraySettings.maxFileSizeMb, 100);
    CHECK(path::FileExists(arrayPath + L".corrupt"));

    // 加载早退路径必须也放开写盘门禁（C# 靠 finally）
    CHECK(!store.IsLoading());
    arraySettings.maxFileSizeMb = 654;
    std::wstring arraySaveError;
    CHECK(store.RequestSave(arraySettings, &arraySaveError));
    CHECK(path::FileExists(arrayPath)); // 已用默认值重新写出
    settings::AppSettings arrayReload;
    CHECK(store.Load(arrayReload, &arraySaveError));
    CHECK_INT(arrayReload.maxFileSizeMb, 654);

    // 缺失文件 → 默认值且算成功
    store.SetFilePathForTesting(path::Combine(root, L"persist\\missing.json"));
    settings::AppSettings missing;
    CHECK(store.Load(missing, &error));
    CHECK_INT(missing.maxFileSizeMb, 100);

    // 加载门禁：加载期间所有保存请求静默丢弃
    const std::wstring gatePath = path::Combine(root, L"gate\\settings.json");
    store.SetFilePathForTesting(gatePath);
    settings::AppSettings gateSettings = MakeFeatureSettings();
    store.BeginLoad();
    CHECK(store.IsLoading());
    std::wstring gateError;
    CHECK(!store.RequestSave(gateSettings, &gateError));
    CHECK(!path::FileExists(gatePath));
    store.EndLoad();
    CHECK(!store.IsLoading());
    CHECK(store.RequestSave(gateSettings, &gateError));
    CHECK(path::FileExists(gatePath));

    // Load 内部会自行开/关门禁（对应 C# 的 finally）
    settings::AppSettings afterLoad;
    CHECK(store.Load(afterLoad, &error));
    CHECK(!store.IsLoading());
    afterLoad.maxFileSizeMb = 321;
    CHECK(store.RequestSave(afterLoad, &gateError));
    settings::AppSettings afterReload;
    CHECK(store.Load(afterReload, &error));
    CHECK_INT(afterReload.maxFileSizeMb, 321);
}

void TestSettingsXmlImport(const std::wstring& root) {
    Section("settings: settings.xml 导入");

    const std::wstring legacyDir = path::Combine(root, L"legacy");
    CHECK(settings::EnsureDirectory(legacyDir));
    const std::wstring xmlPath = path::Combine(legacyDir, L"settings.xml");
    const std::wstring jsonPath = path::Combine(legacyDir, L"settings.json");

    const std::wstring encryptedPassword = settings::EncryptSecret(L"legacy-pass");
    const std::wstring encryptedToken = settings::EncryptSecret(L"legacy-token");

    // 模拟 XmlSerializer 的真实输出：声明 + 命名空间属性 + 空元素 + 实体转义
    std::wstring xml;
    xml += L"<?xml version=\"1.0\" encoding=\"utf-8\"?>\r\n";
    xml += L"<AppSettings xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\" "
           L"xmlns:xsd=\"http://www.w3.org/2001/XMLSchema\">\r\n";
    xml += L"  <TargetDirectory>E:\\导入\\目标</TargetDirectory>\r\n";
    xml += L"  <CopyPpt>false</CopyPpt>\r\n";
    xml += L"  <CopyWord>true</CopyWord>\r\n";
    xml += L"  <DuplicateFileAction>2</DuplicateFileAction>\r\n";
    xml += L"  <MaxFileSizeMB>512</MaxFileSizeMB>\r\n";
    xml += L"  <FileNameKeywords>a&amp;b&lt;c</FileNameKeywords>\r\n";
    xml += L"  <CreateDirectoryTree>false</CreateDirectoryTree>\r\n";
    xml += L"  <SpeedLimitIndex>2</SpeedLimitIndex>\r\n";
    xml += L"  <AutoStartHidden>true</AutoStartHidden>\r\n";
    xml += L"  <Server>\r\n";
    xml += L"    <ServerAddress>10.0.0.5</ServerAddress>\r\n";
    xml += L"    <Port>9443</Port>\r\n";
    xml += L"    <UseHttps>false</UseHttps>\r\n";
    xml += L"    <Password>" + encryptedPassword + L"</Password>\r\n";
    xml += L"    <ApiToken>" + encryptedToken + L"</ApiToken>\r\n";
    xml += L"    <ChunkSizeBytes>1048576</ChunkSizeBytes>\r\n";
    xml += L"  </Server>\r\n";
    xml += L"  <SaveLocation>1</SaveLocation>\r\n";
    xml += L"  <WhitelistDriveIds>AAAA1111</WhitelistDriveIds>\r\n";
    xml += L"  <CustomExtensions />\r\n";
    xml += L"</AppSettings>\r\n";
    CHECK(WriteTextUtf8(xmlPath, xml));

    auto& store = settings::Store::Instance();
    store.SetFilePathForTesting(jsonPath);

    settings::AppSettings importedSettings;
    bool imported = false;
    std::wstring error;
    CHECK(store.ImportLegacyXmlFrom(xmlPath, importedSettings, &imported, &error));
    CHECK(imported);
    CHECK_TEXT(importedSettings.targetDirectory, L"E:\\导入\\目标");
    CHECK(!importedSettings.copyPpt);
    CHECK(importedSettings.copyWord);
    CHECK_INT(importedSettings.duplicateFileAction, 2);
    CHECK_INT(importedSettings.maxFileSizeMb, 512);
    CHECK_TEXT(importedSettings.fileNameKeywords, L"a&b<c"); // 实体已解码
    CHECK(!importedSettings.createDirectoryTree);
    CHECK_INT(importedSettings.speedLimitIndex, 2);
    CHECK(importedSettings.autoStartHidden);
    if (settings::Store::IncludeServerNode()) {
        CHECK_TEXT(importedSettings.server.serverAddress, L"10.0.0.5");
        CHECK_INT(importedSettings.server.port, 9443);
        CHECK(!importedSettings.server.useHttps);
        CHECK_TEXT(importedSettings.server.password, L"legacy-pass"); // DPAPI 已解密
        CHECK_TEXT(importedSettings.server.apiToken, L"legacy-token");
        CHECK_INT(importedSettings.server.chunkSizeBytes, 1048576);
        CHECK_INT(importedSettings.saveLocation, 1);
    } else {
        // 单机版导入：即便 XML 里有 server，也必须被强制回落（基线 §8）
        CHECK(importedSettings.server.serverAddress.empty());
        CHECK_INT(importedSettings.server.port, 443);
        CHECK(importedSettings.server.password.empty());
        CHECK_INT(importedSettings.saveLocation, 0);
        CHECK(!importedSettings.useChunkedUpload);
    }
    CHECK_TEXT(importedSettings.whitelistDriveIds, L"AAAA1111");
    CHECK(importedSettings.customExtensions.empty()); // <CustomExtensions />

    // 原文件已改名，JSON 已产生，且能读回同样的值
    CHECK(!path::FileExists(xmlPath));
    CHECK(path::FileExists(xmlPath + L".imported"));
    CHECK(path::FileExists(jsonPath));
    settings::AppSettings reread;
    CHECK(store.Load(reread, &error));
    CompareAllFields(importedSettings, reread);

    // 再次调用不应重复导入（JSON 已存在 → 走 ImportLegacyXml 会被跳过）
    bool secondImport = true;
    CHECK(store.ImportLegacyXml(importedSettings, &secondImport, &error));
    CHECK(!secondImport);

    // 畸形 XML：报错但不崩溃、不生成 JSON
    const std::wstring badDir = path::Combine(root, L"legacy_bad");
    CHECK(settings::EnsureDirectory(badDir));
    const std::wstring badXml = path::Combine(badDir, L"settings.xml");
    CHECK(WriteBytes(badXml, "<AppSettings><TargetDirectory>x</AppSettings>"));
    store.SetFilePathForTesting(path::Combine(badDir, L"settings.json"));
    settings::AppSettings badSettings;
    bool badImported = true;
    std::wstring badError;
    CHECK(!store.ImportLegacyXmlFrom(badXml, badSettings, &badImported, &badError));
    CHECK(!badError.empty());
    CHECK(!badImported);
    CHECK(!path::FileExists(path::Combine(badDir, L"settings.json")));
    CHECK(!path::FileExists(badXml));                    // 已改名
    CHECK(path::FileExists(badXml + L".failed"));        // 内容保留，可人工改回
    CHECK_INT(static_cast<long long>(ReadAllBytes(badXml + L".failed").size()),
              static_cast<long long>(std::string("<AppSettings><TargetDirectory>x</AppSettings>").size()));

    // 非 AppSettings 根元素 → 拒绝
    const std::wstring wrongRoot = path::Combine(badDir, L"wrong.xml");
    CHECK(WriteBytes(wrongRoot, "<?xml version=\"1.0\"?><Config><A>1</A></Config>"));
    store.SetFilePathForTesting(path::Combine(badDir, L"settings2.json"));
    settings::AppSettings wrongSettings;
    bool wrongImported = true;
    CHECK(!store.ImportLegacyXmlFrom(wrongRoot, wrongSettings, &wrongImported, &badError));
    CHECK(!wrongImported);
    CHECK(!path::FileExists(wrongRoot));
    CHECK(path::FileExists(wrongRoot + L".failed"));
}

void TestLocalOnly() {
    Section("settings: 单机版（LOCAL_ONLY）语义");

    settings::AppSettings s = MakeFeatureSettings();
    settings::ApplyLocalOnlyDefaults(s);
    CHECK_INT(s.saveLocation, 0);
    CHECK(!s.useChunkedUpload);
    CHECK_INT(s.server.port, 443);
    CHECK(s.server.useHttps);
    CHECK(s.server.password.empty());
    CHECK(s.server.apiToken.empty());
    CHECK(s.server.serverAddress.empty());

    // 其余字段不受影响
    CHECK_TEXT(s.targetDirectory, L"D:\\特征\\目标");
    CHECK_INT(s.maxFileSizeMb, 777);

    // 不写 server 节点，但其它字段完整
    const json::Value lite = settings::ToJson(s, false);
    CHECK(lite.Find(L"server") == nullptr);
    CHECK_TEXT(lite.GetString(L"targetDirectory"), L"D:\\特征\\目标");
    CHECK_INT(lite.Size(), 42); // 43 个顶层字段去掉 server

    // 读到带 server 的 JSON 时忽略 server
    const json::Value full = settings::ToJson(MakeFeatureSettings(), true);
    settings::AppSettings fromFull;
    CHECK(settings::FromJson(full, fromFull, false));
    CHECK(fromFull.server.serverAddress.empty());
    CHECK_INT(fromFull.server.port, 443);
    CHECK_TEXT(fromFull.targetDirectory, L"D:\\特征\\目标");
}

void TestPathResolution() {
    Section("settings: 两级路径解析");

    auto& store = settings::Store::Instance();
    store.SetFilePathForTesting(L"");
    store.ResetPathCache();

    const std::wstring resolved = store.FilePath();
    CHECK(!resolved.empty());
#ifdef LOCAL_ONLY
    // 单机版必须与完整版用不同文件名，否则同目录/同 %APPDATA% 会互相覆盖
    CHECK_TEXT(path::FileName(resolved), L"settings.lite.json");
#else
    CHECK_TEXT(path::FileName(resolved), L"settings.json");
#endif

    // 必须落在两级候选之一：exe 目录 / %APPDATA%\UsbCopy
    // （与 C# ResolveFilePath 一致；不做桌面兜底，见基线 §15 D18）
    const std::wstring exeDir = path::ExeDirectory();
    const std::wstring roaming = settings::RoamingDirectory();
    const bool inExe = path::IsUnder(exeDir, resolved);
    const bool inRoaming = path::IsUnder(roaming, resolved);
    CHECK(inExe || inRoaming);
    if (!inExe) {
        SKIP("本机 exe 目录不可写，配置已回退到 APPDATA（正是两级解析的兜底路径）");
    }

    // 目录缓存与文件一致
    CHECK_TEXT(store.Directory(), path::DirectoryName(resolved));

    // 回退目标本身可用（本机 exe 目录可写，所以解析不会走到这里；
    // 但 M3 搬到 Program Files 后靠的就是这两级，先确认它们真的能写）
    const std::wstring roamingDir = settings::RoamingDirectory();
    CHECK_TEXT(path::FileName(roamingDir), L"UsbCopy");
    const bool roamingExisted = path::IsDirectory(roamingDir);
    if (!roamingExisted) {
        CHECK(settings::EnsureDirectory(roamingDir));
    }
    CHECK(path::IsDirectoryWritable(roamingDir));
    if (!roamingExisted) {
        // 测试不留残留：只删自己刚建的空目录
        RemoveDirectoryW(path::ToExtended(roamingDir).c_str());
    }

    const std::wstring desktopDir = settings::DesktopDirectory();
    CHECK(!desktopDir.empty());
    CHECK(path::IsDirectory(desktopDir));
    CHECK(path::IsDirectoryWritable(desktopDir));

    // C# 遗留目录名是中文（用于导入，不用于存放）
    CHECK_TEXT(path::FileName(settings::LegacyRoamingDirectory()), L"U盘文件复制器");
}

void TestXmlLite() {
    Section("xml_lite");

    xml::Node root;
    std::wstring error;
    CHECK(xml::Parse(L"<a><b>1</b><c x=\"y\">2</c><d/></a>", root, &error));
    CHECK_TEXT(root.name, L"a");
    CHECK_TEXT(root.ChildText(L"b"), L"1");
    CHECK_TEXT(root.ChildText(L"c"), L"2");
    CHECK(root.Child(L"d") != nullptr);
    CHECK_TEXT(root.ChildText(L"d"), L"");

    // 注释 / CDATA / 实体 / 数字实体
    CHECK(xml::Parse(L"<a><!-- x --><b><![CDATA[<raw>]]></b><c>&#65;&#x42;</c></a>", root, &error));
    CHECK_TEXT(root.ChildText(L"b"), L"<raw>");
    CHECK_TEXT(root.ChildText(L"c"), L"AB");

    // 属性值里的 '>' 不能截断标签
    CHECK(xml::Parse(L"<a b=\"x>y\"><c>ok</c></a>", root, &error));
    CHECK_TEXT(root.ChildText(L"c"), L"ok");

    // 错误：标签不匹配 / 未闭合 / 嵌套过深
    CHECK(!xml::Parse(L"<a><b></a>", root, &error));
    CHECK(!xml::Parse(L"<a><b>1</b>", root, &error));
    CHECK(!xml::Parse(L"", root, &error));
    std::wstring deep;
    for (int i = 0; i < 100; ++i) {
        deep += L"<a>";
    }
    CHECK(!xml::Parse(deep, root, &error));
}

// ---------------------------------------------------------------------------
//  4. log
// ---------------------------------------------------------------------------

std::wstring BuildExpectedLine(const std::wstring& message) {
    SYSTEMTIME time{};
    GetLocalTime(&time);
    wchar_t buffer[24]{};
    swprintf_s(buffer, L"[%02u:%02u:%02u] ", static_cast<unsigned>(time.wHour),
               static_cast<unsigned>(time.wMinute), static_cast<unsigned>(time.wSecond));
    return std::wstring(buffer) + message;
}

void TestLog(const std::wstring& root) {
    Section("log: 行格式 / 三开关 / 900 行 / 5MB 轮转 / 并发");

    auto& engine = log::Engine::Instance();
    const std::wstring logDir = path::Combine(root, L"logs");
    CHECK(settings::EnsureDirectory(logDir));
    const std::wstring logPath = path::Combine(logDir, L"CopyLog.txt");

    log::Options options;
    options.filePath = logPath;
    engine.Configure(options);
    engine.ClearWindow();

    // --- 行格式：[HH:mm:ss] 消息（与 C# 逐字符一致；跨秒边界则重试）---
    const std::wstring message = L"找到 U 盘：E:\\（测试）";
    bool formatOk = false;
    std::wstring actual;
    std::wstring expected;
    for (int attempt = 0; attempt < 3 && !formatOk; ++attempt) {
        engine.ClearWindow();
        engine.Write(message);
        const std::vector<std::wstring> lines = engine.WindowLines();
        actual = lines.empty() ? L"" : lines.front();
        expected = BuildExpectedLine(message);
        formatOk = (actual == expected);
    }
    CHECK(formatOk);
    if (!formatOk) {
        std::printf("    实际=[%s]\n    期望=[%s]\n", util::ToUtf8(actual).c_str(),
                    util::ToUtf8(expected).c_str());
    }

    // 文件内容与窗口一致，CRLF 结尾，UTF-8 无 BOM
    const std::string fileBytes = ReadAllBytes(logPath);
    CHECK(fileBytes.find(util::ToUtf8(expected) + "\r\n") != std::string::npos);
    CHECK(!(fileBytes.size() >= 3 && static_cast<unsigned char>(fileBytes[0]) == 0xEF));

    // --- 三开关 ---
    log::Options filter;
    filter.showInWindow = false;
    filter.saveToFile = false;

    auto shouldLog = [&filter](bool logSuccess, bool logErrors, bool logNeutral,
                               const wchar_t* text, bool isError) {
        filter.logSuccess = logSuccess;
        filter.logErrors = logErrors;
        filter.logNeutral = logNeutral;
        return log::Engine::ShouldLog(filter, text, isError);
    };

    CHECK(!shouldLog(false, true, true, L"复制成功", false));      // LogSuccess 关
    CHECK(!shouldLog(false, true, true, L"未成功完成", false));    // Contains 也算成功类
    CHECK(shouldLog(false, true, true, L"开始复制", false));       // 普通消息走 LogNeutral
    CHECK(!shouldLog(true, true, false, L"开始复制", false));      // LogNeutral 关
    CHECK(shouldLog(true, true, false, L"复制成功", false));       // 成功类不受影响
    CHECK(!shouldLog(true, false, true, L"写入失败", true));       // LogErrors 关
    CHECK(shouldLog(true, true, true, L"写入失败", true));
    // isError=true 时不做「成功」判断：LogSuccess 关了也照写
    CHECK(shouldLog(false, true, true, L"错误里提到成功", true));

    // --- 900 行上限，逐行丢弃最早的 ---
    log::Options windowOnly;
    windowOnly.showInWindow = true;
    windowOnly.saveToFile = false;
    engine.Configure(windowOnly);
    engine.ClearWindow();
    for (int i = 0; i < 950; ++i) {
        engine.Write(L"line " + std::to_wstring(i));
    }
    CHECK_INT(engine.WindowLineCount(), 900);
    const std::vector<std::wstring> lines = engine.WindowLines();
    CHECK(lines.front().find(L"line 50") != std::wstring::npos);
    CHECK(lines.back().find(L"line 949") != std::wstring::npos);

    // 再写一条：最老的 line 50 消失、line 51 成为队首（证明保留"最新"900 行）
    engine.Write(L"line 950");
    const std::vector<std::wstring> afterOne = engine.WindowLines();
    CHECK_INT(afterOne.size(), 900);
    CHECK(afterOne.front().find(L"line 51") != std::wstring::npos);
    CHECK(afterOne.back().find(L"line 950") != std::wstring::npos);

    // --- 轮转：小阈值（验证逻辑）---
    const std::wstring rotateDir = path::Combine(root, L"rotate");
    CHECK(settings::EnsureDirectory(rotateDir));
    const std::wstring rotatePath = path::Combine(rotateDir, L"CopyLog.txt");
    log::Options rotate;
    rotate.filePath = rotatePath;
    rotate.maxWindowLines = 900;
    rotate.maxFileSizeBytes = 4096;
    engine.Configure(rotate);
    const std::wstring payload(200, L'x');
    for (int i = 0; i < 80; ++i) {
        engine.Write(payload);
    }
    CHECK(CountMatching(rotateDir, L"CopyLog_*.txt") >= 1);
    CHECK(FileSize(rotatePath) <= 4096 + 512);

    // --- 轮转：默认 5MB 阈值 ---
    const std::wstring bigPath = path::Combine(rotateDir, L"Big.txt");
    log::Options big;
    big.filePath = bigPath;
    big.maxWindowLines = 900;
    engine.Configure(big);
    const std::wstring chunk(1023, L'y');
    for (int i = 0; i < 5300; ++i) {
        engine.Write(chunk);
    }
    CHECK(CountMatching(rotateDir, L"Big_*.txt") >= 1);
    CHECK(FileSize(bigPath) < 5ull * 1024 * 1024 + 4096);

    // --- 多线程并发 ---
    const std::wstring mtPath = path::Combine(rotateDir, L"MT.txt");
    log::Options multi;
    multi.filePath = mtPath;
    engine.Configure(multi);
    engine.ClearWindow();
    std::vector<std::thread> threads;
    threads.reserve(4);
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&engine, t]() {
            for (int i = 0; i < 500; ++i) {
                engine.Write(L"t" + std::to_wstring(t) + L"-" + std::to_wstring(i));
            }
        });
    }
    for (std::thread& thread : threads) {
        thread.join();
    }
    CHECK_INT(engine.WindowLineCount(), 900);
    CHECK_INT(CountLines(mtPath), 2000); // 文件不丢行（5MB 内不轮转）

    // --- 边写边轮转（并发）：轮转与追加在同一把锁里，要求"总量守恒"而不是丢行 ---
    const std::wstring racePath = path::Combine(rotateDir, L"Race.txt");
    log::Options race;
    race.filePath = racePath;
    race.maxWindowLines = 900;
    race.maxFileSizeBytes = 2048; // 极小阈值，频繁触发轮转
    engine.Configure(race);
    engine.ClearWindow();

    std::vector<std::thread> racers;
    racers.reserve(2);
    for (int t = 0; t < 2; ++t) {
        racers.emplace_back([&engine, t]() {
            for (int i = 0; i < 400; ++i) {
                engine.Write(L"race-" + std::to_wstring(t) + L"-" + std::to_wstring(i));
            }
        });
    }
    for (std::thread& thread : racers) {
        thread.join();
    }
    const size_t raceCurrent = CountLines(racePath);
    const size_t raceRotated = SumLines(rotateDir, L"Race_*.txt");
    CHECK_INT(raceCurrent + raceRotated, 800); // 一条都没丢
    CHECK(raceRotated > 0);                    // 确实发生过轮转

    // --- 关闭开关后不写文件/不入窗口 ---
    log::Options off;
    off.showInWindow = false;
    off.saveToFile = false;
    engine.Configure(off);
    engine.ClearWindow();
    const std::wstring quietPath = path::Combine(rotateDir, L"Quiet.txt");
    engine.Write(L"不应出现");
    CHECK_INT(engine.WindowLineCount(), 0);
    CHECK(!path::FileExists(quietPath));

    // 恢复默认配置，避免影响后续（当前进程内无其它测试）
    engine.Configure(log::Options());
}

// ---------------------------------------------------------------------------
//  5. file_filter（M2 第一段）
// ---------------------------------------------------------------------------

void TestFileFilter(const std::wstring& root) {
    Section("file_filter: 模式 / 属性 / 关键词 / 大小 / 深度");

    const std::wstring dir = path::Combine(root, L"filter");
    CHECK(settings::EnsureDirectory(dir));
    CHECK(WriteBytes(path::Combine(dir, L"a.txt"), "x"));
    CHECK(WriteBytes(path::Combine(dir, L"b.PDF"), "x"));
    CHECK(WriteBytes(path::Combine(dir, L"noext"), "x"));
    CHECK(WriteBytes(path::Combine(dir, L"中文.txt"), "x"));
    CHECK(WriteBytes(path::Combine(dir, L"tricky.docx"), "x"));

    // 模式匹配走 OS，语义与 C# Directory.EnumerateFiles 一致
    CHECK(copy::MatchesAnyPattern(dir, L"a.txt", {L"*.*"}));
    CHECK(copy::MatchesAnyPattern(dir, L"noext", {L"*.*"})); // *.* 也匹配无扩展名
    CHECK(copy::MatchesAnyPattern(dir, L"a.txt", {L"*.txt"}));
    CHECK(copy::MatchesAnyPattern(dir, L"b.PDF", {L"*.pdf"})); // 不区分大小写
    CHECK(!copy::MatchesAnyPattern(dir, L"a.txt", {L"*.pdf"}));
    CHECK(copy::MatchesAnyPattern(dir, L"中文.txt", {L"*.txt"}));
    CHECK(copy::MatchesAnyPattern(dir, L"a.txt", {L"*.pdf", L"*.txt"})); // 多模式并集

    const bool docQuirk = copy::MatchesAnyPattern(dir, L"tricky.docx", {L"*.doc"});
    std::printf("    [probe] *.doc 是否匹配 tricky.docx = %s（Windows 8.3 短名行为）\n",
                docQuirk ? "yes" : "no");

    // CollectMatchedNames 去重且保序
    const std::vector<std::wstring> matched =
        copy::CollectMatchedNames(dir, {L"*.txt", L"*.*"});
    CHECK(matched.size() >= 5); // *.* 覆盖全部 5 个

    // D37：模式重叠时同一文件只能出现一次
    // （`*.doc` 经 8.3 短名也匹配 tricky.docx，C# 会把它处理两次；实测 KeepBoth 会生成
    //   `tricky (1).docx`。C++ 引擎用 CollectMatchedNames 取并集后只处理一次）
    const std::vector<std::wstring> overlap = copy::CollectMatchedNames(dir, {L"*.doc", L"*.docx"});
    CHECK_INT(overlap.size(), 1);
    CHECK_TEXT(overlap.front(), L"tricky.docx");

    copy::CopyOptions options;

    // 属性
    const std::wstring hiddenPath = path::Combine(dir, L"hidden.txt");
    CHECK(WriteBytes(hiddenPath, "x"));
    SetFileAttributesW(path::ToExtended(hiddenPath).c_str(), FILE_ATTRIBUTE_HIDDEN);
    const auto hiddenEval =
        copy::EvaluateFile(hiddenPath, L"hidden.txt", 1, FILE_ATTRIBUTE_HIDDEN, options, false);
    CHECK(hiddenEval.decision.kind == copy::DecisionKind::Skip);
    CHECK_TEXT(hiddenEval.decision.reason, L"hidden-attr");
    CHECK(!hiddenEval.countedAsFailure);

    // 顺序：名字先于属性（desktop.ini 即使是隐藏+系统，也报 system-file）
    const auto desktopIni = copy::EvaluateFile(L"", L"desktop.ini", 1,
                                               FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM,
                                               options, false);
    CHECK_TEXT(desktopIni.decision.reason, L"system-file");

    // 标记文件：正向 copy.stop，反向 .reverse_copied（不区分大小写）
    CHECK_TEXT(copy::EvaluateFile(L"", L"COPY.STOP", 1, 0, options, false).decision.reason,
               L"marker-file");
    CHECK(copy::EvaluateFile(L"", L".reverse_copied", 1, 0, options, false).decision.kind ==
          copy::DecisionKind::Copy);
    CHECK_TEXT(copy::EvaluateFile(L"", L".REVERSE_COPIED", 1, 0, options, true).decision.reason,
               L"marker-file");

    // reparse point 优先于属性（D27）
    CHECK_TEXT(copy::EvaluateFile(L"", L"x.txt", 1,
                                  FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_HIDDEN, options,
                                  false)
                   .decision.reason,
               L"reparse-point");

    // 目录判定
    CHECK_TEXT(copy::EvaluateDirectory(L"System Volume Information", 0).reason, L"system-dir");
    CHECK_TEXT(copy::EvaluateDirectory(L"$RECYCLE.BIN", 0).reason, L"system-dir");
    CHECK_TEXT(copy::EvaluateDirectory(L".Trashes", 0).reason, L"system-dir");
    CHECK_TEXT(copy::EvaluateDirectory(L"normal", FILE_ATTRIBUTE_HIDDEN).reason, L"attr-dir");
    CHECK(copy::EvaluateDirectory(L"normal", 0).kind == copy::DecisionKind::Copy);
    CHECK_TEXT(copy::EvaluateDirectory(L"link", FILE_ATTRIBUTE_REPARSE_POINT).reason,
               L"reparse-point");

    // 文件名关键词：忽略大小写、包含即可、启用但空 → 一个都不匹配
    copy::CopyOptions nameFilter;
    nameFilter.filterByFileName = true;
    nameFilter.fileNameKeywords = {L"报告", L"REPORT"};
    CHECK(copy::PassFileNameFilter(L"年度报告.docx", nameFilter));
    CHECK(copy::PassFileNameFilter(L"report.txt", nameFilter));
    CHECK(!copy::PassFileNameFilter(L"other.txt", nameFilter));
    nameFilter.fileNameKeywords.clear();
    CHECK(!copy::PassFileNameFilter(L"any.txt", nameFilter));
    nameFilter.filterByFileName = false;
    CHECK(copy::PassFileNameFilter(L"any.txt", nameFilter)); // 未启用 → 全通过

    // 大小限制：严格大于
    copy::CopyOptions sizeOptions;
    sizeOptions.enableSizeLimit = true;
    sizeOptions.maxSizeBytes = 100;
    CHECK(!copy::ExceedsSizeLimit(100, sizeOptions));
    CHECK(copy::ExceedsSizeLimit(101, sizeOptions));
    const auto bigEval = copy::EvaluateFile(L"", L"big.bin", 101, 0, sizeOptions, false);
    CHECK_TEXT(bigEval.decision.reason, L"size-limit");
    CHECK(bigEval.countedAsFailure); // 唯一"跳过但计失败"的例外

    // 深度：currentDepth >= max 时不再下降
    copy::CopyOptions depth;
    depth.limitDirectoryDepth = true;
    depth.maxDirectoryDepth = 0;
    CHECK(copy::DepthExceeded(0, depth));
    depth.maxDirectoryDepth = 3;
    CHECK(!copy::DepthExceeded(2, depth));
    CHECK(copy::DepthExceeded(3, depth));
    depth.limitDirectoryDepth = false;
    CHECK(!copy::DepthExceeded(99, depth)); // 未启用 → 无限

    // 关键词解析：逗号切分、trim、忽略大小写去重
    const std::vector<std::wstring> keywords = copy::ParseKeywords(L" a , A ,b,,  c  ");
    CHECK_INT(keywords.size(), 3);
    CHECK_TEXT(keywords[0], L"a");
    CHECK_TEXT(keywords[1], L"b");
    CHECK_TEXT(keywords[2], L"c");
    CHECK_INT(copy::ParseKeywords(L"").size(), 0);
}

// ---------------------------------------------------------------------------
//  6. counters（D30 裁决后的语义）
// ---------------------------------------------------------------------------

void TestCounters() {
    Section("counters: 每个最终决策后立即上报（D30）");

    struct Recorder {
        int notifyCount = 0;
        int decisionCount = 0;
        int lastTotal = -1;
        int lastSuccess = -1;
        int lastFailure = -1;
        copy::DecisionKind lastKind = copy::DecisionKind::Copy;
        std::wstring lastReason;
    } recorder;

    copy::CopyCallbacks callbacks;
    callbacks.onCounts = [&recorder](int total, int success, int failure) {
        ++recorder.notifyCount;
        recorder.lastTotal = total;
        recorder.lastSuccess = success;
        recorder.lastFailure = failure;
    };
    callbacks.onDecision = [&recorder](const std::wstring&, copy::DecisionKind kind,
                                       const wchar_t* reason) {
        ++recorder.decisionCount;
        recorder.lastKind = kind;
        recorder.lastReason = reason == nullptr ? L"" : reason;
    };

    copy::Counters counters(&callbacks);
    counters.Reset();
    CHECK_INT(recorder.notifyCount, 1); // Reset 也通知（C# 亦然）

    counters.Copy(L"a.txt");
    CHECK_INT(counters.total(), 1);
    CHECK_INT(counters.success(), 1);
    CHECK_INT(counters.failure(), 0);
    CHECK_INT(recorder.notifyCount, 2);

    // 普通跳过：不改计数、不通知，但要发决策
    counters.Skip(L"hidden.txt", copy::reason::kHiddenAttr);
    CHECK_INT(counters.total(), 1);
    CHECK_INT(recorder.notifyCount, 2);
    CHECK_INT(recorder.decisionCount, 2);
    CHECK(recorder.lastKind == copy::DecisionKind::Skip);
    CHECK_TEXT(recorder.lastReason, L"hidden-attr");

    // 超大文件：决策 Skip，但计 total+failure，且通知
    counters.Skip(L"big.bin", copy::reason::kSizeLimit, true);
    CHECK_INT(counters.total(), 2);
    CHECK_INT(counters.failure(), 1);
    CHECK_INT(recorder.notifyCount, 3);

    // 失败：立即通知（C# 在硬错误/取消路径上不通知 —— D30 的修复点）
    counters.Fail(L"locked.txt", copy::reason::kCopyError);
    CHECK_INT(counters.total(), 3);
    CHECK_INT(counters.failure(), 2);
    CHECK_INT(recorder.notifyCount, 4);
    CHECK_INT(recorder.decisionCount, 4);
    CHECK(recorder.lastKind == copy::DecisionKind::Fail);

    // 通知里的数字必须与 getter 一致
    CHECK_INT(recorder.lastTotal, counters.total());
    CHECK_INT(recorder.lastSuccess, counters.success());
    CHECK_INT(recorder.lastFailure, counters.failure());

    // D38：取消单独区分（数字与 fail 相同，action=cancel）
    counters.Cancel(L"half.bin");
    CHECK_INT(counters.total(), 4);
    CHECK_INT(counters.failure(), 3);
    CHECK_INT(recorder.notifyCount, 5);
    CHECK(recorder.lastKind == copy::DecisionKind::Cancelled);
    CHECK_TEXT(recorder.lastReason, L"cancelled");
    CHECK_TEXT(copy::DecisionKindText(copy::DecisionKind::Cancelled), L"cancel");

    // P0-5 的不变量：total 恒等于 success + failure
    // （每个"最终结论"要么成功要么失败，普通 Skip 不参与；若有人把 total 改成
    //   "发现的文件数"，这条立刻失败）
    CHECK_INT(counters.total(), counters.success() + counters.failure());

    counters.Reset();
    CHECK_INT(counters.total(), 0);
    CHECK_INT(counters.success(), 0);
    CHECK_INT(counters.failure(), 0);
    CHECK_INT(recorder.notifyCount, 6);
}

// ============================================================================
// name_util：目录名清洗与「序列号不许被截掉」（D34）
// ============================================================================
void TestNameUtil(const std::wstring& root) {
    Section("name_util: 清洗六步 + 序列号完整性（D34）");

    // ① 空/空白 → UNKNOWN_DRIVE
    CHECK_TEXT(copy::SanitizeFolderName(L""), L"UNKNOWN_DRIVE");
    CHECK_TEXT(copy::SanitizeFolderName(L"   "), L"UNKNOWN_DRIVE");

    // ② 非法字符剔除（含盘符冒号、斜杠、控制字符）
    CHECK_TEXT(copy::SanitizeFolderName(L"A/B:C*D?E\"F<G>H|I"), L"ABCDEFGHI");
    CHECK_TEXT(copy::SanitizeFolderName(std::wstring(L"X") + static_cast<wchar_t>(0x01) + L"Y"),
               L"XY");

    // ③ Trim 只去首尾空白，**不去尾随点**（C# `.Trim()` 如此）
    CHECK_TEXT(copy::SanitizeFolderName(L"  AB  "), L"AB");
    CHECK_TEXT(copy::SanitizeFolderName(L"NAME."), L"NAME.");

    // ④ 设备名 → **追加**后缀 _DATA（不是前缀）；只比整体，不剥扩展名
    CHECK_TEXT(copy::SanitizeFolderName(L"CON"), L"CON_DATA");
    CHECK_TEXT(copy::SanitizeFolderName(L"con"), L"con_DATA");
    CHECK_TEXT(copy::SanitizeFolderName(L"Lpt9"), L"Lpt9_DATA");
    CHECK_TEXT(copy::SanitizeFolderName(L"CON.txt"), L"CON.txt"); // 不剥扩展名比较
    CHECK(copy::IsReservedDeviceName(L"COM7"));
    CHECK(!copy::IsReservedDeviceName(L"COM10")); // C# 列表只到 COM9

    // ⑤ 长度：50 不变，51 → 前 45 + `~`（1:1 复刻 C#，D34 只改拼装层）
    const std::wstring fifty(50, L'A');
    CHECK_TEXT(copy::SanitizeFolderName(fifty), fifty);
    const std::wstring fiftyOne(51, L'A');
    const std::wstring truncated = copy::SanitizeFolderName(fiftyOne);
    CHECK_INT(truncated.size(), 46);
    CHECK_TEXT(truncated, std::wstring(45, L'A') + L"~");

    // ---- ⑥ BuildDriveFolderName：拼装层 ----
    const std::wstring serial = L"1A2B3C4D"; // A1 的 %08X 形态（实际值待真机验证）

    // 短卷标：与 C# 完全一致
    CHECK_TEXT(copy::BuildDriveFolderName(L"KINGSTON", L"E", serial), L"KINGSTON_1A2B3C4D");
    // 卷标为空 → 用盘符
    CHECK_TEXT(copy::BuildDriveFolderName(L"", L"E", serial), L"E_1A2B3C4D");
    CHECK_TEXT(copy::BuildDriveFolderName(L"   ", L"F", serial), L"F_1A2B3C4D");
    // 卷标含非法字符 → 先清洗再拼
    CHECK_TEXT(copy::BuildDriveFolderName(L"MY:DISK", L"E", serial), L"MYDISK_1A2B3C4D");
    // 恰好 50：不截断（41 + 1 + 8 = 50 是**边界**，41 是"不触发截断"的最大卷标长度）
    const std::wstring label41(41, L'A');
    const std::wstring exact = copy::BuildDriveFolderName(label41, L"E", serial);
    CHECK_INT(exact.size(), 50);
    CHECK(exact.find(serial) != std::wstring::npos);
    CHECK(exact.find(L'~') == std::wstring::npos); // 没截断就不该有标记

    // 42 → 必须截断：40 + `~` + `_` + 8 = 50（不是 46，也不会超 50）
    const std::wstring label42(42, L'A');
    const std::wstring boundary = copy::BuildDriveFolderName(label42, L"E", serial);
    CHECK_INT(boundary.size(), 50);
    CHECK(boundary.find(serial) != std::wstring::npos);
    CHECK(boundary.find(L"~_") != std::wstring::npos);
    CHECK_INT(boundary.find(L'~'), 40); // 前缀恰好 40 个字符

    // **核心断言（D34）**：长卷标必须保住序列号，否则反向复制永远找不到目录
    const std::wstring longLabel(50, L'B');
    const std::wstring longName = copy::BuildDriveFolderName(longLabel, L"E", serial);
    CHECK_INT(longName.size(), 50);
    CHECK(longName.find(serial) != std::wstring::npos);
    CHECK(std::wstring::npos != longName.find(L"~_")); // 有截断标记
    std::printf("    [probe] 50 字卷标 -> \"%s\"（C# 会得到 \"%s\"，序列号丢失）\n",
                util::ToUtf8(longName).c_str(), util::ToUtf8(fiftyOne.substr(0, 45) + L"~").c_str());

    // 更长卷标：仍然 50 且含序列号
    const std::wstring hugeLabel(200, L'C');
    const std::wstring hugeName = copy::BuildDriveFolderName(hugeLabel, L"E", serial);
    CHECK_INT(hugeName.size(), 50);
    CHECK(hugeName.find(serial) != std::wstring::npos);

    // 退化输入：空串序列号 → 纯卷标（C# 的 GetDriveId 实际返回 "UNKNOWN"，不是空串）
    CHECK_TEXT(copy::BuildDriveFolderName(L"KINGSTON", L"E", L""), L"KINGSTON");
    // 与 C# 对齐：读不到序列号时是 "UNKNOWN"
    CHECK_TEXT(copy::BuildDriveFolderName(L"KINGSTON", L"E", L"UNKNOWN"),
               L"KINGSTON_UNKNOWN");

    // 目录树文件名（过的是卷标本身，不是 卷标_序列号）
    SYSTEMTIME stamp{};
    stamp.wYear = 2026;
    stamp.wMonth = 10;
    stamp.wDay = 25;
    stamp.wHour = 10;
    stamp.wMinute = 15;
    stamp.wSecond = 0;
    CHECK_TEXT(copy::BuildDirectoryTreeFileName(L"KINGSTON", stamp),
               L"KINGSTON_目录树_20261025_101500.txt");
    // 卷标为空时 C# 传的是盘符，这里同样落在 UNKNOWN_DRIVE 上（调用方负责传盘符）
    CHECK_TEXT(copy::BuildDirectoryTreeFileName(L"", stamp),
               L"UNKNOWN_DRIVE_目录树_20261025_101500.txt");

    // ---- 盘级标记（与文件级判定分开，P1-7）----
    const std::wstring driveRoot = path::Combine(root, L"drive");
    CHECK(settings::EnsureDirectory(driveRoot));

    copy::CopyOptions options;
    options.stopCopyWhenFileExists = true;
    options.reverseCopyWhenFileExists = true;

    std::wstring marker;
    CHECK(copy::DetectDriveAction(driveRoot, options, &marker) == copy::DriveAction::None);
    CHECK(marker.empty());

    CHECK(WriteBytes(path::Combine(driveRoot, L"reverse.copy"), "r"));
    CHECK(copy::DetectDriveAction(driveRoot, options, &marker) == copy::DriveAction::ReverseCopy);
    CHECK_TEXT(path::FileName(marker), L"reverse.copy");

    // 两个都在 → StopCopy 优先（C# 先判 stop.copy）
    CHECK(WriteBytes(path::Combine(driveRoot, L"stop.copy"), "s"));
    CHECK(copy::DetectDriveAction(driveRoot, options, &marker) == copy::DriveAction::StopCopy);
    CHECK_TEXT(path::FileName(marker), L"stop.copy");

    // 开关关闭时即使文件在也不动作
    copy::CopyOptions off;
    off.stopCopyWhenFileExists = false;
    off.reverseCopyWhenFileExists = false;
    CHECK(copy::DetectDriveAction(driveRoot, off, &marker) == copy::DriveAction::None);

    // 标记文件自身在**文件级**被跳过（copy.stop / .reverse_copied）
    const copy::FileDecision indicator =
        copy::EvaluateFileBasics(L"copy.stop", FILE_ATTRIBUTE_NORMAL, options, false);
    CHECK(indicator.kind == copy::DecisionKind::Skip);
    CHECK_TEXT(indicator.reason, L"marker-file");
    const copy::FileDecision markerRev =
        copy::EvaluateFileBasics(L".reverse_copied", FILE_ATTRIBUTE_NORMAL, options, true);
    CHECK(markerRev.kind == copy::DecisionKind::Skip);
}

// ============================================================================
// usb_watcher：队列语义（不需要真机 U 盘；窗口/通知可选开启）
// ============================================================================
void TestUsbWatcher() {
    Section("usb_watcher: 掩码展开 / FIFO 串行 / 去重 / 出队校验");

    // ① unitmask → 盘根（第 n 位 = 'A'+n）
    const std::vector<std::wstring> fromMask = app::DrivesFromUnitMask(0x5UL); // A + C
    CHECK_INT(fromMask.size(), 2);
    CHECK_TEXT(fromMask[0], L"A:\\");
    CHECK_TEXT(fromMask[1], L"C:\\");
    CHECK(app::DrivesFromUnitMask(0).empty());

    // ② 队列：FIFO + 同盘去重 + 出队校验
    std::mutex recorderMutex;
    std::vector<std::wstring> arrived;
    std::vector<std::wstring> skipped; // 被 onLog 记录的"盘已移除"
    app::WatcherCallbacks callbacks;
    callbacks.onDriveArrived = [&](const std::wstring& root) {
        const std::lock_guard<std::mutex> guard(recorderMutex);
        arrived.push_back(root);
    };
    callbacks.onLog = [&](const std::wstring& message, bool isError) {
        (void)isError;
        if (message.find(L"盘已移除") != std::wstring::npos) {
            const std::lock_guard<std::mutex> guard(recorderMutex);
            skipped.push_back(message);
        }
    };

    app::UsbWatcher watcher;
    std::wstring error;
    // 不开设备通知：无 U 盘也能验证队列
    CHECK(watcher.Start(GetModuleHandleW(nullptr), callbacks, &error, false));
    CHECK(error.empty());

    // 出队校验固定为 true（真机上默认校 IsDriveReady）
    watcher.SetValidityCheckForTesting([](const std::wstring&) { return true; });

    CHECK(watcher.Enqueue(L"X:\\"));
    CHECK(!watcher.Enqueue(L"X:\\")); // 已在队列
    CHECK(watcher.Enqueue(L"Y:\\"));
    CHECK(watcher.WaitIdle(3000));
    {
        const std::lock_guard<std::mutex> guard(recorderMutex);
        CHECK_INT(static_cast<int>(arrived.size()), 2);
        if (arrived.size() == 2) {
            CHECK_TEXT(arrived[0], L"X:\\");
            CHECK_TEXT(arrived[1], L"Y:\\");
        }
    }

    // ③ 出队时盘已拔 → 不回调、只记一条 info（§17.34）
    watcher.SetValidityCheckForTesting([](const std::wstring&) { return false; });
    CHECK(watcher.Enqueue(L"Z:\\"));
    CHECK(watcher.WaitIdle(3000));
    {
        const std::lock_guard<std::mutex> guard(recorderMutex);
        CHECK_INT(static_cast<int>(arrived.size()), 2); // 没有新增
        CHECK_INT(static_cast<int>(skipped.size()), 1);
    }
    CHECK_INT(static_cast<int>(watcher.PendingCount()), 0);

    watcher.Stop();
    // 停止后可重复调用（析构里还会调一次）
    watcher.Stop();
}

} // namespace

// 探针模式：m1_tests.exe --import-xml <settings.xml>
// 只做「导入 + 打印」，用于把 C# 版真实生成的 settings.xml 拿来与 C++ 解析结果比对。
int RunImportProbe(const std::wstring& xmlPath) {
    // 导入会重命名源文件，先复制一份再导
    const std::wstring probeRoot = TempRoot() + L"_probe";
    settings::EnsureDirectory(probeRoot);
    const std::wstring copyPath = path::Combine(probeRoot, L"settings.xml");

    const std::string bytes = ReadAllBytes(xmlPath);
    if (bytes.empty()) {
        std::printf("ERROR 无法读取 %s\n", util::ToUtf8(xmlPath).c_str());
        return 2;
    }
    WriteBytes(copyPath, bytes);

    settings::Store::Instance().SetFilePathForTesting(path::Combine(probeRoot, L"settings.json"));

    settings::AppSettings s;
    bool imported = false;
    std::wstring error;
    const bool ok = settings::Store::Instance().ImportLegacyXmlFrom(copyPath, s, &imported, &error);

    std::printf("imported=%d ok=%d error=%s\n", imported ? 1 : 0, ok ? 1 : 0,
                util::ToUtf8(error).c_str());
    if (!ok || !imported) {
        RemoveTree(probeRoot);
        return 1;
    }

    // 以 C# 字段名逐行输出，便于与 settings.xml 对照
    std::printf("TargetDirectory=%s\n", util::ToUtf8(s.targetDirectory).c_str());
    std::printf("CopyPpt=%d\nCopyWord=%d\nCopyExcel=%d\nCopyPdf=%d\n", s.copyPpt ? 1 : 0,
                s.copyWord ? 1 : 0, s.copyExcel ? 1 : 0, s.copyPdf ? 1 : 0);
    std::printf("CopyImage=%d\nCopyVideo=%d\nCopyAudio=%d\nCopyCompressed=%d\n",
                s.copyImage ? 1 : 0, s.copyVideo ? 1 : 0, s.copyAudio ? 1 : 0,
                s.copyCompressed ? 1 : 0);
    std::printf("CopyAllFiles=%d\nUseCustomExtensions=%d\n", s.copyAllFiles ? 1 : 0,
                s.useCustomExtensions ? 1 : 0);
    std::printf("CustomExtensions=%s\n", util::ToUtf8(s.customExtensions).c_str());
    std::printf("DuplicateFileAction=%d\n", s.duplicateFileAction);
    std::printf("EnableFileSizeLimit=%d\nMaxFileSizeMB=%lld\n", s.enableFileSizeLimit ? 1 : 0,
                s.maxFileSizeMb);
    std::printf("EnableFileNameFilter=%d\nFileNameKeywords=%s\n", s.enableFileNameFilter ? 1 : 0,
                util::ToUtf8(s.fileNameKeywords).c_str());
    std::printf("EnableFolderNameFilter=%d\nFolderNameKeywords=%s\n",
                s.enableFolderNameFilter ? 1 : 0, util::ToUtf8(s.folderNameKeywords).c_str());
    std::printf("CreateDirectoryTree=%d\nLimitDirectoryDepth=%d\nMaxDirectoryDepth=%d\n",
                s.createDirectoryTree ? 1 : 0, s.limitDirectoryDepth ? 1 : 0, s.maxDirectoryDepth);
    std::printf("LogSuccess=%d\nLogErrors=%d\nLogNeutral=%d\nSaveLogToFile=%d\nShowLogInWindow=%d\n",
                s.logSuccess ? 1 : 0, s.logErrors ? 1 : 0, s.logNeutral ? 1 : 0,
                s.saveLogToFile ? 1 : 0, s.showLogInWindow ? 1 : 0);
    std::printf("EnableStopCopyFile=%d\nStopCopyFileName=%s\n", s.enableStopCopyFile ? 1 : 0,
                util::ToUtf8(s.stopCopyFileName).c_str());
    std::printf("EnableReverseCopyFile=%d\nReverseCopyFileName=%s\n",
                s.enableReverseCopyFile ? 1 : 0, util::ToUtf8(s.reverseCopyFileName).c_str());
    std::printf("EnableSpeedLimit=%d\nSpeedLimitMinutes=%d\nSpeedLimitIndex=%d\n",
                s.enableSpeedLimit ? 1 : 0, s.speedLimitMinutes, s.speedLimitIndex);
    std::printf("AutoStart=%d\nAutoStartHidden=%d\n", s.autoStart ? 1 : 0, s.autoStartHidden ? 1 : 0);
    std::printf("ServerAddress=%s\nPort=%d\nUseHttps=%d\n",
                util::ToUtf8(s.server.serverAddress).c_str(), s.server.port,
                s.server.useHttps ? 1 : 0);
    std::printf("Password=%s\nApiToken=%s\n", util::ToUtf8(s.server.password).c_str(),
                util::ToUtf8(s.server.apiToken).c_str());
    std::printf("RemoteRootPath=%s\nApiBasePath=%s\n",
                util::ToUtf8(s.server.remoteRootPath).c_str(),
                util::ToUtf8(s.server.apiBasePath).c_str());
    std::printf("ValidateCertificate=%d\nTimeoutSeconds=%d\nChunkSizeBytes=%d\nMaxRetries=%d\n",
                s.server.validateCertificate ? 1 : 0, s.server.timeoutSeconds,
                s.server.chunkSizeBytes, s.server.maxRetries);
    std::printf("SaveLocation=%d\nUseChunkedUpload=%d\nShowTrayIcon=%d\nShowCompletionNotify=%d\n",
                s.saveLocation, s.useChunkedUpload ? 1 : 0, s.showTrayIcon ? 1 : 0,
                s.showCompletionNotify ? 1 : 0);
    std::printf("EnableWhitelist=%d\nWhitelistDriveIds=%s\n", s.enableWhitelist ? 1 : 0,
                util::ToUtf8(s.whitelistDriveIds).c_str());

    RemoveTree(probeRoot);
    return 0;
}

// ============================================================================
//  copy_engine（M2-A）：遍历顺序 / CopyFileExW / SetFileTime / 计数 / dry-run /
//  重复目标 / D37 模式去重 / 目录剪枝与深度 guard / 限速窗口表
//
//  断言口径全部来自 兼容性基线.md：
//    §13（file 13 字段、dir 行）、§17.2（计数）、§17.24（深度）、§17.28（D37）、
//    §17.31（total 语义）、§17.41（dry-run）、§17.46（duplicate-skip）、
//    §17.48（dst* 取值）、§17.67（dir 行时机）
// ============================================================================
void TestCopyEngine(const std::wstring& root) {
    Section("copy_engine: 遍历 / CopyFileExW / SetFileTime / 计数 / dry-run / 去重");

    struct Recorder {
        std::vector<copy::FileReport> files;
        std::vector<std::wstring> dirPaths;
        std::vector<std::wstring> dirReasons;
        std::vector<std::wstring> logMessages;
        int logCount = 0;
        int countsNotifications = 0;
        int lastTotal = -1;
        int lastSuccess = -1;
        int lastFailure = -1;
    };

    auto BuildCallbacks = [](Recorder& recorder) {
        copy::CopyCallbacks callbacks;
        callbacks.onLog = [&recorder](const std::wstring& message, bool) {
            ++recorder.logCount;
            recorder.logMessages.push_back(message);
        };
        callbacks.onCounts = [&recorder](int total, int success, int failure) {
            ++recorder.countsNotifications;
            recorder.lastTotal = total;
            recorder.lastSuccess = success;
            recorder.lastFailure = failure;
        };
        callbacks.onFileHandled = [&recorder](const copy::FileReport& report) {
            recorder.files.push_back(report);
        };
        callbacks.onDirectorySkipped = [&recorder](const std::wstring& path,
                                                   const wchar_t* reason) {
            recorder.dirPaths.push_back(path);
            recorder.dirReasons.push_back(reason == nullptr ? L"" : reason);
        };
        return callbacks;
    };

    auto FindReport = [](const std::vector<copy::FileReport>& files, const std::wstring& path)
        -> const copy::FileReport* {
        for (const copy::FileReport& report : files) {
            if (report.path == path) {
                return &report;
            }
        }
        return nullptr;
    };

    auto HasReason = [](const std::vector<std::wstring>& reasons, const std::wstring& expected) {
        for (const std::wstring& reason : reasons) {
            if (reason == expected) {
                return true;
            }
        }
        return false;
    };

    auto HasLogPrefix = [](const std::vector<std::wstring>& messages, const std::wstring& prefix) {
        for (const std::wstring& message : messages) {
            if (message.rfind(prefix, 0) == 0) {
                return true;
            }
        }
        return false;
    };

    auto CountKind = [](const std::vector<copy::FileReport>& files, copy::DecisionKind kind) {
        int count = 0;
        for (const copy::FileReport& report : files) {
            if (report.kind == kind) {
                ++count;
            }
        }
        return count;
    };

    const std::wstring engineRoot = path::Combine(root, L"copy_engine");
    CHECK(settings::EnsureDirectory(engineRoot));

    // ---- 1) 基本复制：a.txt(3B)/b.log(4B)/sub/c.txt(5B)，空目录不建 ----
    const std::wstring basicSrc = path::Combine(engineRoot, L"basic_src");
    const std::wstring basicDst = path::Combine(engineRoot, L"basic_dst");
    CHECK(settings::EnsureDirectory(basicSrc));
    CHECK(settings::EnsureDirectory(path::Combine(basicSrc, L"sub")));
    CHECK(settings::EnsureDirectory(path::Combine(basicSrc, L"empty")));
    CHECK(WriteBytes(path::Combine(basicSrc, L"a.txt"), "abc"));
    CHECK(WriteBytes(path::Combine(basicSrc, L"b.log"), "defg"));
    CHECK(WriteBytes(path::Combine(basicSrc, L"sub\\c.txt"), "hello"));

    copy::CopyOptions basicOptions;
    basicOptions.searchPatterns = {L"*.*"};
    copy::EngineParams basicParams;
    basicParams.sourceRoot = basicSrc;
    basicParams.targetRoot = basicDst;

    Recorder basic;
    const copy::CopyCallbacks basicCallbacks = BuildCallbacks(basic);
    const copy::EngineStats basicStats =
        copy::RunCopyEngine(basicParams, basicOptions, basicCallbacks);

    CHECK_INT(basicStats.total, 3);
    CHECK_INT(basicStats.success, 3);
    CHECK_INT(basicStats.failure, 0);
    CHECK_INT(basicStats.filesDecided, 3);
    CHECK_INT(basicStats.sourceFiles, 3);
    CHECK(!basicStats.cancelled);
    CHECK_INT(basic.files.size(), 3);
    CHECK_INT(CountKind(basic.files, copy::DecisionKind::Copy), 3);
    CHECK_INT(CountKind(basic.files, copy::DecisionKind::Skip), 0);
    CHECK_INT(basic.logCount, 3);
    CHECK(HasLogPrefix(basic.logMessages, L"成功复制："));

    volume::FileStat sourceA{};
    volume::FileStat targetA{};
    CHECK(volume::StatFile(path::Combine(basicSrc, L"a.txt"), sourceA));
    CHECK(volume::StatFile(path::Combine(basicDst, L"a.txt"), targetA));
    CHECK(sourceA.exists);
    CHECK(targetA.exists);
    CHECK_INT(targetA.size, 3);
    CHECK(sourceA.lastWriteFt != 0);
    CHECK_INT(targetA.lastWriteFt, sourceA.lastWriteFt); // D8：写回源 mtime

    volume::FileStat targetB{};
    volume::FileStat targetC{};
    CHECK(volume::StatFile(path::Combine(basicDst, L"b.log"), targetB));
    CHECK(volume::StatFile(path::Combine(basicDst, L"sub\\c.txt"), targetC));
    CHECK_INT(targetB.size, 4);
    CHECK_INT(targetC.size, 5);
    CHECK(path::DirectoryExists(path::Combine(basicDst, L"sub")));
    CHECK(!path::DirectoryExists(path::Combine(basicDst, L"empty"))); // D7：空目录不建
    CHECK_INT(basic.dirPaths.size(), 0); // 正常进入的目录没有 dir 行（§17.67）

    CHECK_INT(basic.lastTotal, 3);
    CHECK_INT(basic.lastSuccess, 3);
    CHECK_INT(basic.lastFailure, 0);

    const copy::FileReport* basicA = FindReport(basic.files, L"a.txt");
    CHECK(basicA != nullptr);
    if (basicA != nullptr) {
        CHECK(basicA->kind == copy::DecisionKind::Copy);
        CHECK(basicA->dstExists);
        CHECK_INT(basicA->dstBytes, 3);
        CHECK_INT(basicA->dstFt, sourceA.lastWriteFt);
        CHECK_INT(basicA->bytes, 3);
        CHECK_INT(basicA->attempts, 1);
    }

    // ---- 2) 文件名关键词过滤：只有 a.txt 是 copy，其余 name-filter ----
    const std::wstring filterSrc = path::Combine(engineRoot, L"filter_src");
    const std::wstring filterDst = path::Combine(engineRoot, L"filter_dst");
    CHECK(settings::EnsureDirectory(filterSrc));
    CHECK(settings::EnsureDirectory(path::Combine(filterSrc, L"sub")));
    CHECK(WriteBytes(path::Combine(filterSrc, L"a.txt"), "abc"));
    CHECK(WriteBytes(path::Combine(filterSrc, L"b.log"), "defg"));
    CHECK(WriteBytes(path::Combine(filterSrc, L"sub\\c.txt"), "hello"));

    copy::CopyOptions filterOptions;
    filterOptions.searchPatterns = {L"*.*"};
    filterOptions.filterByFileName = true;
    filterOptions.fileNameKeywords = {L"a"};
    copy::EngineParams filterParams;
    filterParams.sourceRoot = filterSrc;
    filterParams.targetRoot = filterDst;

    Recorder filter;
    const copy::CopyCallbacks filterCallbacks = BuildCallbacks(filter);
    const copy::EngineStats filterStats =
        copy::RunCopyEngine(filterParams, filterOptions, filterCallbacks);
    CHECK_INT(filterStats.total, 1);
    CHECK_INT(filterStats.success, 1);
    CHECK_INT(filterStats.failure, 0);
    CHECK_INT(filterStats.filesDecided, 3);
    CHECK_INT(CountKind(filter.files, copy::DecisionKind::Skip), 2);
    const copy::FileReport* filterB = FindReport(filter.files, L"b.log");
    const copy::FileReport* filterC = FindReport(filter.files, L"sub/c.txt");
    CHECK(filterB != nullptr);
    CHECK(filterC != nullptr);
    if (filterB != nullptr) {
        CHECK_TEXT(filterB->reason, L"name-filter");
        CHECK(!filterB->dstExists);
        CHECK_INT(filterB->bytes, 4);
    }
    if (filterC != nullptr) {
        CHECK_TEXT(filterC->reason, L"name-filter");
    }
    CHECK(!path::FileExists(path::Combine(filterDst, L"b.log")));

    // ---- 3) 大小限制：唯一「跳过也计 failure」的例外（§17.2）----
    const std::wstring sizeSrc = path::Combine(engineRoot, L"size_src");
    const std::wstring sizeDst = path::Combine(engineRoot, L"size_dst");
    CHECK(settings::EnsureDirectory(sizeSrc));
    CHECK(WriteBytes(path::Combine(sizeSrc, L"big.bin"), "12345"));  // 5 字节
    CHECK(WriteBytes(path::Combine(sizeSrc, L"small.txt"), "1234")); // 4 字节

    copy::CopyOptions sizeOptions;
    sizeOptions.searchPatterns = {L"*.*"};
    sizeOptions.enableSizeLimit = true;
    sizeOptions.maxSizeBytes = 4; // 严格大于：4 字节通过、5 字节跳过
    copy::EngineParams sizeParams;
    sizeParams.sourceRoot = sizeSrc;
    sizeParams.targetRoot = sizeDst;

    Recorder size;
    const copy::CopyCallbacks sizeCallbacks = BuildCallbacks(size);
    const copy::EngineStats sizeStats =
        copy::RunCopyEngine(sizeParams, sizeOptions, sizeCallbacks);
    CHECK_INT(sizeStats.total, 2);
    CHECK_INT(sizeStats.success, 1);
    CHECK_INT(sizeStats.failure, 1);
    const copy::FileReport* sizeBig = FindReport(size.files, L"big.bin");
    CHECK(sizeBig != nullptr);
    if (sizeBig != nullptr) {
        CHECK(sizeBig->kind == copy::DecisionKind::Skip);
        CHECK_TEXT(sizeBig->reason, L"size-limit");
        CHECK_INT(sizeBig->bytes, 5);
        CHECK(!sizeBig->dstExists);
    }
    CHECK_INT(size.lastFailure, 1); // 引擎 failure 包含超大文件
    CHECK(!path::FileExists(path::Combine(sizeDst, L"big.bin")));

    // ---- 4) dryRun：不落盘，但决策仍是 copy；dst* 读运行前状态（§17.41）----
    const std::wstring drySrc = path::Combine(engineRoot, L"dry_src");
    const std::wstring dryDst = path::Combine(engineRoot, L"dry_dst");
    CHECK(settings::EnsureDirectory(drySrc));
    CHECK(WriteBytes(path::Combine(drySrc, L"a.txt"), "abc"));

    copy::CopyOptions dryOptions;
    dryOptions.searchPatterns = {L"*.*"};
    copy::EngineParams dryParams;
    dryParams.sourceRoot = drySrc;
    dryParams.targetRoot = dryDst;
    dryParams.dryRun = true;

    Recorder dry;
    const copy::CopyCallbacks dryCallbacks = BuildCallbacks(dry);
    const copy::EngineStats dryStats =
        copy::RunCopyEngine(dryParams, dryOptions, dryCallbacks);
    CHECK_INT(dryStats.total, 1);
    CHECK_INT(dryStats.success, 1);
    CHECK_INT(dryStats.filesDecided, 1);
    CHECK_INT(CountKind(dry.files, copy::DecisionKind::Copy), 1);
    const copy::FileReport* dryA = FindReport(dry.files, L"a.txt");
    CHECK(dryA != nullptr);
    if (dryA != nullptr) {
        CHECK(!dryA->dstExists);
        CHECK_INT(dryA->dstBytes, 0);
        CHECK_INT(dryA->dstFt, 0);
    }
    CHECK(!path::DirectoryExists(dryDst)); // 连目标根都不建

    // ---- 5) 目标已存在且内容相同：**content-identical**（在冲突策略之前，§17.36）----
    // 注意：这里不能断言 duplicate-skip —— 内容去重先于 duplicateAction，
    // 上一步刚把这 3 个字节按源复制过去（D8 还写回了 mtime），所以必然是内容相同。
    Recorder duplicate;
    const copy::CopyCallbacks duplicateCallbacks = BuildCallbacks(duplicate);
    const copy::EngineStats duplicateStats =
        copy::RunCopyEngine(basicParams, basicOptions, duplicateCallbacks);
    CHECK_INT(duplicateStats.total, 0);
    CHECK_INT(duplicateStats.success, 0);
    CHECK_INT(duplicateStats.failure, 0);
    CHECK_INT(duplicateStats.filesDecided, 3);
    CHECK_INT(CountKind(duplicate.files, copy::DecisionKind::Skip), 3);
    CHECK_INT(duplicate.countsNotifications, 0); // 普通 Skip 不触发 onCounts（§17.31）
    const copy::FileReport* duplicateA = FindReport(duplicate.files, L"a.txt");
    CHECK(duplicateA != nullptr);
    if (duplicateA != nullptr) {
        CHECK_TEXT(duplicateA->reason, L"content-identical");
        CHECK(duplicateA->dstExists);
        CHECK_INT(duplicateA->dstBytes, 3);
        CHECK_INT(duplicateA->dstFt, sourceA.lastWriteFt);
    }

    // ---- 5b) 目标存在但内容不同：才轮到 duplicate-skip（§17.46）----
    CHECK(WriteBytes(path::Combine(basicDst, L"a.txt"), "XYZ")); // 3 字节但内容不同
    Recorder different;
    const copy::CopyCallbacks differentCallbacks = BuildCallbacks(different);
    const copy::EngineStats differentStats =
        copy::RunCopyEngine(basicParams, basicOptions, differentCallbacks);
    CHECK_INT(differentStats.total, 0);
    const copy::FileReport* differentA = FindReport(different.files, L"a.txt");
    CHECK(differentA != nullptr);
    if (differentA != nullptr) {
        CHECK_TEXT(differentA->reason, L"duplicate-skip");
        CHECK_INT(differentA->dstBytes, 3);
    }

    // ---- 6) D37：*.doc 经 8.3 短名也匹配 a.docx → 并集去重后只处理一次 ----
    const std::wstring overlapSrc = path::Combine(engineRoot, L"overlap_src");
    const std::wstring overlapDst = path::Combine(engineRoot, L"overlap_dst");
    CHECK(settings::EnsureDirectory(overlapSrc));
    CHECK(WriteBytes(path::Combine(overlapSrc, L"a.docx"), "xy"));

    copy::CopyOptions overlapOptions;
    overlapOptions.searchPatterns = {L"*.doc", L"*.docx"};
    copy::EngineParams overlapParams;
    overlapParams.sourceRoot = overlapSrc;
    overlapParams.targetRoot = overlapDst;

    Recorder overlap;
    const copy::CopyCallbacks overlapCallbacks = BuildCallbacks(overlap);
    const copy::EngineStats overlapStats =
        copy::RunCopyEngine(overlapParams, overlapOptions, overlapCallbacks);
    CHECK_INT(overlapStats.filesDecided, 1);
    CHECK_INT(overlap.files.size(), 1);
    CHECK_INT(overlapStats.total, 1);
    CHECK(path::FileExists(path::Combine(overlapDst, L"a.docx")));
    CHECK_INT(FileSize(path::Combine(overlapDst, L"a.docx")), 2);

    // ---- 7) 目录剪枝：system-dir / attr-dir / folder-filter 各一条 dir 事件 ----
    const std::wstring pruneSrc = path::Combine(engineRoot, L"prune_src");
    const std::wstring pruneDst = path::Combine(engineRoot, L"prune_dst");
    const std::wstring hiddenDir = path::Combine(pruneSrc, L"hidden_dir");
    CHECK(settings::EnsureDirectory(pruneSrc));
    CHECK(settings::EnsureDirectory(path::Combine(pruneSrc, L"keep")));
    CHECK(settings::EnsureDirectory(path::Combine(pruneSrc, L"skipme")));
    CHECK(settings::EnsureDirectory(path::Combine(pruneSrc, L"System Volume Information")));
    CHECK(settings::EnsureDirectory(hiddenDir));
    CHECK(WriteBytes(path::Combine(pruneSrc, L"root.txt"), "r"));
    CHECK(WriteBytes(path::Combine(pruneSrc, L"keep\\a.txt"), "abc"));
    CHECK(WriteBytes(path::Combine(pruneSrc, L"skipme\\b.txt"), "b"));
    CHECK(WriteBytes(path::Combine(pruneSrc, L"System Volume Information\\x.txt"), "x"));
    CHECK(WriteBytes(path::Combine(hiddenDir, L"h.txt"), "h"));
    CHECK(SetFileAttributesW(path::ToExtended(hiddenDir).c_str(), FILE_ATTRIBUTE_HIDDEN) != FALSE);

    copy::CopyOptions pruneOptions;
    pruneOptions.searchPatterns = {L"*.*"};
    pruneOptions.filterByFolderName = true;
    pruneOptions.folderNameKeywords = {L"keep"};
    copy::EngineParams pruneParams;
    pruneParams.sourceRoot = pruneSrc;
    pruneParams.targetRoot = pruneDst;

    Recorder prune;
    const copy::CopyCallbacks pruneCallbacks = BuildCallbacks(prune);
    const copy::EngineStats pruneStats =
        copy::RunCopyEngine(pruneParams, pruneOptions, pruneCallbacks);
    CHECK_INT(pruneStats.total, 2); // root.txt + keep/a.txt
    CHECK_INT(pruneStats.success, 2);
    CHECK_INT(pruneStats.filesDecided, 2);
    CHECK_INT(prune.dirPaths.size(), 3);
    CHECK(HasReason(prune.dirReasons, L"system-dir"));
    CHECK(HasReason(prune.dirReasons, L"attr-dir"));
    CHECK(HasReason(prune.dirReasons, L"folder-filter"));
    CHECK(path::FileExists(path::Combine(pruneDst, L"root.txt")));
    CHECK(path::FileExists(path::Combine(pruneDst, L"keep\\a.txt")));
    CHECK(!path::DirectoryExists(path::Combine(pruneDst, L"skipme")));
    CHECK(!path::DirectoryExists(path::Combine(pruneDst, L"System Volume Information")));
    CHECK(!path::DirectoryExists(path::Combine(pruneDst, L"hidden_dir")));
    SetFileAttributesW(path::ToExtended(hiddenDir).c_str(), FILE_ATTRIBUTE_NORMAL); // 收尾还原

    // ---- 8) 深度 guard：只阻断递归，且 depth-limit 不产生 dir 行（§17.24）----
    const std::wstring depthDst = path::Combine(engineRoot, L"depth_dst");
    copy::CopyOptions depthOptions;
    depthOptions.searchPatterns = {L"*.*"};
    depthOptions.limitDirectoryDepth = true;
    depthOptions.maxDirectoryDepth = 0;
    copy::EngineParams depthParams;
    depthParams.sourceRoot = pruneSrc;
    depthParams.targetRoot = depthDst;

    Recorder depth;
    const copy::CopyCallbacks depthCallbacks = BuildCallbacks(depth);
    const copy::EngineStats depthStats =
        copy::RunCopyEngine(depthParams, depthOptions, depthCallbacks);
    CHECK_INT(depthStats.total, 1); // 只复制根目录的 root.txt
    CHECK_INT(depthStats.filesDecided, 1);
    CHECK_INT(depth.dirPaths.size(), 0); // depth-limit 只写日志，不产生 dir 事件
    CHECK(path::FileExists(path::Combine(depthDst, L"root.txt")));
    CHECK(!path::DirectoryExists(path::Combine(depthDst, L"keep")));
    CHECK(HasLogPrefix(depth.logMessages, L"达到目录深度限制(0)"));

    // ---- 9) 限速窗口表（§17.49 / D36：同一盘只记第一次；严格比较）----
    copy::ResetDriveInsertions();
    CHECK(!copy::HasDriveInsertion(L"1A2B3C4D"));
    copy::RecordDriveInsertion(L"1A2B3C4D");
    CHECK(copy::HasDriveInsertion(L"1A2B3C4D"));
    copy::RecordDriveInsertion(L"1A2B3C4D"); // 重复记录不改变已有窗口
    CHECK(copy::HasDriveInsertion(L"1A2B3C4D"));
    copy::RecordDriveInsertion(L"DEADBEEF");
    CHECK(copy::HasDriveInsertion(L"DEADBEEF"));
    CHECK(!copy::HasDriveInsertion(L"1a2b3c4d")); // C# Dictionary 默认区分大小写
    copy::ForgetDriveInsertion(L"1A2B3C4D");
    CHECK(!copy::HasDriveInsertion(L"1A2B3C4D"));
    CHECK(copy::HasDriveInsertion(L"DEADBEEF"));
    copy::ResetDriveInsertions();
    CHECK(!copy::HasDriveInsertion(L"DEADBEEF"));

    // ---- 10) relativeTargetDir：落点是 targetRoot\relativeTargetDir\relativeDir\name ----
    const std::wstring relSrc = path::Combine(engineRoot, L"rel_src");
    const std::wstring relDst = path::Combine(engineRoot, L"rel_dst");
    CHECK(settings::EnsureDirectory(relSrc));
    CHECK(settings::EnsureDirectory(path::Combine(relSrc, L"sub")));
    CHECK(WriteBytes(path::Combine(relSrc, L"sub\\c.txt"), "hello"));

    copy::CopyOptions relOptions;
    relOptions.searchPatterns = {L"*.*"};
    copy::EngineParams relParams;
    relParams.sourceRoot = relSrc;
    relParams.targetRoot = relDst;
    relParams.relativeTargetDir = L"VOL_1A2B3C4D/"; // 尾部分隔符要被归一化掉
    Recorder rel;
    const copy::CopyCallbacks relCallbacks = BuildCallbacks(rel);
    const copy::EngineStats relStats = copy::RunCopyEngine(relParams, relOptions, relCallbacks);
    CHECK_INT(relStats.total, 1);
    CHECK(path::FileExists(path::Combine(relDst, L"VOL_1A2B3C4D\\sub\\c.txt")));
    CHECK_INT(FileSize(path::Combine(relDst, L"VOL_1A2B3C4D\\sub\\c.txt")), 5);
    const copy::FileReport* relC = FindReport(rel.files, L"sub/c.txt");
    CHECK(relC != nullptr); // 输出路径仍相对源根（§13 通则 2）
    if (relC != nullptr) {
        CHECK(relC->dstExists);
        CHECK_INT(relC->dstBytes, 5);
    }

    // ---- 11) 反向复制（M2-E）：标记文件自身被跳过，其余照常复制 ----
    //   reverse=true → 跳过 `.reverse_copied`（上一次反向留下的标记）
    const std::wstring revSrc = path::Combine(engineRoot, L"rev_src");
    const std::wstring revDst = path::Combine(engineRoot, L"rev_dst");
    CHECK(settings::EnsureDirectory(revSrc));
    CHECK(WriteBytes(path::Combine(revSrc, L"a.txt"), "abc"));
    CHECK(WriteBytes(path::Combine(revSrc, L".reverse_copied"), "done"));

    copy::CopyOptions revOptions;
    revOptions.searchPatterns = {L"*.*"};
    revOptions.compareContent = false; // 目标为空，去重与否都不影响
    copy::EngineParams revParams;
    revParams.sourceRoot = revSrc;
    revParams.targetRoot = revDst;
    revParams.reverseCopy = true;
    Recorder rev;
    const copy::CopyCallbacks revCallbacks = BuildCallbacks(rev);
    const copy::EngineStats revStats = copy::RunCopyEngine(revParams, revOptions, revCallbacks);
    CHECK_INT(revStats.total, 1); // 只有 a.txt 进结论；标记文件是普通 skip
    const copy::FileReport* revMarker = FindReport(rev.files, L".reverse_copied");
    CHECK(revMarker != nullptr);
    if (revMarker != nullptr) {
        CHECK(revMarker->kind == copy::DecisionKind::Skip);
        CHECK_TEXT(revMarker->reason, L"marker-file");
    }
    CHECK(path::FileExists(path::Combine(revDst, L"a.txt")));
    CHECK(!path::FileExists(path::Combine(revDst, L".reverse_copied")));

    //   forward=true → 跳过旧版兼容标记 `copy.stop`
    const std::wstring fwdSrc = path::Combine(engineRoot, L"fwd_src");
    const std::wstring fwdDst = path::Combine(engineRoot, L"fwd_dst");
    CHECK(settings::EnsureDirectory(fwdSrc));
    CHECK(WriteBytes(path::Combine(fwdSrc, L"b.txt"), "xyz"));
    CHECK(WriteBytes(path::Combine(fwdSrc, L"copy.stop"), "stop"));

    copy::CopyOptions fwdOptions;
    fwdOptions.searchPatterns = {L"*.*"};
    copy::EngineParams fwdParams;
    fwdParams.sourceRoot = fwdSrc;
    fwdParams.targetRoot = fwdDst;
    Recorder fwd;
    const copy::CopyCallbacks fwdCallbacks = BuildCallbacks(fwd);
    const copy::EngineStats fwdStats = copy::RunCopyEngine(fwdParams, fwdOptions, fwdCallbacks);
    CHECK_INT(fwdStats.total, 1);
    const copy::FileReport* fwdMarker = FindReport(fwd.files, L"copy.stop");
    CHECK(fwdMarker != nullptr);
    if (fwdMarker != nullptr) {
        CHECK_TEXT(fwdMarker->reason, L"marker-file");
    }
    CHECK(path::FileExists(path::Combine(fwdDst, L"b.txt")));
    CHECK(!path::FileExists(path::Combine(fwdDst, L"copy.stop")));
}


// M3：GUI 与 headless 共用同一套 AppSettings → CopyOptions 映射，这里把映射的
// 几个"容易分叉"的点钉死（分组顺序、去重、深度回退、限速映射）。
void TestSettingsBridge() {
    Section("settings_bridge: AppSettings → CopyOptions（GUI 与 headless 同源）");

    settings::AppSettings appSettings;
    settings::SetDefaults(appSettings);
    copy::CopyOptions options;
    app::ApplyAppSettings(appSettings, options);

    // 分组顺序：PPT 先于 Word（FileCategories 的顺序，不是界面顺序）
    CHECK(!options.searchPatterns.empty());
    CHECK_TEXT(options.searchPatterns.front(), L"*.ppt");

    // 未勾选"限制目录深度" → int.MaxValue（不是控件里的 3）
    CHECK_INT(options.maxDirectoryDepth, (std::numeric_limits<int>::max)());
    appSettings.limitDirectoryDepth = true;
    appSettings.maxDirectoryDepth = 2;
    app::ApplyAppSettings(appSettings, options);
    CHECK_INT(options.maxDirectoryDepth, 2);
    appSettings.limitDirectoryDepth = false;

    // "所有文件"短路：只留 *.*，忽略其它勾选
    appSettings.copyAllFiles = true;
    std::vector<std::wstring> all = app::BuildSearchPatterns(appSettings);
    CHECK_INT(static_cast<int>(all.size()), 1);
    CHECK_TEXT(all.front(), L"*.*");
    appSettings.copyAllFiles = false;

    // 自定义扩展：逗号切分 → Trim → TrimStart('.') → 数值去重仍是**区分大小写**
    appSettings.copyPpt = appSettings.copyWord = appSettings.copyExcel = false;
    appSettings.copyPdf = appSettings.copyImage = appSettings.copyVideo = false;
    appSettings.copyAudio = appSettings.copyCompressed = false;
    appSettings.useCustomExtensions = true;
    appSettings.customExtensions = L" .abc , def ,.ABC ";
    std::vector<std::wstring> custom = app::BuildSearchPatterns(appSettings);
    CHECK_INT(static_cast<int>(custom.size()), 3);
    CHECK_TEXT(custom[0], L"*.abc");
    CHECK_TEXT(custom[1], L"*.def");
    CHECK_TEXT(custom[2], L"*.ABC");

    // 限速下拉 0..3 → 1/2/5/10 MB/s；越界回落 2 MB/s（C# 的映射）
    CHECK_INT(app::SpeedLimitBytesPerSecond(0), 1 * 1024 * 1024);
    CHECK_INT(app::SpeedLimitBytesPerSecond(2), 5 * 1024 * 1024);
    CHECK_INT(app::SpeedLimitBytesPerSecond(9), 2 * 1024 * 1024);
    CHECK_INT(app::MegabytesToBytes(2), 2 * 1024 * 1024);

    // 白名单 / 关键词都走 ParseKeywords（忽略大小写去重）
    appSettings.enableWhitelist = true;
    appSettings.whitelistDriveIds = L"1A2B3C4D, 1a2b3c4d";
    app::ApplyAppSettings(appSettings, options);
    CHECK_INT(static_cast<int>(options.whitelistedDriveIds.size()), 1);
}

// M3：GUI 的「取消复制」走 params.userCancel，与 --cancel-after 共用检查点。
// 取消必须落在**复制进行中**（onProgress 里置位）才会产生 D38 的 Cancelled 决策；
// 落在一个文件结束、下一个还没开始的间隙时，只置 stats.cancelled（真实且合理）。
void TestEngineUserCancel(const std::wstring& root) {
    Section("copy_engine: 外部取消（M3 的取消复制按钮）");

    const std::wstring source = path::Combine(root, L"m3cancel_src");
    const std::wstring target = path::Combine(root, L"m3cancel_dst");
    RemoveTree(source);
    RemoveTree(target);
    CHECK(settings::EnsureDirectory(source));
    CHECK(settings::EnsureDirectory(target));

    std::string payload(2 * 1024 * 1024, 'x');   // 2MB：够大到"复制到一半"被打断
    CHECK(WriteBytes(path::Combine(source, L"a.bin"), payload));
    CHECK(WriteBytes(path::Combine(source, L"b.bin"), payload));

    std::atomic<bool> cancelFlag{ false };
    bool sawCancelled = false;
    bool sawCopy = false;
    copy::CopyCallbacks callbacks;
    callbacks.onProgress = [&](const std::wstring&, long long bytes, long long) {
        if (bytes > 0) {
            cancelFlag.store(true);   // 第一次进度回调就"用户点了取消"
        }
    };
    callbacks.onFileHandled = [&](const copy::FileReport& report) {
        if (report.kind == copy::DecisionKind::Copy) {
            sawCopy = true;
        }
        if (report.kind == copy::DecisionKind::Cancelled) {
            sawCancelled = true;
        }
    };

    copy::EngineParams params;
    params.sourceRoot = source;
    params.targetRoot = target;
    params.userCancel = &cancelFlag;

    copy::CopyOptions options;
    options.compareContent = false;
    const copy::EngineStats stats = copy::RunCopyEngine(params, options, callbacks);

    CHECK(stats.cancelled);              // 结论是「被取消」而不是「失败」
    CHECK(sawCancelled);                 // 被中断的那个文件 action=cancel（D38）
    CHECK(!sawCopy);                     // 第一个文件就被打断，不该有"复制成功"
    CHECK_INT(stats.success, 0);
    CHECK(stats.failure >= 1);           // 计数与 C# 对齐：取消计入 failure
    CHECK(stats.total == stats.success + stats.failure);
    // CopyFileExW 收到 PROGRESS_CANCEL 后会**自己删掉**目标半成品；只有限速路径
    // （手写 ReadFile/WriteFile）才会留下半成品（§17.4 说的是那种）。所以这里只断言
    // "没有留下一个完整文件"，两种落盘方式都成立。
    const std::wstring partial = path::Combine(target, L"a.bin");
    if (path::FileExists(partial)) {
        volume::FileStat stat;
        CHECK(volume::StatFile(partial, stat));
        CHECK(stat.size < static_cast<long long>(payload.size()));
        std::printf("    [probe] 取消后留下了半成品：%lld / %d 字节\n", stat.size,
                    static_cast<int>(payload.size()));
    } else {
        std::printf("    [probe] 取消后目标无残留（CopyFileExW 自行删除半成品）\n");
    }

    cancelFlag.store(false);
    RemoveTree(source);
    RemoveTree(target);
}


// M3：全局热键的判定是纯状态机，可以脱离键盘钩子单测（C# KeyboardHook 的 1:1）
void TestHotkeySequence() {
    Section("hotkeys: U→S→B 唤回窗口 / 3 秒内 5×ESC 退出");

    app::HotkeySequence sequence;

    // U→S→B 依次按下（不要求同时）
    CHECK(sequence.Feed(0x55, 0) == app::HotkeyCommand::None);
    CHECK(sequence.Feed(0x53, 50) == app::HotkeyCommand::None);
    CHECK(sequence.Feed(0x42, 100) == app::HotkeyCommand::ShowWindow);

    // 中间夹别的键不打断（C# 只把 U/S/B 入队）
    sequence.Reset();
    sequence.Feed(0x55, 0);
    sequence.Feed(0x41, 10);   // A
    sequence.Feed(0x53, 20);
    CHECK(sequence.Feed(0x42, 30) == app::HotkeyCommand::ShowWindow);

    // 顺序不对不触发
    sequence.Reset();
    sequence.Feed(0x55, 0);
    sequence.Feed(0x42, 10);
    CHECK(sequence.Feed(0x53, 20) == app::HotkeyCommand::None);

    // 3 秒内连按 5 次 ESC → 退出
    sequence.Reset();
    CHECK(sequence.Feed(0x1B, 0) == app::HotkeyCommand::None);
    CHECK(sequence.Feed(0x1B, 400) == app::HotkeyCommand::None);
    CHECK(sequence.Feed(0x1B, 800) == app::HotkeyCommand::None);
    CHECK(sequence.Feed(0x1B, 1200) == app::HotkeyCommand::None);
    CHECK(sequence.Feed(0x1B, 1600) == app::HotkeyCommand::Exit);

    // 超过 3 秒不触发（0/900/1800/2700/3600ms）
    sequence.Reset();
    for (unsigned long long at = 0; at <= 2700; at += 900) {
        CHECK(sequence.Feed(0x1B, at) == app::HotkeyCommand::None);
    }
    CHECK(sequence.Feed(0x1B, 3600) == app::HotkeyCommand::None);

    // 中途按了别的键 → ESC 计数清零
    sequence.Reset();
    sequence.Feed(0x1B, 0);
    sequence.Feed(0x1B, 100);
    sequence.Feed(0x1B, 200);
    sequence.Feed(0x41, 300);
    CHECK(sequence.Feed(0x1B, 400) == app::HotkeyCommand::None);
    CHECK(sequence.Feed(0x1B, 500) == app::HotkeyCommand::None);

    // 触发后清零：第 6 次不会立刻再退出
    sequence.Reset();
    for (unsigned long long at = 0; at <= 1600; at += 400) {
        sequence.Feed(0x1B, at);
    }
    CHECK(sequence.Feed(0x1B, 2000) == app::HotkeyCommand::None);
}

int wmain(int argc, wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8);

    if (argc >= 3 && std::wstring(argv[1]) == L"--import-xml") {
        return RunImportProbe(argv[2]);
    }

    const std::wstring root = TempRoot();
    settings::EnsureDirectory(root);

    std::printf("M1 测试根目录：%s\n", util::ToUtf8(root).c_str());

    TestPathUtil(root);
    TestJson();
    TestSettingsDefaults();
    TestDpapi();
    TestSettingsPersistence(root);
    TestSettingsXmlImport(root);
    TestLocalOnly();
    TestPathResolution();
    TestXmlLite();
    TestFileFilter(root);
    TestNameUtil(root);
    TestCounters();
    TestCopyEngine(root);
    TestSettingsBridge();
    TestEngineUserCancel(root);
    TestHotkeySequence();
    TestUsbWatcher();
    TestLog(root);

    RemoveTree(root);

    std::printf("\n========================================\n");
    // 统计行用 ASCII，避免控制台/重定向编码差异影响日志判读
    std::printf("checks=%d failures=%d skipped=%d\n", g_checks, g_failures, g_skips);
    std::printf(g_failures == 0 ? "RESULT: PASS (M1)\n" : "RESULT: FAIL (see [FAIL] above)\n");
    return g_failures == 0 ? 0 : 1;
}
