// 算法思路：递归倍增 AllReduce。第 k 轮（从 0 开始），列表位置 i 与 i ^ (1 << k) 配对。
// 每对先将一端的结果归约到另一端，再把合并结果写回，使双方覆盖的输入 rank 数翻倍。
// N 个 rank 经过 log2(N) 轮都得到完整结果，无需单独广播；本实现要求 N 至少为 2 且为 2 的幂。

#include "CCLBase.h"

#include <cstddef>
#include <cstdint>
#include <string>

class RecursiveDoublingAllReduce final : public CCLBase {
public:
    Status Run(const TopoContext&, const OpTask& task) const override
    {
        if (task.op != "allreduce") {
            ReportError("RecursiveDoublingAllReduce does not support op: " + task.op);
            return Status::kNotSupported;
        }

        const auto& ranks = task.rankIds;
        const std::size_t count = ranks.size();
        if (count < 2 || (count & (count - 1)) != 0) {
            return ReportError("allreduce requires a power-of-two rank count of at least 2");
        }

        const auto elementSize = GetElementSize(task.data_type);
        if (elementSize == 0) {
            return ReportError("unknown data type: " + task.data_type);
        }
        if (task.data_size == 0 || task.data_size % elementSize != 0) {
            return ReportError("data_size must be a positive multiple of the element size");
        }
        if (task.reduce_op != "sum" && task.reduce_op != "prod" &&
            task.reduce_op != "min" && task.reduce_op != "max") {
            return ReportError("unsupported reduction: " + task.reduce_op);
        }

        for (std::size_t mask = 1; mask < count; mask <<= 1) {
            for (std::size_t index = 0; index < count; ++index) {
                const std::size_t partner = index ^ mask;
                if (index > partner) {
                    continue;
                }

                // 每对只归约一次，再把合并结果写回，使两端都持有完整结果。
                Status status = Reduce(task, ranks[index], ranks[partner], 0, 0, task.data_size);
                if (status != Status::kOk) {
                    return status;
                }

                status = Copy(task, ranks[partner], ranks[index], 0, 0, task.data_size);
                if (status != Status::kOk) {
                    return status;
                }
            }
        }

        return OutputFlowCSV() == 0 ? Status::kOk : Status::kError;
    }
};

PURECCL_REGISTER_ALGORITHM(RecursiveDoublingAllReduce);
