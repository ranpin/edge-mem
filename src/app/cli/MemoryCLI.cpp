// ============================================================================
// edge-mem CLI（Q6 + 易用性迭代 1）
// ----------------------------------------------------------------------------
//   edge-mem remember --user "..." --assistant "..."      # 对话 → 提取 → 消解 → 入库（一步到位）
//   edge-mem extract  --user "..." --assistant "..."     # 只提取候选事实
//   edge-mem ingest   "..." --type semantic              # 跳过提取，直接消解+存储
//   edge-mem recall   "..." --top 4 [--type episodic] [--history] [--flat]
//   edge-mem update   <id> "..." / remove <id>
//   edge-mem list [--type T] [--invalid] / history <id> / stats
//   edge-mem doctor                                      # 配置/模型/DB/LLM 自检
//
// 全局选项（任意位置）：--config <path> --db <path> --json
// 应用层只依赖接口层门面 MemorySystem，不直接碰 core 三件套（Store/Resolver/Extractor）。
// ============================================================================

#include <string>
#include <vector>
#include <iostream>
#include <iomanip>
#include <filesystem>
#include <optional>
#include <cstdlib>
#include <memory>
#include "infra/storage/InitDB.h"
#include "infra/storage/StorageManager.h"
#include "infra/storage/ConfigManager.h"
#include "memory/api/MemorySystem.h"
#include "infra/llm/QwenAPI.h"
#include "app/cli/BackupOps.h"
#include "app/mcp/McpServer.h"
#ifndef _WIN32
#include "app/server/HttpServer.h"
#endif
#include <json/json.h>

static bool g_json = false;

static void usage() {
    std::cerr <<
        "用法: edge-mem <命令> [参数] [--config PATH] [--db PATH] [--json]\n"
        "  remember --user \"...\" [--assistant \"...\"] [--owner U] [--scope S] [--authority A]\n"
        "            [--session ID] [--turn N]          对话 → 提取 → 消解 → 入库\n"
        "  extract  --user \"...\" [--assistant \"...\"]   只提取候选事实\n"
        "  ingest   \"...\" [--type semantic|episodic|procedural] [--owner U] [--scope S]\n"
        "            [--authority asserted|observed|inferred] [--session ID] [--turn N]\n"
        "  recall   \"...\" [--top N] [--type T] [--history] [--flat] [--owner U] [--scope S]\n"
        "            [--authority A]                     默认类型特化检索；--flat 纯余弦\n"
        "  update   <id> \"...\"                           更新内容\n"
        "  remove   <id>                                  删除一条记录\n"
        "  remove   --owner U [--scope S] [--session ID] [--dry-run]\n"
        "                                                 批量删除匹配的记忆（全部版本）+ checkpoint + VACUUM\n"
        "  export   [FILE|-] [--owner U] [--scope S] [--valid-only]\n"
        "                                                 导出 JSONL（表头 + 记忆行，含失效版本与版本链）\n"
        "  import   FILE|- [--owner U] [--scope S] [--dry-run]\n"
        "                                                 导入 JSONL（空库恢复原 id/版本链；非空库重排 id）\n"
        "  list     [--type T] [--invalid] [--limit N] [--owner U] [--scope S]\n"
        "  history  <id>                                  查看版本链\n"
        "  stats                                          统计\n"
        "  doctor                                         检查配置、embedding、DB、LLM 连通性\n"
        "  mcp      [--owner U] [--scope S]               MCP stdio server（agent 接入）\n"
        "  serve    [--host 127.0.0.1] [--port 8787] [--owner U] [--scope S]\n"
        "                                                  HTTP JSON API + MCP Streamable HTTP (POST /mcp)\n";
}

static const char* actionName(MemoryAction a) { return memoryActionName(a); }

static void printMemory(const Memory& m, bool withScore = false) {
    std::cout << "  #" << std::setw(3) << m.id
              << " [" << memoryTypeName(m.type) << "]"
              << (m.valid ? "" : " [失效]");
    if (withScore) std::cout << " score=" << std::fixed << std::setprecision(3) << m.score;
    std::cout << "  " << m.content << "\n";
}

