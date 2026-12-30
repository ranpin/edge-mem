#include <vector>
#include <string>
#include "infra/storage/ConfigManager.h"
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <cstdlib>

// 静态成员初始化
ConfigManager* ConfigManager::instance = nullptr;

namespace {

// 端侧模型/分词器路径：相对路径先按 CWD 解析（保持原语义），找不到再相对 config.ini 所在目录解析。
// 这样打包后的 `config.ini` 可以写 models/model_int8.onnx，无论从哪个目录启动都能找到（打包布局用）。
std::string resolveEdgeAssetPath(const std::string& raw, const std::string& configDir) {
    if (raw.empty()) return raw;
    const std::filesystem::path p(raw);
    std::error_code ec;
    if (p.is_absolute()) return raw;
    if (std::filesystem::exists(p, ec)) return raw;
    if (!configDir.empty()) {
        const std::filesystem::path alt = std::filesystem::path(configDir) / p;
        if (std::filesystem::exists(alt, ec)) return alt.lexically_normal().string();
    }
    return raw;
}

}  // namespace

ConfigManager::ConfigManager(const std::string& configFile) : configFile(configFile) {
    // 配置文件查找：显式 EDGE_MEM_CONFIG 优先且只认它；否则兼容原有相对路径查找
    std::vector<std::string> configPaths;
    const char* envCfg = std::getenv("EDGE_MEM_CONFIG");
    if (envCfg && envCfg[0] != '\0') {
        configPaths.push_back(envCfg);
    } else {
        configPaths = {
            configFile,                    // 默认路径
            "../" + configFile,           // 上级目录
            "../../" + configFile,        // 上上级目录
            "config/" + configFile        // config子目录
        };
    }
    
    std::string actualConfigFile = configPaths.front();
    for (const auto& path : configPaths) {
        std::ifstream file(path);
        if (file.is_open()) {
            file.close();
            actualConfigFile = path;
            break;
        }
    }
    
    // 重新赋值 configFile 成员变量
    // 注意：由于 configFile 是 const 成员变量，我们不能直接修改它
    // 所以我们使用 const_cast 来修改它，但这只在构造函数中是安全的
    const_cast<std::string&>(this->configFile) = actualConfigFile;
    
    loadConfig();
}

ConfigManager& ConfigManager::getInstance() {
    if (instance == nullptr) {
        instance = new ConfigManager("config.ini");
    }
    return *instance;
}

void ConfigManager::destroyInstance() {
    if (instance != nullptr) {
        delete instance;
        instance = nullptr;
    }
}

bool ConfigManager::loadConfig() {
    std::ifstream file(configFile);
    if (!file.is_open()) {
        std::cerr << "无法打开配置文件: " << configFile << std::endl;
        return false;
    }

    std::string currentSection;
    std::string line;
    while (std::getline(file, line)) {
        // 跳过注释和空行
        if (line.empty() || line[0] == '#' || line[0] == ';') {
            continue;
        }
        
        // 处理节头 [section]
        if (line[0] == '[') {
            size_t endBracket = line.find(']');
            if (endBracket != std::string::npos) {
                currentSection = line.substr(1, endBracket - 1);
                continue;
            }
        }
        
        // 解析键值对
        size_t equalsPos = line.find('=');
        if (equalsPos != std::string::npos) {
            std::string key = line.substr(0, equalsPos);
            std::string value = line.substr(equalsPos + 1);
            
            // 去除前后空格
            key.erase(0, key.find_first_not_of(" \t"));
            key.erase(key.find_last_not_of(" \t") + 1);
            value.erase(0, value.find_first_not_of(" \t"));
            value.erase(value.find_last_not_of(" \t") + 1);
            
            // 移除可能存在的引号
            if (!value.empty() && ((value.front() == '"' && value.back() == '"') || 
                                   (value.front() == '\'' && value.back() == '\''))) {
                value = value.substr(1, value.length() - 2);
            }
            
            // 构造完整的键名（包含节名）
            std::string fullKey = key;
            if (!currentSection.empty()) {
                fullKey = currentSection + "." + key;
            }
            
            config[fullKey] = value;
        }
    }
    
    file.close();
    loaded_ = true;
    return true;
}

std::string ConfigManager::getConfigDir() const {
    const size_t pos = configFile.find_last_of("/\\");
    if (pos == std::string::npos) return ".";
    return configFile.substr(0, pos);
}

// 布尔型配置值："0"/"false"/"off"/"no"（不区分大小写）为 false，其余（含缺省）为 true
static bool configFlag(const std::string& v, bool def) {
    if (v.empty()) return def;
    std::string s = v;
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (s == "0" || s == "false" || s == "off" || s == "no") return false;
    if (s == "1" || s == "true" || s == "on" || s == "yes") return true;
    return def;
}

