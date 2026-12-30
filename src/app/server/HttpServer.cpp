#include "app/server/HttpServer.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <cctype>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>

#include <json/json.h>

#include "app/common/EdgeMemRuntime.h"
#include "app/common/EdgeMemService.h"
#include "app/mcp/McpServer.h"

namespace {

constexpr const char* kServerVersion = "0.2.0";
constexpr size_t kMaxBodyBytes = 2 * 1024 * 1024;
constexpr size_t kMaxHeaderBytes = 64 * 1024;

std::string optValue(const std::vector<std::string>& args, const std::string& key,
                     const std::string& def = "") {
    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i] == key && i + 1 < args.size()) return args[i + 1];
        if (args[i].rfind(key + "=", 0) == 0) return args[i].substr(key.size() + 1);
    }
    return def;
}

bool hasFlag(const std::vector<std::string>& args, const std::string& key) {
    for (const auto& a : args) if (a == key) return true;
    return false;
}

std::string jsonDump(const Json::Value& v) {
    Json::StreamWriterBuilder b;
    b["indentation"] = "";
    b["emitUTF8"] = true;
    return Json::writeString(b, v);
}

bool sendAll(int fd, const char* data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
#ifdef MSG_NOSIGNAL
        const ssize_t n = ::send(fd, data + sent, len - sent, MSG_NOSIGNAL);
#else
        const ssize_t n = ::send(fd, data + sent, len - sent, 0);
#endif
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return false;
        }
        sent += static_cast<size_t>(n);
    }
    return true;
}

const char* reasonPhrase(int status) {
    switch (status) {
        case 200: return "OK";
        case 202: return "Accepted";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 413: return "Payload Too Large";
        case 500: return "Internal Server Error";
        case 503: return "Service Unavailable";
        default: return "OK";
    }
}

void sendJson(int fd, int status, const Json::Value& body, bool hasBody = true) {
    const std::string payload = hasBody ? jsonDump(body) + "\n" : std::string();
    std::ostringstream head;
    head << "HTTP/1.1 " << status << " " << reasonPhrase(status) << "\r\n";
    if (status == 401) head << "WWW-Authenticate: Bearer\r\n";
    if (hasBody) head << "Content-Type: application/json; charset=utf-8\r\n";
    head << "Content-Length: " << payload.size() << "\r\n"
         << "Connection: close\r\n"
         << "Cache-Control: no-store\r\n"
         << "\r\n";
    const std::string h = head.str();
    sendAll(fd, h.data(), h.size());
    sendAll(fd, payload.data(), payload.size());
}

struct HttpRequest {
    std::string method;
    std::string target;   // 原始 target（含 query）
    std::string path;     // 去掉 ?query 的路径
    std::string query;
    std::string authorization;   // Authorization 头原文（--token 开启鉴权时用）
    std::string body;
};

// 恒定时间比较 "Bearer <token>"，避免按字节短路比较泄露前缀
bool bearerMatches(const std::string& header, const std::string& token) {
    const std::string expected = "Bearer " + token;
    if (header.size() != expected.size()) return false;
    unsigned char diff = 0;
    for (size_t i = 0; i < expected.size(); ++i) {
        diff |= static_cast<unsigned char>(header[i]) ^ static_cast<unsigned char>(expected[i]);
    }
    return diff == 0;
}

