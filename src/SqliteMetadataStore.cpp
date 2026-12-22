#include "SqliteMetadataStore.h"

#include <sqlite3.h>

#include <system_error>
#include <unordered_set>

namespace {

const char* kSchemaSql = R"SQL(
CREATE TABLE IF NOT EXISTS algorithms (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    name TEXT NOT NULL UNIQUE,
    created_at TEXT NOT NULL
);

CREATE TABLE IF NOT EXISTS algorithm_versions (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    algorithm_id INTEGER NOT NULL REFERENCES algorithms(id) ON DELETE CASCADE,
    uid TEXT NOT NULL UNIQUE,
    version TEXT NOT NULL,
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
    built_at TEXT NOT NULL,
    UNIQUE(algorithm_id, version)
);

CREATE TABLE IF NOT EXISTS runs (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    algorithm_name TEXT NOT NULL,
    version TEXT NOT NULL,
    uid TEXT NOT NULL,
    input_file TEXT NOT NULL,
    output_dir TEXT NOT NULL,
    runner_path TEXT NOT NULL,
    status TEXT NOT NULL,
    error TEXT NOT NULL,
    started_at TEXT NOT NULL,
    finished_at TEXT NOT NULL
);

CREATE INDEX IF NOT EXISTS idx_algorithm_versions_algorithm_id
    ON algorithm_versions(algorithm_id);
CREATE INDEX IF NOT EXISTS idx_runs_algorithm_version
    ON runs(algorithm_name, version);
)SQL";

const char* kVersionColumns =
    "v.id, v.algorithm_id, a.name, v.uid, v.version, v.class_name, v.status, "
    "v.source_file, v.source_path, v.original_path, v.source_size, "
    "v.source_sha256, v.ingested_at, v.created_at, v.build_status, "
    "v.compiler, v.compile_common, v.binary_path, v.build_log, v.built_at";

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

std::string VersionKey(const std::string& algorithm_name,
                       const std::string& version)
{
    return algorithm_name + '\x1f' + version;
}

bool BindVersionFields(Statement& statement,
                       const AlgorithmVersionMetadata& version,
                       std::string& error)
{
    if (!statement.BindInt64(1, version.algorithm_id, error) ||
        !statement.BindText(2, version.uid, error) ||
        !statement.BindText(3, version.version, error) ||
        !statement.BindText(4, version.class_name, error) ||
        !statement.BindText(5, version.status, error) ||
        !statement.BindText(6, version.source_file, error) ||
        !statement.BindText(7, version.source_path, error) ||
        !statement.BindText(8, version.original_path, error) ||
        !statement.BindInt64(9, static_cast<int64_t>(version.source_size), error) ||
        !statement.BindText(10, version.source_sha256, error) ||
        !statement.BindText(11, version.ingested_at, error) ||
        !statement.BindText(12, version.created_at, error) ||
        !statement.BindText(13, version.build_status, error) ||
        !statement.BindText(14, version.compiler, error) ||
        !statement.BindText(15, version.compile_common, error) ||
        !statement.BindText(16, version.binary_path, error) ||
        !statement.BindText(17, version.build_log, error) ||
        !statement.BindText(18, version.built_at, error)) {
        return false;
    }
    return true;
}

const char* kInsertVersionSql =
    "INSERT INTO algorithm_versions ("
    "algorithm_id, uid, version, class_name, status, "
    "source_file, source_path, original_path, source_size, source_sha256, "
    "ingested_at, created_at, build_status, compiler, compile_common, "
    "binary_path, build_log, built_at"
    ") VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?);";

const char* kUpsertVersionSql =
    "INSERT INTO algorithm_versions ("
    "algorithm_id, uid, version, class_name, status, "
    "source_file, source_path, original_path, source_size, source_sha256, "
    "ingested_at, created_at, build_status, compiler, compile_common, "
    "binary_path, build_log, built_at"
    ") VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
    "ON CONFLICT(algorithm_id, version) DO UPDATE SET "
    "uid = excluded.uid, "
    "class_name = excluded.class_name, "
    "status = excluded.status, "
    "source_file = excluded.source_file, "
    "source_path = excluded.source_path, "
    "original_path = excluded.original_path, "
    "source_size = excluded.source_size, "
    "source_sha256 = excluded.source_sha256, "
    "ingested_at = excluded.ingested_at, "
    "created_at = excluded.created_at, "
    "build_status = excluded.build_status, "
    "compiler = excluded.compiler, "
    "compile_common = excluded.compile_common, "
    "binary_path = excluded.binary_path, "
    "build_log = excluded.build_log, "
    "built_at = excluded.built_at;";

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
        !Exec(kSchemaSql, error)) {
        sqlite3_close_v2(db_);
        db_ = nullptr;
        return false;
    }
    return true;
}

