#pragma once
#include <algorithm>

#include "infra/storage/StorageManager.h"
#ifdef EDGE_MEM_HAS_EDGE
#include "infra/embedding/OnnxEmbedder.h"
#include "infra/embedding/WordPieceTokenizer.h"
#endif
#include <string>
#include <vector>
#include <memory>

// 文本 embedding 生成器（v2 端侧主链只用单参 generateTextEmbedding(text)）。
// 2026-10-22 起与 legacy 解耦：原对 legacy/infra-alt 的 ModelManager / CLIPProcessor
// 依赖（多模态图像描述、云端 omni 路径）随桌面多模态系统一起移出构建，见
// docs/01-architecture.md「v1 设计遗产」。
//
// 可用性契约（迭代 1）：没有真实后端时 ready()=false、error() 给出修复方法；
// 不再生成 tanh 哈希“模拟 embedding”让系统假装就绪（那会让所有检索静默出错）。
class TextEmbeddingGenerator {
private:
    StorageManager* storage_;
#ifdef EDGE_MEM_HAS_EDGE
    // 端侧本地 embedding：自写 WordPiece 分词 + ONNX Runtime 原生推理。
    std::unique_ptr<WordPieceTokenizer> edgeTokenizer_;
    std::unique_ptr<OnnxEmbedder> edgeEmbedder_;
    bool edge_ready_ = false;
#endif
    bool cloud_ready_ = false;      // 显式设置 DASHSCOPE_API_KEY 时的云端兼容路径
    bool ready_ = false;
    int embedding_dimension_ = 0;
    std::string error_;

public:
    // 构造函数，接受StorageManager指针（可为空）
    explicit TextEmbeddingGenerator(StorageManager* storage);

    // 生成文本的嵌入向量；后端不可用或推理失败时返回空 vector（不返回假向量）
    std::vector<float> generateTextEmbedding(const std::string& text);

    // 获取嵌入向量的维度（未就绪时为 0）
    int getEmbeddingDimension() const;

    bool ready() const { return ready_; }
    const std::string& error() const { return error_; }

    // 兼容旧版本的方法名
    std::vector<float> generateEmbedding(const std::string& text) {
        return generateTextEmbedding(text);
    }
};
