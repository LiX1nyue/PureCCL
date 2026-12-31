#include "SqliteMetadataStore.h"

#include <sqlite3.h>

#include <algorithm>
#include <chrono>
#include <system_error>
#include <thread>

#include "AlgorithmUtils.h"

namespace {

const char* kSchemaSql = R"SQL(
CREATE TABLE IF NOT EXISTS algorithms (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    name TEXT NOT NULL UNIQUE,
    uid TEXT NOT NULL UNIQUE,
    class_name TEXT NOT NULL,
    status TEXT NOT NULL,
    source_file TEXT NOT NULL,
    source_path TEXT NOT NULL,
    original_path TEXT NOT NULL,
    source_size INTEGER NOT NULL,
    source_sha256 TEXT NOT NULL,
    ingested_at TEXT NOT NULL,
    created_at TEXT NOT NULL,
    build_status TEXT NOT NULL,
    compiler TEXT NOT NULL,
    compile_common TEXT NOT NULL,
    binary_path TEXT NOT NULL,
    build_log TEXT NOT NULL,
    built_at TEXT NOT NULL
);

CREATE TABLE IF NOT EXISTS runs (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    algorithm_name TEXT NOT NULL,
    uid TEXT NOT NULL,
    input_file TEXT NOT NULL,
    output_dir TEXT NOT NULL,
    runner_path TEXT NOT NULL,
    status TEXT NOT NULL,
    error TEXT NOT NULL,
    started_at TEXT NOT NULL,
    finished_at TEXT NOT NULL
);

CREATE INDEX IF NOT EXISTS idx_runs_algorithm_name
    ON runs(algorithm_name);
)SQL";

const char* kAlgorithmColumns =
    "a.id, a.name, a.uid, a.class_name, a.status, a.source_file, "
    "a.source_path, a.original_path, a.source_size, a.source_sha256, "
    "a.ingested_at, a.created_at, a.build_status, a.compiler, "
    "a.compile_common, a.binary_path, a.build_log, a.built_at";

class Statement {
public:
    Statement(sqlite3* db, const char* sql, std::string& error)
        : db_(db), statement_(nullptr)
    {
        const int rc = sqlite3_prepare_v2(db_, sql, -1, &statement_, nullptr);
        if (rc != SQLITE_OK) {
            error = sqlite3_errmsg(db_);
            statement_ = nullptr;
        }
    }

    ~Statement()
    {
        if (statement_ != nullptr) {
            sqlite3_finalize(statement_);
        }
    }

    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;

    bool Valid() const
    {
        return statement_ != nullptr;
    }

    sqlite3_stmt* Get() const
    {
        return statement_;
    }

    bool BindText(int index, const std::string& value, std::string& error)
    {
        const int rc = sqlite3_bind_text(statement_, index, value.c_str(), -1,
                                         SQLITE_TRANSIENT);
        if (rc != SQLITE_OK) {
            error = sqlite3_errmsg(db_);
            return false;
        }
        return true;
    }

    bool BindInt64(int index, int64_t value, std::string& error)
    {
        const int rc = sqlite3_bind_int64(statement_, index,
                                          static_cast<sqlite3_int64>(value));
        if (rc != SQLITE_OK) {
            error = sqlite3_errmsg(db_);
            return false;
        }
        return true;
    }

    bool StepDone(std::string& error)
    {
        const int rc = sqlite3_step(statement_);
        if (rc != SQLITE_DONE) {
            error = sqlite3_errmsg(db_);
            return false;
        }
        return true;
    }

    int Step(std::string& error)
    {
        const int rc = sqlite3_step(statement_);
        if (rc != SQLITE_ROW && rc != SQLITE_DONE) {
            error = sqlite3_errmsg(db_);
        }
        return rc;
    }

private:
    sqlite3* db_;
    sqlite3_stmt* statement_;
};

std::string ColumnText(sqlite3_stmt* statement, int column)
{
    const unsigned char* text = sqlite3_column_text(statement, column);
    return text == nullptr ? std::string()
                           : std::string(reinterpret_cast<const char*>(text));
}

