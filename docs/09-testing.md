# 测试说明

> 本文说明 **edge-mem** 的测试与评测：目录布局、每个测试验什么、怎么跑。实测数字由仓库内程序在
> **Jetson Orin** 实跑生成、可复现（\(*\) 标注者为 x86_64 WSL 实测），与 LLM 生成解耦。
> 权威方案与判据见 [03-memory-design.md](03-memory-design.md) §12 / §14。
> 测试文件一览：[`test/README.md`](../test/README.md)。

## 目录布局

```tree
test/
├── README.md      本目录一览（每个文件验什么、怎么跑）
├── cpp/           12 个 C++ 测试（CMake 构建）：闸门 Q1–Q9 + 基础设施对拍 + 意图路由
├── scripts/       4 个 Python 脚本：mock LLM 服务 / MCP+HTTP 冒烟 / CLI 冒烟 / OpenCode 端到端
└── legacy/        10 个旧 v1 测试（已移出构建，仅留档参考，不再编译）
```

## 分层

| 层 | 载体 | 是否需要 LLM | 怎么跑 |
|---|---|---|---|
| 闸门测试（Q1–Q3、Q5、Q7、Q9） | `test/cpp/test_*.cpp`（Q4 为 `bench/extract_eval.py`） | 部分（Q2/Q9 e2e 需本地 4B） | 编译后直接运行 / `ctest`（确定性子集） |
| 基础设施测试 | `test/cpp/test_{vector_serializer,intent_routing,tokenizer_parity,embed_parity,edge_embedding}.cpp` | 否 | `ctest` 或直接运行 |
| Agent 接入冒烟 | `test/scripts/{mcp_http_smoke,cli_smoke}.py`（自带 mock LLM） | 否（mock） | `python3 ... --bin build/edge-mem` |
| 真实客户端端到端 | `test/scripts/opencode_e2e.py` | 否（mock LLM，需 OpenCode CLI） | 见 [06-agent-integration.md](06-agent-integration.md) |
| 存储/性能基准 | `bench/bench_metrics.py` | 否 | 见 [08-performance.md](08-performance.md) |

## 闸门测试矩阵（Q1–Q9）

| 闸门 | 测试载体（`test/cpp/` 或 `bench/`） | 内容 | 实测判据（Orin） |
|---|---|---|---|
| **Q1** | `test_edge_memory_store` | 版本化 CRUD（独立 `memory` 表 + 非破坏性版本化） | 41/41 单元测试 |
| **Q2** | `test_memory_resolver` | 五操作消解（三层判定 + System-2 本地 4B） | 五分类 70%（21/30）、可记四类 84%（21/25）、目标定位 14/14、System-1 覆盖 43% |
| **Q3** | `test_typed_retrieval` + `test_intent_routing` | 类型特化检索（意图路由 + 同类型加权 + 时间衰减）+ 中英意图路由 | v2 基准 hit@1 **+31.2pp**（episodic 3/8→8/8）；意图路由纯函数 25 例全过（中英） |
| **Q4** | `bench/extract_eval.py` | 受约束提取（本地 4B，JSON 数组输出） | 编造率 **3.7%**（上界）、答案查全 56.7%、JSON 解析 98.4% |
| **Q5** | `test_longmemeval_retrieval` | LongMemEval 接入 + 跨语言 config-only 切换 | s 变体 recall@10=0.7822 / MRR=0.6203；中英切换 5/5（dim 512↔384） |
| **Q6** | `edge-mem` CLI + demo 页 | 命令串完整管线 + 生命周期回放 | 八命令 Orin 全跑通；线上 Playwright 23/23 无控制台错误 |
| **Q7** | `test_memory_governance` | 治理标签过滤 + 强度衰减淘汰 | 27/27（owner/scope/authority 过滤 + episodic 先淘汰 / procedural 最后 + reinforce 耐淘汰） |
| **Q9** | `test_multimodal_authority`（纯函数/离线）+ `test_authority_e2e`（真实 LLM） | authority 感知消解（observed > asserted > inferred） | authority 裁决 18/18；离线真值表/闸门 36/36 |

> Q4 是 Python 评测脚本（`bench/extract_eval.py`），用 LongMemEval oracle 确定性分层子集（30 题/每题型前 5）
> 评测本地 4B 的受约束提取；其余为 C++ 测试可执行文件。

## 基础设施与单元测试

| 测试（`test/cpp/`） | 内容 | 实测判据 |
|---|---|---|
| `test_vector_serializer` | 向量序列化 / 反序列化 | 往返一致 |
| `test_intent_routing` | 意图路由（中英关键词 + 整词边界，纯函数） | 25/25（不依赖模型） |
| `test_tokenizer_parity` | 自写 C++ WordPiece 分词器 vs HuggingFace `tokenizers` | 25/25 逐 token 一致（zh/en/混排/标点/emoji/ja/ko） |
| `test_embed_parity` | C++ ONNX Runtime vs Python `onnxruntime` embedding | FP32 余弦 1.00000000（max diff 2.9e-7） |
| `test_edge_embedding` | TextEmbeddingGenerator 走本地 ONNX 接线 | 5/5（维度正确、norm=1、全程不打云端） |

## 运行方式

