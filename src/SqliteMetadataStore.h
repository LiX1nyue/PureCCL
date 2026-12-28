#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

struct sqlite3;
struct sqlite3_stmt;

// 算法版本的完整元数据。新版本的产物路径相对于 workspace。
struct AlgorithmVersionMetadata {
    int64_t id = 0;
    int64_t algorithm_id = 0;
    std::string uid;
    std::string algorithm_name;
    std::string version;
    std::string class_name;
    std::string status;
    std::string source_file;
    std::string source_path;
    std::string original_path;
    uint64_t source_size = 0;
    std::string source_sha256;
    std::string ingested_at;
    std::string created_at;
    std::string build_status;
    std::string compiler;
    std::string compile_common;
    std::string binary_path;
    std::string build_log;
    std::string built_at;
};

// 一次算法运行的元数据记录。
struct AlgorithmRunRecord {
    std::string algorithm_name;
    std::string version;
    std::string uid;
    std::string input_file;
    std::string output_dir;
    std::string runner_path;
    std::string status;
    std::string error;
    std::string started_at;
    std::string finished_at;
};

// 基于 SQLite C API 的元数据存储，不依赖额外服务进程。
class SqliteMetadataStore {
public:
    explicit SqliteMetadataStore(std::filesystem::path database_path);
    ~SqliteMetadataStore();

    SqliteMetadataStore(const SqliteMetadataStore&) = delete;
    SqliteMetadataStore& operator=(const SqliteMetadataStore&) = delete;

    // 创建数据库文件与表结构，并启用外键约束。
    bool Open(std::string& error);

    bool NeedsLegacyImport(bool& needed, std::string& error) const;

    // 首次打开旧工作区时导入 manifest；已存在的版本不覆盖。
    bool ImportLegacyVersions(const std::vector<AlgorithmVersionMetadata>& versions,
                              std::string& error) const;

    // 在一个写事务中分配算法名和下一个 vN，提交后返回实际名称和版本。
    bool SaveNextVersion(AlgorithmVersionMetadata& version,
                         bool update,
                         std::string& error) const;

    // 查询指定算法的指定版本。
    bool FindVersion(const std::string& algorithm_name,
                     const std::string& version,
                     AlgorithmVersionMetadata& result,
                     bool& found,
                     std::string& error) const;

    // 查询指定算法的最新版本（按 vN 数字版本号排序）。
    bool FindLatestVersion(const std::string& algorithm_name,
                           AlgorithmVersionMetadata& result,
                           bool& found,
                           std::string& error) const;

    // 查询全部已入库算法版本。
    bool ListVersions(std::vector<AlgorithmVersionMetadata>& versions,
                      std::string& error) const;

    // 记录一次算法运行结果。
    bool RecordRun(const AlgorithmRunRecord& run, std::string& error) const;

private:
    bool Exec(const char* sql, std::string& error) const;
    bool GetOrCreateAlgorithmId(const std::string& algorithm_name,
                                const std::string& created_at,
                                int64_t& algorithm_id,
                                std::string& error) const;
    bool AssignVersion(AlgorithmVersionMetadata& version,
                       bool update,
                       std::string& error) const;
    bool WriteVersion(const AlgorithmVersionMetadata& version,
                      int64_t algorithm_id,
                      bool ignore_conflicts,
                      std::string& error) const;
    bool ReadVersion(sqlite3_stmt* statement,
                     AlgorithmVersionMetadata& version) const;

    std::filesystem::path database_path_;
    sqlite3* db_ = nullptr;
};
