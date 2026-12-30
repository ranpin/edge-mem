#include "app/cli/BackupOps.h"

#include <sqlite3.h>

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#include <json/json.h>

#include "infra/storage/StorageManager.h"
#include "infra/storage/VectorSerializer.h"
#include "memory/api/MemorySystem.h"
#include "memory/core/MemoryStore.h"

namespace {

constexpr int kExportVersion = 1;

std::string trimCopy(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

std::string utcNow() {
    std::time_t t = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    gmtime_s(&tm, &t);
#else
    gmtime_r(&t, &tm);
#endif
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm);
    return buf;
}

bool takeOpt(std::vector<std::string>& args, const std::string& key, std::string& out) {
    for (size_t i = 0; i + 1 < args.size(); ++i) {
        if (args[i] == key) {
            out = args[i + 1];
            args.erase(args.begin() + i, args.begin() + i + 2);
            return true;
        }
    }
    return false;
}

bool takeFlag(std::vector<std::string>& args, const std::string& key) {
    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i] == key) {
            args.erase(args.begin() + i);
            return true;
        }
    }
    return false;
}

const char* colText(sqlite3_stmt* stmt, int idx) {
    const unsigned char* t = sqlite3_column_text(stmt, idx);
    return t ? reinterpret_cast<const char*>(t) : "";
}

std::string jsonLine(const Json::Value& v) {
    Json::StreamWriterBuilder b;
    b["indentation"] = "";
    b["emitUTF8"] = true;
    std::string s = Json::writeString(b, v);
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    return s;
}

void emitSummary(const Json::Value& j, bool jsonOut, const std::string& human) {
    if (jsonOut) {
        std::cout << jsonLine(j) << "\n";
    } else {
        std::cout << human << "\n";
    }
}

