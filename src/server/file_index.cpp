// ============================================================================
//  file_index.cpp —— 服务端 SQLite 文件索引实现（winsqlite3，系统自带）
// ============================================================================

#include "file_index.h"

#include <windows.h>
#include <winsqlite/winsqlite3.h>

#include <algorithm>
#include <atomic>
#include <cwctype>
#include <mutex>
#include <utility>

#include "path_util.h"
#include "volume.h"

#pragma comment(lib, "winsqlite3.lib")

namespace usbcopy::server {

namespace {

struct Stmt {
    sqlite3_stmt* stmt = nullptr;
    ~Stmt() {
        if (stmt != nullptr) sqlite3_finalize(stmt);
    }
    Stmt() = default;
    Stmt(const Stmt&) = delete;
    Stmt& operator=(const Stmt&) = delete;

    bool Prepare(sqlite3* db, const char* sql) {
        return sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) == SQLITE_OK;
    }
};

bool ExecSql(sqlite3* db, const char* sql) {
    char* message = nullptr;
    const int rc = sqlite3_exec(db, sql, nullptr, nullptr, &message);
    if (message != nullptr) sqlite3_free(message);
    return rc == SQLITE_OK;
}

void BindText(sqlite3_stmt* stmt, int index, const std::wstring& text) {
    // 第 4 个参数是字节数；SQLITE_TRANSIENT 让 SQLite 自己拷贝一份
    sqlite3_bind_text16(stmt, index, text.c_str(),
                        static_cast<int>(text.size() * sizeof(wchar_t)), SQLITE_TRANSIENT);
}

std::wstring ColumnText(sqlite3_stmt* stmt, int column) {
    const void* raw = sqlite3_column_text16(stmt, column);
    if (raw == nullptr) return {};
    const int bytes = sqlite3_column_bytes16(stmt, column);
    return std::wstring(static_cast<const wchar_t*>(raw),
                        static_cast<size_t>(bytes) / sizeof(wchar_t));
}

std::wstring FormatIso(unsigned short year, unsigned short month, unsigned short day,
                       unsigned short hour, unsigned short minute, unsigned short second,
                       unsigned long long fraction100ns) {
    wchar_t buf[64]{};
    swprintf_s(buf, L"%04u-%02u-%02uT%02u:%02u:%02u.%07lluZ", year, month, day, hour, minute,
               second, fraction100ns);
    return buf;
}

// 相对路径归一化：'\' → '/'，去前导 '/'（与库里的 path 形态一致）
std::wstring NormalizeRelative(std::wstring rel) {
    for (auto& ch : rel) {
        if (ch == L'\\') ch = L'/';
    }
    while (!rel.empty() && rel.front() == L'/') rel.erase(rel.begin());
    return rel;
}

std::wstring LowerCopy(std::wstring text) {
    for (auto& ch : text) ch = static_cast<wchar_t>(towlower(ch));
    return text;
}

// 一个日期/时间字符串 → 可与库里 last_write 做字符串比较的 ISO 键。
//   endOfRange=true 时取「日期 + 1 天的 0 点」（C# 的 endDate.AddDays(1) 语义）。
bool MakeDateKey(const std::wstring& input, bool endOfRange, std::wstring& out) {
    if (input.empty()) return false;
    unsigned year = 0, month = 0, day = 0;
    if (swscanf_s(input.c_str(), L"%u-%u-%u", &year, &month, &day) != 3) return false;
    if (year < 1601 || year > 9999 || month < 1 || month > 12 || day < 1 || day > 31) return false;

    unsigned hour = 0, minute = 0, second = 0;
    bool hasTime = false;
    if (!endOfRange) {
        const size_t tpos = input.find(L'T');
        if (tpos != std::wstring::npos) {
            if (swscanf_s(input.c_str() + tpos + 1, L"%u:%u:%u", &hour, &minute, &second) == 3) {
                if (hour > 23 || minute > 59 || second > 59) return false;
                hasTime = true;
            }
        }
    }
    if (hasTime) {
        out = FormatIso(static_cast<unsigned short>(year), static_cast<unsigned short>(month),
                        static_cast<unsigned short>(day), static_cast<unsigned short>(hour),
                        static_cast<unsigned short>(minute), static_cast<unsigned short>(second), 0);
        return true;
    }
    // 日期边界：用 FILETIME 做「+1 天」，让 2 月/闰年/月末自动进位
    SYSTEMTIME st{};
    st.wYear = static_cast<WORD>(year);
    st.wMonth = static_cast<WORD>(month);
    st.wDay = static_cast<WORD>(day);
    FILETIME ft{};
    if (!SystemTimeToFileTime(&st, &ft)) return false;
    ULARGE_INTEGER ticks{};
    ticks.LowPart = ft.dwLowDateTime;
    ticks.HighPart = ft.dwHighDateTime;
    if (endOfRange) ticks.QuadPart += 864000000000ULL;   // 1 天 = 86400s × 10^7
    ft.dwLowDateTime = ticks.LowPart;
    ft.dwHighDateTime = ticks.HighPart;
    out = FileIndex::FormatFileTimeUtc(ft);
    return true;
}

} // namespace

