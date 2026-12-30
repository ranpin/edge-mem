#ifndef EDGE_MEM_APP_COMMON_RUNTIME_H
#define EDGE_MEM_APP_COMMON_RUNTIME_H

#include <memory>
#include <string>

#include "infra/llm/QwenAPI.h"
#include "infra/storage/ConfigManager.h"
#include "infra/storage/StorageManager.h"
#include "memory/api/MemorySystem.h"

// 常驻服务（MCP / HTTP）的公共运行时：配置 → DB → embedding → LLM 客户端 → MemorySystem。
// CLI 目前保留自己的初始化流程；mcp / serve 共用这一份，保证行为一致。
struct EdgeMemRuntimeOptions {
    std::string configPath;          // 空 = 按 ConfigManager 默认查找 / EDGE_MEM_CONFIG
    std::string dbPath;              // 空 = --db > EDGE_MEM_DB > config db_path > 旧默认
    std::string owner = "user";      // 服务级 owner/scope：agent 不能通过工具参数修改
    std::string scope = "private";
};

class EdgeMemRuntime {
public:
    using Options = EdgeMemRuntimeOptions;

    explicit EdgeMemRuntime(Options opt = Options());
    ~EdgeMemRuntime();

    bool ready() const { return mem_ && mem_->ready(); }
    const std::string& initError() const { return initError_; }

    MemorySystem& mem() { return *mem_; }
    QwenAPI& llm() { return *llm_; }
    StorageManager& storage() { return *storage_; }
    ConfigManager& config() { return ConfigManager::getInstance(); }

    const std::string& dbPath() const { return dbPath_; }
    const std::string& owner() const { return options_.owner; }
    const std::string& scope() const { return options_.scope; }
    GovernanceFilter gov() const;

private:
    Options options_;
    std::string dbPath_;
    std::string initError_;
    std::unique_ptr<StorageManager> storage_;
    std::unique_ptr<QwenAPI> llm_;
    std::unique_ptr<MemorySystem> mem_;
};

#endif // EDGE_MEM_APP_COMMON_RUNTIME_H