// 返回值：0 成功；400 请求格式错；413 请求体过大
int readHttpRequest(int fd, HttpRequest& out) {
    std::string buf;
    char tmp[4096];
    size_t headerEnd = std::string::npos;
    while ((headerEnd = buf.find("\r\n\r\n")) == std::string::npos) {
        const ssize_t n = ::recv(fd, tmp, sizeof(tmp), 0);
        if (n <= 0) return 400;
        buf.append(tmp, static_cast<size_t>(n));
        if (buf.size() > kMaxHeaderBytes) return 413;
    }

    const std::string header = buf.substr(0, headerEnd);
    std::istringstream hs(header);
    std::string requestLine;
    if (!std::getline(hs, requestLine)) return 400;
    if (!requestLine.empty() && requestLine.back() == '\r') requestLine.pop_back();
    {
        std::istringstream ls(requestLine);
        std::string version;
        if (!(ls >> out.method >> out.target >> version)) return 400;
    }
    const size_t q = out.target.find('?');
    out.path = out.target.substr(0, q);
    if (q != std::string::npos) out.query = out.target.substr(q + 1);

    size_t contentLength = 0;
    bool expectContinue = false;
    std::string line;
    while (std::getline(hs, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        std::string key = line.substr(0, colon);
        for (auto& c : key) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        std::string value = line.substr(colon + 1);
        while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) value.erase(value.begin());
        while (!value.empty() && (value.back() == ' ' || value.back() == '\t')) value.pop_back();
        if (key == "content-length") {
            try {
                contentLength = static_cast<size_t>(std::stoull(value));
            } catch (...) {
                return 400;
            }
        } else if (key == "authorization") {
            out.authorization = value;
        } else if (key == "expect") {
            std::string lower = value;
            for (auto& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            expectContinue = (lower.find("100-continue") != std::string::npos);
        }
    }
    if (contentLength > kMaxBodyBytes) return 413;
    if (expectContinue) {
        const char* cont = "HTTP/1.1 100 Continue\r\n\r\n";
        sendAll(fd, cont, std::strlen(cont));
    }

    out.body = buf.substr(headerEnd + 4);
    while (out.body.size() < contentLength) {
        const ssize_t n = ::recv(fd, tmp, sizeof(tmp), 0);
        if (n <= 0) return 400;
        out.body.append(tmp, static_cast<size_t>(n));
        if (out.body.size() > kMaxBodyBytes) return 413;
    }
    out.body.resize(contentLength);
    return 0;
}

bool parseJsonObject(const std::string& body, Json::Value& out) {
    out = Json::Value(Json::objectValue);
    if (body.find_first_not_of(" \t\r\n") == std::string::npos) return true;
    Json::CharReaderBuilder rb;
    std::string errs;
    std::unique_ptr<Json::CharReader> reader(rb.newCharReader());
    if (!reader->parse(body.c_str(), body.c_str() + body.size(), &out, &errs)) return false;
    return out.isObject();
}

bool readOptString(const Json::Value& a, const char* key, std::string& out, std::string& err) {
    if (!a.isMember(key) || a[key].isNull()) return true;
    if (!a[key].isString()) { err = std::string("参数 ") + key + " 必须是字符串"; return false; }
    out = a[key].asString();
    return true;
}

bool readReqString(const Json::Value& a, const char* key, std::string& out, std::string& err) {
    if (!a.isMember(key) || a[key].isNull()) {
        err = std::string("缺少必填参数 ") + key;
        return false;
    }
    if (!readOptString(a, key, out, err)) return false;
    if (out.empty()) { err = std::string("参数 ") + key + " 不能为空"; return false; }
    return true;
}

bool readOptInt(const Json::Value& a, const char* key, int& out, std::string& err) {
    if (!a.isMember(key) || a[key].isNull()) return true;
    if (!a[key].isInt()) { err = std::string("参数 ") + key + " 必须是整数"; return false; }
    out = a[key].asInt();
    return true;
}

bool readReqInt(const Json::Value& a, const char* key, int& out, std::string& err) {
    if (!a.isMember(key) || a[key].isNull()) {
        err = std::string("缺少必填参数 ") + key;
        return false;
    }
    return readOptInt(a, key, out, err);
}

bool readOptBool(const Json::Value& a, const char* key, bool& out, std::string& err) {
    if (!a.isMember(key) || a[key].isNull()) return true;
    if (!a[key].isBool()) { err = std::string("参数 ") + key + " 必须是布尔值"; return false; }
    out = a[key].asBool();
    return true;
}

int queryIntParam(const std::string& query, const std::string& key, int* out) {
    const std::string prefix = key + "=";
    size_t pos = 0;
    while (pos < query.size()) {
        const size_t amp = query.find('&', pos);
        const std::string part = query.substr(pos, amp == std::string::npos ? std::string::npos : amp - pos);
        if (part.rfind(prefix, 0) == 0) {
            try {
                *out = std::stoi(part.substr(prefix.size()));
                return 1;
            } catch (...) {
                return -1;
            }
        }
        if (amp == std::string::npos) break;
        pos = amp + 1;
    }
    return 0;
}

Json::Value errorBody(const std::string& msg) {
    Json::Value j(Json::objectValue);
    j["ok"] = false;
    j["error"] = msg;
    return j;
}

// POST /mcp：MCP Streamable HTTP 的无状态实现（只回 application/json，不建会话、
// 不开 SSE 流）。单条请求与 JSON 数组批量都接受；全是通知/响应时返回 202 无 body。
// 返回值：HTTP 状态码；hasBody=false 表示 202 空响应。
int handleMcpHttp(const std::string& body, McpHandler& handler, Json::Value& out, bool& hasBody) {
    hasBody = true;
    Json::Value parsed;
    {
        Json::CharReaderBuilder rb;
        std::string errs;
        std::unique_ptr<Json::CharReader> reader(rb.newCharReader());
        if (!reader->parse(body.c_str(), body.c_str() + body.size(), &parsed, &errs)) {
            out = Json::Value(Json::objectValue);
            out["jsonrpc"] = "2.0";
            out["id"] = Json::nullValue;
            out["error"]["code"] = -32700;
            out["error"]["message"] = "Parse error";
            return 400;
        }
    }
    if (parsed.isArray()) {
        Json::Value responses(Json::arrayValue);
        for (const auto& item : parsed) {
            Json::Value resp;
            if (handler.handle(item, resp)) responses.append(resp);
        }
        if (responses.empty()) { hasBody = false; return 202; }
        out = responses;
        return 200;
    }
    if (!parsed.isObject()) {
        out = Json::Value(Json::objectValue);
        out["jsonrpc"] = "2.0";
        out["id"] = Json::nullValue;
        out["error"]["code"] = -32600;
        out["error"]["message"] = "Invalid Request";
        return 400;
    }
    Json::Value resp;
    if (!handler.handle(parsed, resp)) { hasBody = false; return 202; }
    out = resp;
    return 200;
}

void routeRequest(const HttpRequest& req, EdgeMemRuntime& rt, EdgeMemService& svc,
                  McpHandler& mcp, int& status, Json::Value& out, bool& hasBody) {
    status = 200;
    hasBody = true;
    out = Json::Value(Json::objectValue);
    const std::string& m = req.method;
    const std::string& path = req.path;

    if (path == "/mcp") {
        if (m != "POST") { status = 405; out = errorBody("method not allowed"); return; }
        status = handleMcpHttp(req.body, mcp, out, hasBody);
        return;
    }

    if (path == "/health") {
        if (m != "GET") { status = 405; out = errorBody("method not allowed"); return; }
        out["ok"] = true;
        out["name"] = "edge-mem";
        out["version"] = kServerVersion;
        out["owner"] = rt.owner();
        out["scope"] = rt.scope();
        out["embedding"]["model"] = rt.mem().embedModelTag();
        out["embedding"]["dim"] = rt.mem().dim();
        out["llm"]["local_url_configured"] = !rt.config().getLocalApiUrl().empty();
        out["stats"] = svc.stats();
        return;
    }

    if (path == "/v1/stats") {
        if (m != "GET") { status = 405; out = errorBody("method not allowed"); return; }
        out = svc.stats();
        return;
    }

    // 以下端点均为 POST + JSON body
    auto requirePost = [&]() -> bool {
        if (m == "POST") return true;
        status = 405;
        out = errorBody("method not allowed");
        return false;
    };

    if (path == "/v1/recall") {
        if (!requirePost()) return;
        Json::Value body;
        if (!parseJsonObject(req.body, body)) { status = 400; out = errorBody("请求体必须是 JSON 对象"); return; }
        EdgeMemService::SearchParams p;
        std::string err;
        if (!readReqString(body, "query", p.query, err) ||
            !readOptInt(body, "top_k", p.topK, err) ||
            !readOptString(body, "type", p.type, err) ||
            !readOptBool(body, "include_history", p.includeHistory, err) ||
            !readOptBool(body, "typed", p.typed, err)) {
            status = 400;
            out = errorBody(err);
            return;
        }
        ServiceError se;
        out = svc.search(p, se);
        if (!se.ok) { status = se.httpStatus; out = errorBody(se.message); }
        return;
    }

    if (path == "/v1/remember" || path == "/v1/ingest") {
        if (!requirePost()) return;
        Json::Value body;
        if (!parseJsonObject(req.body, body)) { status = 400; out = errorBody("请求体必须是 JSON 对象"); return; }
        EdgeMemService::RememberParams p;
        std::string err;
        if (path == "/v1/ingest") {
            if (!readReqString(body, "text", p.fact, err) ||
                !readOptString(body, "type", p.type, err) ||
                !readOptString(body, "authority", p.authority, err) ||
                !readOptString(body, "session", p.session, err)) {
                status = 400;
                out = errorBody(err);
                return;
            }
        } else {
            if (!readOptString(body, "fact", p.fact, err) ||
                !readOptString(body, "user", p.user, err) ||
                !readOptString(body, "assistant", p.assistant, err) ||
                !readOptString(body, "type", p.type, err) ||
                !readOptString(body, "authority", p.authority, err) ||
                !readOptString(body, "session", p.session, err)) {
                status = 400;
                out = errorBody(err);
                return;
            }
        }
        ServiceError se;
        out = svc.remember(p, se);
        if (!se.ok) {
            if (!out.isObject()) out = Json::Value(Json::objectValue);
            out["ok"] = false;
            if (!out.isMember("error")) out["error"] = se.message;
            status = se.httpStatus;
        }
        return;
    }

    if (path == "/v1/history") {
        int id = 0;
        if (m == "GET") {
            if (queryIntParam(req.query, "id", &id) != 1) {
                status = 400;
                out = errorBody("需要查询参数 ?id=<整数>");
                return;
            }
        } else if (m == "POST") {
            Json::Value body;
            if (!parseJsonObject(req.body, body)) { status = 400; out = errorBody("请求体必须是 JSON 对象"); return; }
            std::string err;
            if (!readReqInt(body, "id", id, err)) { status = 400; out = errorBody(err); return; }
        } else {
            status = 405;
            out = errorBody("method not allowed");
            return;
        }
        ServiceError se;
        out = svc.history(id, se);
        if (!se.ok) { status = se.httpStatus; out = errorBody(se.message); }
        return;
    }

    if (path == "/v1/list") {
        if (!requirePost()) return;
        Json::Value body;
        if (!parseJsonObject(req.body, body)) { status = 400; out = errorBody("请求体必须是 JSON 对象"); return; }
        std::string type;
        bool includeInvalid = false;
        int limit = 20;
        std::string err;
        if (!readOptString(body, "type", type, err) ||
            !readOptBool(body, "include_invalid", includeInvalid, err) ||
            !readOptInt(body, "limit", limit, err)) {
            status = 400;
            out = errorBody(err);
            return;
        }
        ServiceError se;
        out = svc.list(type, includeInvalid, limit, se);
        if (!se.ok) { status = se.httpStatus; out = errorBody(se.message); }
        return;
    }

    if (path == "/v1/forget") {
        if (!requirePost()) return;
        Json::Value body;
        if (!parseJsonObject(req.body, body)) { status = 400; out = errorBody("请求体必须是 JSON 对象"); return; }
        int id = 0;
        std::string err;
        if (!readReqInt(body, "id", id, err)) { status = 400; out = errorBody(err); return; }
        ServiceError se;
        out = svc.forget(id, se);
        if (!se.ok) { status = se.httpStatus; out = errorBody(se.message); }
        return;
    }

    status = 404;
    out = errorBody("not found");
}

}  // namespace