bool BindAlgorithmFields(Statement& statement,
                         const AlgorithmMetadata& algorithm,
                         std::string& error)
{
    if (!statement.BindText(1, algorithm.algorithm_name, error) ||
        !statement.BindText(2, algorithm.uid, error) ||
        !statement.BindText(3, algorithm.class_name, error) ||
        !statement.BindText(4, algorithm.status, error) ||
        !statement.BindText(5, algorithm.source_file, error) ||
        !statement.BindText(6, algorithm.source_path, error) ||
        !statement.BindText(7, algorithm.original_path, error) ||
        !statement.BindInt64(
            8, static_cast<int64_t>(algorithm.source_size), error) ||
        !statement.BindText(9, algorithm.source_sha256, error) ||
        !statement.BindText(10, algorithm.ingested_at, error) ||
        !statement.BindText(11, algorithm.created_at, error) ||
        !statement.BindText(12, algorithm.build_status, error) ||
        !statement.BindText(13, algorithm.compiler, error) ||
        !statement.BindText(14, algorithm.compile_common, error) ||
        !statement.BindText(15, algorithm.binary_path, error) ||
        !statement.BindText(16, algorithm.build_log, error) ||
        !statement.BindText(17, algorithm.built_at, error)) {
        return false;
    }
    return true;
}

const char* kInsertAlgorithmSql =
    "INSERT INTO algorithms ("
    "name, uid, class_name, status, "
    "source_file, source_path, original_path, source_size, source_sha256, "
    "ingested_at, created_at, build_status, compiler, compile_common, "
    "binary_path, build_log, built_at"
    ") VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?);";

} // namespace

SqliteMetadataStore::SqliteMetadataStore(std::filesystem::path database_path)
    : database_path_(std::move(database_path))
{
}

SqliteMetadataStore::~SqliteMetadataStore()
{
    if (db_ != nullptr) {
        sqlite3_close_v2(db_);
        db_ = nullptr;
    }
}

bool SqliteMetadataStore::Exec(const char* sql, std::string& error) const
{
    char* message = nullptr;
    const int rc = sqlite3_exec(db_, sql, nullptr, nullptr, &message);
    if (rc != SQLITE_OK) {
        error = message != nullptr ? message : sqlite3_errmsg(db_);
        if (message != nullptr) {
            sqlite3_free(message);
        }
        return false;
    }
    return true;
}

bool SqliteMetadataStore::Open(std::string& error)
{
    if (db_ != nullptr) {
        return true;
    }

    std::error_code ec;
    const std::filesystem::path parent = database_path_.parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
        if (ec) {
            error = "failed to create metadata directory " + parent.string() +
                    ": " + ec.message();
            return false;
        }
    }

    const std::string db_path = database_path_.string();
    const int rc = sqlite3_open_v2(db_path.c_str(), &db_,
                                   SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE,
                                   nullptr);
    if (rc != SQLITE_OK) {
        error = "failed to open metadata database " + db_path + ": " +
                (db_ != nullptr ? sqlite3_errmsg(db_) : sqlite3_errstr(rc));
        if (db_ != nullptr) {
            sqlite3_close_v2(db_);
            db_ = nullptr;
        }
        return false;
    }

    sqlite3_busy_timeout(db_, 5000);
    if (!Exec("PRAGMA foreign_keys = ON;", error) ||
        !MigrateLegacySchema(error) ||
        !Exec(kSchemaSql, error)) {
        sqlite3_close_v2(db_);
        db_ = nullptr;
        return false;
    }
    return true;
}

