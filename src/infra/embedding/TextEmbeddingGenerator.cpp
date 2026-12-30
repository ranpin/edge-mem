#include <stdexcept>
#include <vector>
#include <string>
#include <memory>
#include <iostream>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include "infra/embedding/TextEmbeddingGenerator.h"
#include "infra/llm/QwenAPI.h"
#include "infra/storage/ConfigManager.h"

TextEmbeddingGenerator::TextEmbeddingGenerator(StorageManager* storage) : storage_(storage) {
    ConfigManager& cfg = ConfigManager::getInstance();

#ifdef EDGE_MEM_HAS_EDGE
    const std::string model_path = cfg.getEdgeEmbeddingModelPath();
    const std::string tok_path = cfg.getEdgeTokenizerPath();
    if (!model_path.empty() || !tok_path.empty()) {
        // 只要用户显式配了 [edge]，就要求它必须加载成功，不静默回退到云端/假向量
        if (model_path.empty() || tok_path.empty()) {
            error_ = "config.ini [edge] 需同时配置 embedding_model_path 与 tokenizer_path";
            return;
        }
        auto tokenizer = std::make_unique<WordPieceTokenizer>();
        if (!tokenizer->load(tok_path)) {
            error_ = "分词器加载失败: " + tok_path;
            return;
        }
        auto embedder = std::make_unique<OnnxEmbedder>();
        if (!embedder->load(model_path, cfg.getEdgeEmbeddingThreads())) {
            error_ = "ONNX embedding 模型加载失败: " + model_path;
            return;
        }
        embedding_dimension_ = embedder->dim();
        edgeTokenizer_ = std::move(tokenizer);
        edgeEmbedder_ = std::move(embedder);
        edge_ready_ = true;
        ready_ = true;
        return;
    }
#else
    (void)storage_;
#endif

    // 没有显式端侧配置：仅当用户设置了 DASHSCOPE_API_KEY 才走云端兼容路径
    const char* api_key = std::getenv("DASHSCOPE_API_KEY");
    if (api_key && api_key[0] != '\0') {
        cloud_ready_ = true;
        ready_ = true;
        embedding_dimension_ = 1024;   // text-embedding-v4
        return;
    }

#ifdef EDGE_MEM_HAS_EDGE
    error_ = "未配置 embedding：请在 config.ini [edge] 填写 embedding_model_path 与 tokenizer_path "
             "（或设置 DASHSCOPE_API_KEY 走云端兼容路径）";
#else
    error_ = "此构建未启用端侧推理（EDGE_MEM_ENABLE_EDGE=OFF），且未设置 DASHSCOPE_API_KEY";
#endif
}

std::vector<float> TextEmbeddingGenerator::generateTextEmbedding(const std::string& text) {
    if (!ready_) return {};

#ifdef EDGE_MEM_HAS_EDGE
    if (edge_ready_) {
        std::vector<int> ids = edgeTokenizer_->encode(text, 128);
        std::vector<std::vector<int64_t>> ids_b{std::vector<int64_t>(ids.begin(), ids.end())};
        std::vector<std::vector<int64_t>> mask_b{std::vector<int64_t>(ids.size(), 1)};
        std::vector<std::vector<int64_t>> tt_b{std::vector<int64_t>(ids.size(), 0)};
        std::vector<std::vector<float>> vecs = edgeEmbedder_->run(ids_b, mask_b, tt_b);
        if (!vecs.empty() && !vecs[0].empty() && static_cast<int>(vecs[0].size()) == embedding_dimension_) {
            return vecs[0];
        }
        std::cerr << "[TextEmbeddingGenerator] 端侧 embedding 推理失败" << std::endl;
        return {};
    }
#endif

    if (cloud_ready_) {
        const char* api_key = std::getenv("DASHSCOPE_API_KEY");
        if (!api_key || api_key[0] == '\0') return {};
        try {
            QwenAPI qwen_api;
            qwen_api.set_api_key(api_key);
            QwenEmbeddingRequest request;
            request.model = "text-embedding-v4";
            request.input.push_back(text);
            QwenEmbeddingResponse response = qwen_api.generate_embeddings(request);
            if (!response.data.empty() && !response.data[0].embedding.empty()) {
                return response.data[0].embedding;
            }
            std::cerr << "[TextEmbeddingGenerator] 云端 embedding 失败: "
                      << response.message << std::endl;
        } catch (const std::exception& e) {
            std::cerr << "[TextEmbeddingGenerator] 云端 embedding 异常: " << e.what() << std::endl;
        }
    }
    return {};
}

int TextEmbeddingGenerator::getEmbeddingDimension() const {
    return ready_ ? embedding_dimension_ : 0;
}
