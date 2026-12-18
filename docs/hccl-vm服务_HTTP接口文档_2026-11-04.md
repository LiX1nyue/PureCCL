# hccl-vm 仿真服务 HTTP 接口文档

- 文档日期：2026-11-05（修订）
- 服务版本：`0.2`
- 面向：上游调用方与维护者
- 代码位置：`test/hccl_vm/tools/4layer/service/server.py`
- 相关文档：设计动机见 [`hccl-vm批处理服务_概要设计_2026-10-28.md`](./hccl-vm批处理服务_概要设计_2026-10-28.md)，部署见 [`hccl-vm 仿真服务 部署教程（2026-11-04）`](../部署文档/hccl-vm仿真服务_部署教程_2026-11-04.md)

> **本次修订重点（2026-11-05）**
>
> 1. ranktable 改为**两级生成**：作业开始时按 `cluster.server_list[].rankIds` 生成一次任务级全局表
>    （`ranktable.cluster.json`），算子级只从全局表选子集并重映射，不再按算子独立现算。
> 2. 明确执行期 rank 规则：选中集合恰为 `{0..N-1}` 用 `explicit`，否则 `remap`；
>    全局 rankId 不再要求从 0 连续。
> 3. 新增 `rank_id_mode` / `rank_map` 产物说明（`rank_id_map.json`、flows 追加列）。
> 4. 补充 384 卡规模的内存实测：32 GiB 容器稳定 OOM，需 ≥48 GiB。
>
> 2026-11-04 的修订（去掉 `super_pod_id`、`topo_meta` 增加 `spdId`）仍有效，见第 10 节变更记录。

---

## 0. 30 秒了解

服务接收一个任务，任务里包含 1 到 10000 个算子。服务异步执行，产出每个算子的数据流图（flows CSV/JSON）和 checker 校验结果。

**你只需要提供两样东西：**

1. `cluster`：任务级物理组网，描述整个集群有哪些 server，每个 server 属于哪个 spd/ocsd/pod。
2. 每个算子的 `topo_meta`：这个算子实际用到哪些 pod、server、rank。

Ascend950 的 server 内拓扑由服务内置，请求不需要额外指定。

**你不需要提供** ranktable、`topo.json`、`rootinfo`。这三样由服务端根据 `cluster` 和 `topo_meta` 生成。

**默认执行模式是 check-only**：只落库并生成数据流图，不安装 runner、不执行真实数据搬运。`mock-comm`、`mpirun` 和 rank 启动仍会执行。需要真实数据搬运时，显式设置 `HVM4_CHECK_ONLY=0` 后重启服务。

---

## 1. 最小可运行示例

下面是一个 32 卡例子：1 个 superpod、2 个 ocsd、4 个 pod，每个 pod 1 个 server，每个 server 8 张卡。

### 1.1 请求体

```json
{
  "job_name": "demo-32",
  "on_error": "continue",
  "cluster": {
    "name": "demo-32",
    "spd_num": 1,
    "ocsd_num": 2,
    "pod_num": 4,
    "server_num": 4,
    "server_list": [
      {"spd_id": 0, "ocsd_id": 2, "pod_id": 4, "serId": [4], "rankIds": [0,1,2,3,4,5,6,7]},
      {"spd_id": 0, "ocsd_id": 5, "pod_id": 10, "serId": [10], "rankIds": [8,9,10,11,12,13,14,15]},
      {"spd_id": 0, "ocsd_id": 2, "pod_id": 5, "serId": [5], "rankIds": [16,17,18,19,20,21,22,23]},
      {"spd_id": 0, "ocsd_id": 5, "pod_id": 11, "serId": [11], "rankIds": [24,25,26,27,28,29,30,31]}
    ]
  },
  "ops": [
    {
        "op": "allreduce",
        "algorithm" : "oxc-ring",
        "data_size": 64,
        "data_type": "int32",
        "reduce_op": "sum",
        "rankIds": [0, 8, 16, 24]
     },
     {
        "op": "reducescatter",
        "data_size": 1024,
        "data_type": "int32",
        "reduce_op": "sum",
        "rankIds": [0,1,2,3,4,5,6,7]
     }
  ]
}
```

### 1.1.1 紧凑格式字段

上面的请求是当前推荐的紧凑格式，服务会自动生成内部的 `cluster` 和逐算子 `topo_meta`：

- `cluster.server_list[].serId`：server ID。
- `cluster.server_list[].rankIds`：该 server 的全局 rank 列表；第 i 个元素对应 device i（950 server 为 device 0..7）。
- `ops[].rankIds`：该算子选中的全局 rank。
- `ops[].data_size`：等价于 `size_min = size_max = data_size`。
- `ops[].op=reducescatter` 兼容为 内部名 `reduce_scatter`。

服务会按 `rankIds` 自动生成该算子的 `topo_meta`，上游不需要自己写 `topo_meta`，也不需要在请求里指定 `server_topo`。

**ranktable rank_id 说明（两级生成）：**

- 全局 `rankIds` 只要求**唯一且属于 cluster**，不要求从 0 开始或连续（例如 `100..163` 也可以）。
- 作业开始时（`prepare` 阶段、`hccl-vm start` 之后），服务按 `cluster.server_list[].rankIds`
  生成一次**任务级全局四层 ranktable**，落盘为 `ranktable.cluster.json`，并常驻内存。
