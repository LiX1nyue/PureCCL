// 算法思路：环形 AllReduce。先沿环逐块归约，使每个 rank 得到一个完整归约块；
// 再沿同一方向传递这些块，使所有 rank 都得到完整结果。
//
// 分块和轮次：
//   按 task.rankIds 顺序组成逻辑环：rankIds[i] -> rankIds[(i+1)%N]。
//   每个 rank 的数据按元素边界切成 N 个 chunk（前余数个 chunk 各多 1 个元素）：
//     1) Reduce-Scatter（N-1 轮）：
//        第 s 轮，ring 下标 i 的 rank 把 chunk (i-1-s) mod N 发给下一个 rank，
//        下一个 rank 收到后与本地 chunk 归约；
//        结束后 rank i 持有位于 chunk_offset[i] 的完整归约 chunk i。
//     2) AllGather（N-1 轮）：
//        第 t 轮，ring 下标 i 的 rank 把完整 chunk (i-t) mod N 发给下一个 rank；
//        结束后每个 rank 持有全部 N 个完整归约 chunk。
//
// 算子契约说明：
//   - allreduce 的路径是 Reduce-Scatter + AllGather；
//   - 独立 reducescatter 需要 rank i 的窗口 [i*c,(i+1)*c) 保存 R(i)。
//     等长分块（总元素数能被 N 整除）时直接复用 Reduce-Scatter 阶段；
//     分块不等长时采用按元素对齐区间覆盖规范窗口的 owner 归约实现；
//   - 独立 allgather 要求总元素数能被 N 整除（c = D/N 按元素对齐）：
//     先把每个 rank 的输入 [0,c) 复制到自己的第 i 块位置，再执行环形传播，
//     使输出第 k 段来自 rankIds[k] 的输入偏移 x。
//
// 框架约定：
//   - 用户算法只实现 Run；
//   - 用 Copy 搬运分块，用 Reduce 将源分块归约到接收方的同一位置；
//   - 最终结果必须调用 CCLBase::OutputFlowCSV() 落盘，禁止自行写文件。
//
// 支持算子：
//   - allreduce     : Reduce-Scatter + AllGather
//   - reducescatter : 只执行 Reduce-Scatter 阶段（兼容 reduce_scatter 写法）
//   - allgather     : 只执行 AllGather 阶段（兼容 all_gather 写法）

#include "CCLBase.h"

#include <string>
#include <vector>

