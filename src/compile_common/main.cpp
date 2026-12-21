// main.cpp
// 简化版 HCCL 算法框架内层二进制入口。
// 一次运行读取完整输入，顺序处理 taskList 中的全部 ops，
// 并在 -o 指定的输出目录下为每个 op 生成独立的 flows CSV。
//
// 编译该入口时必须通过编译参数固定算法类型，并让该类定义可见：
//   -DPURECCL_ALGORITHM_CLASS=<算法类名> [-include <用户算法源码>]

#include <cctype>
#include <exception>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

#include "CCLRunner.h"
#include "load_input.h"

#ifndef PURECCL_ALGORITHM_CLASS
#error "PURECCL_ALGORITHM_CLASS must be defined when compiling the algorithm binary"
#endif

namespace {

std::string SanitizeName(const std::string& name)
{
    std::string result;
    result.reserve(name.size());
    for (char ch : name) {
        const unsigned char uch = static_cast<unsigned char>(ch);
        if (std::isalnum(uch) || ch == '_' || ch == '-') {
            result.push_back(ch);
        } else {
            result.push_back('_');
        }
    }
    return result.empty() ? "unknown" : result;
}

std::string MakeOpCsvPath(const std::string& output_dir, size_t index, const OpTask& task)
{
    std::ostringstream file_name;
    file_name << "op_" << std::setw(3) << std::setfill('0') << index << '_'
              << SanitizeName(task.op) << ".csv";
    return (std::filesystem::path(output_dir) / file_name.str()).string();
}

} // namespace

int main(int argc, char* argv[])
{
    std::string input_path;
    std::string output_dir;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "-i" || arg == "--input") {
            if (i + 1 >= argc) {
                std::cerr << "missing value for " << arg << '\n';
                return 2;
            }
            input_path = argv[++i];
        } else if (arg == "-o" || arg == "--output") {
            if (i + 1 >= argc) {
                std::cerr << "missing value for " << arg << '\n';
                return 2;
            }
            output_dir = argv[++i];
        } else {
            std::cerr << "unknown argument: " << arg << '\n';
            return 2;
        }
    }

    if (input_path.empty() || output_dir.empty()) {
        std::cerr << "usage: " << argv[0] << " -i <input.json> -o <output_dir>\n";
        return 2;
    }

    TopoContext topoContext;
    std::vector<OpTask> taskList;
    try {
        if (!loadinput(input_path, topoContext, taskList)) {
            std::cerr << "failed to load input: " << input_path << '\n';
            return 2;
        }
    } catch (const std::exception& ex) {
        std::cerr << "failed to load input " << input_path << ": " << ex.what() << '\n';
        return 2;
    }

    if (taskList.empty()) {
        std::cerr << "no ops found in input: " << input_path << '\n';
        return 2;
    }

    std::error_code ec;
    std::filesystem::create_directories(output_dir, ec);
    if (ec || !std::filesystem::is_directory(output_dir)) {
        std::cerr << "failed to prepare output directory: " << output_dir << '\n';
        return 2;
    }

    bool all_ok = true;
    for (size_t i = 0; i < taskList.size(); ++i) {
        const OpTask& task = taskList[i];
        const std::string csv_path = MakeOpCsvPath(output_dir, i, task);

        // 每个 op 使用新的算法实例，隔离流矩阵和 flow_id 状态。
        auto algorithm = std::make_unique<PURECCL_ALGORITHM_CLASS>();
        CCLRunner runner(csv_path);
        Status status = runner.RunAlgorithm(*algorithm, topoContext, task);
        if (status != Status::kOk) {
            std::cerr << "op " << i << " (" << task.op << ") failed with status "
                      << static_cast<int32_t>(status) << '\n';
            all_ok = false;
        }
    }

    return all_ok ? 0 : 1;
}
