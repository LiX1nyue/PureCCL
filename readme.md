# PureCCL

PureCCL 是一个轻量级的集合通信算法框架。它接收组网拓扑与通信消息，编译并管理用户上传的单文件 C++ 算法（如 Ring AllReduce），按算法描述的搬运与归约请求生成通信流矩阵，并以 flows CSV 格式输出，便于模拟与验证通信算法。

## 目录结构

- `compile_common/`：框架核心，包含 `CCLBase.h` 与入口 `main.cpp`
- `examples/`：示例算法，如 `ring_allreduce.cpp`
- `input/`：拓扑与通信消息示例
- `docs/`：需求与接口文档
