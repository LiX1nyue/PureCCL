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
    algorithm.SetOutputPath(output_path_);
    if (!algorithm.SetTaskContext(topoContext, task)) {
        return algorithm.ReportError("task rank list is empty, contains duplicate ranks, or references a rank missing from the topology");
    }
    return algorithm.Run(topoContext, task);
}
