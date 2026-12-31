// main.cpp
// 算法版本管理器入口。
// 通过运行参数选择本次操作：
//   run     : 运行算法
//   upload  : 上传/管理算法

#include <cstdint>
#include <iostream>
#include <limits>
#include <string>

#include "AlgorithmVersionManager.h"

namespace {

struct RunOptions {
    std::string input_file;
    std::string output_dir;
    std::string algorithm_name;
    std::string version;
    std::string workspace_root = ".";
    bool enable_buffer = false;
    uint64_t buffer_size = 0;
    bool buffer_size_set = false;
};

bool ParseUint64(const std::string& text, uint64_t& value)
{
    if (text.empty()) {
        return false;
    }
    uint64_t result = 0;
    for (char ch : text) {
        if (ch < '0' || ch > '9') {
            return false;
        }
        const uint64_t digit = static_cast<uint64_t>(ch - '0');
        if (result > (std::numeric_limits<uint64_t>::max() - digit) / 10) {
            return false;
        }
        result = result * 10 + digit;
    }
    value = result;
    return true;
}

struct UploadOptions {
    std::string source_file;
    std::string algorithm_name;
    std::string workspace_root = ".";
    std::string compile_common_dir = "src/compile_common";
    bool update = false;
};

bool TakeValue(int argc, char* argv[], int& index, const std::string& arg, std::string& value)
{
    if (index + 1 >= argc) {
        std::cerr << "missing value for " << arg << '\n';
        return false;
    }
    value = argv[++index];
    return true;
}

} // namespace

int main(int argc, char* argv[])
{
    std::string mode;
    RunOptions run_options;
    UploadOptions upload_options;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        std::string value;

        // 模式选择：支持子命令或 --mode。
        if (arg == "run" || arg == "--run") {
            mode = "run";
        } else if (arg == "upload" || arg == "manage" ||
                   arg == "--upload" || arg == "--manage") {
            mode = "upload";
        } else if (arg == "-m" || arg == "--mode") {
            if (!TakeValue(argc, argv, i, arg, mode)) {
                return 2;
            }
        }
        // 运行算法参数。
        else if (arg == "-i" || arg == "--input") {
            if (!TakeValue(argc, argv, i, arg, run_options.input_file)) {
                return 2;
            }
        } else if (arg == "-o" || arg == "--output") {
            if (!TakeValue(argc, argv, i, arg, run_options.output_dir)) {
                return 2;
            }
        } else if (arg == "-n" || arg == "--name" || arg == "--algorithm") {
            if (!TakeValue(argc, argv, i, arg, run_options.algorithm_name)) {
                return 2;
            }
            upload_options.algorithm_name = run_options.algorithm_name;
        } else if (arg == "-v" || arg == "--version") {
            if (!TakeValue(argc, argv, i, arg, run_options.version)) {
                return 2;
            }
        } else if (arg == "--enable-buffer") {
            run_options.enable_buffer = true;
        } else if (arg == "--buffer-size") {
            std::string buffer_size_text;
            if (!TakeValue(argc, argv, i, arg, buffer_size_text)) {
                return 2;
            }
            if (!ParseUint64(buffer_size_text, run_options.buffer_size) ||
                run_options.buffer_size == 0) {
                std::cerr << "invalid --buffer-size value: " << buffer_size_text << '\n';
                return 2;
            }
            run_options.buffer_size_set = true;
        }
        // 上传/管理算法参数。
        else if (arg == "-f" || arg == "--file" || arg == "--source") {
            if (!TakeValue(argc, argv, i, arg, upload_options.source_file)) {
                return 2;
            }
        } else if (arg == "-w" || arg == "--workspace") {
            if (!TakeValue(argc, argv, i, arg, run_options.workspace_root)) {
                return 2;
            }
            upload_options.workspace_root = run_options.workspace_root;
        } else if (arg == "-p" || arg == "--compile-common" ||
                   arg == "--compile-common-dir") {
            if (!TakeValue(argc, argv, i, arg, upload_options.compile_common_dir)) {
                return 2;
            }
        } else if (arg == "--update" || arg == "-u") {
            upload_options.update = true;
        } else {
            std::cerr << "unknown argument: " << arg << '\n';
            return 2;
        }
    }

    if (mode == "run") {
        if (run_options.buffer_size_set && !run_options.enable_buffer) {
            std::cerr << "--buffer-size requires --enable-buffer\n";
            return 2;
        }
        if (run_options.input_file.empty() || run_options.output_dir.empty() ||
            run_options.algorithm_name.empty()) {
            std::cerr << "usage: " << argv[0]
                      << " run -i <input.json> -o <output_dir> -n <algorithm> [-v <version>]"
                      << " [-w <workspace_root>] [--enable-buffer]"
                      << " [--buffer-size <bytes>]\n";
            return 2;
        }

        AlgorithmVersionManager manager(run_options.workspace_root);
        std::string error;
        if (!manager.RunAlgorithm(run_options.input_file,
                                  run_options.output_dir,
                                  run_options.algorithm_name,
                                  run_options.version,
                                  run_options.enable_buffer,
                                  run_options.buffer_size,
                                  error)) {
            std::cerr << "run failed:\n" << error << '\n';
            return 1;
        }

        std::cout << "run success: algorithm=" << run_options.algorithm_name
                  << " version="
                  << (run_options.version.empty() ? "latest" : run_options.version)
                  << " output=" << run_options.output_dir << '\n';
        return 0;
    }

    if (mode == "upload") {
        if (upload_options.source_file.empty() || upload_options.algorithm_name.empty()) {
            std::cerr << "usage: " << argv[0]
                      << " upload -f <source_file> -n <algorithm>"
                      << " [-w <workspace_root>] [-p <compile_common_dir>]"
                      << " [--update]\n";
            return 2;
        }

        AlgorithmVersionManager manager(upload_options.workspace_root);
        AlgorithmVersionInfo info;
        std::string compile_error;
        if (!manager.CompileAndMoveAlgorithmIntoRepository(
                upload_options.source_file,
                upload_options.algorithm_name,
                upload_options.compile_common_dir,
                info,
                compile_error,
                upload_options.update)) {
            std::cerr << "upload failed:\n" << compile_error << '\n';
            return 1;
        }

        if (!info.renamed_from.empty()) {
            std::cerr << "notice: algorithm name '" << info.renamed_from
                      << "' already exists, renamed to '" << info.algorithm_name
                      << "'\n";
        }

        std::cout << "upload success:"
                  << " algorithm=" << info.algorithm_name
                  << " version=" << info.version
                  << " uid=" << info.uid
                  << " source=" << info.source_path << '\n';
        return 0;
    }

    std::cerr << "usage: " << argv[0]
              << " <run|upload> [options]\n";
    return 2;
}
