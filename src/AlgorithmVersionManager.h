#pragma once

#include <cstdint>
#include <string>
#include <vector>

// 算法入库结果：记录分配到的 UID、版本和入库后的源码路径。
struct AlgorithmVersionInfo {
    std::string uid;          // 该版本唯一标识
    std::string algorithm_name;
    std::string version;      // 例如 "v1" / "v2"
    std::string source_path;  // 入库后的源码文件路径
    std::string renamed_from; // 触发自动重命名时的原始算法名，未重命名为空
};

// 算法摘要信息：用于按名称/UID 查询已入库算法。
struct AlgorithmSummary {
    std::string uid;
    std::string algorithm_name;
    std::string version;
};

// 算法版本管理器：负责用户算法源码的编译入库与版本管理。
class AlgorithmVersionManager {
public:
    // workspace_root 为仓库根目录，默认使用当前目录。
    // 入库目录结构：
    //   .pureccl/bin/algorithms/revisions/<uid>/source/<source_file_name>
    explicit AlgorithmVersionManager(std::string workspace_root = ".");

    // 先编译指定位置的算法源码：复制到编译区域并生成二进制文件；
    // 入口类由源码中的 PURECCL_REGISTER_ALGORITHM 声明；
    // 编译成功后保存源码副本、分配版本/UID 并写入版本元数据；
    // 编译失败时不入库，通过 compile_error 返回编译报错（含编译日志内容）。
    // update 为 true 时，若同名算法已存在则追加新版本（v2、v3...），而非自动重命名；
    // update 为 false 时保持原有行为，同名时自动追加 (1)、(2)... 后缀。
    bool CompileAndMoveAlgorithmIntoRepository(
        const std::string& source_file,
        const std::string& algorithm_name,
        const std::string& compile_common_dir,
        AlgorithmVersionInfo& result,
        std::string& compile_error,
        bool update = false) const;

    // 查询所有已入库算法版本的名字、版本号和 UID。
    bool ListAlgorithms(std::vector<AlgorithmSummary>& algorithms) const;

    // 查询已提交版本的源码绝对路径；version 为空时选择最新版本。
    bool GetAlgorithmSourcePath(const std::string& algorithm_name,
                                const std::string& version,
                                std::string& source_path,
                                std::string& error) const;

    // 运行已入库算法：根据 algorithm_name + version 定位二进制；
    // version 为空时默认选择最新版本。读取 input_file 并将 flows CSV 落盘到 output_dir。
    // enable_buffer 为 true 时开启逻辑缓冲区；buffer_size 为 0 表示按各 op 的
    // data_size 取默认值，非 0 时对所有 op 使用同一缓冲区大小（字节）。
    // 失败时通过 error 返回错误信息。
    bool RunAlgorithm(
        const std::string& input_file,
        const std::string& output_dir,
        const std::string& algorithm_name,
        const std::string& version,
        bool enable_buffer,
        uint64_t buffer_size,
        std::string& error) const;

    const std::string& GetWorkspaceRoot() const
    {
        return workspace_root_;
    }

private:
    std::string workspace_root_;
};