class RingAllReduce final : public CCLBase {
public:
    Status Run(const TopoContext&, const OpTask& task) const override
    {
        const bool is_allreduce = task.op == "allreduce";
        const bool is_reduce_scatter =
            task.op == "reducescatter" || task.op == "reduce_scatter";
        const bool is_all_gather =
            task.op == "allgather" || task.op == "all_gather";
        if (!is_allreduce && !is_reduce_scatter && !is_all_gather) {
            ReportError("RingAllReduce does not support op: " + task.op);
            return Status::kNotSupported;
        }
        const size_t rank_count = task.rankIds.size();
        if (rank_count == 0) {
            return ReportError("RingAllReduce requires at least one rank");
        }

        const uint64_t elem_size = GetElementSize(task.data_type);
        if (elem_size == 0) {
            return Status::kNotSupported;
        }
        if (task.data_size == 0 || task.data_size % elem_size != 0) {
            return Status::kError;
        }
        const uint64_t total_elems = task.data_size / elem_size;
        const bool uniform_chunks = total_elems % rank_count == 0;

        if ((is_all_gather) && !uniform_chunks) {
            // AllGather 契约按字节分片 c = D/N 且要求输入来自各 rank 的 [0,c)；
            // 若总元素数不能被 N 整除，c 无法按元素对齐，输出窗口无法构造。
            return ReportError(
                "RingAllGather requires total elements divisible by rank count");
        }

        // 按元素切分 chunk，所有 rank 使用同一套偏移和大小。
        // 当 total_elems < rank_count 时部分 chunk 大小为 0，后续跳过对应请求。
        std::vector<uint64_t> chunk_offset(rank_count, 0);
        std::vector<uint64_t> chunk_size(rank_count, 0);
        const uint64_t base_elems = total_elems / rank_count;
        const uint64_t extra_elems = total_elems % rank_count;
        uint64_t offset = 0;
        for (size_t k = 0; k < rank_count; ++k) {
            const uint64_t elems = base_elems + (k < extra_elems ? 1 : 0);
            chunk_offset[k] = offset;
            chunk_size[k] = elems * elem_size;
            offset += chunk_size[k];
        }

        const size_t rounds = rank_count - 1;

        // 阶段一：Reduce-Scatter，每跳用 kWriteReduce 表示“远端写 + 归约”。
        if (is_reduce_scatter && !uniform_chunks) {
            // 分块与规范 c = D/N 不一致时，直接在每个 owner 的规范窗口上
            // 用按元素对齐的覆盖区间归约所有 rank，保证窗口内来源完整。
            Status status = ReduceScatterByOwner(task, elem_size);
            if (status != Status::kOk) {
                return status;
            }
        } else if (is_allreduce || is_reduce_scatter) {
            for (size_t s = 0; s < rounds; ++s) {
                for (size_t i = 0; i < rank_count; ++i) {
                    const size_t next = (i + 1 == rank_count) ? 0 : i + 1;
                    // 每轮让每个 chunk 沿环前进一步；N-1 轮后 rank i 持有完整 chunk i。
                    const size_t chunk = (i + rank_count - 1 - s) % rank_count;
                    if (chunk_size[chunk] == 0) {
                        continue;
                    }

                    const auto chunk_start = chunk_offset[chunk];
                    Status status = Reduce(task, task.rankIds[i], task.rankIds[next],
                                           chunk_start, chunk_start, chunk_size[chunk]);
                    if (status != Status::kOk) {
                        return status;
                    }
                }
            }
        }

        // 独立 AllGather：先把每个 rank 的输入 [0,c) 复制到自己的第 i 块位置，
        // 避免后续环形写覆盖原始输入，并让输出段来源为 rankIds[k]@0。
        if (is_all_gather) {
            const uint64_t shard_size = chunk_size[0];
            for (size_t i = 1; i < rank_count; ++i) {
                Status status = Copy(task, task.rankIds[i], task.rankIds[i], 0,
                                     chunk_offset[i], shard_size);
                if (status != Status::kOk) {
                    return status;
                }
            }
        }

        // 阶段二：AllGather，每跳用 kWrite 表示远端写。
        // 此时（allreduce 的 Reduce-Scatter 之后，或独立 AllGather 的预搬运之后）
        // rank i 都持有自己的完整 chunk i。
        if (is_allreduce || is_all_gather) {
            for (size_t t = 0; t < rounds; ++t) {
                for (size_t i = 0; i < rank_count; ++i) {
                    const size_t next = (i + 1 == rank_count) ? 0 : i + 1;
                    const size_t chunk = (i + rank_count - t) % rank_count;
                    if (chunk_size[chunk] == 0) {
                        continue;
                    }

                    const auto chunk_start = chunk_offset[chunk];
                    Status status = Copy(task, task.rankIds[i], task.rankIds[next],
                                         chunk_start, chunk_start, chunk_size[chunk]);
                    if (status != Status::kOk) {
                        return status;
                    }
                }
            }
        }

        // 最终流矩阵由框架 OutputFlowCSV() 统一落盘。
        return OutputFlowCSV() == 0 ? Status::kOk : Status::kError;
    }

private:
    // 面向独立 ReduceScatter 的通用兜底：对每个 rank i，在其规范窗口
    // [i*c,(i+1)*c) 所在的元素对齐区间上，将所有其他 rank 归约到该 rank。
    // 窗口外的额外字节属于未定义区，不影响检查。
    Status ReduceScatterByOwner(const OpTask& task, uint64_t elem_size) const
    {
        const auto& ranks = task.rankIds;
        const uint64_t rank_count = static_cast<uint64_t>(ranks.size());
        const uint64_t slice = task.data_size / rank_count;
        if (slice == 0) {
            return Status::kOk;
        }

        for (size_t i = 0; i < ranks.size(); ++i) {
            const uint64_t begin = static_cast<uint64_t>(i) * slice;
            const uint64_t end = begin + slice;
            const uint64_t aligned_begin = (begin / elem_size) * elem_size;
            uint64_t aligned_end = (end / elem_size) * elem_size;
            if (aligned_end < end) {
                if (aligned_end > task.data_size - elem_size) {
                    aligned_end = task.data_size;
                } else {
                    aligned_end += elem_size;
                }
            }
            const uint64_t length = aligned_end - aligned_begin;
            if (length == 0) {
                continue;
            }

            const uint32_t owner = ranks[i];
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
};

PURECCL_REGISTER_ALGORITHM(RingAllReduce);
