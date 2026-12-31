# PureCCL 接口约定与算法要求

## 算法目的

根据输入拓扑和算子任务，编排参与 rank 之间及各 rank 内部的操作，由框架记录为通信流。正确性的标准是：从算子规定的初始数据分布出发，按流中的依赖关系执行这些操作后，所需的输出数据应出现在算子指定的 rank。

## 算法文件

- 提交一个 C++17 `.cpp` 文件，包含 `#include "CCLBase.h"`。该头文件已包含 `CCLTypes.h`；不要复制附录中的类型定义，也不要定义 `main()`。
- 算法类公开继承 `CCLBase`，可默认构造。只需实现 `Status Run(const TopoContext& topoContext, const OpTask& task) const override`。每次调用处理一个 op，各 op 使用独立实例。
- 在算法文件末尾的全局作用域写 `PURECCL_REGISTER_ALGORITHM(ClassName);`。如果类定义在命名空间里，使用 `命名空间::类名`。每个文件仅注册一次；未注册或重复注册都会导致编译失败。上传命令不传 C++ 类名。
- 遇到未支持的 `task.op`，先调用 `ReportError(message)` 说明算法名和请求的算子名，再返回 `Status::kNotSupported`。不要在此分支直接 `return ReportError(message)`，因为它返回的是 `Status::kError`。对支持的算子，按算法定义检查 rank 数量、数据切分和拓扑等前提，再按阶段、轮次提交请求。
- 用 `Copy(task, src_rank, dst_rank, src_offset, dst_offset, data_size)` 覆盖目的区间；用同参数的 `Reduce` 将源区间归约到目的区间。二者取当前 `Run` 的 `task.data_type`，只有 `Reduce` 使用 `task.reduce_op`。偏移和长度均以字节计。同 rank 自动用本地操作，跨 rank 用远端写。显式远端读或同步等仍用 `ExucuteDataTransfer(request)`。
- 三种接口均返回请求状态；若不是 `Status::kOk`，立即返回该状态。所有请求成功后执行 `return OutputFlowCSV() == 0 ? Status::kOk : Status::kError;`。不自行构造流矩阵或写 CSV。
- 算法发现输入或自身前提错误时可调用 `ReportError(message)`：框架将消息打印到 stderr，并在该 op 的 CSV 同目录写入同 basename 的 `.log`。
- 逻辑缓冲区由运行方决定是否开启和缓冲区大小，算法不能自行开启缓冲区，只能通过 `task.buffer_enabled` 判断当前是否开启；未开启时只能使用数据区 `[0, task.data_size)`。开启后每个 rank 的逻辑地址布局为：数据区 `[0, D)`、空洞 `[D, D + 1)`（不可访问）、缓冲区 `[D + 1, D + 1 + B)`，其中 `D = task.data_size`，`B = task.buffer_size`，`task.buffer_base = D + 1`。
- 所有偏移均为逻辑绝对偏移；访问缓冲区时使用 `task.buffer_base + 相对偏移`。单条流的源、目的区间必须各自完整落在数据区或缓冲区之一，不能跨区或包含地址 `D`。

## 请求约定

| 项目 | 算法应遵守的规则 |
|---|---|
| rank | 框架在进入 `Run` 前校验任务 rank 唯一且存在于拓扑中。数据请求使用 `task.rankIds` 中的全局 rank，不能把列表下标当作 rank。本地请求要求 `src_rank == dst_rank`。 |
| 字节范围 | `src_offset`、`dst_offset`、`data_size` 均以字节计，数据请求长度大于零。未开启缓冲区时源、目的区间均须落在 `[0, task.data_size)` 内；开启缓冲区时，源、目的区间须各自完整落在数据区 `[0, task.data_size)` 或缓冲区 `[task.buffer_base, task.buffer_base + task.buffer_size)` 之一，不能跨区。 |
| 元素与归约 | 对有类型的数据按元素边界切分，`GetElementSize(task.data_type)` 返回 0 表示类型未知。归约请求必须指定 `reduce_op`，支持 `sum`、`prod`、`min`、`max`。 |
| 请求类型 | 显式设置 `request.type`。拷贝、读写生成 `TRANS_MEM`；本地或远端归约生成 `REDUCE`；`kSync` 生成 `SYNC_STREAM`；`kCustom` 不支持。 |
| 执行顺序 | 新流依赖源、目的 rank 各自最近参与的流。仅先后提交两组请求不会自动形成全局屏障；无需手填 `deps` 或 `children`。 |

