#include "app/common/EdgeMemRuntime.h"

#include <cstdlib>
#include <filesystem>

#include "infra/storage/InitDB.h"

namespace {

void setConfigEnv(const std::string& path) {
    if (path.empty()) return;
#ifdef _WIN32
    _putenv_s("EDGE_MEM_CONFIG", path.c_str());
#else
    setenv("EDGE_MEM_CONFIG", path.c_str(), 1);
#endif
}

std::string getEnv(const char* name) {
    const char* v = std::getenv(name);
    return (v && v[0] != '\0') ? std::string(v) : std::string();
}

}  // namespace

EdgeMemRuntime::EdgeMemRuntime(Options opt) : options_(std::move(opt)) {
    if (options_.owner.empty()) options_.owner = "user";
    if (options_.scope.empty()) options_.scope = "private";

    setConfigEnv(options_.configPath);
    ConfigManager& cfg = ConfigManager::getInstance();
    if (!options_.configPath.empty() && !cfg.isLoaded()) {
        initError_ = "无法加载配置文件: " + options_.configPath;
        return;
    }

    // DB 路径：--db > EDGE_MEM_DB > config [database] db_path（相对配置文件目录）> 旧默认
    dbPath_ = options_.dbPath;
    if (dbPath_.empty()) dbPath_ = getEnv("EDGE_MEM_DB");
    if (dbPath_.empty()) {
        const std::string cfgDb = cfg.getDatabasePath();
        if (!cfgDb.empty()) {
            std::filesystem::path p(cfgDb);
            if (p.is_relative()) p = std::filesystem::path(cfg.getConfigDir()) / p;
            dbPath_ = p.lexically_normal().string();
        } else {
            dbPath_ = "../database/edge-mem.db";
        }
    }
    {
        std::filesystem::path p(dbPath_);
        if (p.has_parent_path() && !p.parent_path().empty()) {
            std::error_code ec;
            std::filesystem::create_directories(p.parent_path(), ec);
        }
    }

    if (!std::filesystem::exists(dbPath_) && !InitDB::initializeDatabase(dbPath_)) {
        initError_ = "数据库初始化失败: " + dbPath_;
        return;
    }
    storage_ = std::make_unique<StorageManager>(dbPath_);
    if (!storage_->initialize()) {
        initError_ = "无法打开数据库: " + dbPath_;
        return;
    }
    llm_ = std::make_unique<QwenAPI>();
    mem_ = std::make_unique<MemorySystem>(*storage_, llm_.get());
    if (!mem_->ready()) {
        initError_ = mem_->initError().empty() ? "记忆库未就绪" : mem_->initError();
    }
}

EdgeMemRuntime::~EdgeMemRuntime() = default;

GovernanceFilter EdgeMemRuntime::gov() const {
    GovernanceFilter g;
    g.owner = options_.owner;
    g.scope = options_.scope;
    return g;
}
