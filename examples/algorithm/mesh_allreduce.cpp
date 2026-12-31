// 算法思路：Mesh 暴力发包。每个 rank 先把完整输入快照保存到逻辑缓冲区，
// 再直接向每个对端发送全量或分片，避免发送期间本地数据被其他 rank 的写入覆盖。
//
// 缓冲区要求：
//   - 必须开启逻辑缓冲区，且 task.buffer_size >= task.data_size；
//   - 每个 rank 将完整数据区 [0, D) 复制到缓冲区 [buffer_base, buffer_base + D)，
//     后续所有源数据都从缓冲区读取。
//
// 支持算子：
//   - allreduce     : 每个 rank 的缓冲区向其他所有 rank 的数据区做全量 Reduce；
//   - reducescatter : 每个 owner 的规范窗口由其他所有 rank 的缓冲区同偏移 Reduce；
//   - allgather     : 每个 rank 的缓冲区输入块 [0, c) 直接 Copy 到所有 rank 的第 k 块。

#include "CCLBase.h"

#include <cstddef>
#include <cstdint>
#include <string>

class MeshAllReduce final : public CCLBase {
public:
    Status Run(const TopoContext&, const OpTask& task) const override
    {
        const bool is_allreduce = task.op == "allreduce";
        const bool is_reduce_scatter =
            task.op == "reducescatter" || task.op == "reduce_scatter";
        const bool is_all_gather =
            task.op == "allgather" || task.op == "all_gather";
        if (!is_allreduce && !is_reduce_scatter && !is_all_gather) {
            (void)ReportError("MeshAllReduce does not support op: " + task.op);
            return Status::kNotSupported;
        }

        const auto& ranks = task.rankIds;
        if (ranks.empty()) {
            return Fail("requires at least one rank");
        }

        const std::uint64_t element_size = GetElementSize(task.data_type);
        if (element_size == 0) {
            return Fail("unknown data type '" + task.data_type + "'");
        }
        if (task.data_size == 0 || task.data_size % element_size != 0) {
            return Fail("data_size must be a positive multiple of the element size");
        }
        if (!is_all_gather &&
            task.reduce_op != "sum" && task.reduce_op != "prod" &&
            task.reduce_op != "min" && task.reduce_op != "max") {
            return Fail("unsupported reduce_op '" + task.reduce_op + "'");
        }
        if (!task.buffer_enabled) {
            return Fail("requires logical buffer (run with --enable-buffer)");
        }
        if (task.buffer_size < task.data_size) {
            return Fail("requires buffer_size >= data_size");
        }
        if (task.buffer_base != task.data_size + 1) {
            return Fail("unexpected buffer_base");
        }

        const std::uint64_t data_size = task.data_size;
        const std::uint64_t buffer_base = task.buffer_base;
        const std::size_t rank_count = ranks.size();

        std::uint64_t slice_size = 0;
        if (is_reduce_scatter || is_all_gather) {
            if (data_size % rank_count != 0) {
                return Fail(is_all_gather
                                ? "allgather requires data_size divisible by rank count"
                                : "reducescatter requires data_size divisible by rank count");
            }
            slice_size = data_size / rank_count;
            if (slice_size % element_size != 0) {
                return Fail("shard size must be a multiple of the element size");
            }
        }

        // 先把每个 rank 的完整输入复制到自己的缓冲区，保留原始输入快照。
        for (const std::uint32_t rank : ranks) {
            const Status status = Copy(task, rank, rank, 0, buffer_base, data_size);
            if (status != Status::kOk) {
                return status;
            }
        }

        if (is_allreduce) {
            // 暴力全互联：每个 rank 从自己的缓冲区向其他每个 rank 的数据区归约。
            for (const std::uint32_t source : ranks) {
                for (const std::uint32_t destination : ranks) {
                    if (source == destination) {
                        continue;
                    }
                    const Status status = Reduce(task, source, destination,
                                                 buffer_base, 0, data_size);
                    if (status != Status::kOk) {
                        return status;
                    }
                }
            }
        } else if (is_reduce_scatter) {
            // 每个 owner 的规范窗口独立收集所有 rank 同一偏移的输入。
            for (std::size_t owner_index = 0; owner_index < rank_count; ++owner_index) {
                const std::uint32_t owner = ranks[owner_index];
                const std::uint64_t offset =
                    static_cast<std::uint64_t>(owner_index) * slice_size;
                for (const std::uint32_t source : ranks) {
                    if (source == owner) {
                        continue;
                    }
                    const Status status = Reduce(task, source, owner,
                                                 buffer_base + offset, offset, slice_size);
                    if (status != Status::kOk) {
                        return status;
                    }
                }
            }
        } else {
            // AllGather：每个 rank 的输入块直接写到所有 rank 的对应分片位置。
            for (std::size_t slot = 0; slot < rank_count; ++slot) {
                const std::uint32_t source = ranks[slot];
                const std::uint64_t offset =
                    static_cast<std::uint64_t>(slot) * slice_size;
                for (const std::uint32_t destination : ranks) {
                    const Status status = Copy(task, source, destination,
                                               buffer_base, offset, slice_size);
                    if (status != Status::kOk) {
                        return status;
                    }
                }
            }
        }

        return OutputFlowCSV() == 0 ? Status::kOk : Status::kError;
    }

private:
    Status Fail(const std::string& reason) const
    {
        (void)ReportError("MeshAllReduce: " + reason);
        return Status::kError;
    }
};

PURECCL_REGISTER_ALGORITHM(MeshAllReduce);
