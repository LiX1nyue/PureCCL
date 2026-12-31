#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

namespace docker_sandbox {

// 获取编译/运行容器镜像名，可通过环境变量覆盖。
std::string CompileImage();
std::string RunImage();

// 在编译容器中编译算法源码：
//   - 将源码复制到 <build_dir>/source；
//   - 只读挂载 compile_common，仅允许写 build_dir；
//   - 编译产物写入调用方独占的 <build_dir>/runner。
bool CompileSourceToBinary(
    const std::filesystem::path& source_file,
    const std::filesystem::path& build_dir,
    const std::filesystem::path& compile_common_dir,
    const std::filesystem::path& log_path);

// 在运行容器中执行算法二进制：
//   - runner 和 input 只读挂载到 /sandbox；
//   - 只允许写 output_dir 到 /output；
//   - 无网络、无额外 capability、只读根文件系统；
//   - enable_buffer 为 true 时向 runner 追加 --enable-buffer；buffer_size 非 0 时
//     追加 --buffer-size <bytes>。
bool RunAlgorithmBinary(
    const std::filesystem::path& runner_path,
    const std::filesystem::path& input_file,
    const std::filesystem::path& output_dir,
    const std::filesystem::path& log_path,
    bool enable_buffer,
    uint64_t buffer_size);

} // namespace docker_sandbox
