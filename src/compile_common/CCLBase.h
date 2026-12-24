#pragma once

#include <cstddef>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "CCLTypes.h"

class CCLRunner;

// 返回数据类型对应的元素字节数；未知类型返回 0。
uint64_t GetElementSize(const std::string& data_type);

class CCLBase {
public:
    virtual ~CCLBase() = default;

    // 提交一条数据搬运/归约请求，在流矩阵中追加一条流，并按 rank 建立前后依赖。
    // 会校验请求类型、rank、数据类型、归约操作、数据大小和偏移范围。
    virtual Status ExucuteDataTransfer(
        const TopoContext& topoContext,
        const Request& request
    ) const;

    // 将当前流矩阵以 flows CSV 格式落盘到框架注入的输出路径。
    // 用户算法只能调用本接口；输出路径由 main 通过 CCLRunner 指定。
    // 成功返回 0，失败返回 -1。
    virtual int OutputFlowCSV() const;

    // 将算法错误打印到 stderr，并写入与 CSV 同名的 .log 文件；始终返回 kError。
    // 例如 op_002_allreduce.csv 对应 op_002_allreduce.log。
    Status ReportError(const std::string& message) const;

    // 算法整体执行入口，用户算法只需实现本函数（例如编排 ring allreduce）。
    // 要求：算法所需的数据搬运/归约必须通过 ExucuteDataTransfer() 提交，
    // 最终流矩阵必须通过 OutputFlowCSV() 落盘；禁止自行构造 FlowMatrix 或直接写文件。
    virtual Status Run(
        const TopoContext& topoContext,
        const OpTask& task
    ) const = 0;

    // 当前已生成的流矩阵（只读）。
    const FlowMatrix& GetFlowMatrix() const
    {
        return flow_matrix_;
    }

private:
    friend class CCLRunner;

    // 仅框架运行器可设置输出路径。
    void SetOutputPath(const std::string& output_path) const
    {
        output_path_ = output_path;
    }

    // 仅框架运行器可注入当前任务的上下文，用于校验 rank 与内存范围。
    void SetTaskContext(const OpTask& task) const
    {
        has_task_context_ = true;
        task_data_size_ = task.data_size;
        allowed_ranks_.clear();
        allowed_ranks_.insert(task.rankIds.begin(), task.rankIds.end());
    }

    mutable std::string output_path_;
    mutable FlowMatrix flow_matrix_;
    // 每个 rank 最近一条涉及的流在 flow_matrix_.flows 中的下标，用于连接依赖。
    mutable std::unordered_map<uint32_t, size_t> last_flow_index_by_rank_;
    mutable bool has_task_context_ = false;
    mutable uint64_t task_data_size_ = 0;
    mutable std::unordered_set<uint32_t> allowed_ranks_;
    mutable uint64_t next_flow_id_ = 0;
};