- 每个算子只从全局表里选自己用到的子集，不重新计算地址：
  - 选中集合恰好是 `{0..N-1}`：执行期 rank 沿用原全局编号，`rank_id_mode=explicit`；
  - 否则（子集、非零基址、跨 server 不连续等）：HCCL 要求 ranktable 的 `rank_id` 连续覆盖
    `0..rank_count-1`，服务重映射为 `0..N-1`，`rank_id_mode=remap`。
    例如选中 `[0, 8, 16, 24]` 会按拓扑顺序映射为 `0→0, 1→16, 2→8, 3→24`。
- 全局 rankId 与执行期 rank 的对应关系写入每个算子目录的 `rank_id_map.json`
  （`global_rank_id` 字段），flow 产物同步补充全局列，详见 5.5。

旧格式（`cluster.server_list[].id` + 算子级 `topo_meta` + `size_min/size_max`）仍然兼容，4.3/4.4 描述的是这套内部格式。

### 1.2 提交、轮询、取产物

```bash
BASE=http://127.0.0.1:18080

# 提交
JOB=$(curl -s -X POST $BASE/v1/jobs \
  -H 'Content-Type: application/json' \
  --data-binary @job.json \
  | python3 -c 'import json,sys; print(json.load(sys.stdin)["job_id"])')
echo "job=$JOB"

# 轮询，5 到 10 秒一次
while true; do
  ST=$(curl -s $BASE/v1/jobs/$JOB | python3 -c 'import json,sys; print(json.load(sys.stdin)["status"])')
  echo "status=$ST"
  case "$ST" in succeeded|failed|cancelled|interrupted) break ;; esac
  sleep 10
done

# 取产物
curl -s -o result.zip $BASE/v1/jobs/$JOB/archive
unzip -l result.zip
```

### 1.3 你会得到什么

```text
op_000_allreduce/
├── flows/
│   ├── flows_hccl_world_group_0000000000000000_iter0.csv
│   ├── flows_hccl_world_group_0000000000000000_iter0.json
│   ├── flows_hccl_world_group_0000000000000000_iter1.csv
│   └── flows_hccl_world_group_0000000000000000_iter1.json
├── graph/
│   ├── graph.msgpack
│   └── layout.msgpack
├── validation/
│   └── issues.msgpack
├── rank_id_map.json          # 执行期 rank ↔ 全局 rankId
├── evidence.txt
└── op.json
```

作业目录下另有任务级产物：`ranktable.cluster.json`（全局表，整个作业一份）、
`ranktable.cluster.rank_map.json`（全局表为 remap 时才生成）、
`ranktable.4layer.json` / `topo.4layer.json` / `rootinfo.4layer.json`（逐算子覆盖写，见 5.4）。

主产物是 `flows/*.csv`，九列（紧凑格式作业追加两列全局 rank，见 5.5 节）。check-only 模式下 flows 仍然会产出。

> 大 rank 数或作业时序原因，归档里可能只有 iter0 的 flows；以实际存在的 `flows_*.json` 为准，校验时选最后一个存在的 iter 文件。

---

## 2. 核心概念

### 2.1 任务、算子、执行顺序

| 概念 | 说明 |
|---|---|
| 任务（job） | 一次 `POST /v1/jobs`。任务级 `cluster` 固定。 |
| 算子（op） | `ops[]` 里的一项，有自己的 `topo_meta`。 |
| 执行顺序 | 同一任务内算子按数组顺序串行执行；不同任务之间可并行。 |
| 失败策略 | `on_error=continue` 继续后续算子；`abort` 停止，后续标 `skipped`。 |

### 2.2 四层 ID：spd > ocsd > pod > server > rank

```text
spd（逻辑超节点）
└── ocsd（OCS 域）
    └── pod
        └── server（通常 8 张卡）
            └── rank（卡在 server 内的编号）
```

四个编号全部由上游提供，服务端原样使用，不做“必须从 0 连续”之类的限制：

| 字段 | 含义 | 约束 |
|---|---|---|
| `spd_id` | 逻辑超节点编号 | 非负整数；可以有多个 spd，不要求连续 |
| `ocsd_id` | OCS 域编号 | 非负整数；同一个 `(spd_id, ocsd_id)` 下可以有多个 pod |
| `pod_id` | pod 编号 | 非负整数；可以和别的 `(spd_id, ocsd_id)` 下的 pod 重号 |
| `id` / `id_range` | server 在 pod 内的编号 | 必须与 `topo_meta` 的 `serId` 对应 |
| `ranks` | server 内使用的卡号列表 | 必须是该 server 实际存在的 device id |

**唯一键**：`(spd_id, ocsd_id, pod_id, id)`。不同 spd 或不同 ocsd 下允许出现相同的 `pod_id`。

**新请求不要传 `super_pod_id`**。它是旧版引擎目录索引，当前只在 `pod_id` 缺省时作为兜底读取，不再参与分组。显式传了也不会报错，但不应再使用。

服务端会按四层生成目录：

```text
config/network/cluster/<cluster_name>/
└── superpod{spd}/ocsd{ocsd}/pod{pod}/server{srv}/
```

ranktable 的层命名：

| 层 | `net_instance_id` 示例 |
|---|---|
| L0 | `spd_0_ocsd_0_pod_0_srv_0` |
| L1 | `spd_0_ocsd_0_pod_0` |
| L2 | `spd_0_ocsd_0` |
| L3 | `spd_0` |

多 superpod 时 L3 会出现 `spd_0`、`spd_1` 等多个实例。