bool execSql(sqlite3* db, const char* sql, std::string& err) {
    char* msg = nullptr;
    if (sqlite3_exec(db, sql, nullptr, nullptr, &msg) != SQLITE_OK) {
        err = msg ? msg : "sqlite 错误";
        if (msg) sqlite3_free(msg);
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// export
// ---------------------------------------------------------------------------
Json::Value recordToJson(sqlite3_stmt* stmt) {
    Json::Value r(Json::objectValue);
    r["id"] = sqlite3_column_int(stmt, 0);
    r["type"] = colText(stmt, 1);
    r["content"] = colText(stmt, 2);
    r["owner"] = colText(stmt, 3);
    r["scope"] = colText(stmt, 4);
    r["authority"] = colText(stmt, 5);
    r["strength"] = sqlite3_column_double(stmt, 6);
    r["access_count"] = sqlite3_column_int(stmt, 7);
    r["valid_from"] = colText(stmt, 8);
    const std::string validUntil = colText(stmt, 9);
    r["valid_until"] = validUntil;
    r["valid"] = validUntil.empty();
    r["superseded_by"] = sqlite3_column_int(stmt, 10);
    r["supersedes"] = sqlite3_column_int(stmt, 11);
    r["source_session"] = colText(stmt, 12);
    r["source_turn"] = sqlite3_column_int(stmt, 13);
    r["source_image"] = colText(stmt, 14);
    r["created_at"] = colText(stmt, 15);
    r["updated_at"] = colText(stmt, 16);
    return r;
}

}  // namespace

void printBackupUsage(std::ostream& os) {
    os << "  export   [FILE|-] [--owner U] [--scope S] [--valid-only]\n"
          "           导出 JSONL（首行表头 + 每条记忆一行；默认含失效版本与版本链；- 或省略写 stdout）\n"
          "  import   FILE|- [--owner U] [--scope S] [--dry-run]\n"
          "           从 JSONL 导入（空库原样恢复 id/版本链；非空库重排 id 并重映射版本链；\n"
          "           按当前 embedding 模型重新向量化；同内容+类型+owner+scope 跳过，可重复导入）\n"
          "  remove   <id>                              删除单条\n"
          "  remove   --owner U [--scope S] [--session ID] [--dry-run]\n"
          "           批量删除匹配的记忆（全部版本），随后 WAL checkpoint + VACUUM\n";
}

int runExportCommand(const std::vector<std::string>& args, StorageManager& storage,
                     MemorySystem& mem, bool jsonOut) {
    std::vector<std::string> a = args;
    const bool validOnly = takeFlag(a, "--valid-only");
    const bool help = takeFlag(a, "--help");
    if (help) {
        printBackupUsage(std::cerr);
        return 0;
    }
    std::string owner, scope;
    takeOpt(a, "--owner", owner);
    takeOpt(a, "--scope", scope);
    if (a.size() > 1) {
        std::cerr << "export: 参数过多（只接受一个输出文件，或 - 表示 stdout）\n";
        printBackupUsage(std::cerr);
        return 2;
    }
    const std::string target = a.empty() ? "-" : a[0];

    sqlite3* db = storage.getDatabase();
    if (!db) {
        std::cerr << "export: 数据库句柄不可用\n";
        return 1;
    }

    std::string sql =
        "SELECT id, type, content, owner, scope, authority, strength, access_count, "
        "valid_from, valid_until, superseded_by, supersedes, source_session, source_turn, "
        "source_image, created_at, updated_at FROM memory WHERE 1=1";
    if (!owner.empty()) sql += " AND owner = ?";
    if (!scope.empty()) sql += " AND scope = ?";
    if (validOnly) sql += " AND (valid_until IS NULL OR valid_until = '')";
    sql += " ORDER BY id";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
        std::cerr << "export: prepare 失败: " << sqlite3_errmsg(db) << "\n";
        return 1;
    }
    int bi = 1;
    if (!owner.empty()) sqlite3_bind_text(stmt, bi++, owner.c_str(), -1, SQLITE_TRANSIENT);
    if (!scope.empty()) sqlite3_bind_text(stmt, bi++, scope.c_str(), -1, SQLITE_TRANSIENT);

    Json::Value header(Json::objectValue);
    header["format"] = "edge-mem-export";
    header["version"] = kExportVersion;
    header["exported_at"] = utcNow();
    header["embed_model"] = mem.embedModelTag();
    header["dim"] = mem.dim();
    if (!owner.empty()) header["filter_owner"] = owner;
    if (!scope.empty()) header["filter_scope"] = scope;
    if (validOnly) header["valid_only"] = true;

    std::ostringstream body;
    int count = 0;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        body << jsonLine(recordToJson(stmt)) << "\n";
        ++count;
    }
    sqlite3_finalize(stmt);
    header["count"] = count;

    const std::string payload = jsonLine(header) + "\n" + body.str();
    if (target == "-") {
        std::cout << payload << std::flush;
        std::cerr << "已导出 " << count << " 条记忆到 stdout（JSONL，第一行为表头）\n";
        return 0;
    }

    std::ofstream f(target, std::ios::binary | std::ios::trunc);
    if (!f) {
        std::cerr << "export: 无法写入文件: " << target << "\n";
        return 1;
    }
    f << payload;
    f.close();
    if (!f) {
        std::cerr << "export: 写入文件失败: " << target << "\n";
        return 1;
    }

    Json::Value summary(Json::objectValue);
    summary["ok"] = true;
    summary["file"] = target;
    summary["count"] = count;
    summary["embed_model"] = mem.embedModelTag();
    summary["dim"] = mem.dim();
    emitSummary(summary, jsonOut,
                "已导出 " + std::to_string(count) + " 条记忆 → " + target);
    return 0;
}

