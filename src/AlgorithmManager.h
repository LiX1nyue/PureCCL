#pragma once

#include <cstdint>
#include <string>
#include <vector>

// 算法入库结果：记录分配到的 UID、最终算法名和入库后的源码路径。
struct AlgorithmInfo {
    std::string uid;          // 该算法唯一标识
    std::string algorithm_name;
    std::string source_path;  // 入库后的源码文件路径
};

// 算法摘要信息：用于查询已入库算法。
struct AlgorithmSummary {
    std::string uid;
    std::string algorithm_name;
};

// 算法管理器：负责用户算法源码的编译入库与运行。
// 一个名称对应一个算法，版本管理机制已移除。
class AlgorithmManager {
public:
    // workspace_root 为仓库根目录，默认使用当前目录。
    // 入库目录结构：
    //   .pureccl/bin/algorithms/revisions/<uid>/source/<source_file_name>
    explicit AlgorithmManager(std::string workspace_root = ".");

    // 先编译指定位置的算法源码：复制到编译区域并生成二进制文件；
    // 入口类由源码中的 PURECCL_REGISTER_ALGORITHM 声明；
    // 编译成功后自动将算法名重命名为 <name>_<YYYY-MM-DD_HH:MM:SS>，
    // 若仍重名则依次追加 (1)~(10)；原始名称最多 120 个字符；
    // 之后保存源码副本、分配 UID 并写入元数据；
    // 编译失败时不入库，通过 compile_error 返回编译报错（含编译日志内容）。
    bool CompileAndMoveAlgorithmIntoRepository(
        const std::string& source_file,
        const std::string& algorithm_name,
        const std::string& compile_common_dir,
        AlgorithmInfo& result,
        std::string& compile_error) const;

    // 查询所有已入库算法的名字和 UID。
    bool ListAlgorithms(std::vector<AlgorithmSummary>& algorithms) const;

    // 查询已入库算法的源码绝对路径。
    bool GetAlgorithmSourcePath(const std::string& algorithm_name,
                                std::string& source_path,
                                std::string& error) const;

    // 运行已入库算法：根据 algorithm_name 定位二进制；
    // 读取 input_file 并将 flows CSV 落盘到 output_dir。
    // enable_buffer 为 true 时开启逻辑缓冲区；buffer_size 为 0 表示按各 op 的
    // data_size 取默认值，非 0 时对所有 op 使用同一缓冲区大小（字节）。
    // 失败时通过 error 返回错误信息。
    bool RunAlgorithm(
        const std::string& input_file,
        const std::string& output_dir,
        const std::string& algorithm_name,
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
