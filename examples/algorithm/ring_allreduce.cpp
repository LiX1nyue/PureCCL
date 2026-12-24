// 算法思路：环形 AllReduce。先沿环逐块归约，使每个 rank 得到一个完整归约块；
// 再沿同一方向传递这些块，使所有 rank 都得到完整结果。
//
// 分块和轮次：
//   按 task.rankIds 顺序组成逻辑环：rankIds[i] -> rankIds[(i+1)%N]。
//   每个 rank 的数据按元素边界切成 N 个 chunk（前余数个 chunk 各多 1 个元素）：
//     1) Reduce-Scatter（N-1 轮）：
//        第 s 轮，ring 下标 i 的 rank 把 chunk (i-s) mod N 发给下一个 rank，
//        下一个 rank 收到后与本地 chunk 归约；
//        结束后 rank i 持有完整归约 chunk (i+1) mod N。
//     2) AllGather（N-1 轮）：
//        第 t 轮，ring 下标 i 的 rank 把完整 chunk (i+1-t) mod N 发给下一个 rank；
//        结束后每个 rank 持有全部 N 个完整归约 chunk。
//
// 框架约定：
//   - 用户算法只实现 Run；
//   - 所有数据搬运/归约请求必须调用 CCLBase::ExucuteDataTransfer() 提交；
//   - 最终结果必须调用 CCLBase::OutputFlowCSV() 落盘，禁止自行写文件。
//
// 支持算子：
//   - allreduce     : Reduce-Scatter + AllGather
//   - reducescatter : 只执行 Reduce-Scatter 阶段（兼容 reduce_scatter 写法）
//   - allgather     : 只执行 AllGather 阶段（兼容 all_gather 写法）

#include "CCLBase.h"

#include <string>
#include <unordered_set>
#include <vector>

class RingAllReduce final : public CCLBase {
public:
    Status Run(const TopoContext& topoContext, const OpTask& task) const override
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
        if (rank_count < 2) {
            return Status::kError;
        }

        // 校验 rank 都在拓扑中且互不重复。
        std::unordered_set<uint32_t> seen;
        for (uint32_t rank : task.rankIds) {
            if (!seen.insert(rank).second) {
                return Status::kError;
            }
            RankCoordinate coord;
            if (!topoContext.GetRankCoordinate(rank, coord)) {
                return Status::kError;
            }
        }

        const uint64_t elem_size = GetElementSize(task.data_type);
        if (elem_size == 0) {
            return Status::kNotSupported;
        }
        if (task.data_size == 0 || task.data_size % elem_size != 0) {
            return Status::kError;
        }
        const uint64_t total_elems = task.data_size / elem_size;
        if (total_elems < rank_count) {
            // 每个 rank 至少分到一个元素，避免空 chunk。
            return Status::kNotSupported;
        }

        // 按元素切分 chunk，所有 rank 使用同一套偏移和大小。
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
        if (is_allreduce || is_reduce_scatter) {
            for (size_t s = 0; s < rounds; ++s) {
                for (size_t i = 0; i < rank_count; ++i) {
                    const size_t next = (i + 1 == rank_count) ? 0 : i + 1;
                    const size_t chunk = (i + rank_count - s) % rank_count;

                    Request request;
                    request.type = RequestType::kWriteReduce;
                    request.src_rank = task.rankIds[i];
                    request.dst_rank = task.rankIds[next];
                    request.src_offset = chunk_offset[chunk];
                    request.dst_offset = chunk_offset[chunk];
                    request.data_size = chunk_size[chunk];
                    request.data_type = task.data_type;
                    request.reduce_op = task.reduce_op;

                    Status status = ExucuteDataTransfer(topoContext, request);
                    if (status != Status::kOk) {
                        return status;
                    }
                }
            }
        }

        // 阶段二：AllGather，每跳用 kWrite 表示远端写。
        if (is_allreduce) {
            // Reduce-Scatter 后 rank i 持有 chunk (i+1) % N。
            for (size_t t = 0; t < rounds; ++t) {
                for (size_t i = 0; i < rank_count; ++i) {
                    const size_t next = (i + 1 == rank_count) ? 0 : i + 1;
                    const size_t chunk = (i + 1 + rank_count - t) % rank_count;

                    Request request;
                    request.type = RequestType::kWrite;
                    request.src_rank = task.rankIds[i];
                    request.dst_rank = task.rankIds[next];
                    request.src_offset = chunk_offset[chunk];
                    request.dst_offset = chunk_offset[chunk];
                    request.data_size = chunk_size[chunk];
                    request.data_type = task.data_type;

                    Status status = ExucuteDataTransfer(topoContext, request);
                    if (status != Status::kOk) {
                        return status;
                    }
                }
            }
        } else if (is_all_gather) {
            // 独立 AllGather：初始 rank i 只持有自己的 chunk i。
            for (size_t t = 0; t < rounds; ++t) {
                for (size_t i = 0; i < rank_count; ++i) {
                    const size_t next = (i + 1 == rank_count) ? 0 : i + 1;
                    const size_t chunk = (i + rank_count - t) % rank_count;

                    Request request;
                    request.type = RequestType::kWrite;
                    request.src_rank = task.rankIds[i];
                    request.dst_rank = task.rankIds[next];
                    request.src_offset = chunk_offset[chunk];
                    request.dst_offset = chunk_offset[chunk];
                    request.data_size = chunk_size[chunk];
                    request.data_type = task.data_type;

                    Status status = ExucuteDataTransfer(topoContext, request);
                    if (status != Status::kOk) {
                        return status;
                    }
                }
            }
        }

        // 最终流矩阵由框架 OutputFlowCSV() 统一落盘。
        return OutputFlowCSV() == 0 ? Status::kOk : Status::kError;
    }
};