// ---------------------------------------------------------------------------
// import
// ---------------------------------------------------------------------------
namespace {

struct ImpRecord {
    int srcId = 0;
    std::string type;
    std::string content;
    std::string owner;
    std::string scope;
    std::string authority;
    double strength = 1.0;
    int accessCount = 0;
    std::string validFrom;
    std::string validUntil;
    int supersededBy = 0;
    int supersedes = 0;
    std::string sourceSession;
    std::string sourceImage;
    int sourceTurn = 0;
    std::string createdAt;
    std::string updatedAt;
};

std::string jStr(const Json::Value& j, const char* key, const std::string& def = "") {
    if (!j.isMember(key) || !j[key].isString()) return def;
    return j[key].asString();
}

int jInt(const Json::Value& j, const char* key, int def = 0) {
    if (!j.isMember(key) || !j[key].isNumeric()) return def;
    return j[key].asInt();
}

double jDouble(const Json::Value& j, const char* key, double def) {
    if (!j.isMember(key) || !j[key].isNumeric()) return def;
    return j[key].asDouble();
}

bool parseRecord(const Json::Value& j, const std::string& ownerOverride,
                 const std::string& scopeOverride, ImpRecord& r, std::string& err) {
    if (!j.isObject()) {
        err = "记录必须是 JSON 对象";
        return false;
    }
    r.srcId = jInt(j, "id", 0);
    r.content = jStr(j, "content");
    if (trimCopy(r.content).empty()) {
        err = "content 为空";
        return false;
    }
    r.type = jStr(j, "type", "semantic");
    MemoryType mt;
    if (!memoryTypeFromName(r.type, mt)) {
        err = "type 非法: " + r.type + "（只能是 semantic / episodic / procedural）";
        return false;
    }
    r.owner = !ownerOverride.empty() ? ownerOverride : jStr(j, "owner", "user");
    r.scope = !scopeOverride.empty() ? scopeOverride : jStr(j, "scope", "private");
    r.authority = jStr(j, "authority", "asserted");
    if (r.authority != "asserted" && r.authority != "observed" && r.authority != "inferred") {
        err = "authority 非法: " + r.authority + "（只能是 asserted / observed / inferred）";
        return false;
    }
    r.strength = jDouble(j, "strength", 1.0);
    if (r.strength <= 0.0) r.strength = 1.0;
    r.accessCount = jInt(j, "access_count", 0);
    if (r.accessCount < 0) r.accessCount = 0;
    r.validFrom = jStr(j, "valid_from");
    r.validUntil = jStr(j, "valid_until");
    if (r.validUntil.empty() && j.isMember("valid") && j["valid"].isBool() && !j["valid"].asBool()) {
        // 兼容手写 JSONL：valid=false 但没给 valid_until 时用 updated_at / created_at / 当前时间
        r.validUntil = jStr(j, "updated_at");
        if (r.validUntil.empty()) r.validUntil = jStr(j, "created_at");
        if (r.validUntil.empty()) r.validUntil = utcNow();
    }
    r.supersededBy = jInt(j, "superseded_by", 0);
    r.supersedes = jInt(j, "supersedes", 0);
    r.sourceSession = jStr(j, "source_session");
    r.sourceTurn = jInt(j, "source_turn", 0);
    r.sourceImage = jStr(j, "source_image");
    r.createdAt = jStr(j, "created_at");
    r.updatedAt = jStr(j, "updated_at");
    if (r.createdAt.empty()) r.createdAt = utcNow();
    if (r.updatedAt.empty()) r.updatedAt = r.createdAt;
    if (r.validFrom.empty()) r.validFrom = r.createdAt;
    return true;
}

int countRows(sqlite3* db) {
    sqlite3_stmt* st = nullptr;
    int n = 0;
    if (sqlite3_prepare_v2(db, "SELECT COUNT(*) FROM memory", -1, &st, nullptr) == SQLITE_OK) {
        if (sqlite3_step(st) == SQLITE_ROW) n = sqlite3_column_int(st, 0);
        sqlite3_finalize(st);
    }
    return n;
}

}  // namespace

