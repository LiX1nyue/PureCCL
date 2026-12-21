// main.cpp
// 算法版本管理器入口。
// 通过运行参数选择本次操作：
//   run     : 运行算法
//   upload  : 上传/管理算法

#include <iostream>
#include <string>

#include "AlgorithmVersionManager.h"

namespace {

struct RunOptions {
    std::string input_file;
    std::string output_dir;
    std::string algorithm_name;
    std::string version;
    std::string workspace_root = ".";
};

struct UploadOptions {
    std::string source_file;
    std::string algorithm_name;
    std::string class_name;
    std::string workspace_root = ".";
    std::string compile_common_dir = "src/compile_common";
};

} // namespace

int main(int argc, char* argv[])
{
    std::string mode;
    RunOptions run_options;
    UploadOptions upload_options;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];

        // 模式选择：支持子命令或 --mode。
        if (arg == "run" || arg == "--run") {
            mode = "run";
        } else if (arg == "upload" || arg == "manage" ||
                   arg == "--upload" || arg == "--manage") {
            mode = "upload";
        } else if (arg == "-m" || arg == "--mode") {
            mode = argv[++i];
        }
        // 运行算法参数。
        else if (arg == "-i" || arg == "--input") {
            run_options.input_file = argv[++i];
        } else if (arg == "-o" || arg == "--output") {
            run_options.output_dir = argv[++i];
        } else if (arg == "-n" || arg == "--name" || arg == "--algorithm") {
            run_options.algorithm_name = argv[++i];
            upload_options.algorithm_name = run_options.algorithm_name;
        } else if (arg == "-v" || arg == "--version") {
            run_options.version = argv[++i];
        }
        // 上传/管理算法参数。
        else if (arg == "-f" || arg == "--file" || arg == "--source") {
            upload_options.source_file = argv[++i];
        } else if (arg == "-c" || arg == "--class") {
            upload_options.class_name = argv[++i];
        } else if (arg == "-w" || arg == "--workspace") {
            run_options.workspace_root = argv[++i];
            upload_options.workspace_root = run_options.workspace_root;
        } else if (arg == "-p" || arg == "--compile-common" ||
                   arg == "--compile-common-dir") {
            upload_options.compile_common_dir = argv[++i];
        }
    }

    if (mode == "run") {
        AlgorithmVersionManager manager(run_options.workspace_root);
        std::string error;
        if (!manager.RunAlgorithm(run_options.input_file,
                                  run_options.output_dir,
                                  run_options.algorithm_name,
                                  run_options.version,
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
        AlgorithmVersionManager manager(upload_options.workspace_root);
        AlgorithmVersionInfo info;
        std::string compile_error;
        if (!manager.CompileAndMoveAlgorithmIntoRepository(
                upload_options.source_file,
                upload_options.algorithm_name,
                upload_options.class_name,
                upload_options.compile_common_dir,
                info,
                compile_error)) {
            std::cerr << "upload failed:\n" << compile_error << '\n';
            return 1;
        }

        std::cout << "upload success:"
                  << " algorithm=" << info.algorithm_name
                  << " version=" << info.version
                  << " uid=" << info.uid
                  << " source=" << info.source_path << '\n';
        return 0;
    }

    return 0;
}
