#include "CCLBase.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string>
#include <vector>

namespace {

enum class Collective {
    kAllReduce,
    kReduceScatter,
    kAllGather,
};

struct Block {
    std::uint64_t offset = 0;  // byte offset in every participating rank
    std::uint64_t size = 0;    // byte length of the block
};

std::string NormalizeOperation(const std::string& operation) {
    std::string normalized;
    normalized.reserve(operation.size());
    for (const char raw : operation) {
        const unsigned char ch = static_cast<unsigned char>(raw);
        if (ch == '_' || ch == '-' || ch == ' ' || ch == '\t' ||
            ch == '\r' || ch == '\n') {
            continue;
        }
        normalized.push_back(static_cast<char>(std::tolower(ch)));
    }
    return normalized;
}

bool ParseCollective(const std::string& operation, Collective& collective) {
    const std::string normalized = NormalizeOperation(operation);
    if (normalized == "allreduce") {
        collective = Collective::kAllReduce;
        return true;
    }
    if (normalized == "reducescatter") {
        collective = Collective::kReduceScatter;
        return true;
    }
    if (normalized == "allgather") {
        collective = Collective::kAllGather;
        return true;
    }
    return false;
}

bool IsSupportedReduceOperation(const std::string& reduce_op) {
    return reduce_op == "sum" || reduce_op == "prod" ||
           reduce_op == "min" || reduce_op == "max";
}

// Smallest number of communication rounds whose reach covers rank_count ranks.
std::uint32_t CeilLog2(std::uint64_t rank_count) {
    std::uint32_t rounds = 0;
    std::uint64_t remaining = rank_count - 1;
    while (remaining != 0) {
        remaining >>= 1;
        ++rounds;
    }
    return rounds;
}

bool IsPowerOfTwo(std::uint64_t value) {
    return value != 0 && (value & (value - 1)) == 0;
}

}  // namespace

class NBAlgorithm final : public CCLBase {
public:
    Status Run(const TopoContext& topoContext, const OpTask& task) const override {
        (void)topoContext;

        Collective collective = Collective::kAllReduce;
        if (!ParseCollective(task.op, collective)) {
            (void)ReportError("NB (Nonuniform Bruck): unsupported op '" +
                              task.op + "'");
            return Status::kNotSupported;
        }

        const std::uint64_t element_size = GetElementSize(task.data_type);
        if (element_size == 0) {
            return Fail("unknown data type '" + task.data_type + "'");
        }
        if (task.data_size % element_size != 0) {
            return Fail("data_size is not aligned to element size");
        }
        if (task.rankIds.empty()) {
            return Fail("rankIds must contain at least one rank");
        }

        if (collective != Collective::kAllGather &&
            !IsSupportedReduceOperation(task.reduce_op)) {
            return Fail("unsupported reduce_op '" + task.reduce_op + "'");
        }

        const std::uint64_t rank_count =
            static_cast<std::uint64_t>(task.rankIds.size());
        const std::uint64_t total_elements = task.data_size / element_size;
        const bool uniform_blocks = total_elements % rank_count == 0;
        const std::vector<Block> blocks =
            Partition(task, element_size, rank_count);

        // One rank already owns every block (including the only shard).
        // A zero-element tensor also needs no data requests.
        if (rank_count == 1 || task.data_size == 0) {
            return Finish();
        }

        if (collective == Collective::kAllGather) {
            // AllGather 契约要求输出第 k 段来自 rankIds[k] 的输入 [0,c)，
            // 且分片 c = D/N 必须按元素对齐；因此要求各块等长。
            if (!uniform_blocks) {
                return Fail(
                    "allgather requires total elements divisible by rank count");
            }
            // 先把每个 rank 的输入 [0,c) 搬到自己的第 i 块位置，
            // 再执行 NB AllGather，避免直接从错误偏移读取输入。
            for (std::uint64_t logical_rank = 1; logical_rank < rank_count;
                 ++logical_rank) {
                const Block& block = blocks[static_cast<std::size_t>(logical_rank)];
                const Status status = Copy(
                    task, LogicalRank(task, logical_rank),
                    LogicalRank(task, logical_rank), 0, block.offset, block.size);
                if (status != Status::kOk) {
                    return status;
                }
            }
            Status status = RunAllGather(task, blocks, rank_count);
            if (status != Status::kOk) {
                return status;
            }
            return Finish();
        }

        // 独立 ReduceScatter 在非均匀分块时，Partition 的块边界/大小
        // 与规范按 c = D/N 划分的 in-place 窗口不一致，改用 owner 归约兜底。
        if (collective == Collective::kReduceScatter && !uniform_blocks) {
            Status status = RunReduceScatterByOwner(task, element_size);
            if (status != Status::kOk) {
                return status;
            }
            return Finish();
        }

        // Every NB AllReduce is ReduceScatter followed by AllGather.  In the
        // ReduceScatter stage rank i ends with block i fully reduced; the
        // AllGather stage then broadcasts that block to all other ranks.
        Status status = RunReduceScatter(task, blocks, rank_count);
        if (status != Status::kOk) {
            return status;
        }
        if (collective == Collective::kAllReduce) {
            status = RunAllGather(task, blocks, rank_count);
            if (status != Status::kOk) {
                return status;
            }
        }
        return Finish();
    }

private:
    Status Fail(const std::string& reason) const {
        (void)ReportError("NB (Nonuniform Bruck): " + reason);
        return Status::kError;
    }