bool SqliteMetadataStore::GetOrCreateAlgorithmId(
    const std::string& algorithm_name,
    const std::string& created_at,
    int64_t& algorithm_id,
    std::string& error) const
{
    {
        Statement insert(db_,
                         "INSERT OR IGNORE INTO algorithms(name, created_at) "
                         "VALUES(?, ?);",
                         error);
        if (!insert.Valid() ||
            !insert.BindText(1, algorithm_name, error) ||
            !insert.BindText(2, created_at, error) ||
            !insert.StepDone(error)) {
            return false;
        }
    }

    Statement select(db_, "SELECT id FROM algorithms WHERE name = ?;", error);
    if (!select.Valid() ||
        !select.BindText(1, algorithm_name, error)) {
        return false;
    }
    const int rc = select.Step(error);
    if (rc != SQLITE_ROW) {
        if (rc == SQLITE_DONE) {
            error = "algorithm row not found after upsert: " + algorithm_name;
        }
        return false;
    }
    algorithm_id = sqlite3_column_int64(select.Get(), 0);
    return true;
}

bool SqliteMetadataStore::WriteVersion(
    const AlgorithmVersionMetadata& version,
    bool upsert,
    std::string& error) const
{
    int64_t algorithm_id = 0;
    if (!GetOrCreateAlgorithmId(version.algorithm_name,
                                version.created_at,
                                algorithm_id,
                                error)) {
        return false;
    }

    AlgorithmVersionMetadata stored = version;
    stored.algorithm_id = algorithm_id;

    Statement statement(db_, upsert ? kUpsertVersionSql : kInsertVersionSql, error);
    if (!statement.Valid() ||
        !BindVersionFields(statement, stored, error) ||
        !statement.StepDone(error)) {
        return false;
    }
    return true;
}

bool SqliteMetadataStore::SaveVersion(
    const AlgorithmVersionMetadata& version,
    std::string& error) const
{
    if (db_ == nullptr) {
        error = "metadata database is not open";
        return false;
    }
    if (!Exec("BEGIN IMMEDIATE;", error)) {
        return false;
    }
    if (!WriteVersion(version, false, error)) {
        std::string ignored;
        Exec("ROLLBACK;", ignored);
        return false;
    }
    if (!Exec("COMMIT;", error)) {
        std::string ignored;
        Exec("ROLLBACK;", ignored);
        return false;
    }
    return true;
}

bool SqliteMetadataStore::SyncVersions(
    const std::vector<AlgorithmVersionMetadata>& versions,
    std::string& error) const
{
    if (db_ == nullptr) {
        error = "metadata database is not open";
        return false;
    }
    if (!Exec("BEGIN IMMEDIATE;", error)) {
        return false;
    }

    auto rollback = [&]() {
        std::string ignored;
        Exec("ROLLBACK;", ignored);
    };

    std::unordered_set<std::string> manifest_keys;
    manifest_keys.reserve(versions.size());
    for (const AlgorithmVersionMetadata& version : versions) {
        if (!WriteVersion(version, true, error)) {
            rollback();
            return false;
        }
        manifest_keys.insert(VersionKey(version.algorithm_name, version.version));
    }

    struct ExistingVersion {
        int64_t id = 0;
        std::string key;
    };
    std::vector<ExistingVersion> existing_versions;
    {
        Statement select(
            db_,
            "SELECT v.id, a.name, v.version "
            "FROM algorithm_versions v JOIN algorithms a ON a.id = v.algorithm_id;",
            error);
        if (!select.Valid()) {
            rollback();
            return false;
        }
        while (true) {
            const int rc = select.Step(error);
            if (rc == SQLITE_DONE) {
                break;
            }
            if (rc != SQLITE_ROW) {
                rollback();
                return false;
            }
            ExistingVersion existing;
            existing.id = sqlite3_column_int64(select.Get(), 0);
            existing.key = VersionKey(ColumnText(select.Get(), 1),
                                      ColumnText(select.Get(), 2));
            existing_versions.push_back(std::move(existing));
        }
    }

    for (const ExistingVersion& existing : existing_versions) {
        if (manifest_keys.find(existing.key) != manifest_keys.end()) {
            continue;
        }
        Statement remove(db_,
                         "DELETE FROM algorithm_versions WHERE id = ?;",
                         error);
        if (!remove.Valid() ||
            !remove.BindInt64(1, existing.id, error) ||
            !remove.StepDone(error)) {
            rollback();
            return false;
        }
    }

    if (!Exec("DELETE FROM algorithms WHERE id NOT IN "
              "(SELECT DISTINCT algorithm_id FROM algorithm_versions);",
              error)) {
        rollback();
        return false;
    }

    if (!Exec("COMMIT;", error)) {
        rollback();
        return false;
    }
    return true;
}

