// load_input.h
// 读取 PureCCL 输入 JSON 文件（cluster 拓扑 + ops 通信消息）。

#pragma once

#include <string>
#include <vector>

#include "CCLTypes.h"

// 读取合法输入文件，通过引用输出网络拓扑与任务清单。
// 成功返回 true；文件打开/解析失败返回 false。
bool loadinput(std::string file_path, TopoContext& topoContext, std::vector<OpTask>& taskList);