### 2.3 cluster、topo_meta 的分工

| 字段 | 层级 | 回答什么问题 | 生命周期 |
|---|---|---|---|
| `cluster` | 任务级 | 整个集群有哪些 server，每个 server 属于哪个 spd/ocsd/pod | 整个任务固定 |
| `topo_meta` | 算子级 | 这个算子实际用到哪些 pod、server、rank | 该算子执行期间 |

服务端用 `cluster` + 内置 950 server 拓扑生成四层 ranktable，你不需要自己算。生成分两级：

1. **任务级全局表**：作业开始时按 `cluster.server_list[].rankIds` 生成一次，覆盖全部 server/device；
2. **算子级子表**：按该算子的 `topo_meta` 从全局表选子集并重映射执行期 rank。

这样同一作业里不同算子的 rank 子集共享同一份四层地址与全局 rankId 口径，不会各自重算导致不一致。

### 2.4 执行模式：check-only（默认）与 normal

| 模式 | 安装 runner | 真实数据搬运 | 产出 flows | 适用 |
|---|---|---|---|---|
| check-only（默认） | 否 | 否 | 是 | 只需要数据流图、校验结果 |
| normal | 是 | 是 | 是 | 需要真实数据面行为 |

- 默认 `HVM4_CHECK_ONLY=1`。
- 切到 normal：设置 `HVM4_CHECK_ONLY=0` 后重启服务。
- check-only 仍然执行 `mock-comm`、`mpirun` 和 rank 启动，省掉的是 runner 的数据搬运。
- 同一份 64 卡双 superpod 请求实测：check-only 作业 70.4 秒、算子 57.7 秒；normal 作业 85.0 秒、算子 71.7 秒。check-only 作业耗时低 17.2%，算子耗时低 19.5%。

---

## 3. 接口一览

| 方法 | 路径 | 作用 |
|---|---|---|
| `GET` | `/v1/health` | 健康检查 + 全局负载 |
| `POST` | `/v1/jobs` | 提交任务 |
| `GET` | `/v1/jobs/{job_id}` | 查进度 |
| `GET` | `/v1/jobs/{job_id}/results` | 查结果清单 |
| `GET` | `/v1/jobs/{job_id}/archive` | 下载产物 zip |
| `POST` | `/v1/jobs/{job_id}/cancel` | 取消 |

`job_id` 格式：`job_YYYYMMDD_HHMMSS_xxxx`，正则 `^job_[0-9]{8}_[0-9]{6}_[0-9a-f]{4}$`。

典型流程：

```text
POST /v1/jobs                 -> 202，返回 job_id，状态 running 或 queued
GET  /v1/jobs/{job_id}        -> queued -> running -> succeeded / failed / cancelled
GET  /v1/jobs/{job_id}/archive -> zip
```

---

## 4. `POST /v1/jobs`

### 4.1 请求头

| 头 | 必填 | 说明 |
|---|---|---|
| `Content-Type` | 是 | `application/json` |
| `Content-Length` | 是 | 必须提供，否则 `400` |

### 4.2 顶层字段

| 字段 | 必填 | 类型 | 说明 |
|---|---|---|---|
| `cluster` | 是 | object | 任务级物理组网，见 4.4 |
| `ops` | 是 | array | 算子数组，1 到 10000 个，顺序即执行顺序 |
| `topo_meta` | 否 | object | 任务级默认通信域；算子未自带时使用 |
| `job_name` | 否 | string | `A-Za-z0-9_.-`，长度 1 到 64 |
| `on_error` | 否 | string | `continue`（默认）或 `abort` |

> 最小请求需要 `cluster` 和 `ops`。如果 `ops[]` 里没有 `topo_meta`，任务级必须提供 `topo_meta`。

### 4.3 算子字段

> 这里是内部兼容格式。上游推荐使用 1.1 的紧凑格式（`rankIds` + `data_size`）；服务会自动转换。

| 字段 | 必填 | 类型 | 取值或默认 |
|---|---|---|---|
| `op` | 是 | string | `allreduce` / `reduce_scatter` / `allgather` / `alltoall` / `alltoallv` |
| `size_min` | 是 | int | 字节数，接口范围 0 到 2^40；实际执行需大于 0，建议填正整数 |
| `size_max` | 是 | int | 字节数，0 到 2^40，且必须大于等于 `size_min`；实际执行需大于 0 |
| `data_type` | 是 | string | 见 4.8 |
| `topo_meta` | 否 | object | 该算子的通信域；任务级给了则可省 |
| `reduce_op` | 否 | string | `sum`（默认）/ `prod` / `min` / `max` |
| `warmup` | 否 | int | 默认 0，范围 0 到 100000 |
| `iters` | 否 | int | 默认 1，范围 1 到 100000 |
| `check_count` | 否 | int | 默认 1，范围 0 到 2 |
| `timeout_seconds` | 否 | int | 默认 1800，范围 1 到 86400 |

#### 4.3.1 `size_min` / `size_max` 的含义

`size_min` 和 `size_max` 描述**本次算子测试的数据量范围**，单位是**字节**，不是元素个数。服务会把它们分别作为测试程序的 `-b/--minbytes` 和 `-e/--maxbytes` 传入。对 allreduce 这类算子，可以理解为每个 rank 的输入缓冲区字节数；具体 send/recv 大小由算子和测试程序计算。

