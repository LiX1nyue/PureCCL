#pragma once

#include <filesystem>
#include <string>
#include <unordered_set>
#include <vector>

namespace algorithm_utils {

// 解析 "vN" 版本目录名，非法返回 0。
int ParseVersionNumber(const std::string& name);

// 将字符串转义为合法的 JSON 字符串内容（不含外层引号）。
std::string JsonEscape(const std::string& value);

// 返回当前 UTC 时间的 ISO 8601 字符串，例如 2026-12-21T11:40:00Z。
std::string CurrentUtcTimestamp();

// 生成 UUID v4 字符串，避免与 used_uids 中已有 UID 重复。
std::string GenerateUid(const std::unordered_set<std::string>& used_uids);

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
