# PureCCL Agent 规则

轻量级集合通信算法框架（简化版 HCCL）：输入拓扑 + 通信消息 + 单文件 C++ 算法，输出 flows CSV 流矩阵。仓库目前是早期骨架，**没有** CMakeLists/Makefile/测试脚本/CI，不要假设这些存在。

## 构建与验证

- 唯一外部依赖是系统已装的 Boost.PropertyTree（头文件，`/usr/include/boost`）。
- 手工编译内层算法二进制验证（必须通过 `PURECCL_ALGORITHM_CLASS` 固定算法类，并用 `-include` 让类定义对 `main.cpp` 可见）：
  ```bash
  g++ -std=c++17 -Wall -Wextra -Icompile_common \
    -include examples/ring_allreduce.cpp \
    -DPURECCL_ALGORITHM_CLASS=RingAllReduce \
    compile_common/main.cpp compile_common/load_input.cpp compile_common/CCLBase.cpp compile_common/CCLRunner.cpp \
    -o /tmp/pureccl_ring
  /tmp/pureccl_ring -i input/input1.json -o /tmp/out_dir
  ```
- `examples/ring_allreduce.cpp` 是示例算法；只实现 `Run`，本身没有 `main`。后续版本管理程序编译时应将 `-include`/`-DPURECCL_ALGORITHM_CLASS` 只作用于 `main.cpp` 的编译，避免用户代码被注入其他框架编译单元。

## 目录与现状

- `compile_common/`：`CCLTypes.h`（全部数据结构）、`CCLBase.h/.cpp`（算法基类 + `GetElementSize`）、`CCLRunner.h/.cpp`（框架运行器）、`load_input.h/.cpp`（JSON 解析，`loadinput`）、`main.cpp`（内层算法二进制入口）。
- `main.cpp` 读取 `-i/--input` 与 `-o/--output`（输出目录），顺序处理 `taskList` 中全部 ops：每个 op 按编译期宏 `PURECCL_ALGORITHM_CLASS` 新建算法实例，通过 `CCLRunner` 落盘到 `op_<三位下标>_<op>.csv`；有 op 失败时继续处理后续 op，最终返回非零。算法注册/编译/版本管理程序尚未实现。
- `ExucuteDataTransfer` 已实现：每个请求生成一条 `FlowNode`，按源/目的 rank 的最近流建立依赖，并校验请求类型、rank、数据类型、归约操作、数据大小和偏移范围（修复记录见 `安全性存疑文件.md`）。`OutputFlowCSV` 已实现：按九列格式写 flows CSV；输出路径只能由 `main` 构造 `CCLRunner(output_path)` 后经 `RunAlgorithm()` 注入 `CCLBase`，用户算法只能调用无参 `OutputFlowCSV()`，路径为空/写文件失败返回 -1。
- `input/input1.json`：示例输入。`docs/`：需求文档 + 上游 hccl-vm HTTP 接口文档。

## 算法 API 约定（改代码前先看）

- 用户算法继承 `CCLBase`，只需实现 `Run(topoContext, task)`；数据搬运/归约必须经 `ExucuteDataTransfer(topoContext, request)` 提交，结束必须调用 `OutputFlowCSV()` 落盘；算法不得自行构造 `FlowMatrix` 或直接写文件。
- `CCLBase` 内部状态（`flow_matrix_`、`output_path_` 等）均为 `private`，只读访问用 `GetFlowMatrix()`；`CCLRunner` 是 `CCLBase` 的 friend，独占 `SetOutputPath()` 权限。`Run` 仍是纯虚接口，`ExucuteDataTransfer`、`OutputFlowCSV` 已由基类实现。`docs/需求文档.md` 里的 `GetTopoConetxt`/`GetOpTask`/带 `FlowMatrix` 参数的版本是旧草案，以 `compile_common/CCLBase.h` 为准。
- 保留既有拼写：`ExucuteDataTransfer`、`loadinput`、字段名 `serId`/`rankIds`/`data_type` 等是公共接口/JSON 契约，不要顺手改名。
- 数据类型字节数只认 `CCLBase.cpp` 中 `kElementSize` 表白名单（含 `bfloat16`、`float`、`double` 等别名）；未知类型返回 0，算法据此返回 `kNotSupported`。

## 输入/输出约束

- 输入 JSON 格式：顶层 `cluster{name,spd_num,ocsd_num,pod_num,server_num,server_list[{spd_id,ocsd_id,pod_id,serId[],rankIds[]}]}` 和 `ops[{op,algorithm?,data_size,data_type,reduce_op,rankIds[]}]`；`algorithm` 可省略（默认空串）。
- `load_input.cpp` 用 Boost.PropertyTree 按字符串取值，缺字段会抛异常；虽然声明“失败返回 false”，实际没有 try/catch，错误输入会直接终止。新增字段解析时注意这一点。
- flows CSV 固定九列：`flow_id,task_type,src_rank,dst_rank,src_offset,dst_offset,datasize,deps,children`；紧凑格式（带 `rankIds`）追加 `src_global_rank,dst_global_rank` 两列。`task_type` 数据面为 `TRANS_MEM/BATCH_TRANS_MEM/REDUCE/BATCH_REDUCE`，控制面为 `RECORD/WAIT/SYNC_STREAM`；拆片节点 `flow_id` 形如 `<id>#<idx>`。
- `docs/hccl-vm服务_HTTP接口文档_2026-11-04.md` 是上游仿真服务文档的拷贝，用于对齐输入/产物格式；文中引用的 `test/hccl_vm/...` 等路径不在本仓库。