- `size_min`：最小数据量。
- `size_max`：最大数据量。
- 两者相等：只测一个数据量。例如 `64/64` 表示每个 rank 使用 64 字节执行一次 allreduce；`data_type=int32` 时按元素大小换算约为 16 个 int32 元素。
- 两者不等：在一次算子任务内，从 `size_min` 递增到 `size_max`，每个数据量点执行一遍。服务只传上下界，不额外设置步长；底层测试程序默认按 `(size_max - size_min) / 10` 的步长递增，通常是 10 段左右。
- 每个数据量点仍会按 `warmup` 和 `iters` 执行。`size_min`/`size_max` 控制单次搬运的数据量，`iters` 控制同一数据量重复多少次，两者不是一回事。

示例：

```json
{"op": "allreduce", "size_min": 64, "size_max": 64, "data_type": "int32"}
```

只测 64 字节。

```json
{"op": "allreduce", "size_min": 64, "size_max": 4096, "data_type": "int32"}
```

测 64 字节到 4096 字节之间的多个数据量点。

> 接口校验允许 `size_min=0`，但底层测试程序要求数据量大于 0，实际请求请使用正数字节。若只需要数据流图、希望缩短单算子耗时，可优先使用 `size_min=size_max=64`；数据量可能影响算法选择和 flow 形状，不能保证与真实大 size 完全一致。

### 4.4 `cluster`（任务级）

```json
{
  "name": "demo-32",
  "spd_num": 1,
  "ocsd_num": 2,
  "pod_num": 4,
  "server_num": 4,
  "server_list": [
    {"spd_id": 0, "ocsd_id": 0, "pod_id": 0, "id": [0]},
    {"spd_id": 0, "ocsd_id": 1, "pod_id": 2, "id": [0]}
  ]
}
```

> 上面只截取了两项，完整四项见 1.1；`spd_num` 等按实际填写。

| 字段 | 必填 | 说明 |
|---|---|---|
| `name` | 是 | 集群名。服务端落盘时加 `hvm_task_` 前缀，不覆盖安装根自带配置 |
| `server_list` | 是 | 非空数组，逐项描述 server |
| `spd_id` | 否 | 逻辑超节点，默认 0；多 superpod 时填不同值 |
| `ocsd_id` | 否 | OCS 域，默认 0；旧字段 `oecs_id` 仍兼容 |
| `pod_id` | 否 | pod 编号，默认取 `super_pod_id`，再缺省 0；新请求建议显式填写 |
| `id` / `id_range` | 旧格式必填 | server 在 pod 内的编号；`id` 支持单值或数组，`id_range` 是 `[begin, end]` 闭区间；紧凑格式改用 `serId` |
| `serId` | 紧凑格式必填 | 单个 server 编号（整数，也接受 `[n]` 单元素数组），语义同 `id` |
| `rankIds` | 紧凑格式必填 | 该 server 的全局 rank 列表，1..8 个；**第 i 个元素 = 这台 server 的 device i**；全局唯一 |
| `soc_version` | 否 | 省略时从内置 950 拓扑继承；不要依赖文件名推断 |
| `super_pod_id` | 否 | **旧字段，仅兼容**。新请求不要传；缺省 `pod_id` 时才会作为兜底 |

`spd_num`、`ocsd_num`、`pod_num`、`server_num` 是描述性字段，服务端会按 `server_list` 重新计算；填了也不参与校验，建议填成与实际一致，便于人工核对。

约束：

- `(spd_id, ocsd_id, pod_id, id)` 必须唯一。
- `(spd_id, ocsd_id, pod_id, serId)` 必须能在 `cluster` 中找到。
- 所有 server 的 `device_num` 必须一致，非对称组网不支持。
- 单个 pod 下 12 个 server 已实测通过（2 pod × 12 server，24 rank 和 96 rank 均成功）。旧版“超过 10 个 server 会因目录字典序导致 rank/rootinfo 错位”的问题在当前实现中未复现；192 卡失败是容器 16g 内存 OOM，不是 server 数限制。
- 四层执行器要求通信域至少 2 个 pod。

**字段与四层的对应**

| 四层 | cluster 字段 | 说明 |
|---|---|---|
| spd | `spd_id` | 逻辑超节点，可以有多个 |
| ocsd | `ocsd_id` | OCS 域 |
| pod | `pod_id` | pod 编号，可在不同 spd/ocsd 下重复 |
| srv | `id` / `id_range` | server 在 pod 内的编号 |
| rank | `topo_meta.topology[].servers[].ranks` | server 内卡号列表 |

### 4.5 server 内拓扑

Ascend950 的 server 内拓扑由服务内置，请求不需要额外指定。服务固定使用内置的 950 拓扑。

### 4.6 `topo_meta`（算子级，可回落到任务级）

```json
{
  "meta": {"podNum": 4, "serNum": 4, "rankNum": 32},
  "topology": [
    {"spdId": 0, "ocsdId": 0, "podId": 0,
     "servers": [{"serId": [0], "ranks": [0,1,2,3,4,5,6,7]}]},
    {"spdId": 0, "ocsdId": 1, "podId": 2,
     "servers": [{"serId": [0], "ranks": [0,1,2,3,4,5,6,7]}]}
  ]
}
```

> 上面只展示两项，完整四项见 1.1。