static std::string getOpt(const std::vector<std::string>& args, const std::string& key,
                          const std::string& def = "") {
    for (size_t i = 0; i + 1 < args.size(); ++i)
        if (args[i] == key) return args[i + 1];
    return def;
}
static bool hasFlag(const std::vector<std::string>& args, const std::string& key) {
    for (const auto& a : args) if (a == key) return true;
    return false;
}
// 取出并删除 --key value；返回是否出现
static bool takeOpt(std::vector<std::string>& args, const std::string& key, std::string& out) {
    for (size_t i = 0; i + 1 < args.size(); ++i) {
        if (args[i] == key) {
            out = args[i + 1];
            args.erase(args.begin() + i, args.begin() + i + 2);
            return true;
        }
    }
    return false;
}
static bool takeFlag(std::vector<std::string>& args, const std::string& key) {
    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i] == key) {
            args.erase(args.begin() + i);
            return true;
        }
    }
    return false;
}

static void emitJson(const Json::Value& root) {
    Json::StreamWriterBuilder b;
    b["indentation"] = "  ";
    b["emitUTF8"] = true;   // 中文直接输出，不转成 \uXXXX
    std::cout << Json::writeString(b, root) << std::endl;
}

static Json::Value memoryJson(const Memory& m, bool withScore = false) {
    Json::Value j(Json::objectValue);
    j["id"] = m.id;
    j["type"] = memoryTypeName(m.type);
    j["content"] = m.content;
    j["valid"] = m.valid;
    j["strength"] = m.strength;
    j["access_count"] = m.accessCount;
    j["superseded_by"] = m.supersededBy;
    j["supersedes"] = m.supersedes;
    j["owner"] = m.owner;
    j["scope"] = m.scope;
    j["authority"] = m.authority;
    j["valid_from"] = m.validFrom;
    j["valid_until"] = m.validUntil;
    j["source_session"] = m.sourceSession;
    j["source_turn"] = m.sourceTurn;
    j["source_image"] = m.sourceImage;
    j["created_at"] = m.createdAt;
    j["updated_at"] = m.updatedAt;
    if (withScore) j["score"] = m.score;
    return j;
}

static Json::Value candidateJson(const CandidateFact& f) {
    Json::Value j(Json::objectValue);
    j["text"] = f.text;
    j["type"] = memoryTypeName(f.type);
    j["owner"] = f.owner;
    j["scope"] = f.scope;
    return j;
}

static Json::Value ingestResultJson(const IngestResult& r) {
    Json::Value j(Json::objectValue);
    j["action"] = actionName(r.action);
    j["id"] = r.id;
    j["similarity"] = r.similarity;
    j["used_llm"] = r.usedLlm;
    j["reason"] = r.reason;
    j["blocked_by_authority"] = r.blockedByAuthority;
    j["authority_promoted"] = r.authorityPromoted;
    return j;
}

static GovernanceFilter buildGov(const std::vector<std::string>& args) {
    GovernanceFilter gov;
    const std::string owner = getOpt(args, "--owner");
    const std::string scope = getOpt(args, "--scope");
    const std::string authority = getOpt(args, "--authority");
    if (!owner.empty()) gov.owner = owner;
    if (!scope.empty()) gov.scope = scope;
    if (!authority.empty()) gov.authority = authority;
    return gov;
}

static int parseInt(const std::string& s, int def) {
    try { return std::stoi(s); } catch (...) { return def; }
}

