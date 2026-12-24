// 算法思路：按块指定归约结果的所有者。每个 rank 将输入等分为 N 块，列表位置 i 的 rank 负责第 i 块。
// 所有者以本地第 i 块为初值，其余 rank 各将自己的第 i 块归约到该位置一次。
// 全部块归约后，各所有者再把自己的结果移到本地偏移 0，避免过早覆盖仍需读取的第 0 块。

#include "CCLBase.h"

#include <cstddef>
#include <cstdint>
#include <unordered_set>

class OwnerReduceScatter : public CCLBase {
public:
    Status Run(const TopoContext& topoContext, const OpTask& task) const override
    {
        if (task.op != "reducescatter" && task.op != "reduce_scatter") {
            ReportError("OwnerReduceScatter does not support op: " + task.op);
            return Status::kNotSupported;
        }

        const auto& ranks = task.rankIds;
        if (ranks.empty()) {
            return ReportError("reduce_scatter requires at least one rank");
        }
        if (task.reduce_op != "sum" && task.reduce_op != "prod" &&
            task.reduce_op != "min" && task.reduce_op != "max") {
            return ReportError("Unsupported reduce_op: " + task.reduce_op);
        }

        const std::uint64_t elementSize = GetElementSize(task.data_type);
        if (elementSize == 0) {
            return ReportError("Unknown data_type: " + task.data_type);
        }
        if (task.data_size == 0 || task.data_size % ranks.size() != 0) {
            return ReportError("data_size must divide into equal, nonempty rank blocks");
        }
        const std::uint64_t blockBytes = task.data_size / ranks.size();
        if (blockBytes % elementSize != 0) {
            return ReportError("Each rank block must contain a whole number of elements");
        }

        std::unordered_set<std::uint32_t> seen;
        for (const auto rank : ranks) {
            if (!seen.insert(rank).second) {
                return ReportError("Duplicate rank in rankIds");
            }
            RankCoordinate coordinate{};
            if (!topoContext.GetRankCoordinate(rank, coordinate)) {
                return ReportError("Participant rank is missing from the topology");
            }
        }

        // 所有者的原始块就是累加初值，仅归约其他 rank 的同一块。
        for (std::size_t i = 0; i < ranks.size(); ++i) {
            Request reduce{};
            reduce.type = RequestType::kWriteReduce;
            reduce.dst_rank = ranks[i];
            reduce.src_offset = reduce.dst_offset = i * blockBytes;
            reduce.data_size = blockBytes;
            reduce.data_type = task.data_type;
            reduce.reduce_op = task.reduce_op;

            for (const auto source : ranks) {
                if (source == reduce.dst_rank) {
                    continue;
                }
                reduce.src_rank = source;
                const Status status = ExucuteDataTransfer(topoContext, reduce);
                if (status != Status::kOk) {
                    return status;
                }
            }
        }

        // 本地拷贝依赖该 rank 先前的流：块 0 已被读出，自有块也已归约完成。
        // 第一个所有者的结果本来就在偏移 0，单 rank 时同样无需搬运。
        for (std::size_t i = 1; i < ranks.size(); ++i) {
            Request copy{};
            copy.type = RequestType::kLocalCopy;
            copy.src_rank = ranks[i];
            copy.dst_rank = ranks[i];
            copy.src_offset = i * blockBytes;
            copy.dst_offset = 0;
            copy.data_size = blockBytes;
            copy.data_type = task.data_type;

            const Status status = ExucuteDataTransfer(topoContext, copy);
            if (status != Status::kOk) {
                return status;
            }
        }

        return OutputFlowCSV() == 0 ? Status::kOk : Status::kError;
    }
};
