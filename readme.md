# PureCCL

![C++](https://img.shields.io/badge/C%2B%2B-17%2B-orange)
![Docker](https://img.shields.io/badge/Docker-24.04-red)
![License](https://img.shields.io/badge/License-Apache%202.0-blue)

PureCCL 是一个轻量级的集合通信算法框架。它接收组网拓扑与通信消息，编译并管理用户上传的单文件 C++ 算法（如 Ring AllReduce），按算法描述的搬运与归约请求生成通信流矩阵，并以 flows CSV 格式输出，便于模拟与验证通信算法。

## 快速开始

```bash
# 1. 构建 Docker 镜像并编译算法版本管理器
./docker/build.sh

# 2. 上传并编译示例算法 RingAllReduce
./.pureccl/bin/algo_manager upload \
  -f examples/algorithm/ring_allreduce.cpp \
  -n ring_all_reduce

# 3. 运行算法（省略 -v 时默认使用最新版本）
./.pureccl/bin/algo_manager run \
  -i examples/input/input1.json \
  -o output/ring_run \
  -n ring_all_reduce

# 4. 查看生成的 flows CSV
ls output/ring_run/
```

运行完成后，`output/ring_run/` 下会为每个 op 生成一个 `op_<三位下标>_<op>.csv`（例如 `op_000_allreduce.csv`），并生成记录容器执行信息的 `run.log`。

## 目录结构

- `src/`：算法版本管理器，包含入口 `main.cpp`、`AlgorithmVersionManager.*`、`SqliteMetadataStore.*`、`AlgorithmUtils.*`
- `src/compile_common/`：框架公共编译文件，包含 `CCLBase.h` 与内层入口 `main.cpp`
- `examples/algorithm/`：示例算法，如 `ring_allreduce.cpp`
- `examples/input/`：拓扑与通信消息示例
- `docs/`：需求与接口文档

## Docker 编译与运行环境

本项目提供两个 Docker 镜像：

- `pureccl-compile:ubuntu24.04`：编译容器，包含 `g++`、Boost 头文件、SQLite 头文件，用于编译算法源码和版本管理器；
- `pureccl-run:ubuntu24.04`：运行容器，仅包含运行算法二进制所需的最小运行库。

### 1. 构建镜像并编译管理器

```bash
./docker/build.sh
```

脚本会：

1. 构建 `docker/Dockerfile.compile` 和 `docker/Dockerfile.run`；
2. 在编译容器中编译宿主机使用的版本管理器：

```text
.pureccl/bin/algo_manager
```

镜像名可以通过环境变量覆盖：

```bash
PURECCL_COMPILE_IMAGE=my-compile:latest \
PURECCL_RUN_IMAGE=my-run:latest \
./docker/build.sh
```

### 2. 容器隔离策略

`algo_manager` 在宿主机运行，但内部会启动隔离容器执行用户代码：

- 编译阶段：
  - 使用编译镜像；
  - `--network none`；
  - `--cap-drop ALL`；
  - `--security-opt no-new-privileges`；
  - 非 root 用户（当前 uid:gid）；
  - 只读根文件系统 + 临时 `/tmp`；
  - 只读挂载 `src/compile_common`，仅可写当前构建目录；
  - 限制 pids、内存、CPU。

- 运行阶段：
  - 使用运行镜像；
  - 只读挂载 runner 和输入 JSON 到 `/sandbox`；
  - 仅将本次输出目录挂载到 `/output`；
  - 无网络、只读根文件系统、非 root、cap-drop、资源限制和只读临时目录。

## 算法上传（编译入库）

### 1. 编译算法版本管理器

推荐使用 Docker 方式：

```bash
./docker/build.sh
```

也可以直接在宿主机编译（需要本机有 g++、Boost、SQLite3 开发库，且 Docker 中已存在上述两个镜像）：

```bash
mkdir -p .pureccl/bin
g++ -std=c++17 -Wall -Wextra \
  src/main.cpp \
  src/AlgorithmVersionManager.cpp \
  src/AlgorithmUtils.cpp \
  src/DockerSandbox.cpp \
  src/SqliteMetadataStore.cpp \
  -lsqlite3 \
  -o .pureccl/bin/algo_manager
```

### 2. 上传算法

```bash
./.pureccl/bin/algo_manager upload \
  -f examples/algorithm/ring_allreduce.cpp \
  -n ring_all_reduce \
  -w . \
  -p src/compile_common
```

参数说明：

- `-f/--file/--source`：用户算法源码文件路径；
- `-n/--name/--algorithm`：算法名称；
- `-w/--workspace`：工作区根目录，默认 `.`；
- `-p/--compile-common/--compile-common-dir`：公共编译目录，默认 `src/compile_common`；
- `-u/--update`：使用原算法名追加版本，省略时同名上传会自动重命名。

算法源码必须在文件末尾的全局作用域声明唯一入口，例如 `PURECCL_REGISTER_ALGORITHM(RingAllReduce);`。已有源码如果还没有这行，重新上传前需补上。未注册或重复注册会导致编译失败。

成功时会输出类似信息并返回 `0`：

```text
upload success: algorithm=ring_all_reduce version=v1 uid=... source=.pureccl/bin/algorithms/revisions/<uid>/source/ring_allreduce.cpp
```

算法产物集中在 `-w/--workspace` 指定的工作区（默认当前目录）的 `.pureccl/` 下。管理器本身由构建脚本生成到项目的 `.pureccl/bin/`，运行结果仍写入 `-o` 指定的目录。

```text
.pureccl/metadata.db                                          # 算法版本与运行记录
.pureccl/staging/<uid>/build/                                 # 本次上传的临时编译目录
.pureccl/bin/algorithms/revisions/<uid>/source/<source_file>   # 实际编译的源码
.pureccl/bin/algorithms/revisions/<uid>/compile.log            # 编译日志
.pureccl/bin/algorithms/revisions/<uid>/runner                 # 编译产物
```

同一个本地 workspace 支持多进程并发上传。各请求独立编译，随后原子移动整套产物，再由 SQLite 短事务按提交顺序分配算法名和版本。查询和运行只使用数据库中已提交的记录；并发运行请为每次调用指定不同的 `-o` 目录。

当前版本只使用上述布局和 SQLite 元数据，不读取或导入旧算法目录与 `manifest.json`。旧工作区需要重新上传算法源码。运行记录写入 `runs` 表。

编译失败时不会入库，错误信息会输出到 `stderr`（包含编译报错日志），程序返回 `1`。请求正常失败时清理本次上传的文件。进程被强制终止时可能留下临时目录或未提交的 revision，这些产物不会被查询或运行选中。

如果上传的算法名在工作区中已存在，会自动追加后缀生成新名称，例如 `ring_all_reduce` 已存在时，下次上传得到 `ring_all_reduce(1)`，再次重复得到 `ring_all_reduce(2)`，并在输出信息的 `algorithm=` 字段返回实际入库名称；触发自动重命名时，控制台还会输出类似提示：

```text
notice: algorithm name 'ring_all_reduce' already exists, renamed to 'ring_all_reduce(1)'
```

## 算法运行

已入库并编译成功的算法可以直接运行：

```bash
# 指定版本运行
./.pureccl/bin/algo_manager run \
  -i examples/input/input1.json \
  -o output/ring_run \
  -n ring_all_reduce \
  -v v1

# 不指定版本时默认使用最新版本
./.pureccl/bin/algo_manager run \
  -i examples/input/input1.json \
  -o output/ring_run_latest \
  -n ring_all_reduce
```

参数说明：

- `-i/--input`：输入 JSON 文件路径；
- `-o/--output`：flows CSV 输出目录（每个 op 生成一个 `op_<下标>_<op>.csv`）；
- `-n/--name/--algorithm`：已入库算法名称；
- `-v/--version`：可选版本号（`v1`、`v2`...），省略时选择最新版本；
- `-w/--workspace`：工作区根目录，默认 `.`；
- `--enable-buffer`：开启逻辑缓冲区，默认关闭；不指定时行为与原有版本完全一致；
- `--buffer-size <bytes>`：逻辑缓冲区大小（字节），必须和 `--enable-buffer` 一起使用；省略时每个 op 的缓冲区大小默认等于该 op 的 `data_size`，显式指定时对所有 op 使用同一大小。

成功返回 `0`，失败时错误信息输出到 `stderr` 并返回 `1`。

注意：当前 `upload` 和 `run` 默认通过 Docker 容器执行编译和运行，需要先执行 `./docker/build.sh` 构建镜像；运行时会自动在 `<output_dir>/run.log` 中记录容器执行命令和输出。

## 逻辑缓冲区

开启 `--enable-buffer` 后，每个 rank 的逻辑地址布局为：

```text
[0, D)             数据区，D = op 的 data_size
[D, D + 1)         空洞，地址 D 不可访问
[D + 1, D + 1 + B) 缓冲区，B = --buffer-size 指定的值，省略时 B = D
```

- 一条流（Request）的源地址区间和目标地址区间必须各自完整落在单一区域内，不能跨越空洞或区域边界；源和目标可以分别位于数据区和缓冲区（例如本地拷贝数据区到缓冲区，或跨 rank 写入对端缓冲区）。
- flows CSV 格式不变，偏移仍为逻辑绝对偏移；缓冲区内的偏移位于 `[D + 1, D + 1 + B)`。
- 算法通过 `task.buffer_enabled`、`task.buffer_base`（等于 `D + 1`）、`task.buffer_size` 使用缓冲区，`task.data_size` 仍为原始数据区大小 `D`；不使用缓冲区的算法在开启后输出不变。
- 修改 `compile_common` 后，已有算法版本需要重新 `upload` 编译才能支持 `--enable-buffer`；关闭缓冲区时旧版本二进制仍可正常运行。