int main(int argc, char** argv) {
    std::vector<std::string> raw(argv + 1, argv + argc);

    // 全局选项：先取走 --config / --db / --json
    std::string configOpt, dbOpt;
    takeOpt(raw, "--config", configOpt);
    takeOpt(raw, "--db", dbOpt);
    g_json = takeFlag(raw, "--json");

    if (configOpt.empty()) {
        const char* envCfg = std::getenv("EDGE_MEM_CONFIG");
        if (envCfg) configOpt = envCfg;
    }
    if (!configOpt.empty()) {
#ifdef _WIN32
        _putenv_s("EDGE_MEM_CONFIG", configOpt.c_str());
#else
        setenv("EDGE_MEM_CONFIG", configOpt.c_str(), 1);
#endif
    }

    if (raw.empty()) { usage(); return 1; }
    const std::string cmd = raw[0];
    std::vector<std::string> args(raw.begin() + 1, raw.end());

    // 常驻子命令自带运行时（EdgeMemRuntime），不经过下面的 CLI 默认 DB/config 初始化。
    if (cmd == "mcp" || cmd == "serve") {
        std::vector<std::string> sub;
        sub.reserve(args.size() + 4);
        if (!configOpt.empty()) { sub.push_back("--config"); sub.push_back(configOpt); }
        if (!dbOpt.empty()) { sub.push_back("--db"); sub.push_back(dbOpt); }
        sub.insert(sub.end(), args.begin(), args.end());
        if (cmd == "mcp") return runMcpServer(sub);
#ifndef _WIN32
        return runHttpServer(sub);
#else
        std::cerr << "serve 仅支持 Linux/macOS（当前平台未编译 HTTP server）\n";
        return 2;
#endif
    }

    ConfigManager& cfg = ConfigManager::getInstance();
    if (!configOpt.empty() && !cfg.isLoaded()) {
        std::cerr << "无法加载配置文件: " << configOpt << "\n";
        return 1;
    }

    // DB 路径：--db > EDGE_MEM_DB > config [database] db_path（相对配置文件目录）> 旧默认
    std::string dbPath = dbOpt;
    if (dbPath.empty()) {
        const char* envDb = std::getenv("EDGE_MEM_DB");
        if (envDb && envDb[0] != '\0') dbPath = envDb;
    }
    if (dbPath.empty()) {
        const std::string cfgDb = cfg.getDatabasePath();
        if (!cfgDb.empty()) {
            std::filesystem::path p(cfgDb);
            if (p.is_relative()) p = std::filesystem::path(cfg.getConfigDir()) / p;
            dbPath = p.lexically_normal().string();
        } else {
            dbPath = "../database/edge-mem.db";
        }
    }
    {
        std::filesystem::path p(dbPath);
        if (p.has_parent_path() && !p.parent_path().empty()) {
            std::error_code ec;
            std::filesystem::create_directories(p.parent_path(), ec);
        }
    }

    if (!std::filesystem::exists(dbPath)) {
        if (!InitDB::initializeDatabase(dbPath)) { std::cerr << "DB init failed\n"; return 1; }
    }
    StorageManager storage(dbPath);
    if (!storage.initialize()) { std::cerr << "storage init failed\n"; return 1; }

    QwenAPI llm;   // 走 config.ini 的 local_url（本地 llama-server）
    MemorySystem mem(storage, &llm);

    // ------------------------------------------------------------------ doctor
    if (cmd == "doctor") {
        Json::Value j(Json::objectValue);
        j["config"]["path"] = cfg.getConfigPath();
        j["config"]["loaded"] = cfg.isLoaded();
        j["db"]["path"] = dbPath;
        j["embedding"]["ready"] = mem.ready();
        j["embedding"]["dim"] = mem.dim();
        j["embedding"]["model"] = mem.embedModelTag();
        j["embedding"]["error"] = mem.initError();
        if (mem.ready()) {
            auto st = mem.stats();
            j["db"]["ready"] = true;
            j["db"]["total"] = st.total;
            j["db"]["valid"] = st.valid;
            j["db"]["invalid"] = st.invalid;
        } else {
            j["db"]["ready"] = false;
        }

        const std::string localUrl = cfg.getLocalApiUrl();
        const bool hasCloudKey = !cfg.getApiKey().empty() || std::getenv("DASHSCOPE_API_KEY");
        j["llm"]["local_url"] = localUrl;
        std::string probeDetail;
        if (!localUrl.empty()) {
            j["llm"]["configured"] = true;
            j["llm"]["mode"] = "local";
            j["llm"]["probe_ok"] = llm.probe_local(3, &probeDetail);
            j["llm"]["detail"] = probeDetail;
        } else if (hasCloudKey) {
            j["llm"]["configured"] = true;
            j["llm"]["mode"] = "cloud";
        } else {
            j["llm"]["configured"] = false;
            j["llm"]["error"] = "未配置 [api] local_url（remember / System-2 不可用；直写 ingest 仍可用）";
        }

        if (g_json) {
            emitJson(j);
        } else {
            std::cout << "[配置] " << cfg.getConfigPath()
                      << (cfg.isLoaded() ? "  (已加载)" : "  (未找到，使用默认值)") << "\n";
            std::cout << "[数据库] " << dbPath << "\n";
            if (mem.ready()) {
                std::cout << "[OK] embedding: " << mem.embedModelTag() << " (" << mem.dim() << " 维)\n";
                auto st = mem.stats();
                std::cout << "[OK] 记忆库: total=" << st.total << " valid=" << st.valid
                          << " invalid=" << st.invalid << "\n";
            } else {
                std::cout << "[FAIL] embedding/记忆库未就绪: " << mem.initError() << "\n";
            }
            if (!localUrl.empty()) {
                if (j["llm"]["probe_ok"].asBool())
                    std::cout << "[OK] LLM: " << probeDetail << "\n";
                else
                    std::cout << "[WARN] LLM 不可达: " << probeDetail
                              << "（start llama-server 后重试；不影响直写 ingest）\n";
            } else if (hasCloudKey) {
                std::cout << "[OK] LLM: 云端 API 已配置\n";
            } else {
                std::cout << "[WARN] " << j["llm"]["error"].asString() << "\n";
            }
        }
        return mem.ready() ? 0 : 1;
    }

    if (!mem.ready()) {
        const std::string msg = mem.initError().empty() ? "记忆库未就绪" : mem.initError();
        if (g_json) {
            Json::Value j(Json::objectValue);
            j["ok"] = false;
            j["error"] = msg;
            emitJson(j);
        }
        std::cerr << "store 未就绪: " << msg << "\n（运行 edge-mem doctor 查看排查）\n";
        return 1;
    }

    // ------------------------------------------------------------------ export / import
    if (cmd == "export") return runExportCommand(args, storage, mem, g_json);
    if (cmd == "import") return runImportCommand(args, storage, mem, g_json);

    // ------------------------------------------------------------------ remember
    if (cmd == "remember") {
        const std::string user = getOpt(args, "--user");
        const std::string assistant = getOpt(args, "--assistant");
        const std::string owner = getOpt(args, "--owner");
        const std::string scope = getOpt(args, "--scope");
        const std::string authority = getOpt(args, "--authority", "asserted");
        const std::string session = getOpt(args, "--session");
        const int turn = parseInt(getOpt(args, "--turn", "0"), 0);
        if (user.empty() && assistant.empty()) {
            std::cerr << "remember 需要 --user 和/或 --assistant\n";
            return 1;
        }
        RememberResult rr = mem.remember(user, assistant, owner, scope, authority, session, turn);
        if (g_json) {
            Json::Value j(Json::objectValue);
            j["ok"] = rr.ok;
            if (!rr.ok) j["error"] = rr.error;
            Json::Value cands(Json::arrayValue);
            for (const auto& f : rr.candidates) cands.append(candidateJson(f));
            j["candidates"] = cands;
            Json::Value results(Json::arrayValue);
            for (const auto& r : rr.results) results.append(ingestResultJson(r));
            j["results"] = results;
            emitJson(j);
        } else if (!rr.ok) {
            std::cerr << "提取失败: " << rr.error << "\n";
        } else {
            std::cout << "提取出 " << rr.candidates.size() << " 条候选事实:\n";
            for (size_t i = 0; i < rr.candidates.size(); ++i) {
                const auto& f = rr.candidates[i];
                std::cout << "  [" << memoryTypeName(f.type) << "/" << f.owner << "/" << f.scope
                          << "] " << f.text;
                if (i < rr.results.size()) {
                    const auto& r = rr.results[i];
                    std::cout << "  → " << actionName(r.action) << " id=" << r.id
                              << (r.usedLlm ? " [System-2]" : " [System-1]");
                }
                std::cout << "\n";
            }
            if (rr.candidates.empty()) std::cout << "  （无可记事实 → NOOP）\n";
        }
        return rr.ok ? 0 : 1;
    }

    // ------------------------------------------------------------------ extract
    if (cmd == "extract") {
        const std::string user = getOpt(args, "--user");
        const std::string assistant = getOpt(args, "--assistant");
        ExtractionResult er = mem.extractDetailed(user, assistant);
        if (g_json) {
            Json::Value j(Json::objectValue);
            j["ok"] = er.ok;
            if (!er.ok) j["error"] = er.error;
            Json::Value cands(Json::arrayValue);
            for (const auto& f : er.facts) cands.append(candidateJson(f));
            j["candidates"] = cands;
            emitJson(j);
        } else if (!er.ok) {
            std::cerr << "提取失败: " << er.error << "\n";
        } else {
            std::cout << "提取出 " << er.facts.size() << " 条候选事实:\n";
            for (const auto& f : er.facts)
                std::cout << "  [" << memoryTypeName(f.type) << "/" << f.owner << "/" << f.scope
                          << "] " << f.text << "\n";
            if (er.facts.empty()) std::cout << "  （无可记事实 → NOOP）\n";
        }
        return er.ok ? 0 : 1;
    }

    // ------------------------------------------------------------------ ingest
    if (cmd == "ingest") {
        if (args.empty()) { usage(); return 1; }
        const std::string text = args[0];
        MemoryType type = MemoryType::Semantic;
        memoryTypeFromName(getOpt(args, "--type", "semantic"), type);
        const std::string owner = getOpt(args, "--owner", "user");
        const std::string scope = getOpt(args, "--scope", "private");
        const std::string authority = getOpt(args, "--authority", "asserted");
        const std::string session = getOpt(args, "--session");
        const int turn = parseInt(getOpt(args, "--turn", "0"), 0);
        IngestResult r = mem.ingest(text, type, owner, scope, authority, session, turn);
        if (g_json) {
            emitJson(ingestResultJson(r));
        } else {
            std::cout << "动作=" << actionName(r.action)
                      << " id=" << r.id
                      << " sim=" << std::fixed << std::setprecision(3) << r.similarity
                      << (r.usedLlm ? " [System-2]" : " [System-1]") << "\n"
                      << "  理由: " << r.reason << "\n";
        }
        return r.action == MemoryAction::Failed ? 1 : 0;
    }

    // ------------------------------------------------------------------ recall
    if (cmd == "recall") {
        if (args.empty()) { usage(); return 1; }
        const std::string query = args[0];
        const int top = parseInt(getOpt(args, "--top", "4"), 4);
        std::optional<MemoryType> filter;
        const std::string tname = getOpt(args, "--type");
        if (!tname.empty()) {
            MemoryType t;
            if (memoryTypeFromName(tname, t)) filter = t;
        }
        const bool history = hasFlag(args, "--history");
        const bool flat = hasFlag(args, "--flat");
        const GovernanceFilter gov = buildGov(args);
        const bool typed = !flat && !filter.has_value();
        std::vector<Memory> hits = typed
            ? mem.recallTyped(query, top, history, gov)
            : mem.recall(query, top, filter, history, gov);

        if (g_json) {
            Json::Value j(Json::objectValue);
            j["query"] = query;
            j["typed"] = typed;
            if (typed) j["intent"] = memoryTypeName(MemoryStore::detectQueryIntent(query));
            Json::Value items(Json::arrayValue);
            for (const auto& m : hits) items.append(memoryJson(m, true));
            j["items"] = items;
            emitJson(j);
        } else {
            std::cout << "查询「" << query << "」 top-" << top
                      << (typed ? "（类型特化）" : "（余弦过滤）") << ":\n";
            for (const auto& m : hits) printMemory(m, /*withScore=*/true);
            if (hits.empty()) std::cout << "  （无命中）\n";
        }
        return 0;
    }

    // ------------------------------------------------------------------ update
    if (cmd == "update") {
        if (args.size() < 2) { usage(); return 1; }
        const int id = parseInt(args[0], -1);
        const std::string text = args[1];
        const bool ok = mem.update(id, text);
        if (g_json) {
            Json::Value j(Json::objectValue);
            j["ok"] = ok;
            j["id"] = id;
            emitJson(j);
        } else {
            std::cout << (ok ? "已更新 #" : "更新失败 #") << id << "\n";
        }
        return ok ? 0 : 1;
    }

    // ------------------------------------------------------------------ remove
    if (cmd == "remove") {
        const bool batch = hasFlag(args, "--owner") || hasFlag(args, "--scope") ||
                           hasFlag(args, "--session") || hasFlag(args, "--dry-run");
        if (batch) return runBatchRemoveCommand(args, storage, g_json);
        if (args.empty()) { usage(); return 1; }
        const int id = parseInt(args[0], -1);
        const bool ok = mem.remove(id);
        if (g_json) {
            Json::Value j(Json::objectValue);
            j["ok"] = ok;
            j["id"] = id;
            emitJson(j);
        } else {
            std::cout << (ok ? "已删除 #" : "删除失败 #") << id << "\n";
        }
        return ok ? 0 : 1;
    }

    // ------------------------------------------------------------------ list
    if (cmd == "list") {
        std::optional<MemoryType> filter;
        const std::string tname = getOpt(args, "--type");
        if (!tname.empty()) {
            MemoryType t;
            if (memoryTypeFromName(tname, t)) filter = t;
        }
        const bool invalid = hasFlag(args, "--invalid");
        const int limit = parseInt(getOpt(args, "--limit", "0"), 0);
        const GovernanceFilter gov = buildGov(args);
        auto rows = mem.list(filter, limit, invalid, gov);
        if (g_json) {
            Json::Value j(Json::objectValue);
            j["count"] = static_cast<int>(rows.size());
            Json::Value items(Json::arrayValue);
            for (const auto& m : rows) items.append(memoryJson(m));
            j["items"] = items;
            emitJson(j);
        } else {
            std::cout << "共 " << rows.size() << " 条" << (invalid ? "（含失效）" : "") << ":\n";
            for (const auto& m : rows) printMemory(m);
        }
        return 0;
    }

    // ------------------------------------------------------------------ history
    if (cmd == "history") {
        if (args.empty()) { usage(); return 1; }
        const int id = parseInt(args[0], -1);
        auto chain = mem.history(id);
        if (g_json) {
            Json::Value j(Json::objectValue);
            j["id"] = id;
            j["count"] = static_cast<int>(chain.size());
            Json::Value items(Json::arrayValue);
            for (const auto& m : chain) items.append(memoryJson(m));
            j["items"] = items;
            emitJson(j);
        } else {
            std::cout << "#" << id << " 的版本链（旧→新）:\n";
            for (const auto& m : chain) printMemory(m);
            if (chain.empty()) std::cout << "  （无此记忆或无版本链）\n";
        }
        return 0;
    }

    // ------------------------------------------------------------------ stats
    if (cmd == "stats") {
        auto st = mem.stats();
        if (g_json) {
            Json::Value j(Json::objectValue);
            j["total"] = st.total;
            j["valid"] = st.valid;
            j["invalid"] = st.invalid;
            j["semantic"] = st.semantic;
            j["episodic"] = st.episodic;
            j["procedural"] = st.procedural;
            j["dim"] = st.dim;
            j["embed_model"] = mem.embedModelTag();
            emitJson(j);
        } else {
            std::cout << "total=" << st.total << " valid=" << st.valid << " invalid=" << st.invalid
                      << "\n  semantic=" << st.semantic << " episodic=" << st.episodic
                      << " procedural=" << st.procedural << "\n";
        }
        return 0;
    }

    usage();
    return 1;
}
