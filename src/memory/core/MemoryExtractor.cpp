#include "memory/core/MemoryExtractor.h"
#include "infra/llm/QwenAPI.h"
#include "infra/storage/ConfigManager.h"
#include <json/json.h>
#include <sstream>
#include <iostream>

// Q4 实测有效的提取 prompt（bench/extract_eval.py 同款）：受约束 JSON 输出、
// 明确禁止编造、跳过寒暄。{{ }} 是字面花括号（本 prompt 不走 std::format）。
static const char* kExtractPromptTemplate = R"(You are the memory-extraction module of an on-device agent. Extract persistent, reusable facts from the conversation.

Strict rules:
- Output ONLY a JSON array, no prose, no code fences.
- Each element: {"text": "<one self-contained fact>", "type": "semantic|episodic|procedural", "owner": "user|assistant", "scope": "private|shared"}
- type: semantic = facts/preferences/attributes; episodic = past events (keep any date/time); procedural = how-to / skills / routines.
- Extract ONLY what is explicitly stated. NEVER invent, infer, or add any detail not present in the conversation.
- Skip small talk, questions, and filler. If nothing is worth remembering, output [].

Conversation:
{conversation}

JSON array:)";

static MemoryType typeFromString(const std::string& s) {
    if (s == "episodic")   return MemoryType::Episodic;
    if (s == "procedural") return MemoryType::Procedural;
    return MemoryType::Semantic;
}

std::vector<CandidateFact> MemoryExtractor::extract(const std::string& userTurn,
                                                    const std::string& assistantTurn) {
    return extractDetailed(userTurn, assistantTurn).facts;
}

ExtractionResult MemoryExtractor::extractDetailed(const std::string& userTurn,
                                                  const std::string& assistantTurn) {
    ExtractionResult res;
    if (!llm_) {
        res.error = "LLM 未配置（config.ini [api] local_url 为空且未设置 DASHSCOPE_API_KEY）";
        return res;
    }

    // 拼对话（与 Q4 extract_eval.py 的 session_to_text 同格式）
    std::string conv;
    if (!userTurn.empty())      conv += "user: " + userTurn + "\n";
    if (!assistantTurn.empty()) conv += "assistant: " + assistantTurn + "\n";
    if (conv.empty()) {
        res.ok = true;   // 空输入 = 没有可提取的，不算失败
        return res;
    }

    // 分块（kMaxChunkChars）。单轮对话通常 < 8000 字符，但长 assistant 回复可能超。
    std::vector<std::string> chunks;
    if ((int)conv.size() <= kMaxChunkChars) {
        chunks.push_back(conv);
    } else {
        // 按行切块，尽量不切断一句话
        std::istringstream iss(conv);
        std::string line, cur;
        int curLen = 0;
        while (std::getline(iss, line)) {
            if (curLen + (int)line.size() + 1 > kMaxChunkChars && !cur.empty()) {
                chunks.push_back(cur);
                cur.clear();
                curLen = 0;
            }
            cur += line + "\n";
            curLen += (int)line.size() + 1;
        }
        if (!cur.empty()) chunks.push_back(cur);
    }

    int okChunks = 0;
    std::string lastError;
    for (const auto& chunk : chunks) {
        ExtractionResult cr = extractChunk(chunk);
        if (cr.ok) {
            ++okChunks;
            res.facts.insert(res.facts.end(), cr.facts.begin(), cr.facts.end());
        } else {
            lastError = cr.error;
        }
    }
    if (okChunks == 0) {
        res.ok = false;
        res.error = lastError.empty() ? "提取失败" : lastError;
        res.facts.clear();
        return res;
    }
    res.ok = true;
    return res;
}

ExtractionResult MemoryExtractor::extractChunk(const std::string& conversation) {
    ExtractionResult res;
    if (!llm_) {
        res.error = "LLM 未配置";
        return res;
    }

    // 替换 {conversation} 占位符
    std::string prompt = kExtractPromptTemplate;
    const std::string placeholder = "{conversation}";
    const size_t pos = prompt.find(placeholder);
    if (pos != std::string::npos) prompt.replace(pos, placeholder.size(), conversation);

    // 模型名可配（[api] llm_model，默认 qwen3-4b；刻意不含 "omni" 以避开 QwenAPI 的流式分支）。
    // [api] extract_no_think=1 时在提示前加 /no_think（Qwen3 系列默认思考的通用模型用）。
    ConfigManager& cfg = ConfigManager::getInstance();
    QwenChatCompletionRequest req;
    req.model = cfg.getLlmModel();
    const std::string promptText = cfg.getExtractNoThink() ? ("/no_think\n" + prompt) : prompt;
    req.messages.push_back(QwenMessage{"user", promptText, {}});
    req.temperature = 0.0f;
    req.top_p = 1.0f;
    req.max_tokens = 1024;

    QwenChatCompletionResponse resp;
    try {
        resp = llm_->chat_completion(req);
    } catch (const std::exception& e) {
        res.error = std::string("LLM 调用异常: ") + e.what();
        return res;
    } catch (...) {
        res.error = "LLM 调用异常";
        return res;
    }
    if (resp.content.rfind("Error:", 0) == 0 || resp.content.empty()) {
        res.error = resp.content.empty() ? "LLM 返回空响应" : resp.content;
        return res;
    }
    bool parsed = false;
    res.facts = parseFacts(resp.content, &parsed);
    if (!parsed) {
        res.error = "LLM 输出不是合法 JSON 数组: " + resp.content.substr(0, 120);
        res.facts.clear();
        return res;
    }
    res.ok = true;
    return res;
}

std::vector<CandidateFact> MemoryExtractor::parseFacts(const std::string& out, bool* parsed) {
    if (parsed) *parsed = false;
    std::vector<CandidateFact> facts;
    // 找第一个平衡的 [...]（容错：LLM 可能在 JSON 前后加文字）
    const size_t start = out.find('[');
    if (start == std::string::npos) return facts;
    int depth = 0;
    size_t end = std::string::npos;
    for (size_t i = start; i < out.size(); ++i) {
        if (out[i] == '[') ++depth;
        else if (out[i] == ']') {
            --depth;
            if (depth == 0) { end = i; break; }
        }
    }
    if (end == std::string::npos) return facts;

    Json::Value arr;
    Json::CharReaderBuilder rb;
    std::string errs;
    std::istringstream is(out.substr(start, end - start + 1));
    if (!Json::parseFromStream(rb, is, &arr, &errs) || !arr.isArray()) return facts;
    if (parsed) *parsed = true;

    for (const auto& e : arr) {
        if (!e.isObject() || !e.isMember("text")) continue;
        CandidateFact f;
        f.text = e["text"].asString();
        if (f.text.empty()) continue;
        f.type = typeFromString(e.get("type", "semantic").asString());
        f.owner = e.get("owner", "user").asString();
        f.scope = e.get("scope", "private").asString();
        facts.push_back(std::move(f));
    }
    return facts;
}