| 字段 | 必填 | 说明 |
|---|---|---|
| `meta.podNum` | 是 | `topology` 的条目数，必须等于实际 pod 数 |
| `meta.serNum` | 是 | server 总数，必须等于 `serId` / `serId_range` 展开后的数量 |
| `meta.rankNum` | 是 | 总 rank 数，直接作为 `mpirun -np`；必须等于所有 `ranks` 的元素总数 |
| `topology[].spdId` | 否 | 该 pod 所属 spd，默认 0 |
| `topology[].ocsdId` | 否 | 该 pod 所属 ocsd，默认 0；旧字段 `oecsId` 仍兼容 |
| `topology[].podId` | 是 | pod 编号 |
| `topology[].servers` | 是 | 非空数组 |
| `topology[].servers[].serId` | 是 | server 编号，单值、数组，或用 `serId_range: [begin, end]` |
| `topology[].servers[].ranks` | 是 | 该 server 内使用的卡号列表，非空 |

必须满足：

- `(spdId, ocsdId, podId)` 在 `topology` 内唯一。
- `(spdId, ocsdId, podId, serId)` 能在 `cluster.server_list` 中找到。
- `podNum` 等于 `topology` 条目数，`serNum` 等于展开后的 server 数。
- `rankNum` 等于所有 `ranks` 的元素总数；不一致会在 `mock-comm` 阶段失败。

**topo_meta 与 cluster 的对应**

| topo_meta | cluster | 说明 |
|---|---|---|
| `spdId` | `spd_id` | 必须一致 |
| `ocsdId` | `ocsd_id` | 必须一致；旧 `oecsId` 兼容 |
| `podId` | `pod_id` | 必须一致 |
| `serId` | `id` / `id_range` 展开后的 server id | 必须能查到 |
| `ranks` | 无直接字段 | server 内 device id，必须存在于该 server 的 rootinfo |

### 4.7 常用组网写法

**写法一：单 superpod，2 个 ocsd，4 个 pod，32 卡**

```text
cluster:
  spd_id 0, ocsd_id 0, pod_id 0, id [0]
  spd_id 0, ocsd_id 0, pod_id 1, id [0]
  spd_id 0, ocsd_id 1, pod_id 2, id [0]
  spd_id 0, ocsd_id 1, pod_id 3, id [0]

topo_meta:
  podNum 4, serNum 4, rankNum 32
  spdId 0, ocsdId 0/1, podId 0..3，每个 server ranks 0..7
```

**写法二：多 superpod，2 个 spd，每个 spd 2 个 ocsd、2 个 pod，64 卡**

```text
cluster:
  spd_id 0, ocsd_id 0, pod_id 0, id [0]
  spd_id 0, ocsd_id 0, pod_id 1, id [0]
  spd_id 0, ocsd_id 1, pod_id 0, id [0]
  spd_id 0, ocsd_id 1, pod_id 1, id [0]
  spd_id 1, ocsd_id 0, pod_id 0, id [0]
  spd_id 1, ocsd_id 0, pod_id 1, id [0]
  spd_id 1, ocsd_id 1, pod_id 0, id [0]
  spd_id 1, ocsd_id 1, pod_id 1, id [0]

topo_meta:
  podNum 8, serNum 8, rankNum 64
  每个 pod 的 spdId/ocsdId/podId 与 cluster 对应，server ranks 0..7
```

这份 64 卡双 superpod 请求已实测通过，L3 会生成 `spd_0` 和 `spd_1` 两个网络实例。

**写法三：128 卡**

```text
2 个 ocsd × 8 个 pod，每个 pod 2 个 server，每个 server 8 卡
podNum 8, serNum 16, rankNum 128
```

### 4.8 支持的算子和数据类型

支持的算子：

```text
allreduce  reduce_scatter  allgather  alltoall  alltoallv
```

支持的数据类型：

```text
int8  int16  int32  int64
uint8 uint16 uint32 uint64
fp16  fp32   fp64   bfp16
hif8  fp8e4m3  fp8e5m2  fp8e8m0
```

### 4.9 校验时机

`POST` 阶段只校验字段类型和必填，以及 `cluster` / `topo_meta` 的基本语义。更深的组网错误不会返回 4xx：

1. 请求先返回 `202`，作业进入 `queued` 或 `running`。
2. 建 worker 安装根或算子执行时失败。
3. 作业状态变 `failed`，作业级 `error` 会写具体原因。

想提前挡住，调用方需要在提交前按 8 节的约束自检。

---

## 5. 查询接口与产物

### 5.1 `GET /v1/health`

```json
{
  "status": "ok",
  "version": "0.2",
  "active_jobs": ["job_20261104_030108_2644"],
  "current_job_id": "job_20261104_030108_2644",
  "max_workers": 2,
  "active_count": 1,
  "max_queue": 16,
  "queued_count": 3,
  "supported_ops": ["allreduce", "reduce_scatter", "allgather", "alltoall", "alltoallv"]
}
```

| 字段 | 类型 | 说明 |
|---|---|---|
| `status` | string | 恒为 `ok` |
| `version` | string | 服务版本 |
| `active_jobs` | string[] | 运行中的 `job_id` 列表 |
| `current_job_id` | string\|null | 兼容字段，取 `active_jobs[0]` |
| `max_workers` / `active_count` | int | 并发上限 / 当前运行数 |
| `max_queue` / `queued_count` | int | 队列上限 / 当前排队数 |
| `supported_ops` | string[] | 支持的算子名 |

`active_count + queued_count` 可以判断服务整体负载。

### 5.2 `GET /v1/jobs/{job_id}`