int runHttpServer(const std::vector<std::string>& args) {
    if (hasFlag(args, "--help") || hasFlag(args, "-h")) {
        std::cerr << "用法: edge-mem serve [--host 127.0.0.1] [--port 8787] [--config PATH] [--db PATH]\n"
                  << "                    [--owner U] [--scope private|shared] [--token TOKEN]\n"
                  << "  HTTP JSON API：GET /health /v1/stats；POST /v1/recall /v1/remember /v1/ingest\n"
                  << "  /v1/history /v1/list /v1/forget；GET /v1/history?id=N\n"
                  << "  MCP Streamable HTTP（无状态）：POST /mcp\n"
                  << "  --token（或环境变量 EDGE_MEM_SERVE_TOKEN）：要求所有请求带\n"
                  << "    Authorization: Bearer <token>；不设则无鉴权（默认只监听回环地址）\n";
        return 0;
    }

    const std::string host = optValue(args, "--host", "127.0.0.1");
    const std::string portStr = optValue(args, "--port", "8787");
    std::string serveToken = optValue(args, "--token");
    if (serveToken.empty()) {
        if (const char* envTok = std::getenv("EDGE_MEM_SERVE_TOKEN")) serveToken = envTok;
    }
    int port = 0;
    try { port = std::stoi(portStr); } catch (...) { port = 0; }
    if (port < 1 || port > 65535) {
        std::cerr << "edge-mem serve: --port 无效: " << portStr << "\n";
        return 2;
    }

    EdgeMemRuntime::Options opt;
    opt.configPath = optValue(args, "--config");
    opt.dbPath = optValue(args, "--db");
    opt.owner = optValue(args, "--owner", "user");
    opt.scope = optValue(args, "--scope", "private");
    if (opt.scope != "private" && opt.scope != "shared") {
        std::cerr << "edge-mem serve: --scope 只能是 private 或 shared\n";
        return 2;
    }
    if (std::getenv("EDGE_MEM_CONFIG") && opt.configPath.empty()) {
        opt.configPath = std::getenv("EDGE_MEM_CONFIG");
    }

    EdgeMemRuntime rt(opt);
    if (!rt.ready()) {
        std::cerr << "edge-mem serve 未就绪: " << rt.initError() << "\n";
        return 1;
    }
    EdgeMemService svc(rt);
    McpHandler mcp(svc);

    std::signal(SIGPIPE, SIG_IGN);
    const int srv = ::socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0) {
        std::cerr << "socket() 失败: " << std::strerror(errno) << "\n";
        return 1;
    }
    int yes = 1;
    ::setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(port));
    if (::inet_pton(AF_INET, host.c_str(), &addr.sin_addr) != 1) {
        std::cerr << "edge-mem serve: --host 需为 IPv4 地址（如 127.0.0.1 或 0.0.0.0）: " << host << "\n";
        ::close(srv);
        return 2;
    }
    if (::bind(srv, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        std::cerr << "bind " << host << ":" << port << " 失败: " << std::strerror(errno) << "\n";
        ::close(srv);
        return 1;
    }
    if (::listen(srv, 16) < 0) {
        std::cerr << "listen 失败: " << std::strerror(errno) << "\n";
        ::close(srv);
        return 1;
    }

    std::cerr << "[edge-mem] HTTP API listening on http://" << host << ":" << port
              << " (owner=" << rt.owner() << ", scope=" << rt.scope() << ", version="
              << kServerVersion << ", auth=" << (serveToken.empty() ? "off" : "bearer")
              << ")\n" << std::flush;
    const bool loopback = (host == "127.0.0.1");
    if (!loopback && serveToken.empty()) {
        std::cerr << "[edge-mem] 注意：HTTP API 未启用鉴权（未设 --token），当前绑定 " << host
                  << "；请只在可信网络使用、启用 --token，或放在鉴权代理之后。\n" << std::flush;
    }

    while (true) {
        sockaddr_in cli{};
        socklen_t clen = sizeof(cli);
        const int cfd = ::accept(srv, reinterpret_cast<sockaddr*>(&cli), &clen);
        if (cfd < 0) {
            if (errno == EINTR) continue;
            std::cerr << "[edge-mem] accept 失败: " << std::strerror(errno) << "\n";
            break;
        }
        timeval tv{};
        tv.tv_sec = 10;
        ::setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

        HttpRequest req;
        const int r = readHttpRequest(cfd, req);
        if (r != 0) {
            sendJson(cfd, r, errorBody(r == 413 ? "请求体过大" : "请求格式错误"));
            ::close(cfd);
            continue;
        }
        if (!serveToken.empty() && !bearerMatches(req.authorization, serveToken)) {
            sendJson(cfd, 401, errorBody("unauthorized: 需要 Authorization: Bearer <token>"));
            ::close(cfd);
            continue;
        }
        try {
            int status = 200;
            Json::Value out;
            bool hasBody = true;
            routeRequest(req, rt, svc, mcp, status, out, hasBody);
            sendJson(cfd, status, out, hasBody);
        } catch (const std::exception& e) {
            sendJson(cfd, 500, errorBody(std::string("内部错误: ") + e.what()));
        }
        ::close(cfd);
    }
    ::close(srv);
    return 0;
}
