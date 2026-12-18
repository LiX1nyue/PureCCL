// main.cpp
// 简化版 HCCL 算法框架入口。

#include <string>
#include <vector>

#include "CCLRunner.h"
#include "load_input.h"

int main(int argc, char* argv[])
{
    std::string input_path;
    std::string output_path;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "-i" || arg == "--input") {
            input_path = argv[++i];
        } else if (arg == "-o" || arg == "--output") {
            output_path = argv[++i];
        }
    }

    TopoContext topoContext;
    std::vector<OpTask> taskList;
    loadinput(input_path, topoContext, taskList);

    // 输出路径只由 main 指定，后续加载算法后通过 runner.RunAlgorithm(...) 执行。
    CCLRunner runner(output_path);
    (void)runner;
    return 0;
}
