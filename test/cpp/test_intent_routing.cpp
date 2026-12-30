#include <iostream>
#include <string>

#include "memory/core/MemoryStore.h"

// 意图路由（MemoryStore::detectQueryIntent）纯函数测试：不依赖 embedding / LLM / DB。
// 覆盖中文既有行为（不得回归）与英文关键词（英文模型 config-only 切换时不再全部落 semantic），
// 以及英文整词边界（"ago" 不应命中 "dragon"）。
static int g_fail = 0;
static int g_total = 0;

static void expectIntent(const std::string& query, MemoryType want) {
    ++g_total;
    const MemoryType got = MemoryStore::detectQueryIntent(query);
    if (got != want) {
        std::cerr << "FAIL [" << query << "] want=" << memoryTypeName(want)
                  << " got=" << memoryTypeName(got) << "\n";
        ++g_fail;
    }
}

int main() {
    // ---- 中文：既有行为 ----
    expectIntent("上次充电在哪", MemoryType::Episodic);
    expectIntent("我什么时候去保养的", MemoryType::Episodic);
    expectIntent("上个月去了哪里", MemoryType::Episodic);
    expectIntent("还记得我家的 WiFi 密码吗", MemoryType::Episodic);
    expectIntent("座椅加热怎么开", MemoryType::Procedural);
    expectIntent("如何设置导航", MemoryType::Procedural);
    expectIntent("停车的步骤是什么", MemoryType::Procedural);
    expectIntent("我的车是什么颜色", MemoryType::Semantic);
    expectIntent("路线是怎样的", MemoryType::Semantic);
    expectIntent("我喜欢吃什么", MemoryType::Semantic);

    // ---- 英文：episodic / procedural / semantic ----
    expectIntent("Where did I go last week?", MemoryType::Episodic);
    expectIntent("When did I last charge the car?", MemoryType::Episodic);
    expectIntent("What did we talk about yesterday?", MemoryType::Episodic);
    expectIntent("Where did I live before?", MemoryType::Episodic);
    expectIntent("REMEMBER WHEN we went to the lake", MemoryType::Episodic);
    expectIntent("What happened two days ago", MemoryType::Episodic);
    expectIntent("How to enable seat heating?", MemoryType::Procedural);
    expectIntent("How do I set the navigation?", MemoryType::Procedural);
    expectIntent("Steps to pair my phone", MemoryType::Procedural);
    expectIntent("Teach me the parking routine", MemoryType::Procedural);
    expectIntent("Tell me about my favorite tea", MemoryType::Semantic);
    expectIntent("What color is my car", MemoryType::Semantic);
    // 整词边界：dragon / wagon 中的 "ago" 不应误判为 episodic
    expectIntent("What is the dragon's name", MemoryType::Semantic);
    expectIntent("Where is my station wagon", MemoryType::Semantic);
    // 中文与英文同时出现时仍按 episodic > procedural 优先级
    expectIntent("how to fix the car I drove last week", MemoryType::Episodic);

    if (g_fail == 0) {
        std::cout << "test_intent_routing: " << g_total << "/" << g_total << " passed\n";
        return 0;
    }
    std::cerr << "test_intent_routing: " << (g_total - g_fail) << "/" << g_total << " passed\n";
    return 1;
}
