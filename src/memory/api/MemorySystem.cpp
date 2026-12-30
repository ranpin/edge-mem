#include "memory/api/MemorySystem.h"
#include <utility>

// 成员按 store_ → resolver_ → extractor_ 顺序初始化：resolver_ 持有 store_ 的引用，
// 必须保证 store_ 先构造完成。
MemorySystem::MemorySystem(StorageManager& storage, QwenAPI* llm)
    : store_(storage), resolver_(store_, llm), extractor_(llm) {}

std::vector<CandidateFact> MemorySystem::extract(const std::string& userTurn,
                                                 const std::string& assistantTurn) {
    return extractor_.extract(userTurn, assistantTurn);
}

ExtractionResult MemorySystem::extractDetailed(const std::string& userTurn,
                                               const std::string& assistantTurn) {
    return extractor_.extractDetailed(userTurn, assistantTurn);
}

RememberResult MemorySystem::remember(const std::string& userTurn, const std::string& assistantTurn,
                                      const std::string& owner, const std::string& scope,
                                      const std::string& authority,
                                      const std::string& sourceSession, int sourceTurn) {
    RememberResult rr;
    ExtractionResult er = extractor_.extractDetailed(userTurn, assistantTurn);
    rr.ok = er.ok;
    rr.error = er.error;
    rr.candidates = std::move(er.facts);
    if (!rr.ok) return rr;
    for (const auto& f : rr.candidates) {
        rr.results.push_back(resolver_.ingest(
            f.text, f.type,
            owner.empty() ? f.owner : owner,
            scope.empty() ? f.scope : scope,
            authority, sourceSession, sourceTurn));
    }
    return rr;
}

IngestResult MemorySystem::ingest(const std::string& text, MemoryType type,
                                  const std::string& owner, const std::string& scope,
                                  const std::string& authority, const std::string& sourceSession,
                                  int sourceTurn, const std::string& sourceImage) {
    return resolver_.ingest(text, type, owner, scope, authority, sourceSession, sourceTurn,
                            sourceImage);
}

std::vector<Memory> MemorySystem::recall(const std::string& query, int topK,
                                         std::optional<MemoryType> filter, bool includeHistory,
                                         const GovernanceFilter& gov) {
    return store_.recall(query, topK, filter, includeHistory, gov);
}

std::vector<Memory> MemorySystem::recallTyped(const std::string& query, int topK,
                                              bool includeHistory, const GovernanceFilter& gov) {
    return store_.recallTyped(query, topK, includeHistory, gov);
}

bool MemorySystem::update(int id, const std::string& newContent) {
    return store_.update(id, newContent);
}

bool MemorySystem::remove(int id) { return store_.remove(id); }

std::vector<Memory> MemorySystem::list(std::optional<MemoryType> type, int limit,
                                       bool includeInvalid, const GovernanceFilter& gov) {
    return store_.list(type, limit, includeInvalid, gov);
}

int MemorySystem::evictToCapacity(int capacity) { return store_.evictToCapacity(capacity); }

std::vector<Memory> MemorySystem::history(int id) { return store_.history(id); }

Memory MemorySystem::get(int id) { return store_.get(id); }

MemoryStats MemorySystem::stats() { return store_.stats(); }
