#include "AlgorithmVersionManager.h"

#include <algorithm>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <unordered_set>
#include <utility>
#include <vector>

#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>

#include "AlgorithmUtils.h"

using algorithm_utils::AbsolutePath;
using algorithm_utils::ComputeFileSha256;
using algorithm_utils::CurrentUtcTimestamp;
using algorithm_utils::GenerateUid;
using algorithm_utils::JsonEscape;
using algorithm_utils::ParseVersionNumber;
using algorithm_utils::ReadTextFile;
using algorithm_utils::RunCommand;

namespace {

struct ManifestBuildInfo {
    std::string status;
    std::string compiler;
    std::string compile_common;
    std::string binary;
    std::string log;
    std::string built_at;
};

struct ManifestData {
    std::string uid;
    std::string algorithm;
    std::string class_name;
    std::string version;
    std::string status = "built";
    std::string source_file;
    std::string source_path;
    std::string original_path;
    uint64_t source_size = 0;
    std::string source_sha256;
    std::string ingested_at;
    std::string created_at;
    ManifestBuildInfo build;
};

bool WriteManifest(const std::filesystem::path& manifest_path, const ManifestData& data)
{
    std::ofstream out(manifest_path, std::ios::out | std::ios::trunc);
    if (!out.is_open()) {
        return false;
    }

    out << "{\n"
        << "  \"manifest_version\": 1,\n"
        << "  \"uid\": \"" << JsonEscape(data.uid) << "\",\n"
        << "  \"algorithm\": \"" << JsonEscape(data.algorithm) << "\",\n"
        << "  \"class_name\": \"" << JsonEscape(data.class_name) << "\",\n"
        << "  \"version\": \"" << JsonEscape(data.version) << "\",\n"
        << "  \"status\": \"" << JsonEscape(data.status) << "\",\n"
        << "  \"source\": {\n"
        << "    \"file\": \"" << JsonEscape(data.source_file) << "\",\n"
        << "    \"path\": \"" << JsonEscape(data.source_path) << "\",\n"
        << "    \"original_path\": \"" << JsonEscape(data.original_path) << "\",\n"
        << "    \"size_bytes\": " << data.source_size << ",\n"
        << "    \"sha256\": \"" << JsonEscape(data.source_sha256) << "\",\n"
        << "    \"ingested_at\": \"" << JsonEscape(data.ingested_at) << "\"\n"
        << "  },\n"
        << "  \"created_at\": \"" << JsonEscape(data.created_at) << "\",\n"
        << "  \"build\": {\n"
        << "    \"status\": \"" << JsonEscape(data.build.status) << "\",\n"
        << "    \"compiler\": \"" << JsonEscape(data.build.compiler) << "\",\n"
        << "    \"compile_common\": \"" << JsonEscape(data.build.compile_common) << "\",\n"
        << "    \"binary\": \"" << JsonEscape(data.build.binary) << "\",\n"
        << "    \"log\": \"" << JsonEscape(data.build.log) << "\",\n"
        << "    \"built_at\": \"" << JsonEscape(data.build.built_at) << "\"\n"
        << "  }\n"
        << "}\n";

    return out.good();
}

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

bool CompileSourceToBinary(
    const std::filesystem::path& source_file,
    const std::filesystem::path& build_dir,
    const std::filesystem::path& binary_path,
    const std::string& class_name,
    const std::string& compile_common_dir,
    std::filesystem::path& log_path)
{
    const std::filesystem::path build_source_dir = build_dir / "source";
    const std::filesystem::path obj_dir = build_dir / "obj";
    log_path = build_dir / "compile.log";

    std::error_code ec;
    std::filesystem::remove_all(build_dir, ec);
    ec.clear();
    std::filesystem::create_directories(build_source_dir, ec);
    std::filesystem::create_directories(obj_dir, ec);
    std::filesystem::create_directories(binary_path.parent_path(), ec);
    std::filesystem::remove(binary_path, ec);
    ec.clear();

    {
        std::ofstream log(log_path, std::ios::out | std::ios::trunc);
    }

    const std::filesystem::path build_source_path =
        build_source_dir / std::filesystem::path(source_file).filename();
    std::filesystem::copy_file(source_file,
                               build_source_path,
                               std::filesystem::copy_options::overwrite_existing,
                               ec);
    if (ec) {
        std::ofstream log(log_path, std::ios::out | std::ios::app);
        log << "failed to copy source into build area: " << ec.message() << '\n';
        return false;
    }

    const std::filesystem::path common_dir = AbsolutePath(compile_common_dir);
    const std::filesystem::path abs_build_source = AbsolutePath(build_source_path);
    const std::filesystem::path abs_obj_dir = AbsolutePath(obj_dir);
    const std::filesystem::path abs_binary_path = AbsolutePath(binary_path);

    const std::filesystem::path main_cpp = common_dir / "main.cpp";
    const std::filesystem::path main_obj = abs_obj_dir / "main.o";

    std::vector<std::string> main_cmd = {
        "g++",
        "-std=c++17",
        "-I" + common_dir.string(),
        "-include",
        abs_build_source.string(),
        "-DPURECCL_ALGORITHM_CLASS=" + class_name,
        "-c",
        main_cpp.string(),
        "-o",
        main_obj.string()
    };
    if (!RunCommand(main_cmd, log_path)) {
        return false;
    }

    const std::vector<std::string> common_sources = {
        "CCLBase.cpp", "CCLRunner.cpp", "load_input.cpp"
    };
    for (const std::string& source_name : common_sources) {
        const std::filesystem::path obj_path =
            abs_obj_dir / (std::filesystem::path(source_name).stem().string() + ".o");
        std::vector<std::string> cmd = {
            "g++",
            "-std=c++17",
            "-I" + common_dir.string(),
            "-c",
            (common_dir / source_name).string(),
            "-o",
            obj_path.string()
        };
        if (!RunCommand(cmd, log_path)) {
            return false;
        }
    }

    std::vector<std::string> link_cmd = {
        "g++",
        main_obj.string(),
        (abs_obj_dir / "CCLBase.o").string(),
        (abs_obj_dir / "CCLRunner.o").string(),
        (abs_obj_dir / "load_input.o").string(),
        "-o",
        abs_binary_path.string()
    };
    if (!RunCommand(link_cmd, log_path)) {
        return false;
    }

    return std::filesystem::exists(binary_path, ec);
}

} // namespace

