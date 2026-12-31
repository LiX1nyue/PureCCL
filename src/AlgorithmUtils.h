#pragma once

#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

namespace algorithm_utils {

// 上传时原始算法名最多 120 个字符，随后自动追加 `_YYYY-MM-DD_HH:MM:SS`
// （重名再追加 `(1)`~`(10)`）。
inline constexpr std::size_t kAlgorithmNameTimestampSuffixLength = 1 + 19;
inline constexpr std::size_t kAlgorithmNameDuplicateSuffixLength = 4;
inline constexpr std::size_t kMaxAlgorithmBaseLength = 120;
inline constexpr std::size_t kMaxAlgorithmNameLength =
    kMaxAlgorithmBaseLength + kAlgorithmNameTimestampSuffixLength +
    kAlgorithmNameDuplicateSuffixLength;

// 返回本地时间戳 `YYYY-MM-DD_HH:MM:SS`。
std::string LocalTimestamp();

// 将字符串转义为合法的 JSON 字符串内容（不含外层引号）。
std::string JsonEscape(const std::string& value);

// 返回当前 UTC 时间的 ISO 8601 字符串，例如 2026-12-21T11:40:00Z。
std::string CurrentUtcTimestamp();

// 生成 UUID v4 字符串；调用方通过独占目录及数据库约束防止冲突。
std::string GenerateUid();

// 计算文件的 SHA-256 十六进制摘要。
bool ComputeFileSha256(const std::filesystem::path& file_path, std::string& digest);

// 将路径转为规范化绝对路径。
std::filesystem::path AbsolutePath(const std::filesystem::path& path);

// 执行外部命令并把命令及输出追加到日志文件，返回进程是否成功退出。
bool RunCommand(const std::vector<std::string>& args,
                const std::filesystem::path& log_path);

// 读取文本文件内容；打开失败返回空串。
std::string ReadTextFile(const std::filesystem::path& path);

} // namespace algorithm_utils
