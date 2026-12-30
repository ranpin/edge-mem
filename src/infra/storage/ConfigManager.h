#ifndef CONFIG_MANAGER_H
#define CONFIG_MANAGER_H

#include <string>
#include <map>

class ConfigManager {
private:
    std::map<std::string, std::string> config;
    std::string configFile;
    bool loaded_ = false;
    static ConfigManager* instance;

    ConfigManager(const std::string& configFile = "config.ini");
    
public:
    static ConfigManager& getInstance();
    static void destroyInstance();
    
    bool loadConfig();
    bool saveConfig();
    void setConfig(const std::string& key, const std::string& value);
    std::string getConfig(const std::string& key, const std::string& defaultValue = "") const;

    // 实际加载到的配置文件路径，以及它所在目录（相对路径配置以它为基准）
    const std::string& getConfigPath() const { return configFile; }
    std::string getConfigDir() const;
    bool isLoaded() const { return loaded_; }
    
    // API配置
    std::string getApiKey() const;
    void setApiKey(const std::string& apiKey);
    
    // 本地API配置
    std::string getLocalApiUrl() const;
    void setLocalApiUrl(const std::string& localApiUrl);
    // LLM/embedding HTTP 超时（秒）；[api] timeout_sec，默认 120（本地 4B 可能较慢）
    int getApiTimeoutSeconds() const;

    // ---- 模型可替换（只改配置）----
    // [api] llm_model：提取 / System-2 消解 / 座舱对话请求里的 model 字段，默认 qwen3-4b。
    // llama-server 忽略该名（用启动时加载的模型）；Ollama/vLLM/其它 OpenAI 兼容服务按它选模型。
    std::string getLlmModel() const;
    // [api] vlm_model：Q9 座舱 VLM 的 model 字段，默认 qwen3vl。
    std::string getVlmModel() const;
    // [api] no_think：1（默认）= 消解提示前加 "/no_think"（Qwen3 系列关思考，保持现有行为）；
    // 0 = 不加（Qwen3.5 等不支持该软开关的模型，改由服务端关闭思考）。
    bool getNoThink() const;
    // [api] extract_no_think：1 = 提取提示前也加 "/no_think"（Qwen3-0.6B 等默认思考的通用模型建议开）；
    // 默认 0（保持现有 fine-tuned qwen3-4b 的提示不变）。
    bool getExtractNoThink() const;
    // [api] enable_thinking：auto（默认，不发送 chat_template_kwargs，保持现有行为）/ 0 / 1。
    // 非 auto 时在 chat/completions 请求体里附带 chat_template_kwargs.enable_thinking（llama-server /
    // vLLM 支持）：Qwen3.5 等默认思考且不支持 "/no_think" 软开关的模型靠它关闭思考。
    // 返回：-1 = auto，0 = false，1 = true。
    int getEnableThinking() const;

    // Q9：VLM（视觉语言模型）本地服务 URL——caption-then-embed 的图像描述端点。
    // 与 local_url（文本 LLM）分开：座舱多模态轮次要同时调两个 llama-server 实例。
    std::string getVlmApiUrl() const;
    void setVlmApiUrl(const std::string& vlmApiUrl);
    
    // 数据库配置
    std::string getDatabasePath() const;
    void setDatabasePath(const std::string& dbPath);
    
    // 模型配置
    std::string getTextModelName() const;
    void setTextModelName(const std::string& modelName);
    
    std::string getEmbeddingModelName() const;
    void setEmbeddingModelName(const std::string& modelName);
    
    std::string getMultimodalModelName() const;
    void setMultimodalModelName(const std::string& modelName);

    // 端侧推理配置（仅 EDGE_MEM_ENABLE_EDGE 构建使用）
    // 两个路径都非空时，文本 embedding 走本地 ONNX，不再走云端 DashScope。
    std::string getEdgeEmbeddingModelPath() const;
    std::string getEdgeTokenizerPath() const;
    int getEdgeEmbeddingThreads() const;
};

#endif // CONFIG_MANAGER_H