```bash
mkdir build && cd build
cmake .. -DEDGE_MEM_ENABLE_EDGE=ON -DEDGE_MEM_ONNXRUNTIME_ROOT=/opt/onnxruntime
make -j8

# ① 确定性测试（不依赖 LLM；需先填好 config.ini 的 [edge] 模型路径）：ctest 7 项
ctest --output-on-failure
# test_vector_serializer / test_intent_routing（纯函数，不依赖模型）/ test_edge_embedding /
# test_edge_memory_store / test_typed_retrieval / test_memory_governance / test_multimodal_authority

# ② 需要真实 LLM / 数据的测试（直接运行）
./test_memory_resolver        # Q2（需本地 llama-server，见 config.ini local_url）
./test_longmemeval_retrieval  # Q5（需 bench/data/ 的 LongMemEval 数据）
./test_authority_e2e          # Q9 e2e（需本地 llama-server）
./test_tokenizer_parity       # 对拍工具（带命令行参数，不默认进 ctest）
./test_embed_parity           # 对拍工具（带命令行参数，不默认进 ctest）
```

- 确定性测试与 Q2/Q4/Q6 依赖本地 LLM 的测试：`config.ini` 的 `local_url` 填本地 llama-server 地址（如 `http://127.0.0.1:8099`）。
- embedding 依赖 `config.ini` 的 `[edge]` 段（模型 + 分词器路径）；未配置或与库内 `embed_model`/维度不一致会
  **直接失败并说明原因**（`edge-mem doctor` 可自检），不会回退假向量。
- Q5 依赖 `bench/data/` 的 LongMemEval 数据（已 gitignore，按需下载）。

## Agent 接入冒烟（自带 mock LLM，无需真实 4B / GPU）

```bash
# MCP stdio + HTTP API + MCP Streamable HTTP 冒烟（117 项）
python3 ../test/scripts/mcp_http_smoke.py --bin ./edge-mem \
  --embedding-model /opt/models/bge-small-zh/model_int8.onnx \
  --tokenizer /opt/models/bge-small-zh/tokenizer.json
# 覆盖：六工具全链路、纠正 SUPERSEDE 与版本链、参数/协议错误、未知参数拒绝、owner/scope 隔离、
#       输入清洗、特殊字符往返、MCP+CLI 并发写同一库、/health /v1/* 与 POST /mcp、--token 鉴权

# CLI 回归 + export/import/批量 remove（86 项）
python3 ../test/scripts/cli_smoke.py --bin ./edge-mem \
  --embedding-model /opt/models/bge-small-zh/model_int8.onnx \
  --tokenizer /opt/models/bge-small-zh/tokenizer.json
# 覆盖：doctor / remember 两轮 CREATE→SUPERSEDE / history / list / recall（类型特化与 --flat）/
#       治理过滤 / --db 覆盖 / export / import（空库恢复、幂等、非空重排 id、owner 覆盖、dry-run、
#       特殊字符往返、坏文件回滚）/ remove 批量删除 + dry-run / 空 embedding、模型失配、LLM 不可达

# 可选：单独启动 mock OpenAI 服务（上面两个脚本会自动起自己的；手动跑 CLI 时可用）
python3 ../test/scripts/mock_llm_server.py 18099   # 在 config.ini 设 local_url=http://127.0.0.1:18099
```

当前基线（x86_64 WSL）：`ctest` **7/7**；`mcp_http_smoke.py` **117/117**；`cli_smoke.py` **86/86**；
`opencode_e2e.py` **7/7 轮**（真实 OpenCode CLI，需已配置好的 OpenCode 项目与空测试库；配 mock LLM 约 3 分钟；
实测记录见 [11-iteration-log.md](11-iteration-log.md)）。

> 两个冒烟脚本只需 Python 3（标准库）与可用的 embedding 模型/分词器，不需要 llama-server。
> 真实客户端（Claude Code / Codex / Cursor / OpenCode）接入步骤见 [06-agent-integration.md](06-agent-integration.md)。

## 存储占用与性能基准（可选）

```bash
python3 bench/bench_metrics.py --bin build/edge-mem \
  --embedding-model /opt/models/bge-small-zh/model_int8.onnx \
  --tokenizer /opt/models/bge-small-zh/tokenizer.json
# 约 3-4 分钟；输出 JSON + /tmp/edge-mem-bench/result.json
# 覆盖：空库/1k/10k 条 DB 体积、import 吞吐、CLI 冷启动与峰值 RSS、
#       serve RSS 与 /v1/recall（空库/1k/10k）、/v1/ingest 直写、MCP stdio 启动/检索延迟
```

实测数字与口径见 [08-performance.md](08-performance.md)。需 Release 构建（`-DCMAKE_BUILD_TYPE=Release`）与本地
embedding 模型，不需要 LLM/GPU。

## 旧 v1 测试（`test/legacy/`）

旧 v1 / P3-P4 时代依赖 legacy 代码的 10 个测试（`test_memory_orchestrator` / `test_retrieval_eval` /
`test_system_initialization` / `test_embedding_comprehensive` / `test_embedding_functionality` /
`test_chat_with_model` / `test_chat_with_auto_capture` / `test_clip_processor` / `test_initialize_memories` /
`test_real_multimodal_demo`）已于 2026-10-22 随 legacy **移出构建**，源文件留盘于 `test/legacy/` 仅作参考，
不再编译运行。它们对应的功能已被 Q1–Q9 闸门测试取代。