struct FileIndex::Impl {
    sqlite3* db = nullptr;
    std::atomic<bool> ready{false};
    mutable std::mutex mutex;
};

FileIndex::FileIndex() : impl_(new Impl()) {}

FileIndex::~FileIndex() {
    Close();
    delete impl_;
}

bool FileIndex::Open(const std::wstring& dbPath) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (impl_->db != nullptr) return true;
    sqlite3* db = nullptr;
    if (sqlite3_open16(dbPath.c_str(), &db) != SQLITE_OK) {
        if (db != nullptr) sqlite3_close(db);
        return false;
    }
    sqlite3_busy_timeout(db, 3000);
    const char* schema =
        "CREATE TABLE IF NOT EXISTS files ("
        "    path       TEXT PRIMARY KEY,"
        "    name       TEXT NOT NULL,"
        "    size       INTEGER NOT NULL,"
        "    last_write TEXT NOT NULL,"
        "    is_dir     INTEGER NOT NULL"
        ");"
        "CREATE INDEX IF NOT EXISTS idx_files_name ON files(name);"
        "CREATE INDEX IF NOT EXISTS idx_files_last_write ON files(last_write);";
    if (!ExecSql(db, schema)) {
        sqlite3_close(db);
        return false;
    }
    impl_->db = db;
    return true;
}

void FileIndex::Close() {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (impl_->db != nullptr) {
        sqlite3_close(impl_->db);
        impl_->db = nullptr;
    }
    impl_->ready.store(false);
}

bool FileIndex::Ready() const {
    return impl_->ready.load();
}

std::wstring FileIndex::FormatFileTimeUtc(const FILETIME& ft) {
    SYSTEMTIME st{};
    if (!FileTimeToSystemTime(&ft, &st)) return {};
    ULARGE_INTEGER ticks{};
    ticks.LowPart = ft.dwLowDateTime;
    ticks.HighPart = ft.dwHighDateTime;
    const unsigned long long fraction = ticks.QuadPart % 10000000ULL;
    return FormatIso(st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, fraction);
}