```json
{
  "job_id": "job_20261104_030108_2644",
  "status": "running",
  "job_name": "demo",
  "total_ops": 2,
  "completed_ops": 1,
  "failed_ops": 0,
  "current_op_index": 1,
  "current_op": {"op": "allgather", "status": "running", "elapsed_seconds": null},
  "started_at": "2026-11-04T03:01:08+00:00",
  "updated_at": "2026-11-04T03:01:47+00:00",
  "elapsed_seconds": null,
  "error": null,
  "queue_position": null,
  "ahead_estimate_seconds": 0,
  "active_count": 1,
  "queued_count": 0,
  "max_workers": 2,
  "max_queue": 16,
  "ops": [
    {"index": 0, "op": "allreduce", "status": "succeeded", "elapsed_seconds": 34.1},
    {"index": 1, "op": "allgather", "status": "running", "elapsed_seconds": null}
  ]
}
```

| 字段 | 类型 | 说明 |
|---|---|---|
| `job_id` | string | 任务 ID |
| `status` | string | 作业状态，见下表 |
| `job_name` | string | 提交时的 `job_name`，可能为空 |
| `total_ops` / `completed_ops` / `failed_ops` | int | 算子总数 / 已结束数 / 失败数 |
| `current_op_index` | int\|null | 当前算子下标 |
| `current_op` | object\|null | 当前算子摘要 |
| `started_at` / `updated_at` | string | ISO 8601 时间 |
| `elapsed_seconds` | float\|null | 作业总耗时，结束后才有 |
| `error` | string\|null | 作业级错误 |
| `queue_position` | int\|null | 排队位置，`null` 表示未排队 |
| `ahead_estimate_seconds` | int | 粗略等待秒数 |
| `active_count` / `queued_count` | int | 全服务负载 |
| `max_workers` / `max_queue` | int | 当前配置 |
| `ops` | array | 逐算子状态 |

`ops[]` 元素：

| 字段 | 类型 | 说明 |
|---|---|---|
| `index` | int | 算子下标，从 0 开始 |
| `op` | string | 算子名 |
| `status` | string | 算子状态 |
| `elapsed_seconds` | float\|null | 该算子耗时，结束后才有 |

作业状态：

| 值 | 含义 |
|---|---|
| `queued` | 排队中 |
| `running` | 执行中 |
| `succeeded` | 全部算子成功 |
| `failed` | 有算子失败 |
| `cancelled` | 被取消 |
| `interrupted` | 服务重启时遗留，已中止 |

算子状态：

| 值 | 含义 |
|---|---|
| `pending` | 未开始 |
| `running` | 执行中 |
| `succeeded` | 成功 |
| `failed` | 失败 |
| `skipped` | 因前序失败或取消而跳过 |
| `cancelled` | 被取消 |

### 5.3 `GET /v1/jobs/{job_id}/results`

返回结果清单，只有路径摘要，不含产物内容。

```json
{
  "job_id": "job_20261104_030108_2644",
  "status": "succeeded",
  "job_name": "demo",
  "job_dir": "/data/jobs/job_20261104_030108_2644",
  "summary": {"total": 1, "succeeded": 1, "failed": 0, "cancelled": 0, "skipped": 0},
  "ops": [
    {
      "index": 0,
      "op": "allreduce",
      "status": "succeeded",
      "output_dir": "/data/jobs/job_20261104_030108_2644/op_000_allreduce",
      "artifacts": {
        "flows_json": "flows_hccl_world_group_0000000000000000_iter1.json",
        "flows_csv": "flows_hccl_world_group_0000000000000000_iter1.csv"
      },
      "elapsed_seconds": 34.1,
      "error": null
    }
  ]
}
```

| 字段 | 类型 | 说明 |
|---|---|---|
| `job_id` / `status` / `job_name` | string | 任务标识与终态 |
| `job_dir` | string | 服务端作业目录，调用方一般访问不到 |
| `summary` | object | `total` / `succeeded` / `failed` / `cancelled` / `skipped` |
| `ops[].index` / `op` / `status` | int / string / string | 算子下标、名称、状态 |
| `ops[].output_dir` | string | 服务端算子目录 |
| `ops[].artifacts` | object | 产物文件名映射；失败时可能为空对象 |
| `ops[].elapsed_seconds` | float\|null | 算子耗时 |
| `ops[].error` | string\|null | 算子级错误 |

`job_dir` 和 `output_dir` 是服务端路径，调用方一般访问不到。取产物请用 `/archive`。

### 5.4 `GET /v1/jobs/{job_id}/archive`

把整个作业目录打包成 zip，这是取产物的正确方式。

```text
Content-Type: application/zip
Content-Disposition: attachment; filename="job_20261104_030108_2644.zip"
```

zip 内主要文件：

```text
request.json                     # 原始请求体
job.json                         # 作业状态
manifest.json
ranktable.cluster.json           # 任务级全局四层 ranktable（整个作业一份）
ranktable.cluster.rank_map.json  # 全局表为 remap 时才有
ranktable.4layer.json            # 逐算子覆盖写，最终为最后一个算子
topo.4layer.json
rootinfo.4layer.json
op_000_allreduce/
├── flows/flows_*.csv
├── flows/flows_*.json
├── graph/graph.msgpack
├── graph/layout.msgpack
├── validation/issues.msgpack
├── rank_id_map.json             # 执行期 rank ↔ global_rank_id
├── evidence.txt
└── op.json
```

