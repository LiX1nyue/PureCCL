// 算法思路：直接交换 AllGather。每个 rank 的等长输入块起初都在本地偏移 0。
// 列表位置 i 的 rank 先把自己的输入放到本地第 i 块，以免后续写入第 0 块时覆盖它；
// 再将第 i 块直接写到其他每个 rank 的相同位置。最终各 rank 都按 task.rankIds 顺序集齐所有块。

#include "CCLBase.h"

#include <cstddef>
#include <cstdint>
#include <string>

class DirectAllGather : public CCLBase {
public:
    Status Run(const TopoContext&, const OpTask& task) const override
    {
        if (task.op != "allgather" && task.op != "all_gather") {
            ReportError("DirectAllGather does not support op: " + task.op);
            return Status::kNotSupported;
        }

        const auto& ranks = task.rankIds;
        if (ranks.empty()) {
            return ReportError("DirectAllGather requires at least one rank");
        }

        const std::uint64_t elementSize = GetElementSize(task.data_type);
        if (elementSize == 0) {
            return ReportError("DirectAllGather: unknown data type " + task.data_type);
        }
        if (task.data_size == 0 || task.data_size % ranks.size() != 0) {
            return ReportError("DirectAllGather requires equal, nonempty shards");
        }
        const std::uint64_t shardSize = task.data_size / ranks.size();
        if (shardSize % elementSize != 0) {
            return ReportError("DirectAllGather: shard size must be a multiple of the element size");
        }

        // Slot zero is already in place. Save every other owner's input before
        // an incoming write to slot zero can overwrite it on that rank.
        for (std::size_t slot = 1; slot < ranks.size(); ++slot) {
            const Status status = Copy(task, ranks[slot], ranks[slot], 0,
                                       slot * shardSize, shardSize);
            if (status != Status::kOk) {
                return status;
            }
        }

        for (std::size_t slot = 0; slot < ranks.size(); ++slot) {
            const auto source = ranks[slot];
            const auto offset = slot * shardSize;

            for (const auto destination : ranks) {
                if (destination == source) {
                    continue;
                }
                const Status status = Copy(task, source, destination, offset, offset, shardSize);
                if (status != Status::kOk) {
                    return status;
                }
            }
        }

        return OutputFlowCSV() == 0 ? Status::kOk : Status::kError;
    }
};

PURECCL_REGISTER_ALGORITHM(DirectAllGather);