bool FileIndex::Rebuild(const std::wstring& rootAbs) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    sqlite3* db = impl_->db;
    if (db == nullptr) return false;

    if (!ExecSql(db, "BEGIN IMMEDIATE")) return false;
    if (!ExecSql(db, "DELETE FROM files")) {
        ExecSql(db, "ROLLBACK");
        return false;
    }

    bool ok = true;
    {
        Stmt insert;
        if (!insert.Prepare(db,
                            "INSERT OR REPLACE INTO files (path, name, size, last_write, is_dir) "
                            "VALUES (?, ?, ?, ?, 0)")) {
            ExecSql(db, "ROLLBACK");
            return false;
        }

        // 待访问目录栈：{ 绝对路径, 相对路径（无前导/尾随 '/'，根为空串） }
        std::vector<std::pair<std::wstring, std::wstring>> pending;
        pending.emplace_back(rootAbs, std::wstring());
        while (!pending.empty() && ok) {
            const auto current = std::move(pending.back());
            pending.pop_back();
            const std::wstring pattern =
                usbcopy::path::ToExtended(usbcopy::path::Combine(current.first, L"*"));
            WIN32_FIND_DATAW data{};
            HANDLE handle = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &data,
                                             FindExSearchNameMatch, nullptr,
                                             FIND_FIRST_EX_LARGE_FETCH);
            if (handle == INVALID_HANDLE_VALUE) continue;
            do {
                const std::wstring name = data.cFileName;
                if (name == L"." || name == L"..") continue;
                if (IsExcludedEntryName(name)) continue;
                const std::wstring full = usbcopy::path::Combine(current.first, name);
                const std::wstring rel =
                    current.second.empty() ? name : (current.second + L"/" + name);
                if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                    if ((data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) continue;
                    pending.emplace_back(full, rel);
                    continue;
                }
                if ((data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) continue;

                const long long size = (static_cast<long long>(data.nFileSizeHigh) << 32) |
                                       static_cast<long long>(data.nFileSizeLow);
                const std::wstring lastWrite = FormatFileTimeUtc(data.ftLastWriteTime);
                BindText(insert.stmt, 1, rel);
                BindText(insert.stmt, 2, name);
                sqlite3_bind_int64(insert.stmt, 3, size);
                BindText(insert.stmt, 4, lastWrite);
                if (sqlite3_step(insert.stmt) != SQLITE_DONE) {
                    ok = false;
                    break;
                }
                sqlite3_reset(insert.stmt);
                sqlite3_clear_bindings(insert.stmt);
            } while (FindNextFileW(handle, &data));
            FindClose(handle);
        }
    }

    if (!ok) {
        ExecSql(db, "ROLLBACK");
        return false;
    }
    if (!ExecSql(db, "COMMIT")) return false;
    impl_->ready.store(true);
    return true;
}

bool FileIndex::Upsert(const std::wstring& relativePath, long long size,
                       const std::wstring& lastWriteIso) {
    const std::wstring rel = NormalizeRelative(relativePath);
    if (rel.empty()) return false;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    sqlite3* db = impl_->db;
    if (db == nullptr) return false;
    Stmt stmt;
    if (!stmt.Prepare(db,
                      "INSERT OR REPLACE INTO files (path, name, size, last_write, is_dir) "
                      "VALUES (?, ?, ?, ?, 0)")) {
        return false;
    }
    const size_t slash = rel.find_last_of(L'/');
    const std::wstring name = (slash == std::wstring::npos) ? rel : rel.substr(slash + 1);
    BindText(stmt.stmt, 1, rel);
    BindText(stmt.stmt, 2, name);
    sqlite3_bind_int64(stmt.stmt, 3, size);
    BindText(stmt.stmt, 4, lastWriteIso);
    return sqlite3_step(stmt.stmt) == SQLITE_DONE;
}

bool FileIndex::UpsertFromDisk(const std::wstring& rootAbs, const std::wstring& relativePath) {
    const std::wstring rel = NormalizeRelative(relativePath);
    if (rel.empty()) return false;
    std::wstring local = rel;
    for (auto& ch : local) {
        if (ch == L'/') ch = L'\\';
    }
    const std::wstring full = usbcopy::path::Combine(rootAbs, local);
    WIN32_FILE_ATTRIBUTE_DATA info{};
    if (!GetFileAttributesExW(usbcopy::path::ToExtended(full).c_str(), GetFileExInfoStandard,
                              &info) ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        Remove(rel);
        return false;
    }
    const long long size = (static_cast<long long>(info.nFileSizeHigh) << 32) |
                           static_cast<long long>(info.nFileSizeLow);
    return Upsert(rel, size, FormatFileTimeUtc(info.ftLastWriteTime));
}

bool FileIndex::Remove(const std::wstring& relativePath) {
    const std::wstring rel = NormalizeRelative(relativePath);
    if (rel.empty()) return false;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    sqlite3* db = impl_->db;
    if (db == nullptr) return false;
    Stmt stmt;
    if (!stmt.Prepare(db, "DELETE FROM files WHERE path = ?")) return false;
    BindText(stmt.stmt, 1, rel);
    return sqlite3_step(stmt.stmt) == SQLITE_DONE;
}

