#include "CCLRunner.h"

#include <utility>

CCLRunner::CCLRunner(std::string output_path)
    : output_path_(std::move(output_path))
{
}

Status CCLRunner::RunAlgorithm(
    const CCLBase& algorithm,
    const TopoContext& topoContext,
    const OpTask& task) const
{
    algorithm.SetTaskContext(task);
    algorithm.SetOutputPath(output_path_);
    return algorithm.Run(topoContext, task);
}