> 作业级 `ranktable.4layer.json` / `topo.4layer.json` / `rootinfo.4layer.json` 每个算子重写一次；
> 多算子且 rank 子集不同时只保留最后一个算子的版本。回溯某个算子的执行期身份请用该算子目录下的
> `rank_id_map.json`。

默认只保留最近 10 个已结束作业。调用方要在保留窗口内取走产物。作业未结束时也可以调用，但拿到的是当时已有的内容，建议终态后再取。

### 5.5 flows CSV 格式

九列：

```text
flow_id, task_type, src_rank, dst_rank, src_offset, dst_offset, datasize, deps, children
```

| 列 | 类型 | 说明 |
|---|---|---|
| `flow_id` | string | 流 ID；节点拆片时为 `<id>#<idx>` |
| `task_type` | string | 流类型，见下表 |
| `src_rank` / `dst_rank` | int | 源、目的 rank；控制面流可能为空 |
| `src_offset` / `dst_offset` | int | 源、目的内存偏移；无地址的流可能为空 |
| `datasize` | int | 数据字节数 |
| `deps` | string | 直接前驱的 `flow_id` 列表 |
| `children` | string | 直接后继的 `flow_id` 列表 |

`task_type` 取值：

| 类别 | 值 |
|---|---|
| 数据面 | `TRANS_MEM` / `BATCH_TRANS_MEM` / `REDUCE` / `BATCH_REDUCE` |
| 控制面 | `RECORD` / `WAIT` / `SYNC_STREAM` |

`deps` 和 `children` 是直接前驱、后继的 `flow_id` 列表。节点拆片时 `flow_id` 形如 `<id>#<idx>`，按基础 ID 折叠即可。

**紧凑格式作业追加两列**（原有九列不变）：

```text
..., children, src_global_rank, dst_global_rank
```

- `src_global_rank` / `dst_global_rank`：请求里的全局 rankId；控制面流或旧格式（无 `rankIds`）为空。
- 同时 `flows/*.json` 的 `rank_map[]` 每项补充 `global_rank_id` 字段。
- flow JSON 里 checker 自带的 `device_id` 是「1 基全局设备序号」（server 序号 × 每 server 卡数 +
  device 序号 + 1），与 ranktable 的 server 内 `device_id` 口径不同；回溯身份请用 `global_rank_id`。

---

## 6. 并发、队列、取消

### 6.1 并发模型

- 任务之间并行，最多 `max_workers` 个同时执行。
- 超过并发的任务进入 FIFO 队列，最多 `max_queue` 个。
- 总容量 = `max_workers + max_queue`。
- 容器部署默认 `max_workers=2`、`max_queue=16`，可用 `HCCL_VM_SVC_MAX_WORKERS` / `HCCL_VM_SVC_MAX_QUEUE` 覆盖。
- 单个任务内算子串行。

### 6.2 队列满 `429`

只有总容量也满了才返回 `429`：

```json
{
  "error": "queue_full",
  "detail": "已达总容量：运行中 2 + 排队 16，上限 2+16",
  "max_workers": 2,
  "max_queue": 16,
  "retry_after_seconds": 50
}
```

响应头带 `Retry-After`。普通提交返回 `202` 时不需要重试，排队由服务端自动处理。

### 6.3 `POST /v1/jobs/{job_id}/cancel`

运行中和排队中都可以取消。

- 排队中：直接出队，作业标 `cancelled`。
- 运行中：当前算子标 `cancelled`，后续算子标 `skipped`。

成功返回 `202`：

```json
{"accepted": true, "status": "cancelling"}
```

已结束返回 `409 already_finished`。

---

## 7. 错误码与排错

| 状态码 | `error` | 触发条件 |
|---|---|---|
| `200` | — | 查询或下载成功 |
| `202` | — | 提交或取消已接受 |
| `400` | `bad_request` | `Content-Length` 非法、请求体为空、JSON 解析失败 |
| `404` | `not_found` | 路径不存在、`job_id` 格式非法、作业不存在 |
| `405` | `method_not_allowed` | 已注册路径上的错误方法 |
| `409` | `already_finished` | 取消已结束的作业 |
| `409` | `not_cancellable` | 状态允许但内部找不到执行体 |
| `413` | `payload_too_large` | 请求体超过 64 MiB |
| `422` | `validation_error` | 字段类型或必填校验失败 |
| `422` | `unsupported_op` | 算子名不在支持列表 |
| `429` | `queue_full` | 并发和队列都满 |

`422` 响应体里的 `field` 是 JSON 路径，可直接定位：

```json
{"error": "validation_error", "field": "ops[0].size_max", "detail": "size_max=32 < size_min=64"}
```

常见失败原因：

