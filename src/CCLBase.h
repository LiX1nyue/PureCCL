#pragma once

#include <cstddef>
#include <string>
#include <unordered_map>

#include "CCLTypes.h"

class CCLRunner;

// 返回数据类型对应的元素字节数；未知类型返回 0。
uint64_t GetElementSize(const std::string& data_type);

class CCLBase {
public:
    virtual ~CCLBase() = default;

    // 提交一条数据搬运/归约请求，在流矩阵中追加一条流，并按 rank 建立前后依赖。
    // 当前假设调用方传入的请求数据均合法，不做拓扑/数据合法性校验（见 安全性存疑文件.md）。
    virtual Status ExucuteDataTransfer(
        const TopoContext& topoContext,
        const Request& request
    ) const;

    // 将当前流矩阵以 flows CSV 格式落盘到框架注入的输出路径。
    // 用户算法只能调用本接口；输出路径由 main 通过 CCLRunner 指定。
    // 成功返回 0，失败返回 -1。
    virtual int OutputFlowCSV() const;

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

    int WriteFlowCSV(const std::string& file_path) const;

    mutable std::string output_path_;
    mutable FlowMatrix flow_matrix_;
    // 每个 rank 最近一条涉及的流在 flow_matrix_.flows 中的下标，用于连接依赖。
    mutable std::unordered_map<uint32_t, size_t> last_flow_index_by_rank_;
    mutable uint64_t next_flow_id_ = 0;
};
