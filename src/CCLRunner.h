#pragma once

#include <string>

#include "CCLBase.h"

// 框架运行器：持有 main 传入的输出路径，并在执行用户算法前注入 CCLBase。
class CCLRunner {
public:
    explicit CCLRunner(std::string output_path);

    Status RunAlgorithm(
        const CCLBase& algorithm,
        const TopoContext& topoContext,
        const OpTask& task) const;

private:
    std::string output_path_;
};
