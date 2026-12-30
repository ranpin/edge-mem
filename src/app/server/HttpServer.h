#ifndef MEMLINK_APP_SERVER_HTTP_SERVER_H
#define MEMLINK_APP_SERVER_HTTP_SERVER_H

#include <string>
#include <vector>

// 轻量 HTTP JSON API（POSIX sockets，单进程单线程，按连接串行处理）。
// 用法：memlink serve [--host 127.0.0.1] [--port 8787] [--config PATH] [--db PATH]
//                    [--owner U] [--scope private|shared]
// 无鉴权：默认只监听 loopback；绑定到外部地址前请自行放在可信代理/内网后面。
int runHttpServer(const std::vector<std::string>& args);

#endif // MEMLINK_APP_SERVER_HTTP_SERVER_H
