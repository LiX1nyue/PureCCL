// load_input.cpp
// 使用 Boost.PropertyTree 解析输入 JSON。

#include "load_input.h"

#include <exception>
#include <unordered_set>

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

bool ValidateTopology(const TopoContext& topoContext)
{
    if (topoContext.server_list.empty()) {
        return false;
    }

    std::unordered_set<uint32_t> all_ranks;
    for (const ServerInfo& server : topoContext.server_list) {
        if (server.serId.empty() || server.rankIds.empty()) {
            return false;
        }
        for (uint32_t rank : server.rankIds) {
            if (!all_ranks.insert(rank).second) {
                return false;
            }
        }
    }
    return true;
}

bool ValidateTasks(const TopoContext& topoContext, const std::vector<OpTask>& taskList)
{
    for (const OpTask& task : taskList) {
        if (task.op.empty() || task.rankIds.empty()) {
            return false;
        }
        std::unordered_set<uint32_t> ranks;
        for (uint32_t rank : task.rankIds) {
            if (!ranks.insert(rank).second) {
                return false;
            }
            RankCoordinate coordinate;
            if (!topoContext.GetRankCoordinate(rank, coordinate)) {
                return false;
            }
        }
    }
    return true;
}

} // namespace

bool loadinput(std::string file_path, TopoContext& topoContext, std::vector<OpTask>& taskList)
{
    try {
        ptree root;
        boost::property_tree::read_json(file_path, root);
        ParseCluster(root.get_child("cluster"), topoContext);
        ParseOps(root, taskList);
        if (!ValidateTopology(topoContext) || !ValidateTasks(topoContext, taskList)) {
            topoContext = TopoContext{};
            taskList.clear();
            return false;
        }
        return true;
    } catch (const std::exception&) {
        topoContext = TopoContext{};
        taskList.clear();
        return false;
    }
}
