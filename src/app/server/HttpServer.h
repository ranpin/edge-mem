#ifndef EDGE_MEM_APP_SERVER_HTTP_SERVER_H
#define EDGE_MEM_APP_SERVER_HTTP_SERVER_H

#include <string>
#include <vector>

// 轻量 HTTP JSON API（POSIX sockets，单进程单线程，按连接串行处理）。
// 用法：edge-mem serve [--host 127.0.0.1] [--port 8787] [--config PATH] [--db PATH]
//                    [--owner U] [--scope private|shared] [--token TOKEN]
// 默认无鉴权且只监听 loopback；--token（或 EDGE_MEM_SERVE_TOKEN）开启
// Authorization: Bearer <token> 校验（覆盖所有端点，含 /health 与 /mcp）。
int runHttpServer(const std::vector<std::string>& args);

#endif // EDGE_MEM_APP_SERVER_HTTP_SERVER_H
