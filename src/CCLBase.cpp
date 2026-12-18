#include "CCLBase.h"

#include <fstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

std::string EscapeCsvField(const std::string& field)
{
    if (field.find_first_of(",\"\n\r") == std::string::npos) {
        return field;
    }
    std::string escaped = "\"";
    for (char ch : field) {
        if (ch == '"') {
            escaped.push_back('"');
        }
        escaped.push_back(ch);
    }
    escaped.push_back('"');
    return escaped;
}

std::string JoinFlowIds(const std::vector<std::string>& ids)
{
    std::string result;
    for (size_t i = 0; i < ids.size(); ++i) {
        if (i != 0) {
            result.push_back(';');
        }
        result += ids[i];
    }
    return result;
}

// RequestType 到 FlowNode::task_type 的映射。
bool GetTaskType(RequestType type, std::string& task_type)
{
    switch (type) {
        case RequestType::kLocalCopy:
        case RequestType::kWrite:
        case RequestType::kRead:
            task_type = "TRANS_MEM";
            return true;
        case RequestType::kLocalReduce:
        case RequestType::kWriteReduce:
        case RequestType::kReadReduce:
            task_type = "REDUCE";
            return true;
        case RequestType::kSync:
            task_type = "SYNC_STREAM";
            return true;
        case RequestType::kCustom:
        default:
            return false;
    }
}

} // namespace

// 返回数据类型对应的元素字节数；未知类型返回 0。
uint64_t GetElementSize(const std::string& data_type)
{
    static const std::unordered_map<std::string, uint64_t> kElementSize = {
        {"int8", 1},    {"uint8", 1},   {"fp8e4m3", 1}, {"fp8e5m2", 1}, {"fp8e8m0", 1},
        {"hif8", 1},    {"int16", 2},   {"uint16", 2},  {"fp16", 2},    {"bf16", 2},
        {"bfloat16", 2}, {"int32", 4},  {"uint32", 4},  {"fp32", 4},    {"float", 4},
        {"int64", 8},   {"uint64", 8},  {"fp64", 8},    {"double", 8},
    };
    auto it = kElementSize.find(data_type);
    return it == kElementSize.end() ? 0 : it->second;
}

Status CCLBase::ExucuteDataTransfer(const TopoContext& topoContext, const Request& request) const
{
    // 当前阶段假定输入均合法，不使用拓扑信息做校验（隐患见 安全性存疑文件.md）。
    (void)topoContext;

    // 1. 将请求类型转换为流矩阵中的任务类型，例如 kWrite -> TRANS_MEM。
    std::string task_type;
    if (!GetTaskType(request.type, task_type)) {
        return Status::kNotSupported;
    }

    // 2. 生成全局唯一流 ID，并用请求内容初始化新的流节点。
    const std::string flow_id = "flow_" + std::to_string(next_flow_id_);
    FlowNode node;
    node.flow_id = flow_id;
    node.task_type = task_type;
    node.src_rank = request.src_rank;
    node.dst_rank = request.dst_rank;
    node.src_offset = request.src_offset;
    node.dst_offset = request.dst_offset;
    node.data_size = request.data_size;

    // 3. 收集依赖：每个 rank 视为一条串行执行流，新流要等待其源 rank 和
    //    目的 rank 上最近一条流完成，不同 rank 之间则可以并行。
    //    源 rank 和目的 rank 可能指向同一条最近流，因此这里先收集下标并去重，
    //    避免同一依赖在 deps/children 中重复记录。
    std::vector<size_t> dep_indices;
    auto add_dep = [&](uint32_t rank) {
        // 该 rank 还没有任何流时，无前驱依赖。
        auto it = last_flow_index_by_rank_.find(rank);
        if (it == last_flow_index_by_rank_.end()) {
            return;
        }
        // 同一前驱流只记录一次（例如 src 和 dst 最近流相同）。
        for (size_t index : dep_indices) {
            if (index == it->second) {
                return;
            }
        }
        dep_indices.push_back(it->second);
    };

    add_dep(request.src_rank);
    if (request.dst_rank != request.src_rank) {
        add_dep(request.dst_rank);
    }

    // 4. 建立双向依赖：新流记录前驱 flow_id，前驱流的 children 追加新流 ID。
    for (size_t dep_index : dep_indices) {
        FlowNode& dep_node = flow_matrix_.flows[dep_index];
        node.deps.push_back(dep_node.flow_id);
        dep_node.children.push_back(flow_id);
    }

    // 5. 将新流追加到流矩阵，并递增下一个流 ID。
    flow_matrix_.flows.push_back(std::move(node));
    next_flow_id_++;

    // 6. 更新源 rank 和目的 rank 的最近一条流，供后续请求继续串联依赖。
    const size_t new_index = flow_matrix_.flows.size() - 1;
    last_flow_index_by_rank_[request.src_rank] = new_index;
    if (request.dst_rank != request.src_rank) {
        last_flow_index_by_rank_[request.dst_rank] = new_index;
    }
    return Status::kOk;
}

int CCLBase::OutputFlowCSV() const
{
    if (output_path_.empty()) {
        return -1;
    }
    return WriteFlowCSV(output_path_);
}

int CCLBase::WriteFlowCSV(const std::string& file_path) const
{
    if (file_path.empty()) {
        return -1;
    }

    std::ofstream out(file_path, std::ios::out | std::ios::trunc);
    if (!out.is_open()) {
        return -1;
    }

    // flows CSV 固定九列：flow_id, task_type, src_rank, dst_rank,
    // src_offset, dst_offset, datasize, deps, children。
    out << "flow_id,task_type,src_rank,dst_rank,src_offset,dst_offset,"
           "datasize,deps,children\n";

    for (const FlowNode& flow : flow_matrix_.flows) {
        out << EscapeCsvField(flow.flow_id) << ','
            << EscapeCsvField(flow.task_type) << ','
            << flow.src_rank << ','
            << flow.dst_rank << ','
            << flow.src_offset << ','
            << flow.dst_offset << ','
            << flow.data_size << ','
            << EscapeCsvField(JoinFlowIds(flow.deps)) << ','
            << EscapeCsvField(JoinFlowIds(flow.children)) << '\n';
    }

    if (!out.good()) {
        return -1;
    }
    return 0;
}