    Status Finish() const {
        return OutputFlowCSV() == 0 ? Status::kOk : Status::kError;
    }

    // Blocks cover the complete tensor exactly once.  The remainder is
    // distributed one element at a time, in logical-rank order, so block i
    // has floor(E/N) or ceil(E/N) elements and all ranks use identical
    // offsets for the same block.
    static std::vector<Block> Partition(const OpTask& task,
                                        std::uint64_t element_size,
                                        std::uint64_t rank_count) {
        std::vector<Block> blocks(static_cast<std::size_t>(rank_count));
        const std::uint64_t total_elements = task.data_size / element_size;
        const std::uint64_t base_elements = total_elements / rank_count;
        const std::uint64_t remainder = total_elements % rank_count;

        for (std::uint64_t logical_rank = 0; logical_rank < rank_count;
             ++logical_rank) {
            const std::uint64_t extra = logical_rank < remainder ? 1 : 0;
            const std::uint64_t element_offset =
                base_elements * logical_rank +
                std::min(logical_rank, remainder);
            Block& block = blocks[static_cast<std::size_t>(logical_rank)];
            block.offset = element_offset * element_size;
            block.size = (base_elements + extra) * element_size;
        }
        return blocks;
    }

    // ReduceScatter NB:
    //   round k uses stride delta = 2^k and visits
    //   floor((N - 1 + delta) / (2 * delta)) blocks.  Logical rank r sends
    //   those blocks to (r + delta) mod N and reduces them into the matching
    //   blocks of that destination.  After the final round, rank r owns the
    //   fully reduced block r.
    Status RunReduceScatter(const OpTask& task,
                            const std::vector<Block>& blocks,
                            std::uint64_t rank_count) const {
        const std::uint32_t rounds = CeilLog2(rank_count);
        for (std::uint32_t round = 0; round < rounds; ++round) {
            const std::uint64_t delta =
                static_cast<std::uint64_t>(1) << round;
            const std::uint64_t stride = delta * 2;
            const std::uint64_t block_increment = stride % rank_count;
            const std::uint64_t send_count =
                (rank_count - 1 + delta) / stride;

            for (std::uint64_t source_logical = 0;
                 source_logical < rank_count; ++source_logical) {
                const std::uint64_t destination_logical =
                    (source_logical + delta) % rank_count;
                std::uint64_t block_index = destination_logical;

                for (std::uint64_t sent = 0; sent < send_count; ++sent) {
                    const Block& block =
                        blocks[static_cast<std::size_t>(block_index)];
                    if (block.size != 0) {
                        const Status status = Reduce(
                            task, LogicalRank(task, source_logical),
                            LogicalRank(task, destination_logical),
                            block.offset, block.offset, block.size);
                        if (status != Status::kOk) {
                            return status;
                        }
                    }
                    block_index =
                        (block_index + block_increment) % rank_count;
                }
            }
        }
        return Status::kOk;
    }

