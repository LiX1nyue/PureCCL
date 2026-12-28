#include "AlgorithmVersionManager.h"

#include <algorithm>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <system_error>
#include <utility>
#include <vector>

#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>

#include "AlgorithmUtils.h"
#include "DockerSandbox.h"
#include "SqliteMetadataStore.h"

using algorithm_utils::AbsolutePath;
using algorithm_utils::ComputeFileSha256;
using algorithm_utils::CurrentUtcTimestamp;
using algorithm_utils::GenerateUid;
using algorithm_utils::ParseVersionNumber;
using algorithm_utils::ReadTextFile;

namespace {

constexpr char kWorkArea[] = ".pureccl";
constexpr char kRevisions[] = "revisions";

bool IsValidPathComponent(const std::string& value)
{
    if (value.empty() || value == "." || value == "..") {
        return false;
    }
    return value.find('\0') == std::string::npos &&
           value.find('/') == std::string::npos &&
           value.find('\\') == std::string::npos;
}

struct ScopedDirectoryCleanup
{
    std::filesystem::path path;

    ~ScopedDirectoryCleanup()
    {
        if (!path.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    }
};

std::filesystem::path MetadataDatabasePath(const std::filesystem::path& root)
{
    return root / kWorkArea / "metadata.db";
}

bool ResolveArtifact(const std::filesystem::path& path,
                     const std::filesystem::path& allowed_root,
                     std::filesystem::path& resolved)
{
    std::error_code ec;
    const std::filesystem::path canonical_path = std::filesystem::canonical(path, ec);
    if (ec || !std::filesystem::is_regular_file(canonical_path, ec)) {
        return false;
    }
    const std::filesystem::path canonical_root = std::filesystem::canonical(allowed_root, ec);
    if (ec) {
        return false;
    }
    const std::filesystem::path relative = canonical_path.lexically_relative(canonical_root);
    if (relative.empty() || relative == "." || *relative.begin() == "..") {
        return false;
    }
    resolved = canonical_path;
    return true;
}

bool ParseManifestVersion(const std::filesystem::path& manifest_path,
                          AlgorithmVersionMetadata& metadata)
{
    try {
        boost::property_tree::ptree root;
        boost::property_tree::read_json(manifest_path.string(), root);

        AlgorithmVersionMetadata parsed;
        parsed.uid = root.get<std::string>("uid", "");
        parsed.algorithm_name = root.get<std::string>("algorithm", "");
        parsed.version = root.get<std::string>("version", "");
        parsed.class_name = root.get<std::string>("class_name", "");
        parsed.status = root.get<std::string>("status", "");
        parsed.source_file = root.get<std::string>("source.file", "");
        parsed.source_path = root.get<std::string>("source.path", "");
        parsed.original_path = root.get<std::string>("source.original_path", "");
        parsed.source_size = root.get<uint64_t>("source.size_bytes", 0);
        parsed.source_sha256 = root.get<std::string>("source.sha256", "");
        parsed.ingested_at = root.get<std::string>("source.ingested_at", "");
        parsed.created_at = root.get<std::string>("created_at", "");
        parsed.build_status = root.get<std::string>("build.status", "");
        parsed.compiler = root.get<std::string>("build.compiler", "");
        parsed.compile_common = root.get<std::string>("build.compile_common", "");
        parsed.binary_path = root.get<std::string>("build.binary", "");
        parsed.build_log = root.get<std::string>("build.log", "");
        parsed.built_at = root.get<std::string>("build.built_at", "");

        if (parsed.uid.empty() || parsed.algorithm_name.empty() ||
            parsed.version.empty()) {
            return false;
        }
        metadata = std::move(parsed);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

void CollectManifestVersions(
    const std::filesystem::path& algorithms_root,
    std::vector<AlgorithmVersionMetadata>& versions)
{
    if (!std::filesystem::exists(algorithms_root)) {
        return;
    }

    for (const auto& algorithm_entry : std::filesystem::directory_iterator(algorithms_root)) {
        if (!algorithm_entry.is_directory()) {
            continue;
        }
        for (const auto& version_entry :
             std::filesystem::directory_iterator(algorithm_entry.path())) {
            if (!version_entry.is_directory()) {
                continue;
            }
            const std::filesystem::path manifest_path =
                version_entry.path() / "manifest.json";
            if (!std::filesystem::exists(manifest_path)) {
                continue;
            }
            AlgorithmVersionMetadata metadata;
            if (ParseManifestVersion(manifest_path, metadata)) {
                versions.push_back(std::move(metadata));
            }
        }
    }
}

bool OpenMetadataStore(const std::filesystem::path& root,
                       SqliteMetadataStore& store,
                       std::string& error)
{
    if (!store.Open(error)) {
        return false;
    }

    bool needs_import = false;
    if (!store.NeedsLegacyImport(needs_import, error)) {
        return false;
    }
    if (!needs_import) {
        return true;
    }

    std::vector<AlgorithmVersionMetadata> manifest_versions;
    try {
        CollectManifestVersions(root / kWorkArea / "algorithms", manifest_versions);
    } catch (const std::filesystem::filesystem_error& ex) {
        error = std::string("failed to scan legacy metadata: ") + ex.what();
        return false;
    }
    if (!store.ImportLegacyVersions(manifest_versions, error)) {
        error = "failed to import legacy metadata: " + error;
        return false;
    }
    return true;
}

bool FindPublishedVersion(const SqliteMetadataStore& store,
                          const std::string& algorithm_name,
                          const std::string& version,
                          AlgorithmVersionMetadata& selected,
                          std::string& error)
{
    bool found = false;
    const bool queried = version.empty()
        ? store.FindLatestVersion(algorithm_name, selected, found, error)
        : store.FindVersion(algorithm_name, version, selected, found, error);
    if (!queried) {
        error = "failed to query metadata: " + error;
        return false;
    }
    if (!found) {
        error = version.empty() ? "no available algorithm version for " + algorithm_name
                                : "algorithm version not found: " + algorithm_name + " " + version;
    }
    return found;
}

} // namespace

AlgorithmVersionManager::AlgorithmVersionManager(std::string workspace_root)
    : workspace_root_(std::move(workspace_root))
{
}

bool AlgorithmVersionManager::CompileAndMoveAlgorithmIntoRepository(
    const std::string& source_file,
    const std::string& algorithm_name,
    const std::string& compile_common_dir,
    AlgorithmVersionInfo& result,
    std::string& compile_error,
    bool update) const
{
    compile_error.clear();
    result = {};
    if (!IsValidPathComponent(algorithm_name)) {
        compile_error = "invalid algorithm name";
        return false;
    }
    if (!std::filesystem::exists(source_file)) {
        compile_error = "source file not found: " + source_file;
        return false;
    }

    const std::filesystem::path root(workspace_root_);
    SqliteMetadataStore store(MetadataDatabasePath(root));
    if (!OpenMetadataStore(root, store, compile_error)) {
        return false;
    }

    const std::filesystem::path staging_root = root / kWorkArea / "staging";
    const std::filesystem::path revisions_rel =
        std::filesystem::path(kWorkArea) / "bin" / "algorithms" / kRevisions;
    const std::filesystem::path revisions_root = root / revisions_rel;
    std::error_code ec;
    std::filesystem::create_directories(staging_root, ec);
    if (ec) {
        compile_error = "failed to create staging root: " + ec.message();
        return false;
    }
    std::filesystem::create_directories(revisions_root, ec);
    if (ec) {
        compile_error = "failed to create revisions root: " + ec.message();
        return false;
    }

    // staging 保留到提交结束，保证同一个 UID 在发布期间也只有一个请求可以使用。
    ScopedDirectoryCleanup staging;
    std::string uid;
    while (staging.path.empty()) {
        uid = GenerateUid();
        const std::filesystem::path candidate = staging_root / uid;
        const bool created = std::filesystem::create_directory(candidate, ec);
        if (ec && ec != std::errc::file_exists) {
            compile_error = "failed to create upload staging: " + ec.message();
            return false;
        }
        if (!created) {
            continue;
        }
        ScopedDirectoryCleanup reservation{candidate};
        const bool already_published = std::filesystem::exists(revisions_root / uid, ec);
        if (ec) {
            compile_error = "failed to check revision path: " + ec.message();
            return false;
        }
        if (!already_published) {
            staging.path.swap(reservation.path);
        }
    }

    const std::filesystem::path build_dir = staging.path / "build";
    const std::filesystem::path log_path = build_dir / "compile.log";
    if (!docker_sandbox::CompileSourceToBinary(source_file,
                                                build_dir,
                                                compile_common_dir,
                                                log_path)) {
        compile_error = ReadTextFile(log_path);
        if (compile_error.empty()) {
            compile_error = "compilation failed";
        }
        return false;
    }

    const std::filesystem::path source_path(source_file);
    const std::filesystem::path source_in_revision =
        std::filesystem::path("source") / source_path.filename();
    const std::filesystem::path compiled_source = build_dir / source_in_revision;
    const uint64_t source_size = std::filesystem::file_size(compiled_source, ec);
    std::string source_sha256;
    if (ec || !ComputeFileSha256(compiled_source, source_sha256)) {
        compile_error = ec ? ec.message() : "failed to compute source hash";
        return false;
    }

    const std::filesystem::path absolute_source =
        std::filesystem::absolute(source_path, ec).lexically_normal();
    const std::string original_path = ec ? source_file : absolute_source.string();

    const std::string timestamp = CurrentUtcTimestamp();
    const std::filesystem::path revision_rel = revisions_rel / uid;

    AlgorithmVersionMetadata metadata;
    metadata.uid = uid;
    metadata.algorithm_name = algorithm_name;
    // 保留旧元数据字段；具体类名由各版本的源码声明。
    metadata.class_name = "PureCCLAlgorithmRegistration::Type";
    metadata.status = "built";
    metadata.source_file = source_path.filename().string();
    metadata.source_path = (revision_rel / source_in_revision).generic_string();
    metadata.original_path = original_path;
    metadata.source_size = source_size;
    metadata.source_sha256 = source_sha256;
    metadata.ingested_at = timestamp;
    metadata.created_at = timestamp;
    metadata.build_status = "built";
    metadata.compiler = "g++";
    metadata.compile_common = compile_common_dir;
    metadata.binary_path = (revision_rel / "runner").generic_string();
    metadata.build_log = (revision_rel / "compile.log").generic_string();
    metadata.built_at = timestamp;

    // 一次 rename 同时发布实际编译的源码、runner 和日志；提交前查询不可见。
    std::filesystem::path revision_path = root / revision_rel;
    std::filesystem::rename(build_dir, revision_path, ec);
    if (ec) {
        compile_error = "failed to publish revision: " + ec.message();
        return false;
    }
    ScopedDirectoryCleanup revision{std::move(revision_path)};
    std::string db_error;
    if (!store.SaveNextVersion(metadata, update, db_error)) {
        compile_error = "failed to save metadata to sqlite: " + db_error;
        return false;
    }
    revision.path.clear(); // SQLite 已持有该 revision，不能再随本次请求清理。

    result.uid = uid;
    result.algorithm_name = metadata.algorithm_name;
    result.version = metadata.version;
    result.source_path = (root / metadata.source_path).lexically_normal().string();
    if (metadata.algorithm_name != algorithm_name) {
        result.renamed_from = algorithm_name;
    }
    return true;
}

bool AlgorithmVersionManager::GetAlgorithmSourcePath(
    const std::string& algorithm_name,
    const std::string& version,
    std::string& source_path,
    std::string& error) const
{
    source_path.clear();
    error.clear();
    if (!IsValidPathComponent(algorithm_name) ||
        (!version.empty() && !IsValidPathComponent(version))) {
        error = "invalid algorithm name or version";
        return false;
    }

    const std::filesystem::path root(workspace_root_);
    SqliteMetadataStore store(MetadataDatabasePath(root));
    AlgorithmVersionMetadata selected;
    if (!OpenMetadataStore(root, store, error) ||
        !FindPublishedVersion(store, algorithm_name, version, selected, error)) {
        return false;
    }

    const std::filesystem::path stored_path(selected.source_path);
    const std::filesystem::path legacy_root = root / kWorkArea / "algorithms";
    const std::filesystem::path revisions_root =
        root / kWorkArea / "bin" / "algorithms" / kRevisions;
    std::filesystem::path resolved;
    // 旧记录中的 source/... 相对于该算法版本目录；新记录相对于 workspace。
    if (!stored_path.empty() && *stored_path.begin() == "source") {
        const std::filesystem::path legacy_version =
            legacy_root / selected.algorithm_name / selected.version;
        ResolveArtifact(legacy_version / stored_path, legacy_root, resolved);
    } else if (!stored_path.empty() &&
               !ResolveArtifact(root / stored_path, revisions_root, resolved)) {
        ResolveArtifact(root / stored_path, legacy_root, resolved);
    }
    if (resolved.empty()) {
        error = "algorithm source is missing or outside the repository: " +
                algorithm_name + " " + selected.version;
        return false;
    }
    source_path = resolved.string();
    return true;
}

bool AlgorithmVersionManager::RunAlgorithm(
    const std::string& input_file,
    const std::string& output_dir,
    const std::string& algorithm_name,
    const std::string& version,
    std::string& error) const
{
    error.clear();
    if (!IsValidPathComponent(algorithm_name)) {
        error = "invalid algorithm name";
        return false;
    }
    if (!version.empty() && !IsValidPathComponent(version)) {
        error = "invalid version";
        return false;
    }

    const std::filesystem::path root(workspace_root_);
    std::error_code ec;

    SqliteMetadataStore store(MetadataDatabasePath(root));
    if (!OpenMetadataStore(root, store, error)) {
        return false;
    }

    // 从 SQLite 元数据中查找指定版本；未指定时选择最新 vN 版本。
    AlgorithmVersionMetadata selected;
    if (!FindPublishedVersion(store, algorithm_name, version, selected, error)) {
        return false;
    }

    if (selected.build_status != "built" || selected.binary_path.empty()) {
        error = "algorithm is not built: " + algorithm_name + " " + selected.version;
        return false;
    }

    const std::filesystem::path stored_runner = root / selected.binary_path;
    if (!std::filesystem::is_regular_file(stored_runner, ec)) {
        error = "algorithm binary not found: " + stored_runner.string();
        return false;
    }

    // 限制元数据中的二进制只能位于 workspace/.pureccl/bin/algorithms 下。
    std::filesystem::path runner_path;
    if (!ResolveArtifact(stored_runner, root / kWorkArea / "bin" / "algorithms", runner_path)) {
        error = "algorithm binary path escapes .pureccl/bin/algorithms: " +
                stored_runner.string();
        return false;
    }

    if (!std::filesystem::exists(input_file, ec)) {
        error = "input file not found: " + input_file;
        return false;
    }

    // 准备本次运行的输出目录并启动算法运行容器。
    const std::filesystem::path abs_output_dir = AbsolutePath(output_dir);
    std::filesystem::create_directories(abs_output_dir, ec);
    if (ec) {
        error = "failed to create output directory: " + ec.message();
        return false;
    }

    const std::filesystem::path log_path = abs_output_dir / "run.log";
    const std::string started_at = CurrentUtcTimestamp();
    const bool run_ok = docker_sandbox::RunAlgorithmBinary(runner_path,
                                                           input_file,
                                                           abs_output_dir,
                                                           log_path);
    if (!run_ok) {
        error = ReadTextFile(log_path);
        if (error.empty()) {
            error = "algorithm run failed";
        }
    }

    AlgorithmRunRecord run;
    run.algorithm_name = algorithm_name;
    run.version = selected.version;
    run.uid = selected.uid;
    run.input_file = input_file;
    run.output_dir = abs_output_dir.string();
    run.runner_path = stored_runner.lexically_normal().string();
    run.status = run_ok ? "success" : "failed";
    run.error = run_ok ? std::string() : error;
    run.started_at = started_at;
    run.finished_at = CurrentUtcTimestamp();
    std::string record_error;
    store.RecordRun(run, record_error);

    return run_ok;
}

bool AlgorithmVersionManager::ListAlgorithms(std::vector<AlgorithmSummary>& algorithms) const
{
    algorithms.clear();

    const std::filesystem::path root(workspace_root_);
    SqliteMetadataStore store(MetadataDatabasePath(root));
    std::string db_error;
    if (!OpenMetadataStore(root, store, db_error)) {
        return false;
    }

    std::vector<AlgorithmVersionMetadata> versions;
    if (!store.ListVersions(versions, db_error)) {
        return false;
    }
    algorithms.reserve(versions.size());
    for (const AlgorithmVersionMetadata& version : versions) {
        AlgorithmSummary summary;
        summary.uid = version.uid;
        summary.algorithm_name = version.algorithm_name;
        summary.version = version.version;
        algorithms.push_back(std::move(summary));
    }

    std::sort(algorithms.begin(), algorithms.end(),
              [](const AlgorithmSummary& lhs, const AlgorithmSummary& rhs) {
                  if (lhs.algorithm_name != rhs.algorithm_name) {
                      return lhs.algorithm_name < rhs.algorithm_name;
                  }
                  const int lhs_version = ParseVersionNumber(lhs.version);
                  const int rhs_version = ParseVersionNumber(rhs.version);
                  if (lhs_version != rhs_version) {
                      return lhs_version < rhs_version;
                  }
                  return lhs.version < rhs.version;
              });

    return true;
}