int runImportCommand(const std::vector<std::string>& args, StorageManager& storage,
                     MemorySystem& mem, bool jsonOut) {
    std::vector<std::string> a = args;
    const bool help = takeFlag(a, "--help");
    if (help) {
        printBackupUsage(std::cerr);
        return 0;
    }
    const bool dryRun = takeFlag(a, "--dry-run");
    std::string ownerOverride, scopeOverride;
    takeOpt(a, "--owner", ownerOverride);
    takeOpt(a, "--scope", scopeOverride);
    if (a.size() != 1) {
        std::cerr << "import: 需要且只接受一个输入文件（- 表示 stdin）\n";
        printBackupUsage(std::cerr);
        return 2;
    }
    const std::string source = a[0];

    // ---- 读入并解析整份 JSONL（先全部校验，再写库：要么全成功，要么不动库）----
    std::istream* in = nullptr;
    std::ifstream fin;
    if (source == "-") {
        in = &std::cin;
    } else {
        fin.open(source, std::ios::binary);
        if (!fin) {
            std::cerr << "import: 无法读取文件: " << source << "\n";
            return 1;
        }
        in = &fin;
    }

    std::vector<ImpRecord> records;
    bool haveHeader = false;
    std::string headerEmbedModel;
    std::string line;
    int lineNo = 0;
    while (std::getline(*in, line)) {
        ++lineNo;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.find_first_not_of(" \t") == std::string::npos) continue;
        Json::Value j;
        {
            Json::CharReaderBuilder rb;
            std::string errs;
            std::unique_ptr<Json::CharReader> reader(rb.newCharReader());
            if (!reader->parse(line.c_str(), line.c_str() + line.size(), &j, &errs)) {
                std::cerr << "import: 第 " << lineNo << " 行不是合法 JSON: " << errs << "\n";
                return 1;
            }
        }
        if (j.isObject() && j.isMember("format")) {
            const std::string fmt = jStr(j, "format");
            if (fmt != "edge-mem-export") {
                std::cerr << "import: 第 " << lineNo << " 行表头 format 不支持: " << fmt << "\n";
                return 1;
            }
            const int ver = jInt(j, "version", 1);
            if (ver > kExportVersion) {
                std::cerr << "import: 导出文件版本 " << ver << " 高于当前支持的 "
                          << kExportVersion << "，请升级 edge-mem\n";
                return 1;
            }
            haveHeader = true;
            headerEmbedModel = jStr(j, "embed_model");
            continue;
        }
        ImpRecord rec;
        std::string err;
        if (!parseRecord(j, ownerOverride, scopeOverride, rec, err)) {
            std::cerr << "import: 第 " << lineNo << " 行: " << err << "\n";
            return 1;
        }
        records.push_back(std::move(rec));
    }

    sqlite3* db = storage.getDatabase();
    if (!db) {
        std::cerr << "import: 数据库句柄不可用\n";
        return 1;
    }
    const int countBefore = countRows(db);
    const bool preserveIds = (countBefore == 0);

    if (dryRun) {
        Json::Value summary(Json::objectValue);
        summary["ok"] = true;
        summary["dry_run"] = true;
        summary["records"] = static_cast<int>(records.size());
        summary["target_count_before"] = countBefore;
        summary["preserve_ids"] = preserveIds;
        summary["embed_model_file"] = headerEmbedModel;
        summary["embed_model_target"] = mem.embedModelTag();
        emitSummary(summary, jsonOut,
                    std::string("dry-run: 待导入 ") + std::to_string(records.size()) +
                        " 条，目标库现有 " + std::to_string(countBefore) + " 条；" +
                        (preserveIds ? "目标为空库 → 保留原 id/版本链" : "目标非空 → 重排 id 并重映射版本链"));
        return 0;
    }

    // ---- 写库（单事务）----
    std::string err;
    if (!execSql(db, "BEGIN IMMEDIATE", err)) {
        std::cerr << "import: 开启事务失败: " << err << "\n";
        return 1;
    }
    auto abort = [&](const std::string& msg) -> int {
        std::cerr << "import: " << msg << "\n";
        std::string e2;
        execSql(db, "ROLLBACK", e2);
        return 1;
    };

    const char* kInsertWithId =
        "INSERT INTO memory (id, type, content, embedding, embed_model, strength, access_count, "
        " owner, scope, authority, valid_from, valid_until, superseded_by, supersedes, "
        " source_session, source_turn, source_image, created_at, updated_at) "
        "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, 0, 0, ?, ?, ?, ?, ?)";
    const char* kInsertAuto =
        "INSERT INTO memory (type, content, embedding, embed_model, strength, access_count, "
        " owner, scope, authority, valid_from, valid_until, superseded_by, supersedes, "
        " source_session, source_turn, source_image, created_at, updated_at) "
        "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, 0, 0, ?, ?, ?, ?, ?)";
    sqlite3_stmt* ins = nullptr;
    if (sqlite3_prepare_v2(db, preserveIds ? kInsertWithId : kInsertAuto, -1, &ins, nullptr) != SQLITE_OK) {
        return abort(std::string("prepare insert 失败: ") + sqlite3_errmsg(db));
    }
    // 重复检测索引：同内容+类型+owner+scope → 已有 id。整表一次读入内存，
    // 避免每条记录做一次无索引全表扫描（1 万条导入从 O(N²) 降到 O(N)）。
    std::unordered_map<std::string, int> dupIndex;
    auto dupKey = [](const ImpRecord& r, const std::string& owner, const std::string& scope) {
        std::string k;
        k.reserve(r.content.size() + r.type.size() + owner.size() + scope.size() + 3);
        k += r.content; k += '\x1f'; k += r.type; k += '\x1f'; k += owner; k += '\x1f'; k += scope;
        return k;
    };
    {
        sqlite3_stmt* existing = nullptr;
        if (sqlite3_prepare_v2(db, "SELECT id, content, type, owner, scope FROM memory",
                               -1, &existing, nullptr) != SQLITE_OK) {
            sqlite3_finalize(ins);
            return abort(std::string("读取现有记忆失败: ") + sqlite3_errmsg(db));
        }
        while (sqlite3_step(existing) == SQLITE_ROW) {
            std::string k;
            k += colText(existing, 1); k += '\x1f'; k += colText(existing, 2); k += '\x1f';
            k += colText(existing, 3); k += '\x1f'; k += colText(existing, 4);
            dupIndex.emplace(std::move(k), sqlite3_column_int(existing, 0));
        }
        sqlite3_finalize(existing);
    }

    std::map<int, int> idMap;          // 旧 id → 新 id
    struct Pending { int newId; int oldSupBy; int oldSupersedes; };
    std::vector<Pending> pending;
    int imported = 0;
    int skipped = 0;

    for (size_t i = 0; i < records.size(); ++i) {
        const ImpRecord& r = records[i];
        // 重复跳过：同内容 + 同类型 + 同 owner/scope 已存在
        const std::string key = dupKey(r, r.owner, r.scope);
        auto dupIt = dupIndex.find(key);
        if (dupIt != dupIndex.end()) {
            if (r.srcId > 0 && idMap.find(r.srcId) == idMap.end()) idMap[r.srcId] = dupIt->second;
            ++skipped;
            continue;
        }

        const std::vector<float> emb = mem.store().embedText(r.content);
        if (emb.empty()) {
            sqlite3_finalize(ins);
            return abort("embedding 失败（embedding 模型未就绪？）");
        }
        const std::string blob = VectorSerializer::serialize(emb);
        const std::string embedModel = mem.embedModelTag();

        sqlite3_reset(ins);
        sqlite3_clear_bindings(ins);
        int b = 1;
        if (preserveIds) {
            if (r.srcId <= 0) {
                sqlite3_finalize(ins);
                return abort("第 " + std::to_string(i + 1) + " 条记录缺少正整数 id（保留 id 模式需要）");
            }
            sqlite3_bind_int(ins, b++, r.srcId);
        }
        sqlite3_bind_text(ins, b++, r.type.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, b++, r.content.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_blob(ins, b++, blob.data(), static_cast<int>(blob.size()), SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, b++, embedModel.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_double(ins, b++, r.strength);
        sqlite3_bind_int(ins, b++, r.accessCount);
        sqlite3_bind_text(ins, b++, r.owner.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, b++, r.scope.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, b++, r.authority.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, b++, r.validFrom.c_str(), -1, SQLITE_TRANSIENT);
        if (r.validUntil.empty()) sqlite3_bind_null(ins, b++);
        else sqlite3_bind_text(ins, b++, r.validUntil.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, b++, r.sourceSession.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(ins, b++, r.sourceTurn);
        sqlite3_bind_text(ins, b++, r.sourceImage.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, b++, r.createdAt.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, b++, r.updatedAt.c_str(), -1, SQLITE_TRANSIENT);

        if (sqlite3_step(ins) != SQLITE_DONE) {
            const std::string msg = std::string("插入第 ") + std::to_string(i + 1) + " 条失败: " + sqlite3_errmsg(db);
            sqlite3_finalize(ins);
            return abort(msg);
        }
        const int newId = preserveIds ? r.srcId : static_cast<int>(sqlite3_last_insert_rowid(db));
        if (r.srcId > 0) idMap[r.srcId] = newId;
        dupIndex.emplace(key, newId);
        pending.push_back(Pending{newId, r.supersededBy, r.supersedes});
        ++imported;
    }
    sqlite3_finalize(ins);

    // 重映射版本链：旧 id → 新 id；找不到对应（目标非空且未导入）则清 0
    auto mapLink = [&](int oldId) -> int {
        if (oldId <= 0) return 0;
        auto it = idMap.find(oldId);
        if (it != idMap.end()) return it->second;
        return preserveIds ? oldId : 0;   // 空库原样恢复时保留原链接（跨 owner 子集导出时可能指向库外）
    };
    sqlite3_stmt* upd = nullptr;
    if (sqlite3_prepare_v2(db, "UPDATE memory SET superseded_by = ?, supersedes = ? WHERE id = ?",
                           -1, &upd, nullptr) != SQLITE_OK) {
        return abort(std::string("prepare update 失败: ") + sqlite3_errmsg(db));
    }
    for (const auto& p : pending) {
        sqlite3_reset(upd);
        sqlite3_bind_int(upd, 1, mapLink(p.oldSupBy));
        sqlite3_bind_int(upd, 2, mapLink(p.oldSupersedes));
        sqlite3_bind_int(upd, 3, p.newId);
        if (sqlite3_step(upd) != SQLITE_DONE) {
            const std::string msg = std::string("更新版本链失败: ") + sqlite3_errmsg(db);
            sqlite3_finalize(upd);
            return abort(msg);
        }
    }
    sqlite3_finalize(upd);

    if (!execSql(db, "COMMIT", err)) {
        return abort("提交事务失败: " + err);
    }

    const bool modelMismatch = !headerEmbedModel.empty() && headerEmbedModel != mem.embedModelTag();
    if (modelMismatch) {
        std::cerr << "import: 注意：导出文件 embedding 模型为 " << headerEmbedModel
                  << "，当前模型为 " << mem.embedModelTag() << "；已按当前模型重新向量化\n";
    }

    Json::Value summary(Json::objectValue);
    summary["ok"] = true;
    summary["file"] = source;
    summary["records"] = static_cast<int>(records.size());
    summary["imported"] = imported;
    summary["skipped"] = skipped;
    summary["preserve_ids"] = preserveIds;
    summary["target_count_before"] = countBefore;
    summary["target_count_after"] = countBefore + imported;
    summary["embed_model_target"] = mem.embedModelTag();
    summary["embed_model_mismatch"] = modelMismatch;
    emitSummary(summary, jsonOut,
                "已导入 " + std::to_string(imported) + " 条（跳过重复 " + std::to_string(skipped) +
                    " 条；" + (preserveIds ? "空库，保留原 id 与版本链" : "非空库，已重排 id 并重映射版本链") +
                    "）");
    return 0;
}

// ---------------------------------------------------------------------------
// remove（批量模式）
// ---------------------------------------------------------------------------
int runBatchRemoveCommand(const std::vector<std::string>& args, StorageManager& storage,
                          bool jsonOut) {
    std::vector<std::string> a = args;
    const bool help = takeFlag(a, "--help");
    if (help) {
        printBackupUsage(std::cerr);
        return 0;
    }
    const bool dryRun = takeFlag(a, "--dry-run");
    std::string owner, scope, session;
    takeOpt(a, "--owner", owner);
    takeOpt(a, "--scope", scope);
    takeOpt(a, "--session", session);
    if (!a.empty()) {
        std::cerr << "remove: 批量模式不接受位置参数（多余参数: " << a[0] << "）\n";
        return 2;
    }
    if (owner.empty() && session.empty()) {
        std::cerr << "remove: 批量删除至少需要 --owner 或 --session（删除单条请用 remove <id>）；"
                     "为避免误删，不支持无条件清空\n";
        return 2;
    }

    sqlite3* db = storage.getDatabase();
    if (!db) {
        std::cerr << "remove: 数据库句柄不可用\n";
        return 1;
    }
    std::string where = "WHERE 1=1";
    if (!owner.empty()) where += " AND owner = ?";
    if (!scope.empty()) where += " AND scope = ?";
    if (!session.empty()) where += " AND source_session = ?";

    auto bindFilters = [&](sqlite3_stmt* st) {
        int b = 1;
        if (!owner.empty()) sqlite3_bind_text(st, b++, owner.c_str(), -1, SQLITE_TRANSIENT);
        if (!scope.empty()) sqlite3_bind_text(st, b++, scope.c_str(), -1, SQLITE_TRANSIENT);
        if (!session.empty()) sqlite3_bind_text(st, b++, session.c_str(), -1, SQLITE_TRANSIENT);
    };

    if (dryRun) {
        sqlite3_stmt* st = nullptr;
        int n = 0;
        if (sqlite3_prepare_v2(db, ("SELECT COUNT(*) FROM memory " + where).c_str(), -1, &st, nullptr) != SQLITE_OK) {
            std::cerr << "remove: prepare 失败: " << sqlite3_errmsg(db) << "\n";
            return 1;
        }
        bindFilters(st);
        if (sqlite3_step(st) == SQLITE_ROW) n = sqlite3_column_int(st, 0);
        sqlite3_finalize(st);
        Json::Value j(Json::objectValue);
        j["ok"] = true;
        j["dry_run"] = true;
        j["matched"] = n;
        if (!owner.empty()) j["owner"] = owner;
        if (!scope.empty()) j["scope"] = scope;
        if (!session.empty()) j["session"] = session;
        emitSummary(j, jsonOut, "dry-run: 将删除 " + std::to_string(n) + " 条匹配的记忆（未执行）");
        return 0;
    }

    std::string err;
    if (!execSql(db, "BEGIN IMMEDIATE", err)) {
        std::cerr << "remove: 开启事务失败: " << err << "\n";
        return 1;
    }
    sqlite3_stmt* st = nullptr;
    const std::string delSql = "DELETE FROM memory " + where;
    if (sqlite3_prepare_v2(db, delSql.c_str(), -1, &st, nullptr) != SQLITE_OK) {
        std::string e2;
        execSql(db, "ROLLBACK", e2);
        std::cerr << "remove: prepare 失败: " << sqlite3_errmsg(db) << "\n";
        return 1;
    }
    bindFilters(st);
    const bool ok = (sqlite3_step(st) == SQLITE_DONE);
    const int deleted = ok ? sqlite3_changes(db) : 0;
    sqlite3_finalize(st);
    if (!ok) {
        std::string e2;
        execSql(db, "ROLLBACK", e2);
        std::cerr << "remove: 删除失败: " << sqlite3_errmsg(db) << "\n";
        return 1;
    }
    if (!execSql(db, "COMMIT", err)) {
        std::string e2;
        execSql(db, "ROLLBACK", e2);
        std::cerr << "remove: 提交失败: " << err << "\n";
        return 1;
    }

    // 删除后压实：WAL checkpoint(TRUNCATE) + VACUUM（secure_delete=ON 已先清零被删页）
    std::string vacuumErr;
    const bool checkpointOk = execSql(db, "PRAGMA wal_checkpoint(TRUNCATE)", vacuumErr);
    if (!checkpointOk) vacuumErr.clear();
    const bool vacuumOk = execSql(db, "VACUUM", vacuumErr);

    Json::Value j(Json::objectValue);
    j["ok"] = true;
    j["deleted"] = deleted;
    j["vacuumed"] = vacuumOk;
    if (!owner.empty()) j["owner"] = owner;
    if (!scope.empty()) j["scope"] = scope;
    if (!session.empty()) j["session"] = session;
    emitSummary(j, jsonOut,
                "已删除 " + std::to_string(deleted) + " 条匹配的记忆" +
                    (vacuumOk ? "（已 WAL checkpoint + VACUUM）" : "（VACUUM 未完成，可稍后重试）"));
    return 0;
}
