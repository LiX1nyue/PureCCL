# PureCCL

PureCCL 是一个轻量级的集合通信算法框架。它接收组网拓扑与通信消息，编译并管理用户上传的单文件 C++ 算法（如 Ring AllReduce），按算法描述的搬运与归约请求生成通信流矩阵，并以 flows CSV 格式输出，便于模拟与验证通信算法。

## 目录结构

- `src/`：算法版本管理器，包含入口 `main.cpp`、`AlgorithmVersionManager.*`、`AlgorithmUtils.*`
- `src/compile_common/`：框架公共编译文件，包含 `CCLBase.h` 与内层入口 `main.cpp`
- `examples/algorithm/`：示例算法，如 `ring_allreduce.cpp`
- `examples/input/`：拓扑与通信消息示例
- `docs/`：需求与接口文档

## 算法上传（编译入库）

### 1. 编译算法版本管理器

在仓库根目录执行：

```bash
g++ -std=c++17 -Wall -Wextra \
  src/main.cpp \
  src/AlgorithmVersionManager.cpp \
  src/AlgorithmUtils.cpp \
  -o bin/algo_manager
```

### 2. 上传算法

```bash
./bin/algo_manager upload \
  -f examples/algorithm/ring_allreduce.cpp \
  -n ring_all_reduce \
  -c RingAllReduce \
  -w . \
  -p src/compile_common
```

参数说明：

- `-f/--file/--source`：用户算法源码文件路径；
- `-n/--name/--algorithm`：算法名称；
- `-c/--class`：算法 C++ 类名，例如 `RingAllReduce`；
- `-w/--workspace`：工作区根目录，默认 `.`；
- `-p/--compile-common/--compile-common-dir`：公共编译目录，默认 `src/compile_common`。

成功时会输出类似信息并返回 `0`：

```text
upload success: algorithm=ring_all_reduce version=v1 uid=... source=./algorithms/ring_all_reduce/v1/source/ring_allreduce.cpp
```

生成的主要文件：

```text
algorithms/<algorithm>/vN/source/<source_file>  # 入库源码
algorithms/<algorithm>/vN/manifest.json         # 版本与构建信息
build/algorithms/<algorithm>/vN/compile.log     # 编译日志
bin/algorithms/<algorithm>/vN/runner            # 编译产物
```

编译失败时不会入库，错误信息会输出到 `stderr`（包含编译报错日志），程序返回 `1`。

如果上传的算法名在工作区中已存在，会自动追加后缀生成新名称，例如 `ring_all_reduce` 已存在时，下次上传得到 `ring_all_reduce(1)`，再次重复得到 `ring_all_reduce(2)`，并在输出信息的 `algorithm=` 字段返回实际入库名称。

## 算法运行

已入库并编译成功的算法可以直接运行：

```bash
# 指定版本运行
./bin/algo_manager run \
  -i examples/input/input1.json \
  -o output/ring_run \
  -n ring_all_reduce \
  -v v1

# 不指定版本时默认使用最新版本
./bin/algo_manager run \
  -i examples/input/input1.json \
  -o output/ring_run_latest \
  -n ring_all_reduce
```

参数说明：

- `-i/--input`：输入 JSON 文件路径；
- `-o/--output`：flows CSV 输出目录（每个 op 生成一个 `op_<下标>_<op>.csv`）；
- `-n/--name/--algorithm`：已入库算法名称；
- `-v/--version`：可选版本号（`v1`、`v2`...），省略时选择最新版本；
- `-w/--workspace`：工作区根目录，默认 `.`。

成功返回 `0`，失败时错误信息输出到 `stderr` 并返回 `1`。
