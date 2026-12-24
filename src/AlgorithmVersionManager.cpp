#include "AlgorithmVersionManager.h"

#include <algorithm>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <system_error>
#include <unordered_set>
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

bool IsValidPathComponent(const std::string& value)
{
    if (value.empty() || value == "." || value == "..") {
        return false;
    }
    return value.find('/') == std::string::npos &&
           value.find('\\') == std::string::npos;
}

void CleanupBinaryArtifacts(const std::filesystem::path& binary_path)
{
    std::error_code ec;
    std::filesystem::remove(binary_path, ec);
    std::filesystem::remove(binary_path.parent_path(), ec);
    std::filesystem::remove(binary_path.parent_path().parent_path(), ec);
}

std::filesystem::path MetadataDatabasePath(const std::filesystem::path& root)
{
    return root / kWorkArea / "metadata.db";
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
    std::error_code ec;
    if (!std::filesystem::exists(algorithms_root, ec)) {
        return;
    }

    for (const auto& algorithm_entry :
         std::filesystem::directory_iterator(algorithms_root, ec)) {
        if (ec) {
            return;
        }
        if (!algorithm_entry.is_directory(ec)) {
            continue;
        }
        for (const auto& version_entry :
             std::filesystem::directory_iterator(algorithm_entry.path(), ec)) {
            if (ec) {
                return;
            }
            if (!version_entry.is_directory(ec)) {
                continue;
            }
            const std::filesystem::path manifest_path =
                version_entry.path() / "manifest.json";
            if (!std::filesystem::exists(manifest_path, ec)) {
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

    std::vector<AlgorithmVersionMetadata> manifest_versions;
    CollectManifestVersions(root / kWorkArea / "algorithms", manifest_versions);
    if (!store.ImportLegacyVersions(manifest_versions, error)) {
        error = "failed to import legacy metadata: " + error;
        return false;
    }
    return true;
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
    if (!IsValidPathComponent(algorithm_name)) {
        compile_error = "invalid algorithm name";
        return false;
    }
    if (!std::filesystem::exists(source_file)) {
        compile_error = "source file not found: " + source_file;
        return false;
    }

    const std::filesystem::path root(workspace_root_);
    const std::filesystem::path algorithms_root = root / kWorkArea / "algorithms";
    std::error_code ec;

    SqliteMetadataStore store(MetadataDatabasePath(root));
    if (!OpenMetadataStore(root, store, compile_error)) {
        return false;
    }

    // 1. 解决算法重名：update 模式下保留原名以追加版本；
    //    否则若目录已存在，自动追加 (1)、(2)... 后缀。
    std::string final_algorithm_name = algorithm_name;
    if (!update) {
        int name_suffix = 0;
        while (std::filesystem::exists(algorithms_root / final_algorithm_name, ec)) {
            ec.clear();
            ++name_suffix;
            final_algorithm_name =
                algorithm_name + "(" + std::to_string(name_suffix) + ")";
        }
    }
    const std::filesystem::path algorithm_dir = algorithms_root / final_algorithm_name;

    // 2. 分配目标版本号（编译成功后才会真正创建该入库目录）。
    int max_version = 0;
    if (std::filesystem::exists(algorithm_dir, ec)) {
        for (const auto& entry : std::filesystem::directory_iterator(algorithm_dir, ec)) {
            if (!entry.is_directory(ec)) {
                continue;
            }
            const int version_number = ParseVersionNumber(entry.path().filename().string());
            if (version_number > max_version) {
                max_version = version_number;
            }
        }
    }
    const std::string version = "v" + std::to_string(max_version + 1);

    // 3. 先复制源码到编译区域并编译生成二进制；失败时直接返回编译报错，不入库。
    const std::filesystem::path build_rel =
        std::filesystem::path(kWorkArea) / "build" / "algorithms" /
        final_algorithm_name / version;
    const std::filesystem::path build_dir = root / build_rel;
    const std::filesystem::path binary_rel =
        std::filesystem::path(kWorkArea) / "bin" / "algorithms" /
        final_algorithm_name / version / "runner";
    const std::filesystem::path binary_path = root / binary_rel;

    const std::filesystem::path log_path = build_dir / "compile.log";
    if (!docker_sandbox::CompileSourceToBinary(source_file,
                                               build_dir,
                                               compile_common_dir,
                                               log_path,
                                               binary_path)) {
        compile_error = ReadTextFile(log_path);
        if (compile_error.empty()) {
            compile_error = "compilation failed";
        }
        CleanupBinaryArtifacts(binary_path);
        return false;
    }

    // 3. 编译成功后再将源码移动入库。
    const std::filesystem::path version_dir = algorithm_dir / version;
    const std::filesystem::path source_path(source_file);
    const std::filesystem::path target_dir = version_dir / "source";
    const std::filesystem::path target_file = target_dir / source_path.filename();

    std::filesystem::create_directories(target_dir, ec);
    if (ec) {
        compile_error = ec.message();
        CleanupBinaryArtifacts(binary_path);
        return false;
    }
    std::filesystem::copy_file(source_path, target_file, ec);
    if (ec) {
        compile_error = ec.message();
        std::filesystem::remove_all(version_dir, ec);
        CleanupBinaryArtifacts(binary_path);
        return false;
    }

    const uint64_t source_size = std::filesystem::file_size(target_file, ec);
    std::string source_sha256;
    if (ec || !ComputeFileSha256(target_file, source_sha256)) {
        compile_error = ec ? ec.message() : "failed to compute source hash";
        std::filesystem::remove_all(version_dir, ec);
        CleanupBinaryArtifacts(binary_path);
        return false;
    }

    const std::filesystem::path absolute_source =
        std::filesystem::absolute(source_path, ec).lexically_normal();
    const std::string original_path = ec ? source_file : absolute_source.string();

    std::unordered_set<std::string> used_uids;
    std::vector<AlgorithmVersionMetadata> existing_versions;
    std::string db_error;
    if (!store.ListVersions(existing_versions, db_error)) {
        compile_error = "failed to list metadata: " + db_error;
        std::filesystem::remove_all(version_dir, ec);
        CleanupBinaryArtifacts(binary_path);
        return false;
    }
    for (const AlgorithmVersionMetadata& existing : existing_versions) {
        if (!existing.uid.empty()) {
            used_uids.insert(existing.uid);
        }
    }
    const std::string uid = GenerateUid(used_uids);
    const std::string timestamp = CurrentUtcTimestamp();

    AlgorithmVersionMetadata metadata;
    metadata.uid = uid;
    metadata.algorithm_name = final_algorithm_name;
    // 保留旧元数据字段；具体类名由各版本的源码声明。
    metadata.class_name = "PureCCLAlgorithmRegistration::Type";
    metadata.version = version;
    metadata.status = "built";
    metadata.source_file = source_path.filename().string();
    metadata.source_path = "source/" + metadata.source_file;
    metadata.original_path = original_path;
    metadata.source_size = source_size;
    metadata.source_sha256 = source_sha256;
    metadata.ingested_at = timestamp;
    metadata.created_at = timestamp;
    metadata.build_status = "built";
    metadata.compiler = "g++";
    metadata.compile_common = compile_common_dir;
    metadata.binary_path = binary_rel.generic_string();
    metadata.build_log = (build_rel / "compile.log").generic_string();
    metadata.built_at = timestamp;

    if (!store.SaveVersion(metadata, db_error)) {
        compile_error = "failed to save metadata to sqlite: " + db_error;
        std::filesystem::remove_all(version_dir, ec);
        CleanupBinaryArtifacts(binary_path);
        return false;
    }

    result.uid = uid;
    result.algorithm_name = final_algorithm_name;
    result.version = version;
    result.source_path = target_file.lexically_normal().string();
    if (final_algorithm_name != algorithm_name) {
        result.renamed_from = algorithm_name;
    }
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

    // 1. 从 SQLite 元数据中查找指定版本；未指定时选择最新 vN 版本。
    AlgorithmVersionMetadata selected;
    bool found = false;
    std::string db_error;
    if (version.empty()) {
        if (!store.FindLatestVersion(algorithm_name, selected, found, db_error)) {
            error = "failed to query metadata: " + db_error;
            return false;
        }
        if (!found) {
            error = "no available algorithm version for " + algorithm_name;
            return false;
        }
    } else {
        if (!store.FindVersion(algorithm_name, version, selected, found, db_error)) {
            error = "failed to query metadata: " + db_error;
            return false;
        }
        if (!found) {
            error = "algorithm version not found: " + algorithm_name + " " + version;
            return false;
        }
    }

    if (selected.build_status != "built" || selected.binary_path.empty()) {
        error = "algorithm is not built: " + algorithm_name + " " + selected.version;
        return false;
    }

    const std::filesystem::path runner_path = root / selected.binary_path;
    if (!std::filesystem::exists(runner_path, ec)) {
        error = "algorithm binary not found: " + runner_path.string();
        return false;
    }

    // 限制元数据中的二进制只能位于 workspace/.pureccl/bin/algorithms 下。
    const std::filesystem::path abs_bin_root =
        AbsolutePath(root / kWorkArea / "bin" / "algorithms");
    const std::filesystem::path abs_runner = AbsolutePath(runner_path);
    const std::filesystem::path rel_runner =
        std::filesystem::relative(abs_runner, abs_bin_root, ec);
    if (ec || rel_runner.empty() || rel_runner.is_absolute() ||
        rel_runner.native().rfind("..", 0) == 0) {
        error = "algorithm binary path escapes .pureccl/bin/algorithms: " +
                runner_path.string();
        return false;
    }

    if (!std::filesystem::exists(input_file, ec)) {
        error = "input file not found: " + input_file;
        return false;
    }

    // 3. 准备输出目录并启动算法运行容器。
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
    run.runner_path = runner_path.lexically_normal().string();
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