bool SqliteMetadataStore::ReadVersion(
    sqlite3_stmt* statement,
    AlgorithmVersionMetadata& version) const
{
    version.id = sqlite3_column_int64(statement, 0);
    version.algorithm_id = sqlite3_column_int64(statement, 1);
    version.algorithm_name = ColumnText(statement, 2);
    version.uid = ColumnText(statement, 3);
    version.version = ColumnText(statement, 4);
    version.class_name = ColumnText(statement, 5);
    version.status = ColumnText(statement, 6);
    version.source_file = ColumnText(statement, 7);
    version.source_path = ColumnText(statement, 8);
    version.original_path = ColumnText(statement, 9);
    version.source_size = static_cast<uint64_t>(sqlite3_column_int64(statement, 10));
    version.source_sha256 = ColumnText(statement, 11);
    version.ingested_at = ColumnText(statement, 12);
    version.created_at = ColumnText(statement, 13);
    version.build_status = ColumnText(statement, 14);
    version.compiler = ColumnText(statement, 15);
    version.compile_common = ColumnText(statement, 16);
    version.binary_path = ColumnText(statement, 17);
    version.build_log = ColumnText(statement, 18);
    version.built_at = ColumnText(statement, 19);
    return true;
}

bool SqliteMetadataStore::FindVersion(
    const std::string& algorithm_name,
    const std::string& version,
    AlgorithmVersionMetadata& result,
    bool& found,
    std::string& error) const
{
    found = false;
    if (db_ == nullptr) {
        error = "metadata database is not open";
        return false;
    }
    const std::string sql = std::string("SELECT ") + kVersionColumns +
                            " FROM algorithm_versions v "
                            "JOIN algorithms a ON a.id = v.algorithm_id "
                            "WHERE a.name = ? AND v.version = ? LIMIT 1;";
    Statement statement(db_, sql.c_str(), error);
    if (!statement.Valid() ||
        !statement.BindText(1, algorithm_name, error) ||
        !statement.BindText(2, version, error)) {
        return false;
    }
    const int rc = statement.Step(error);
    if (rc == SQLITE_DONE) {
        return true;
    }
    if (rc != SQLITE_ROW) {
        return false;
    }
    ReadVersion(statement.Get(), result);
    found = true;
    return true;
}

bool SqliteMetadataStore::FindLatestVersion(
    const std::string& algorithm_name,
    AlgorithmVersionMetadata& result,
    bool& found,
    std::string& error) const
{
    found = false;
    if (db_ == nullptr) {
        error = "metadata database is not open";
        return false;
    }
    const std::string sql = std::string("SELECT ") + kVersionColumns +
                            " FROM algorithm_versions v "
                            "JOIN algorithms a ON a.id = v.algorithm_id "
                            "WHERE a.name = ? "
                            "ORDER BY CAST(SUBSTR(v.version, 2) AS INTEGER) DESC, "
                            "v.version DESC LIMIT 1;";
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
    ReadVersion(statement.Get(), result);
    found = true;
    return true;
}

bool SqliteMetadataStore::ListVersions(
    std::vector<AlgorithmVersionMetadata>& versions,
    std::string& error) const
{
    versions.clear();
    if (db_ == nullptr) {
        error = "metadata database is not open";
        return false;
    }
    const std::string sql = std::string("SELECT ") + kVersionColumns +
                            " FROM algorithm_versions v "
                            "JOIN algorithms a ON a.id = v.algorithm_id;";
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
        AlgorithmVersionMetadata version;
        ReadVersion(statement.Get(), version);
        versions.push_back(std::move(version));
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
        "algorithm_name, version, uid, input_file, output_dir, runner_path, "
        "status, error, started_at, finished_at"
        ") VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?);",
        error);
    if (!statement.Valid() ||
        !statement.BindText(1, run.algorithm_name, error) ||
        !statement.BindText(2, run.version, error) ||
        !statement.BindText(3, run.uid, error) ||
        !statement.BindText(4, run.input_file, error) ||
        !statement.BindText(5, run.output_dir, error) ||
        !statement.BindText(6, run.runner_path, error) ||
        !statement.BindText(7, run.status, error) ||
        !statement.BindText(8, run.error, error) ||
        !statement.BindText(9, run.started_at, error) ||
        !statement.BindText(10, run.finished_at, error) ||
        !statement.StepDone(error)) {
        return false;
    }
    return true;
}
