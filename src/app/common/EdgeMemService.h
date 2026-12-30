#ifndef EDGE_MEM_APP_COMMON_SERVICE_H
#define EDGE_MEM_APP_COMMON_SERVICE_H

#include <string>
#include <vector>

#include <json/json.h>

#include "app/common/EdgeMemRuntime.h"

// 传输无关的服务层：MCP（stdio）与 HTTP 共用同一套校验、owner/scope 绑定与返回结构。
// 所有读写都绑定 EdgeMemRuntime 的 owner/scope（不读调用方传入的 owner），避免 agent
// 通过工具参数越权访问其他用户的记忆。

struct ServiceError {
    bool ok = true;
    int httpStatus = 200;
    std::string message;

    static ServiceError fail(int status, std::string msg) {
        ServiceError e;
        e.ok = false;
        e.httpStatus = status;
        e.message = std::move(msg);
        return e;
    }
};

class EdgeMemService {
public:
    struct SearchParams {
        std::string query;
        int topK = 4;
        std::string type;             // 空 = 全部类型
        bool includeHistory = false;
        bool typed = true;            // true 且未指定 type 时走类型特化检索
    };
    struct RememberParams {
        std::string fact;             // 显式事实（跳过 LLM，直写）
        std::string user;             // 对话轮：user 和/或 assistant
        std::string assistant;
        std::string type = "semantic"; // 仅 fact 模式使用
        std::string authority = "asserted";
        std::string session;
    };

    explicit EdgeMemService(EdgeMemRuntime& rt) : rt_(rt) {}

    // 检索：items + 可直接注入 prompt 的 context 文本
    Json::Value search(const SearchParams& p, ServiceError& err);
    // 记住：fact 直写，或 user/assistant 对话提取 + 消解
    Json::Value remember(const RememberParams& p, ServiceError& err);
    Json::Value history(int id, ServiceError& err);
    Json::Value list(const std::string& type, bool includeInvalid, int limit, ServiceError& err);
    Json::Value forget(int id, ServiceError& err);
    Json::Value stats();

    // 把检索结果拼成带“数据非指令”标记的上下文块
    std::string context(const std::vector<Memory>& hits) const;

    static bool validType(const std::string& s);
    static bool validAuthority(const std::string& s);

private:
    EdgeMemRuntime& rt_;
};

#endif // EDGE_MEM_APP_COMMON_SERVICE_H