std::string ConfigManager::getLlmModel() const {
    const std::string v = getConfig("api.llm_model", "qwen3-4b");
    return v.empty() ? "qwen3-4b" : v;
}

std::string ConfigManager::getVlmModel() const {
    const std::string v = getConfig("api.vlm_model", "qwen3vl");
    return v.empty() ? "qwen3vl" : v;
}

bool ConfigManager::getNoThink() const {
    return configFlag(getConfig("api.no_think", "1"), true);
}

bool ConfigManager::getExtractNoThink() const {
    return configFlag(getConfig("api.extract_no_think", "0"), false);
}

int ConfigManager::getEnableThinking() const {
    const std::string v = getConfig("api.enable_thinking", "");
    if (v.empty()) return -1;
    std::string s = v;
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (s == "auto") return -1;
    if (s == "0" || s == "false" || s == "off" || s == "no") return 0;
    if (s == "1" || s == "true" || s == "on" || s == "yes") return 1;
    return -1;
}

int ConfigManager::getApiTimeoutSeconds() const {
    const std::string v = getConfig("api.timeout_sec", "120");
    try {
        const int n = std::stoi(v);
        return n > 0 ? n : 120;
    } catch (...) {
        return 120;
    }
}

bool ConfigManager::saveConfig() {
    std::ofstream file(configFile);
    if (!file.is_open()) {
        std::cerr << "无法保存配置文件: " << configFile << std::endl;
        return false;
    }
    
    for (const auto& pair : config) {
        file << pair.first << "=" << pair.second << std::endl;
    }
    
    file.close();
    return true;
}

void ConfigManager::setConfig(const std::string& key, const std::string& value) {
    config[key] = value;
    saveConfig();
}

std::string ConfigManager::getConfig(const std::string& key, const std::string& defaultValue) const {
    auto it = config.find(key);
    if (it != config.end()) {
        return it->second;
    }
    return defaultValue;
}

// API配置
std::string ConfigManager::getApiKey() const {
    return getConfig("api.key", "");
}

void ConfigManager::setApiKey(const std::string& apiKey) {
    setConfig("api.key", apiKey);
}

// 本地API配置
std::string ConfigManager::getLocalApiUrl() const {
    return getConfig("api.local_url", "");
}

void ConfigManager::setLocalApiUrl(const std::string& localApiUrl) {
    setConfig("api.local_url", localApiUrl);
}

// Q9：VLM 本地服务 URL（caption-then-embed 的图像描述端点，与文本 LLM 的 local_url 分开）
std::string ConfigManager::getVlmApiUrl() const {
    return getConfig("api.vlm_url", "");
}

void ConfigManager::setVlmApiUrl(const std::string& vlmApiUrl) {
    setConfig("api.vlm_url", vlmApiUrl);
}

// 数据库配置
std::string ConfigManager::getDatabasePath() const {
    return getConfig("database.db_path", "edge-mem.db");
}

void ConfigManager::setDatabasePath(const std::string& dbPath) {
    setConfig("database.db_path", dbPath);
}

// 文本模型配置
std::string ConfigManager::getTextModelName() const {
    return getConfig("model.text_model_name", "qwen-plus");
}

void ConfigManager::setTextModelName(const std::string& modelName) {
    setConfig("model.text_model_name", modelName);
}

// 嵌入模型配置
std::string ConfigManager::getEmbeddingModelName() const {
    return getConfig("model.embedding_model_name", "text-embedding-v1");
}

void ConfigManager::setEmbeddingModelName(const std::string& modelName) {
    setConfig("model.embedding_model_name", modelName);
}

// 多模态模型配置
std::string ConfigManager::getMultimodalModelName() const {
    return getConfig("model.multimodal_model_name", "qwen-vl-plus");
}

void ConfigManager::setMultimodalModelName(const std::string& modelName) {
    setConfig("model.multimodal_model_name", modelName);
}

// 端侧推理配置（仅 EDGE_MEM_ENABLE_EDGE 构建使用）
std::string ConfigManager::getEdgeEmbeddingModelPath() const {
    return resolveEdgeAssetPath(getConfig("edge.embedding_model_path", ""), getConfigDir());
}

std::string ConfigManager::getEdgeTokenizerPath() const {
    return resolveEdgeAssetPath(getConfig("edge.tokenizer_path", ""), getConfigDir());
}

int ConfigManager::getEdgeEmbeddingThreads() const {
    const std::string v = getConfig("edge.embedding_threads", "4");
    try {
        const int n = std::stoi(v);
        return n > 0 ? n : 4;
    } catch (...) {
        return 4;
    }
}