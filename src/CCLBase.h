#pragma once

#include "CCLTypes.h"

// 返回数据类型对应的元素字节数；未知类型返回 0。
uint64_t GetElementSize(const std::string& data_type);

class CCLBase {
public:
    virtual ~CCLBase() = default;

    virtual Status ExucuteDataTransfer(
        const TopoContext& topoContext,
        const Request& request
    ) const = 0;

    // 增加输出路径参数，否则用户实现无法知道写到哪里
    virtual int OutputFlowCSV() const = 0;

    // 算法整体执行入口，用户算法只需实现本函数（例如编排 ring allreduce）。
    // 要求：算法所需的数据搬运/归约必须通过 ExucuteDataTransfer() 提交，
    // 最终流矩阵必须通过 OutputFlowCSV() 落盘；禁止自行构造 FlowMatrix 或直接写文件。
    virtual Status Run(
        const TopoContext& topoContext,
        const OpTask& task
    ) const = 0;
};