bool SqliteMetadataStore::MigrateLegacySchema(std::string& error) const
{
    auto table_exists = [&](const char* table, bool& exists) -> bool {
        Statement statement(
            db_, "SELECT 1 FROM sqlite_master WHERE type = 'table' AND name = ?;",
            error);
        if (!statement.Valid() || !statement.BindText(1, table, error)) {
            return false;
        }
        const int rc = statement.Step(error);
        if (rc != SQLITE_ROW && rc != SQLITE_DONE) {
            return false;
        }
        exists = (rc == SQLITE_ROW);
        return true;
    };

    bool has_algorithms = false;
    bool has_versions = false;
    bool has_runs = false;
    if (!table_exists("algorithms", has_algorithms) ||
        !table_exists("algorithm_versions", has_versions) ||
        !table_exists("runs", has_runs)) {
        return false;
    }

    bool needs_migration = has_versions;
    if (has_algorithms && !has_versions) {
        Statement columns(db_, "PRAGMA table_info(algorithms);", error);
        if (!columns.Valid()) {
            return false;
        }
        bool has_uid = false;
        while (true) {
            const int rc = columns.Step(error);
            if (rc == SQLITE_DONE) {
                break;
            }
            if (rc != SQLITE_ROW) {
                return false;
            }
            if (ColumnText(columns.Get(), 1) == "uid") {
                has_uid = true;
                break;
            }
        }
        needs_migration = !has_uid;
    }

    if (!needs_migration) {
        return true;
    }

    if (!Exec("BEGIN IMMEDIATE;", error)) {
        return false;
    }
    const auto rollback = [&]() {
        std::string ignored;
        Exec("ROLLBACK;", ignored);
    };

    if (has_versions) {
        const char* rename_sql =
            "ALTER TABLE algorithm_versions RENAME TO algorithm_versions_legacy;"
            "ALTER TABLE algorithms RENAME TO algorithms_legacy;"
            "ALTER TABLE runs RENAME TO runs_legacy;";
        if (!Exec(rename_sql, error) || !Exec(kSchemaSql, error)) {
            rollback();
            return false;
        }
        const char* migrate_sql = R"SQL(
INSERT INTO algorithms (
    name, uid, class_name, status, source_file, source_path,
    original_path, source_size, source_sha256, ingested_at, created_at,
    build_status, compiler, compile_common, binary_path, build_log, built_at
)
SELECT a.name, v.uid, v.class_name, v.status, v.source_file, v.source_path,
       v.original_path, v.source_size, v.source_sha256, v.ingested_at, v.created_at,
       v.build_status, v.compiler, v.compile_common, v.binary_path, v.build_log, v.built_at
FROM algorithm_versions_legacy AS v
JOIN algorithms_legacy AS a ON a.id = v.algorithm_id
JOIN (
    SELECT algorithm_id, MAX(CAST(SUBSTR(version, 2) AS INTEGER)) AS latest_version
    FROM algorithm_versions_legacy
    GROUP BY algorithm_id
) AS latest ON latest.algorithm_id = v.algorithm_id
         AND CAST(SUBSTR(v.version, 2) AS INTEGER) = latest.latest_version;

INSERT INTO runs (
    algorithm_name, uid, input_file, output_dir, runner_path,
    status, error, started_at, finished_at
)
SELECT algorithm_name, uid, input_file, output_dir, runner_path,
       status, error, started_at, finished_at
FROM runs_legacy;

DROP TABLE algorithm_versions_legacy;
DROP TABLE algorithms_legacy;
DROP TABLE runs_legacy;
)SQL";
        if (!Exec(migrate_sql, error)) {
            rollback();
            return false;
        }
    } else {
        if (!Exec("DROP TABLE algorithms;", error)) {
            rollback();
            return false;
        }
    }

    if (!Exec("COMMIT;", error)) {
        rollback();
        return false;
    }
    return true;
}

bool SqliteMetadataStore::AssignAlgorithmName(
    AlgorithmMetadata& algorithm,
    std::string& error) const
{
    const std::string base_name = algorithm.algorithm_name;
    const std::string stamp = algorithm_utils::LocalTimestamp();
    const std::string suffixes[] = {
        "",
        "(1)", "(2)", "(3)", "(4)", "(5)",
        "(6)", "(7)", "(8)", "(9)", "(10)",
    };

    for (const std::string& suffix : suffixes) {
        const std::string candidate = base_name + "_" + stamp + suffix;
        if (candidate.size() > algorithm_utils::kMaxAlgorithmNameLength) {
            error = "algorithm name too long";
            return false;
        }

        Statement name(db_, "SELECT 1 FROM algorithms WHERE name = ?;", error);
        if (!name.Valid() || !name.BindText(1, candidate, error)) {
            return false;
        }
        const int rc = name.Step(error);
        if (rc == SQLITE_DONE) {
            algorithm.algorithm_name = candidate;
            return true;
        }
        if (rc != SQLITE_ROW) {
            return false;
        }
    }
    error = "too many duplicate algorithm names for: " + base_name;
    return false;
}

bool SqliteMetadataStore::InsertAlgorithm(
    const AlgorithmMetadata& algorithm,
    std::string& error) const
{
    Statement statement(db_, kInsertAlgorithmSql, error);
    if (!statement.Valid() ||
        !BindAlgorithmFields(statement, algorithm, error) ||
        !statement.StepDone(error)) {
        return false;
    }
    return true;
}

bool SqliteMetadataStore::SaveAlgorithm(
    AlgorithmMetadata& algorithm,
    std::string& error) const
{
    if (db_ == nullptr) {
        error = "metadata database is not open";
        return false;
    }
    constexpr int kMaxAttempts = 3;
    for (int attempt = 1; attempt <= kMaxAttempts; ++attempt) {
        AlgorithmMetadata candidate = algorithm;
        error.clear();
        if (Exec("BEGIN IMMEDIATE;", error) &&
            AssignAlgorithmName(candidate, error) &&
            InsertAlgorithm(candidate, error) &&
            Exec("COMMIT;", error)) {
            algorithm = std::move(candidate);
            return true;
        }

        const int rc = sqlite3_extended_errcode(db_) & 0xff;
        if (!sqlite3_get_autocommit(db_)) {
            std::string rollback_error;
            if (!Exec("ROLLBACK;", rollback_error)) {
                error += "; rollback failed: " + rollback_error;
                return false;
            }
        }
        if (rc != SQLITE_BUSY && rc != SQLITE_LOCKED) {
            return false;
        }
        if (attempt < kMaxAttempts) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20 * attempt));
        }
    }
    error = "metadata database is busy after " + std::to_string(kMaxAttempts) +
            " attempts: " + error;
    return false;
}