AlgorithmVersionManager::AlgorithmVersionManager(std::string workspace_root)
    : workspace_root_(std::move(workspace_root))
{
}

bool AlgorithmVersionManager::CompileAndMoveAlgorithmIntoRepository(
    const std::string& source_file,
    const std::string& algorithm_name,
    const std::string& class_name,
    const std::string& compile_common_dir,
    AlgorithmVersionInfo& result,
    std::string& compile_error) const
{
    compile_error.clear();
    if (!IsValidPathComponent(algorithm_name)) {
        compile_error = "invalid algorithm name";
        return false;
    }
    if (class_name.empty()) {
        compile_error = "class name is empty";
        return false;
    }
    if (!std::filesystem::exists(source_file)) {
        compile_error = "source file not found: " + source_file;
        return false;
    }

    const std::filesystem::path root(workspace_root_);
    const std::filesystem::path algorithms_root = root / "algorithms";
    std::error_code ec;

    // 1. 解决算法重名：若目录已存在，自动追加 (1)、(2)... 后缀。
    std::string final_algorithm_name = algorithm_name;
    int name_suffix = 0;
    while (std::filesystem::exists(algorithms_root / final_algorithm_name, ec)) {
        ec.clear();
        ++name_suffix;
        final_algorithm_name =
            algorithm_name + "(" + std::to_string(name_suffix) + ")";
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
        std::filesystem::path("build") / "algorithms" / final_algorithm_name / version;
    const std::filesystem::path build_dir = root / build_rel;
    const std::filesystem::path binary_rel =
        std::filesystem::path("bin") / "algorithms" / final_algorithm_name / version / "runner";
    const std::filesystem::path binary_path = root / binary_rel;

    std::filesystem::path log_path;
    if (!CompileSourceToBinary(source_file,
                               build_dir,
                               binary_path,
                               class_name,
                               compile_common_dir,
                               log_path)) {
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
    std::vector<AlgorithmSummary> existing_algorithms;
    ListAlgorithms(existing_algorithms);
    for (const AlgorithmSummary& algorithm : existing_algorithms) {
        if (!algorithm.uid.empty()) {
            used_uids.insert(algorithm.uid);
        }
    }
    const std::string uid = GenerateUid(used_uids);
    const std::string timestamp = CurrentUtcTimestamp();

    ManifestData manifest;
    manifest.uid = uid;
    manifest.algorithm = final_algorithm_name;
    manifest.class_name = class_name;
    manifest.version = version;
    manifest.status = "built";
    manifest.source_file = source_path.filename().string();
    manifest.source_path = "source/" + manifest.source_file;
    manifest.original_path = original_path;
    manifest.source_size = source_size;
    manifest.source_sha256 = source_sha256;
    manifest.ingested_at = timestamp;
    manifest.created_at = timestamp;
    manifest.build.status = "built";
    manifest.build.compiler = "g++";
    manifest.build.compile_common = compile_common_dir;
    manifest.build.binary = binary_rel.generic_string();
    manifest.build.log = (build_rel / "compile.log").generic_string();
    manifest.build.built_at = timestamp;

    const std::filesystem::path manifest_path = version_dir / "manifest.json";
    if (!WriteManifest(manifest_path, manifest)) {
        compile_error = "failed to write manifest";
        std::filesystem::remove_all(version_dir, ec);
        CleanupBinaryArtifacts(binary_path);
        return false;
    }

    result.uid = uid;
    result.algorithm_name = final_algorithm_name;
    result.version = version;
    result.source_path = target_file.lexically_normal().string();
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
    const std::filesystem::path algorithm_dir = root / "algorithms" / algorithm_name;
    std::error_code ec;

    // 1. 确定版本号；未指定版本时选择最新 vN 版本。
    std::string selected_version = version;
    if (selected_version.empty()) {
        int max_version = 0;
        if (std::filesystem::exists(algorithm_dir, ec)) {
            for (const auto& entry :
                 std::filesystem::directory_iterator(algorithm_dir, ec)) {
                if (!entry.is_directory(ec)) {
                    continue;
                }
                const int version_number =
                    ParseVersionNumber(entry.path().filename().string());
                if (version_number > max_version) {
                    max_version = version_number;
                }
            }
        }
        if (max_version == 0) {
            error = "no available algorithm version for " + algorithm_name;
            return false;
        }
        selected_version = "v" + std::to_string(max_version);
    }

    // 2. 从 manifest 中读取构建状态和二进制路径。
    const std::filesystem::path version_dir = algorithm_dir / selected_version;
    const std::filesystem::path manifest_path = version_dir / "manifest.json";
    if (!std::filesystem::exists(manifest_path, ec)) {
        error = "manifest not found: " + manifest_path.string();
        return false;
    }

    std::string build_status;
    std::string binary_rel;
    try {
        boost::property_tree::ptree manifest;
        boost::property_tree::read_json(manifest_path.string(), manifest);
        build_status = manifest.get<std::string>("build.status", "");
        binary_rel = manifest.get<std::string>("build.binary", "");
    } catch (const std::exception& ex) {
        error = std::string("failed to read manifest: ") + ex.what();
        return false;
    }

    if (build_status != "built" || binary_rel.empty()) {
        error = "algorithm is not built: " + algorithm_name + " " + selected_version;
        return false;
    }

    const std::filesystem::path runner_path = root / binary_rel;
    if (!std::filesystem::exists(runner_path, ec)) {
        error = "algorithm binary not found: " + runner_path.string();
        return false;
    }

    if (!std::filesystem::exists(input_file, ec)) {
        error = "input file not found: " + input_file;
        return false;
    }

    // 3. 准备输出目录并启动算法二进制。
    const std::filesystem::path abs_output_dir = AbsolutePath(output_dir);
    std::filesystem::create_directories(abs_output_dir, ec);
    if (ec) {
        error = "failed to create output directory: " + ec.message();
        return false;
    }

    const std::filesystem::path log_path = abs_output_dir / "run.log";
    const std::filesystem::path abs_input = AbsolutePath(input_file);
    const std::filesystem::path abs_runner = AbsolutePath(runner_path);

    std::vector<std::string> args = {
        abs_runner.string(),
        "-i",
        abs_input.string(),
        "-o",
        abs_output_dir.string()
    };

    if (!RunCommand(args, log_path)) {
        error = ReadTextFile(log_path);
        if (error.empty()) {
            error = "algorithm run failed";
        }
        return false;
    }
    return true;
}

bool AlgorithmVersionManager::ListAlgorithms(std::vector<AlgorithmSummary>& algorithms) const
{
    algorithms.clear();

    const std::filesystem::path algorithms_root =
        std::filesystem::path(workspace_root_) / "algorithms";
    std::error_code ec;
    if (!std::filesystem::exists(algorithms_root, ec)) {
        return true;
    }

    for (const auto& algorithm_entry :
         std::filesystem::directory_iterator(algorithms_root, ec)) {
        if (ec) {
            return false;
        }
        if (!algorithm_entry.is_directory(ec)) {
            continue;
        }

        for (const auto& version_entry :
             std::filesystem::directory_iterator(algorithm_entry.path(), ec)) {
            if (ec) {
                return false;
            }
            if (!version_entry.is_directory(ec)) {
                continue;
            }

            const std::filesystem::path manifest_path = version_entry.path() / "manifest.json";
            if (!std::filesystem::exists(manifest_path, ec)) {
                continue;
            }

            try {
                boost::property_tree::ptree root;
                boost::property_tree::read_json(manifest_path.string(), root);
                AlgorithmSummary summary;
                summary.uid = root.get<std::string>("uid", "");
                summary.algorithm_name = root.get<std::string>("algorithm", "");
                summary.version = root.get<std::string>("version", "");
                algorithms.push_back(std::move(summary));
            } catch (const std::exception&) {
                continue;
            }
        }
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