    // AllGather NB:
    //   round k uses stride delta = 2^k.  Every rank sends the 2^k blocks
    //   it has already gathered (or only N - 2^k blocks in the last round
    //   when N is not a power of two) to (r + delta) mod N, which stores
    //   them at the same block offsets.  The last round is the only short
    //   round for a non-power-of-two rank count.
    //   Assumes each rank's own block r is already at blocks[r].offset:
    //   for standalone allgather Run() prepositions the input there; for
    //   allreduce ReduceScatter has already left the reduced block there.
    Status RunAllGather(const OpTask& task,
                        const std::vector<Block>& blocks,
                        std::uint64_t rank_count) const {
        const std::uint32_t rounds = CeilLog2(rank_count);
        const bool exact_power_of_two = IsPowerOfTwo(rank_count);

        for (std::uint32_t round = 0; round < rounds; ++round) {
            const std::uint64_t delta =
                static_cast<std::uint64_t>(1) << round;
            std::uint64_t send_count = delta;
            if (round + 1 == rounds && !exact_power_of_two) {
                send_count = rank_count - delta;
            }

            for (std::uint64_t source_logical = 0;
                 source_logical < rank_count; ++source_logical) {
                const std::uint64_t destination_logical =
                    (source_logical + delta) % rank_count;
                std::uint64_t block_index = source_logical;

                for (std::uint64_t sent = 0; sent < send_count; ++sent) {
                    const Block& block =
                        blocks[static_cast<std::size_t>(block_index)];
                    if (block.size != 0) {
                        const Status status = Copy(
                            task, LogicalRank(task, source_logical),
                            LogicalRank(task, destination_logical),
                            block.offset, block.offset, block.size);
                        if (status != Status::kOk) {
                            return status;
                        }
                    }

                    // The gathered blocks are contiguous in descending
                    // logical order: r, r-1, r-2, ...
                    block_index =
                        block_index == 0 ? rank_count - 1 : block_index - 1;
                }
            }
        }
        return Status::kOk;
    }

    // 独立 ReduceScatter 的非均匀分块兜底：对每个 rank i，在其规范窗口
    // [i*c,(i+1)*c) 所在的元素对齐区间上，将所有其他 rank 归约到该 rank。
    // 窗口外被覆盖的字节属于未定义区，不影响来源契约。
    Status RunReduceScatterByOwner(const OpTask& task,
                                   std::uint64_t element_size) const {
        const auto& ranks = task.rankIds;
        const std::uint64_t rank_count = static_cast<std::uint64_t>(ranks.size());
        const std::uint64_t slice = task.data_size / rank_count;
        if (slice == 0) {
            return Status::kOk;
        }

        for (std::size_t i = 0; i < ranks.size(); ++i) {
            const std::uint64_t begin = static_cast<std::uint64_t>(i) * slice;
            const std::uint64_t end = begin + slice;
            const std::uint64_t aligned_begin = (begin / element_size) * element_size;
            std::uint64_t aligned_end = (end / element_size) * element_size;
            if (aligned_end < end) {
                if (aligned_end > task.data_size - element_size) {
                    aligned_end = task.data_size;
                } else {
                    aligned_end += element_size;
                }
            }
            const std::uint64_t length = aligned_end - aligned_begin;
            if (length == 0) {
                continue;
            }

            const std::uint32_t owner = ranks[i];
            for (const auto source : ranks) {
                if (source == owner) {
                    continue;
                }
                const Status status = Reduce(task, source, owner,
                                             aligned_begin, aligned_begin, length);
                if (status != Status::kOk) {
                    return status;
                }
            }
        }
        return Status::kOk;
    }

    static std::uint32_t LogicalRank(const OpTask& task,
                                     std::uint64_t logical_rank) {
        return task.rankIds[static_cast<std::size_t>(logical_rank)];
    }
};

PURECCL_REGISTER_ALGORITHM(NBAlgorithm);