**每个算法另行给定：** 类名、支持的算子、rank 的逻辑顺序或拓扑分组、数据块划分及余数处理、每轮通信和归约规则，以及预期终态（哪个 rank 应持有哪些数据块）。可用一个小规模输入说明验收条件。

## 附录 A：`CCLBase.h` 公开接口

以下是[框架头文件](../src/compile_common/CCLBase.h)的公开签名，仅供查阅。

```cpp
uint64_t GetElementSize(const std::string& data_type);

class CCLBase {
public:
    virtual ~CCLBase() = default;
    virtual Status Run(const TopoContext& topoContext, const OpTask& task) const = 0;
    virtual Status ExucuteDataTransfer(const Request& request) const;
    Status Copy(const OpTask& task, uint32_t src_rank, uint32_t dst_rank,
                uint64_t src_offset, uint64_t dst_offset, uint64_t data_size) const;
    Status Reduce(const OpTask& task, uint32_t src_rank, uint32_t dst_rank,
                  uint64_t src_offset, uint64_t dst_offset, uint64_t data_size) const;
    virtual int OutputFlowCSV() const;
    Status ReportError(const std::string& message) const;
};
```

注册示例（`MyAlgorithm` 需实现上面的 `Run`）：

```cpp
PURECCL_REGISTER_ALGORITHM(MyAlgorithm);
```

## 附录 B：`CCLTypes.h` 公开类型

字段、类型和枚举顺序对应 [CCLTypes.h](../src/compile_common/CCLTypes.h)。`GetRankCoordinate` 仅列出签名。框架使用 `FlowNode` 和 `FlowMatrix` 记录结果，用户算法通过 `OutputFlowCSV()` 输出结果。

```cpp
enum class Status : int32_t {
    kOk = 0,
    kError = -1,
    kNotSupported = -2,
};

struct RankCoordinate {
    uint32_t rank = 0;
    uint32_t spd_id = 0;
    uint32_t ocsd_id = 0;
    uint32_t pod_id = 0;
    uint32_t serId = 0;
    uint32_t deviceId = 0;  // rank 在所属 server 的 rankIds 中的下标
};

struct ServerInfo {
    uint32_t spd_id = 0;
    uint32_t ocsd_id = 0;
    uint32_t pod_id = 0;
    std::vector<uint32_t> serId;
    std::vector<uint32_t> rankIds;
};

struct TopoContext {
    std::string name;
    uint32_t spd_num = 0;
    uint32_t ocsd_num = 0;
    uint32_t pod_num = 0;
    uint32_t server_num = 0;
    std::vector<ServerInfo> server_list;

    // 查不到该全局 rank 时返回 false。
    bool GetRankCoordinate(uint32_t rank, RankCoordinate& out) const;
};

enum class RequestType : uint32_t {
    kLocalCopy = 0,
    kLocalReduce,
    kWrite,
    kRead,
    kWriteReduce,
    kReadReduce,
    kSync,
    kCustom,
};

struct Request {
    RequestType type;
    uint32_t src_rank = 0;
    uint32_t dst_rank = 0;
    uint64_t src_offset = 0;
    uint64_t dst_offset = 0;
    uint64_t data_size = 0;
    std::string data_type;
    std::string reduce_op;
    uint32_t root = 0;
};

class OpTask {
public:
    std::string op;
    std::string algorithm;
    uint64_t data_size = 0;
    std::string data_type;
    std::string reduce_op;
    std::vector<uint32_t> rankIds;

    // 逻辑缓冲区配置；未开启时 buffer_enabled=false。
    bool buffer_enabled = false;
    uint64_t buffer_base = 0;   // 开启时等于 data_size + 1
    uint64_t buffer_size = 0;   // 开启时为缓冲区大小（字节）
};

struct FlowNode {
    std::string flow_id;
    std::string task_type;
    uint32_t src_rank = 0;
    uint32_t dst_rank = 0;
    uint64_t src_offset = 0;
    uint64_t dst_offset = 0;
    uint64_t data_size = 0;
    std::vector<std::string> deps;
    std::vector<std::string> children;
};

struct FlowMatrix {
    std::vector<FlowNode> flows;
};
```