| 现象 | 原因 | 处理 |
|---|---|---|
| 提交后 `failed`，提示 `(spdId, ocsdId, podId)` 重复 | `topo_meta.topology` 里同一个四层 pod 出现两次 | 每个 `(spdId, ocsdId, podId)` 只能出现一次 |
| `podNum` 或 `serNum` 不符 | `meta` 与实际 topology 数量不一致 | 按展开后的数量填写 |
| `topo_meta` 里的 `(spdId, ocsdId, podId, serId)` 在 cluster 中不存在 | cluster 和 topo_meta 的四层 ID 不一致 | 两边逐项对齐 |
| 失败在 `mock-comm`，提示 `server not found in static topo` | `rankNum` 与 `ranks` 总数不一致 | 检查 `rankNum` 和 `ranks` |
| 大 rank 作业失败，`mpirun_rc=137`、checker 报 `actualRankCount` 小于 `expectedRankCount` | 容器内存不足（OOM 中途杀进程） | 提高 `HCCL_VM_SVC_MEMORY`，或降低 rank 数/并发；不是 server 数限制。实测：192 卡在 16g 下 OOM；**384 卡在 32g 下稳定 OOM（峰值 31.7 GiB，新旧代码一致），需 ≥48g** |
| `422 unsupported_op` | 算子不在支持列表 | 使用 4.8 的五个算子 |
| `checker 未产出 flows` | checker 的 insight dump 被关闭，或算子没有真正执行 | 服务端会按作业打开 insight dump；确认 check-only 模式并查看 `op_000_*/evidence.txt` |
| `HCCL_RDMA_TIMEOUT` 解析失败 | 环境变量为空或非法 | 服务端会补默认值 20；如仍失败，检查是否有外部环境覆盖 |

---

## 8. 当前限制

### 8.1 组网

- **多 superpod 已支持**：`spd_id` 可以取多个值，不要求连续。已实测 2 个 spd、64 卡。
- **单个 pod 下 12 个 server 已实测通过**：2 pod × 12 server 的 24 rank 和 96 rank 均成功，ranktable 正确包含 `srv_10`/`srv_11`。旧版“超过 10 个 server 会因字典序错位”的问题在当前实现中未复现。192 卡失败是容器内存 OOM，需要给容器更大内存，不是 server 数限制。
- **对称组网**：所有 server 的 `device_num` 必须一致，非对称不支持。
- **至少 2 个 pod**：四层 OCS 需要至少 2 个 pod；单 pod 通信域会被裁成 3 层。

### 8.2 规模

- **单作业 rank 数上限 1024**：编译期常量 `HCCL_VM_MAX_RANKS=1024`。超过需要改常量并重编。
- **`podNum` 上限 1024**。
- **单作业算子数上限 10000**：`HCCL_VM_SVC_MAX_OPS_PER_JOB` 可覆盖。
- **请求体上限 64 MiB**：`HCCL_VM_SVC_MAX_BODY_MB` 可覆盖。
- **容器内存随 rank 数增长**：实测 128 卡 16g 可跑；192–320 建议 ≥32g（验收环境用 48g）；
  384 卡在 32g 下稳定 OOM（峰值 31.7 GiB），需 ≥48g。内存不足表现为 `mpirun_rc=137`，
  不是 rank 数或 server 数限制。

### 8.3 服务与产物

- **任务内算子串行**，没有任务内并行。
- **请求体必须自包含**：`cluster`、`topo_meta` 必须内联，不支持传文件路径。
- **没有鉴权**：内网任意 IP 都能提交和下载，上线前必须加防火墙或反向代理。
- **没有 SSE / 推送**：只能轮询。
- **作业保留窗口默认 10 个**。
- **check-only 不执行真实数据搬运**：需要真实数据面行为时设 `HVM4_CHECK_ONLY=0` 并重启服务。

### 8.4 校验缺口

- `rankNum` 会作为 `mpirun -np` 使用，服务端只做基本校验，最终由 `mock-comm` 阶段确认。
- 组网语义错误在提交阶段不一定拦截，返回 `202` 后作业可能转 `failed`。

### 8.5 提交前检查清单

- [ ] `cluster.server_list` 的 `(spd_id, ocsd_id, pod_id, id)` 唯一。
- [ ] `topo_meta.topology` 的 `(spdId, ocsdId, podId)` 唯一。
- [ ] `topo_meta` 的每个 `(spdId, ocsdId, podId, serId)` 都能在 cluster 中找到。
- [ ] `meta.podNum` 等于 topology 条目数，`meta.serNum` 等于 server 数，`meta.rankNum` 等于 `ranks` 总数。
- [ ] 大 rank 作业确认容器内存足够（192 卡在 16g 下会 OOM；384 卡需 ≥48g，32g 实测峰值 31.7 GiB 必被 OOM 杀）。
- [ ] 总 rank 数不超过 1024。

---

## 9. 安全

当前服务没有任何鉴权。内网任意 IP 无凭据即可提交作业、查询、下载任意作业产物。

上线前至少加一层：

```bash
# 方案一：防火墙只放行调用方 IP
sudo ufw allow from <调用方IP> to any port 18080

# 方案二：前置 nginx 做 token 校验（服务本身不用改）
```

---

## 10. 变更记录

| 日期 | 变更 |
|---|---|
| 2026-11-05 | ranktable 改为两级生成（任务级 `ranktable.cluster.json` + 算子级子集重映射）；明确 `explicit`/`remap` 规则，全局 rankId 不再要求从 0 连续；补充 `rank_id_map.json` 与 flows 全局 rank 列；补充 384 卡内存实测与错误排查 |
| 2026-11-04 | 四层请求体去掉 `super_pod_id`；支持多 superpod；`topo_meta` 增加 `spdId`，唯一键改为 `(spdId, ocsdId, podId)`；补充 check-only/normal 实测耗时；示例和限制重写 |
| 2026-11-03 | 按上游反馈重写：澄清四层 ID 关系，删除 `ocsd_id == super_pod_id` 旧约束；补充 check-only 默认模式、256 卡组网写法、当前限制和排错表 |
| 2026-11-02 | 补充 4 层直出、千算子上限、request.json 拆分 |
