#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

struct sqlite3;
struct sqlite3_stmt;

// 算法的完整元数据。产物路径相对于 workspace。
struct AlgorithmMetadata {
    int64_t id = 0;
    std::string uid;
    std::string algorithm_name;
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
// 一个名称对应一个算法，不再维护版本表。
class SqliteMetadataStore {
public:
    explicit SqliteMetadataStore(std::filesystem::path database_path);
    ~SqliteMetadataStore();

    SqliteMetadataStore(const SqliteMetadataStore&) = delete;
    SqliteMetadataStore& operator=(const SqliteMetadataStore&) = delete;

    // 创建数据库文件与表结构，并启用外键约束。
    bool Open(std::string& error);

    // 在一个写事务中生成最终算法名（<name>_YYYYMMDDHHMM，重名追加 (1)~(10)），
    // 提交后返回实际名称。
    bool SaveAlgorithm(AlgorithmMetadata& algorithm, std::string& error) const;

    // 查询指定算法。
    bool FindAlgorithm(const std::string& algorithm_name,
                       AlgorithmMetadata& result,
                       bool& found,
                       std::string& error) const;

    // 查询全部已入库算法。
    bool ListAlgorithms(std::vector<AlgorithmMetadata>& algorithms,
                        std::string& error) const;

    // 记录一次算法运行结果。
    bool RecordRun(const AlgorithmRunRecord& run, std::string& error) const;

private:
    bool Exec(const char* sql, std::string& error) const;
    bool MigrateLegacySchema(std::string& error) const;
    bool AssignAlgorithmName(AlgorithmMetadata& algorithm,
                             std::string& error) const;
    bool InsertAlgorithm(const AlgorithmMetadata& algorithm,
                         std::string& error) const;
    bool ReadAlgorithm(sqlite3_stmt* statement,
                       AlgorithmMetadata& algorithm) const;

    std::filesystem::path database_path_;
    sqlite3* db_ = nullptr;
};
