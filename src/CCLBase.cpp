#include "CCLBase.h"

#include <unordered_map>

// 返回数据类型对应的元素字节数；未知类型返回 0。
uint64_t GetElementSize(const std::string& data_type)
{
    static const std::unordered_map<std::string, uint64_t> kElementSize = {
        {"int8", 1},    {"uint8", 1},   {"fp8e4m3", 1}, {"fp8e5m2", 1}, {"fp8e8m0", 1},
        {"hif8", 1},    {"int16", 2},   {"uint16", 2},  {"fp16", 2},    {"bf16", 2},
        {"bfloat16", 2}, {"int32", 4},  {"uint32", 4},  {"fp32", 4},    {"float", 4},
        {"int64", 8},   {"uint64", 8},  {"fp64", 8},    {"double", 8},
    };
    auto it = kElementSize.find(data_type);
    return it == kElementSize.end() ? 0 : it->second;
}
