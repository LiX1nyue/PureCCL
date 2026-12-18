#pragma once

#include <cstdint>
#include <string>
#include <vector>
enum class Status : int32_t {
    kOk = 0,
    kError = -1,
    kNotSupported = -2,
};

// 返回数据类型对应的元素字节数；未知类型返回 0。
uint64_t GetElementSize(const std::string& data_type);

struct RankCoordinate {
    uint32_t rank = 0;          // 全局 rankId
    uint32_t spd_id = 0;        // 所属逻辑超节点
    uint32_t ocsd_id = 0;       // 所属 OCS 域
    uint32_t pod_id = 0;        // 所属 pod
    uint32_t serId = 0;         // 所属 server
    uint32_t deviceId = 0;      // server 内设备号（rankIds 下标）
};

struct ServerInfo {
    uint32_t spd_id = 0;          // 逻辑超节点 ID
    uint32_t ocsd_id = 0;         // OCS 域 ID
    uint32_t pod_id = 0;          // pod ID
    std::vector<uint32_t> serId;  // server ID，示例中为单元素数组，如 [4]
    std::vector<uint32_t> rankIds;  // 该 server 的全局 rank 列表；第 i 个元素对应 device i
};

struct TopoContext {
    std::string name;
    uint32_t spd_num = 0;
    uint32_t ocsd_num = 0;
    uint32_t pod_num = 0;
    uint32_t server_num = 0;
    std::vector<ServerInfo> server_list;

    // 查询指定 rank 的坐标；找不到返回 false。
    bool GetRankCoordinate(uint32_t rank, RankCoordinate& out) const
    {
        for (const auto& server : server_list) {
            for (size_t i = 0; i < server.rankIds.size(); ++i) {
                if (server.rankIds[i] != rank) {
                    continue;
                }
                out.rank = rank;
                out.spd_id = server.spd_id;
                out.ocsd_id = server.ocsd_id;
                out.pod_id = server.pod_id;
                out.serId = server.serId.empty() ? 0 : server.serId.front();
                out.deviceId = static_cast<uint32_t>(i);
                return true;
            }
        }
        return false;
    }
};

enum class RequestType : uint32_t {
    kLocalCopy = 0,   // 本地拷贝
    kLocalReduce,     // 本地归约
    kWrite,           // 远端写
    kRead,            // 远端读
    kWriteReduce,     // 写 + 归约
    kReadReduce,      // 读 + 归约
    kSync,            // 同步原语
    kCustom,          // 自定义请求
};

struct Request {
    RequestType type;
    uint32_t src_rank = 0;       // 源 rank
    uint32_t dst_rank = 0;       // 目的 rank
    uint64_t src_offset = 0;     // 源偏移（字节）
    uint64_t dst_offset = 0;     // 目的偏移（字节）
    uint64_t data_size = 0;      // 数据字节数

    std::string data_type;       // 可选，例如 "int32" / "fp16"
    std::string reduce_op;       // 可选，例如 "sum" / "max"
    uint32_t root = 0;           // 可选，reduce/broadcast 等需要 root 的场景
};

class OpTask {
public:
    std::string op;                  // 算子类型，如 "allreduce"
    std::string algorithm;           // 算法名称，如 "oxc-ring"
    uint64_t data_size = 0;          // 数据大小（字节）
    std::string data_type;           // 数据类型，如 "int32"
    std::string reduce_op;           // 归约操作，如 "sum"
    std::vector<uint32_t> rankIds;   // 参与通信的 rank 列表
};

// ---------------------------------------------------------------------------
// 流矩阵：输出结果
// ---------------------------------------------------------------------------

struct FlowNode {
    std::string flow_id;
    std::string task_type;       // 例如 "TRANS_MEM" / "REDUCE" / "RECORD" / "WAIT" 等
    uint32_t src_rank = 0;
    uint32_t dst_rank = 0;
    uint64_t src_offset = 0;
    uint64_t dst_offset = 0;
    uint64_t data_size = 0;
    std::vector<std::string> deps;      // 直接前驱 flow_id
    std::vector<std::string> children;  // 直接后继 flow_id
};

struct FlowMatrix {
    std::vector<FlowNode> flows;
};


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