# PureCCL Agent 规则

轻量级集合通信算法框架（简化版 HCCL）：输入拓扑 + 通信消息 + 单文件 C++ 算法，输出每 op 一个 flows CSV。纯 C++17，无 CMake/Makefile/CI/自动化测试；依赖 Boost.PropertyTree 头文件、libsqlite3（管理器）和 Docker（`upload`/`run`）。

## 构建与验证

- 官方构建：在本目录执行 `./docker/build.sh`。它构建 `pureccl-compile:ubuntu24.04`、`pureccl-run:ubuntu24.04` 并在容器内编译 `.pureccl/bin/algo_manager`。`upload`/`run` 始终调用 Docker 沙箱，未构建镜像会失败；镜像名可用 `PURECCL_COMPILE_IMAGE` / `PURECCL_RUN_IMAGE` 覆盖。
- 宿主机可直接编译管理器（但 `upload`/`run` 仍需要 Docker 镜像）：
  ```bash
  mkdir -p .pureccl/bin
  g++ -std=c++17 -Wall -Wextra \
    src/main.cpp src/AlgorithmManager.cpp src/AlgorithmUtils.cpp \
    src/DockerSandbox.cpp src/SqliteMetadataStore.cpp -lsqlite3 -o .pureccl/bin/algo_manager
  ```
- 手工验证内层算法二进制（必须只对 `main.cpp` 用 `-include`，其他框架 `.cpp` 不带 `-include`，与 `DockerSandbox.cpp` 一致）：
  ```bash
  g++ -std=c++17 -Wall -Wextra -Isrc/compile_common \
    -include examples/algorithm/ring_allreduce.cpp \
    -c src/compile_common/main.cpp -o /tmp/pureccl_ring_main.o
  g++ -std=c++17 -Wall -Wextra -Isrc/compile_common \
    /tmp/pureccl_ring_main.o src/compile_common/load_input.cpp \
    src/compile_common/CCLBase.cpp src/compile_common/CCLRunner.cpp \
    -o /tmp/pureccl_ring
  /tmp/pureccl_ring -i examples/input/input1.json -o /tmp/out_dir
  ```
  `examples/algorithm/ring_allreduce.cpp` 是没有 `main` 的示例算法，支持 `allreduce` / `reducescatter` / `allgather`（含 `reduce_scatter`、`all_gather` 别名）。
- 无版本管理机制，一个名称对应一个算法。`upload` 自动把算法名改成 `name_YYYY-MM-DD_HH:MM:SS`（本地时间），仍重名时依次追加 `(1)`~`(10)`；原始名称最多 120 个字符，由 SQLite 短事务分配。`run` 只接收 `-n`，不再支持 `-v`；`upload` 不再支持 `-u`。
- 上传命令不再接收 `-c`；算法文件须在目标类定义后通过 `PURECCL_REGISTER_ALGORITHM(ClassName);` 注册唯一入口。

## 目录与产物

- `src/`：算法管理器（`main.cpp`、`AlgorithmManager.*`、`SqliteMetadataStore.*`、`DockerSandbox.*`、`AlgorithmUtils.*`）。
- `src/compile_common/`：框架编译单元（`CCLTypes.h`、`CCLBase.*`、`CCLRunner.*`、`load_input.*`、内层 `main.cpp`）。注意目录在 `src/` 下，不是仓库根的 `compile_common/`。
- 管理器构建在项目的 `.pureccl/bin/algo_manager`。算法产物相对 `-w/--workspace`（默认 `.`）：每次上传在 `.pureccl/staging/<uid>/build/` 编译，成功后源码、编译缓存、日志和 runner 一起发布到 `.pureccl/bin/algorithms/revisions/<uid>/`，再写入 `.pureccl/metadata.db`。不读取或导入旧算法目录及 `manifest.json`。并发运行使用独立的 `-o` 目录。

## 算法 API 与易错点

- 用户算法继承 `CCLBase`，只需实现 `Run(topoContext, task)`；请求必须经 `ExucuteDataTransfer(request)` 提交，结束必须调用无参 `OutputFlowCSV()`。`FlowMatrix`、输出路径等为 `private`，`CCLRunner` 是 friend 负责注入路径和任务上下文。
- 保留既有拼写/契约：`ExucuteDataTransfer`、`loadinput`、`serId`、`rankIds`、`data_type` 等不要顺手改名。
- 数据类型字节数只认 `CCLBase.cpp` 的 `kElementSize` 白名单（`CCLFlowsChecker` 有同步副本）；未知类型返回 0。
- 内层 `main.cpp` 顺序处理全部 ops，每 op 新建算法实例并输出 `op_<三位下标>_<op>.csv`；某 op 失败仍继续后续 op，最终返回非零。
- `OutputFlowCSV()` 当前固定写 9 列：`flow_id,task_type,src_rank,dst_rank,src_offset,dst_offset,datasize,deps,children`；`task_type` 由 `CCLBase` 映射为 `TRANS_MEM`/`REDUCE`/`SYNC_STREAM`，`kCustom` 不支持。
- `load_input.cpp` 用 Boost.PropertyTree 并捕获异常返回 `false`，还会校验拓扑与任务 rank（重复/缺失即失败）；旧说明“无 try/catch”已过时。接口以 `CCLBase.h` 为准，`docs/需求文档.md` 是早期草案；`docs/hccl-vm服务_HTTP接口文档_2026-11-04.md` 是上游格式参考，其中 `test/hccl_vm/...` 路径不在本仓库。
