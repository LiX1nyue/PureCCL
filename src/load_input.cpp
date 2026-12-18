// load_input.cpp
// 使用 Boost.PropertyTree 解析输入 JSON。

#include "load_input.h"

#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>

namespace {

using boost::property_tree::ptree;

uint32_t ParseUInt32(const std::string& value)
{
    return static_cast<uint32_t>(std::stoul(value));
}

uint64_t ParseUInt64(const std::string& value)
{
    return static_cast<uint64_t>(std::stoull(value));
}

std::vector<uint32_t> ReadUInt32Array(const ptree& node)
{
    std::vector<uint32_t> result;
    for (const auto& item : node) {
        result.push_back(ParseUInt32(item.second.get_value<std::string>()));
    }
    return result;
}

void ParseCluster(const ptree& cluster, TopoContext& topoContext)
{
    topoContext = TopoContext{};
    topoContext.name = cluster.get<std::string>("name");
    topoContext.spd_num = ParseUInt32(cluster.get<std::string>("spd_num"));
    topoContext.ocsd_num = ParseUInt32(cluster.get<std::string>("ocsd_num"));
    topoContext.pod_num = ParseUInt32(cluster.get<std::string>("pod_num"));
    topoContext.server_num = ParseUInt32(cluster.get<std::string>("server_num"));

    for (const auto& entry : cluster.get_child("server_list")) {
        const ptree& node = entry.second;
        ServerInfo info;
        info.spd_id = ParseUInt32(node.get<std::string>("spd_id"));
        info.ocsd_id = ParseUInt32(node.get<std::string>("ocsd_id"));
        info.pod_id = ParseUInt32(node.get<std::string>("pod_id"));
        info.serId = ReadUInt32Array(node.get_child("serId"));
        info.rankIds = ReadUInt32Array(node.get_child("rankIds"));
        topoContext.server_list.push_back(std::move(info));
    }
}

void ParseOps(const ptree& root, std::vector<OpTask>& taskList)
{
    taskList.clear();
    for (const auto& entry : root.get_child("ops")) {
        const ptree& node = entry.second;
        OpTask task;
        task.op = node.get<std::string>("op");
        task.algorithm = node.get<std::string>("algorithm", "");
        task.data_size = ParseUInt64(node.get<std::string>("data_size"));
        task.data_type = node.get<std::string>("data_type");
        task.reduce_op = node.get<std::string>("reduce_op");
        task.rankIds = ReadUInt32Array(node.get_child("rankIds"));
        taskList.push_back(std::move(task));
    }
}

} // namespace

bool loadinput(std::string file_path, TopoContext& topoContext, std::vector<OpTask>& taskList)
{
    ptree root;
    boost::property_tree::read_json(file_path, root);
    ParseCluster(root.get_child("cluster"), topoContext);
    ParseOps(root, taskList);
    return true;
}
