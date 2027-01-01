#pragma once

// ============================================================================
//  file_index —— 服务端文件索引（SQLite）
//
//  为什么用它：旧 .NET 服务端的 `Server/Services/FileIndex.cs` 把文件元数据写进
//  `<root>\fileindex.db`，让 search / stats 不必每次全盘扫描。C++ 服务端此前是
//  实时扫描；这里补上同语义的索引，并保持表结构、字段含义与 C# 一致：
//
//    CREATE TABLE files (
//        path       TEXT PRIMARY KEY,   -- 相对根目录、'/' 分隔
//        name       TEXT NOT NULL,      -- 文件名（不含目录）
//        size       INTEGER NOT NULL,   -- 字节数
//        last_write TEXT NOT NULL,      -- ISO 8601 UTC，与 C# ToString("O") 同形
//        is_dir     INTEGER NOT NULL    -- 恒为 0（与 C# 一致：只索引文件）
//    );
//
//  链接方式：Windows 10+ 自带的 `winsqlite3.dll`（系统 DLL，不随包分发、不引入第三方源码）。
//  线程模型：所有调用由内部 mutex 串行化；服务端主循环是单线程，只有启动时的后台
//  全量重建在另一条线程上跑 → 重建期间 `Ready()` 为 false，调用方回退实时扫描
//  （与 C# `FileIndex.IsReady` 的用法一致）。
// ============================================================================

#include <windows.h>

#include <string>
#include <vector>

namespace usbcopy::server {

struct IndexedFile {
    std::wstring path;       // 相对根目录、'/' 分隔
    std::wstring name;       // 文件名
    long long size = 0;
    std::wstring lastWrite;  // ISO 8601 UTC（"yyyy-MM-ddTHH:mm:ss.fffffffZ"）
};

struct SearchQuery {
    std::wstring keyword;    // 文件名包含（LIKE，大小写不敏感仅 ASCII，与 SQLite/C# 一致）
    std::wstring extension;  // 可带前导点；空 = 不限
    std::wstring startDate;  // "yyyy-MM-dd" 或 ISO；空 = 不限
    std::wstring endDate;    // "yyyy-MM-dd"；含当天（内部 +1 天，与 C# 一致）
    int page = 1;
    int pageSize = 100;
};

struct SearchResult {
    long long total = 0;
    std::vector<IndexedFile> items;
};

class FileIndex {
public:
    FileIndex();
    ~FileIndex();
    FileIndex(const FileIndex&) = delete;
    FileIndex& operator=(const FileIndex&) = delete;

    // 打开并建表（幂等）。失败返回 false，调用方回退实时扫描。
    bool Open(const std::wstring& dbPath);
    void Close();

    // 后台全量重建完成后置 true；重建失败保持 false（调用方回退扫描）
    bool Ready() const;

    // 清空后递归扫描 rootAbs 全量重建（事务内批量写）
    bool Rebuild(const std::wstring& rootAbs);

    // 增量：写入/更新单条记录（relativePath 为相对路径，'/' 或 '\' 均可）
    bool Upsert(const std::wstring& relativePath, long long size,
                const std::wstring& lastWriteIso);
    // 增量：从磁盘读当前元数据后写入；文件不存在则移除
    bool UpsertFromDisk(const std::wstring& rootAbs, const std::wstring& relativePath);
    bool Remove(const std::wstring& relativePath);

    // 搜索（分页；按 last_write DESC 排序，与 C# FileIndex.Search 一致）
    bool Search(const SearchQuery& query, SearchResult& out) const;
    // 统计（文件数 / 总字节）
    bool Stats(long long& fileCount, long long& totalBytes) const;

    // FILETIME → "O" 形态 ISO 8601 UTC（供 main.cpp 的扫描回退复用）
    static std::wstring FormatFileTimeUtc(const FILETIME& ft);

private:
    struct Impl;
    Impl* impl_;
};

// 是否应从索引/列表/统计里排除的条目名（`.trash` / `audit.log` / `fileindex.db*` / 分块目录）
// 对应 C# LocalFileStore.IsExcludedPath 的保留名与目录标记。
bool IsExcludedEntryName(const std::wstring& name);

} // namespace usbcopy::server