bool FileIndex::Search(const SearchQuery& query, SearchResult& out) const {
    out.total = 0;
    out.items.clear();
    std::lock_guard<std::mutex> lock(impl_->mutex);
    sqlite3* db = impl_->db;
    if (db == nullptr) return false;

    int page = query.page < 1 ? 1 : query.page;
    int pageSize = query.pageSize <= 0 ? 100 : query.pageSize;
    if (pageSize > 1000) pageSize = 1000;

    // 动态拼 WHERE（只用 ASCII SQL；值全部走绑定）
    std::string where = " WHERE 1=1";
    std::vector<std::pair<int, std::wstring>> textParams;   // 占位符序号 → 文本
    std::wstring keyword = query.keyword;
    if (!keyword.empty()) {
        where += " AND name LIKE ?";
        textParams.emplace_back(static_cast<int>(textParams.size()) + 1, L"%" + keyword + L"%");
    }
    std::wstring extension = query.extension;
    while (!extension.empty() && extension.front() == L'.') extension.erase(extension.begin());
    if (!extension.empty()) {
        where += " AND name LIKE ?";
        textParams.emplace_back(static_cast<int>(textParams.size()) + 1, L"%." + extension);
    }
    std::wstring startKey;
    if (MakeDateKey(query.startDate, false, startKey)) {
        where += " AND last_write >= ?";
        textParams.emplace_back(static_cast<int>(textParams.size()) + 1, startKey);
    }
    std::wstring endKey;
    if (MakeDateKey(query.endDate, true, endKey)) {
        where += " AND last_write <= ?";
        textParams.emplace_back(static_cast<int>(textParams.size()) + 1, endKey);
    }

    // 总数
    {
        const std::string countSql = "SELECT COUNT(*) FROM files" + where;
        Stmt stmt;
        if (!stmt.Prepare(db, countSql.c_str())) return false;
        for (const auto& param : textParams) BindText(stmt.stmt, param.first, param.second);
        if (sqlite3_step(stmt.stmt) != SQLITE_ROW) return false;
        out.total = sqlite3_column_int64(stmt.stmt, 0);
    }

    // 分页
    const std::string pageSql =
        "SELECT path, name, size, last_write FROM files" + where +
        " ORDER BY last_write DESC LIMIT ? OFFSET ?";
    Stmt stmt;
    if (!stmt.Prepare(db, pageSql.c_str())) return false;
    for (const auto& param : textParams) BindText(stmt.stmt, param.first, param.second);
    const int limitIndex = static_cast<int>(textParams.size()) + 1;
    sqlite3_bind_int64(stmt.stmt, limitIndex, pageSize);
    sqlite3_bind_int64(stmt.stmt, limitIndex + 1,
                       static_cast<long long>(page - 1) * static_cast<long long>(pageSize));
    while (sqlite3_step(stmt.stmt) == SQLITE_ROW) {
        IndexedFile item;
        item.path = ColumnText(stmt.stmt, 0);
        item.name = ColumnText(stmt.stmt, 1);
        item.size = sqlite3_column_int64(stmt.stmt, 2);
        item.lastWrite = ColumnText(stmt.stmt, 3);
        out.items.push_back(std::move(item));
    }
    return true;
}

bool FileIndex::Stats(long long& fileCount, long long& totalBytes) const {
    fileCount = 0;
    totalBytes = 0;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    sqlite3* db = impl_->db;
    if (db == nullptr) return false;
    Stmt stmt;
    if (!stmt.Prepare(db, "SELECT COUNT(*), COALESCE(SUM(size), 0) FROM files")) return false;
    if (sqlite3_step(stmt.stmt) != SQLITE_ROW) return false;
    fileCount = sqlite3_column_int64(stmt.stmt, 0);
    totalBytes = sqlite3_column_int64(stmt.stmt, 1);
    return true;
}

bool IsExcludedEntryName(const std::wstring& name) {
    const std::wstring lower = LowerCopy(name);
    if (lower == L".trash" || lower == L"audit.log" || lower == L"fileindex.db" ||
        lower == L"fileindex.db-journal" || lower == L"fileindex.db-wal" ||
        lower == L"fileindex.db-shm") {
        return true;
    }
    return lower.find(L"._chunks") != std::wstring::npos;
}

} // namespace usbcopy::server
