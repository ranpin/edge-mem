#ifndef EDGE_MEM_APP_MCP_SERVER_H
#define EDGE_MEM_APP_MCP_SERVER_H

#include <string>
#include <vector>

#include <json/json.h>

class EdgeMemService;

// JSON-RPC 2.0 / MCP 协议处理核心：stdio（edge-mem mcp）与 Streamable HTTP（POST /mcp）共用。
// 协议兼容 MCP 2024-11-05 / 2025-03-26 / 2025-06-18 / 2025-11-25。
class McpHandler {
public:
    explicit McpHandler(EdgeMemService& svc);

    // 处理单条 JSON-RPC 消息。是通知/响应（无需回包）时返回 false；
    // 否则把要回给客户端的 JSON-RPC 响应写入 response 并返回 true。
    bool handle(const Json::Value& req, Json::Value& response);

private:
    EdgeMemService& svc_;
    Json::Value tools_;
};

// 运行 MCP stdio server（JSON-RPC 2.0，按行分隔）。
// 用法：edge-mem mcp [--config PATH] [--db PATH] [--owner U] [--scope private|shared]
int runMcpServer(const std::vector<std::string>& args);

#endif // EDGE_MEM_APP_MCP_SERVER_H