bool SqliteMetadataStore::ReadAlgorithm(
    sqlite3_stmt* statement,
    AlgorithmMetadata& algorithm) const
{
    algorithm.id = sqlite3_column_int64(statement, 0);
    algorithm.algorithm_name = ColumnText(statement, 1);
    algorithm.uid = ColumnText(statement, 2);
    algorithm.class_name = ColumnText(statement, 3);
    algorithm.status = ColumnText(statement, 4);
    algorithm.source_file = ColumnText(statement, 5);
    algorithm.source_path = ColumnText(statement, 6);
    algorithm.original_path = ColumnText(statement, 7);
    algorithm.source_size = static_cast<uint64_t>(sqlite3_column_int64(statement, 8));
    algorithm.source_sha256 = ColumnText(statement, 9);
    algorithm.ingested_at = ColumnText(statement, 10);
    algorithm.created_at = ColumnText(statement, 11);
    algorithm.build_status = ColumnText(statement, 12);
    algorithm.compiler = ColumnText(statement, 13);
    algorithm.compile_common = ColumnText(statement, 14);
    algorithm.binary_path = ColumnText(statement, 15);
    algorithm.build_log = ColumnText(statement, 16);
    algorithm.built_at = ColumnText(statement, 17);
    return true;
}

bool SqliteMetadataStore::FindAlgorithm(
    const std::string& algorithm_name,
    AlgorithmMetadata& result,
    bool& found,
    std::string& error) const
{
    found = false;
    if (db_ == nullptr) {
        error = "metadata database is not open";
        return false;
    }
    const std::string sql = std::string("SELECT ") + kAlgorithmColumns +
                            " FROM algorithms a WHERE a.name = ? LIMIT 1;";
    Statement statement(db_, sql.c_str(), error);
    if (!statement.Valid() ||
        !statement.BindText(1, algorithm_name, error)) {
        return false;
    }
    const int rc = statement.Step(error);
    if (rc == SQLITE_DONE) {
        return true;
    }
    if (rc != SQLITE_ROW) {
        return false;
    }
    ReadAlgorithm(statement.Get(), result);
    found = true;
    return true;
}

bool SqliteMetadataStore::ListAlgorithms(
    std::vector<AlgorithmMetadata>& algorithms,
    std::string& error) const
{
    algorithms.clear();
    if (db_ == nullptr) {
        error = "metadata database is not open";
        return false;
    }
    const std::string sql = std::string("SELECT ") + kAlgorithmColumns +
                            " FROM algorithms a ORDER BY a.name;";
    Statement statement(db_, sql.c_str(), error);
    if (!statement.Valid()) {
        return false;
    }
    while (true) {
        const int rc = statement.Step(error);
        if (rc == SQLITE_DONE) {
            break;
        }
        if (rc != SQLITE_ROW) {
            return false;
        }
        AlgorithmMetadata algorithm;
        ReadAlgorithm(statement.Get(), algorithm);
        algorithms.push_back(std::move(algorithm));
    }
    return true;
}

bool SqliteMetadataStore::RecordRun(
    const AlgorithmRunRecord& run,
    std::string& error) const
{
    if (db_ == nullptr) {
        error = "metadata database is not open";
        return false;
    }
    Statement statement(
        db_,
        "INSERT INTO runs ("
        "algorithm_name, uid, input_file, output_dir, runner_path, "
        "status, error, started_at, finished_at"
        ") VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?);",
        error);
    if (!statement.Valid() ||
        !statement.BindText(1, run.algorithm_name, error) ||
        !statement.BindText(2, run.uid, error) ||
        !statement.BindText(3, run.input_file, error) ||
        !statement.BindText(4, run.output_dir, error) ||
        !statement.BindText(5, run.runner_path, error) ||
        !statement.BindText(6, run.status, error) ||
        !statement.BindText(7, run.error, error) ||
        !statement.BindText(8, run.started_at, error) ||
        !statement.BindText(9, run.finished_at, error) ||
        !statement.StepDone(error)) {
        return false;
    }
    return true;
}
