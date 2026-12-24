// 算法思路：树形 AllReduce，先向根归约，再沿原路广播。
// 以 task.rankIds 的列表位置配对，步长依次为 1、2、4……；每对中高位置的 rank
// 将整个缓冲区归约到低位置的 rank，直到位置 0 持有最终结果。再按相反轮序沿树边
// 将结果写回所有 rank。本实现要求参与数至少为 2，且是 2 的幂。

#include "CCLBase.h"

#include <cstddef>
#include <cstdint>
#include <unordered_set>

class PairwiseTreeAllReduce : public CCLBase {
public:
    Status Run(const TopoContext& topoContext, const OpTask& task) const override
    {
        if (task.op != "allreduce") {
            ReportError("PairwiseTreeAllReduce does not support op: " + task.op);
            return Status::kNotSupported;
        }

        const auto& ranks = task.rankIds;
        const std::size_t count = ranks.size();
        if (count < 2 || (count & (count - 1)) != 0) {
            return Status::kError;
        }

        const auto elementSize = GetElementSize(task.data_type);
        if (elementSize == 0 || task.data_size == 0 || task.data_size % elementSize != 0) {
            return Status::kError;
        }
        if (task.reduce_op != "sum" && task.reduce_op != "prod" &&
            task.reduce_op != "min" && task.reduce_op != "max") {
            return Status::kError;
        }

        std::unordered_set<std::uint32_t> seen;
        for (const auto rank : ranks) {
            RankCoordinate coordinate{};
            if (!seen.insert(rank).second || !topoContext.GetRankCoordinate(rank, coordinate)) {
                return Status::kError;
            }
        }

        Request request{};
        request.src_offset = 0;
        request.dst_offset = 0;
        request.data_size = task.data_size;
        request.data_type = task.data_type;
        request.root = ranks.front();

        // 每组的低位置保存该组的完整归约结果。
        request.type = RequestType::kWriteReduce;
        request.reduce_op = task.reduce_op;
        for (std::size_t step = 1; step < count; step *= 2) {
            for (std::size_t low = 0; low < count; low += 2 * step) {
                request.src_rank = ranks[low + step];
                request.dst_rank = ranks[low];
                const Status status = ExucuteDataTransfer(topoContext, request);
                if (status != Status::kOk) {
                    return status;
                }
            }
        }

        // 沿同一棵树反向广播，用最终结果覆盖子节点的部分结果。
        request.type = RequestType::kWrite;
        request.reduce_op.clear();
        for (std::size_t step = count / 2; step > 0; step /= 2) {
            for (std::size_t low = 0; low < count; low += 2 * step) {
                request.src_rank = ranks[low];
                request.dst_rank = ranks[low + step];
                const Status status = ExucuteDataTransfer(topoContext, request);
                if (status != Status::kOk) {
                    return status;
                }
            }
        }

        return OutputFlowCSV() == 0 ? Status::kOk : Status::kError;
    }
};
