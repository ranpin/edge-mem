# test/ 目录一览

测试说明与测试矩阵见 [`docs/09-testing.md`](../docs/09-testing.md)。本目录结构：

```tree
test/
├── cpp/        12 个 C++ 测试（CMake 构建；含 7 个进 ctest 的确定性测试）
├── scripts/    4 个 Python 脚本（mock LLM 服务、MCP/HTTP 冒烟、CLI 冒烟、OpenCode 端到端）
└── legacy/     10 个旧 v1 测试（已移出构建，仅留档参考）
```

## cpp/（C++ 测试，CMake 构建）

| 文件 | 类别 | 验证什么 | 怎么跑 | 需要 LLM？ |
|---|---|---|---|---|
| `test_intent_routing.cpp` | 单元（ctest） | 意图路由（中英关键词 + 整词边界，纯函数） | `ctest` / `./test_intent_routing` | 否 |
| `test_vector_serializer.cpp` | 单元（ctest） | 向量序列化/反序列化往返一致 | `ctest` / `./test_vector_serializer` | 否 |
| `test_edge_embedding.cpp` | 基础设施（ctest） | TextEmbeddingGenerator 走本地 ONNX 接线（维度/norm/不打云端） | `ctest` / `./test_edge_embedding` | 否 |
| `test_edge_memory_store.cpp` | 闸门 Q1（ctest） | 版本化 CRUD（41/41） | `ctest` / `./test_edge_memory_store` | 否 |
| `test_typed_retrieval.cpp` | 闸门 Q3（ctest） | 类型特化检索 vs 纯余弦基线（hit@1 / 意图识别） | `ctest` / `./test_typed_retrieval` | 否 |
| `test_memory_governance.cpp` | 闸门 Q7（ctest） | 治理标签过滤 + 强度衰减淘汰（27/27） | `ctest` / `./test_memory_governance` | 否 |
| `test_multimodal_authority.cpp` | 闸门 Q9（ctest） | authority 裁决纯函数/离线闸门真值表（36/36） | `ctest` / `./test_multimodal_authority` | 否 |
| `test_memory_resolver.cpp` | 闸门 Q2 | 五操作消解（三层判定 + System-2 本地 4B） | `./test_memory_resolver` | 是 |
| `test_authority_e2e.cpp` | 闸门 Q9 e2e | 真实 System-2 → authority 闸门 → 落库（18 冲突场景） | `./test_authority_e2e` | 是 |
| `test_longmemeval_retrieval.cpp` | 闸门 Q5 | LongMemEval 检索评测（recall@k / MRR） | `./test_longmemeval_retrieval`（需 `bench/data/`） | 否 |
| `test_tokenizer_parity.cpp` | 对拍工具 | C++ WordPiece vs HuggingFace tokenizers（25/25） | `./test_tokenizer_parity <args>`（不默认进 ctest） | 否 |
| `test_embed_parity.cpp` | 对拍工具 | C++ ONNX vs Python onnxruntime embedding（余弦 1.00000000） | `./test_embed_parity <args>`（不默认进 ctest） | 否 |

- 构建：仓库根 `cmake -S . -B build -DEDGE_MEM_ENABLE_EDGE=ON ... && cmake --build build`；测试在 `build/` 下运行
  （相对路径 `../bench/`、`../database/` 以 `build/` 为基准）。
- 填好 `config.ini` 的 `[edge]` 模型/分词器路径后可 `cd build && ctest --output-on-failure`（7 项确定性测试）。

## scripts/（Python 3，仅标准库，不需要真实 LLM / GPU）

| 脚本 | 用途 | 怎么跑 | 覆盖 / 产出 |
|---|---|---|---|
| `mcp_http_smoke.py` | MCP stdio + HTTP API + MCP Streamable HTTP 冒烟（自带 mock OpenAI 服务，随机空闲端口） | `python3 test/scripts/mcp_http_smoke.py --bin build/edge-mem` | 117 项检查：6 工具全链路、纠正/版本链、协议与参数错误、owner 隔离、输入清洗、特殊字符、并发、`/mcp`、`--token` |
| `cli_smoke.py` | CLI 回归 + `export`/`import` + 批量 `remove` 冒烟（自带 mock OpenAI 服务） | `python3 test/scripts/cli_smoke.py --bin build/edge-mem` | 86 项检查：doctor、remember 两轮 CREATE→SUPERSEDE、history/list/recall、治理过滤、`--db`、备份恢复/重排/回滚、批量删除、失败路径 |
| `mock_llm_server.py` | 本地 mock OpenAI 兼容服务（提取/消解固定响应） | `python3 test/scripts/mock_llm_server.py 18099` | `/health` + `/v1/chat/completions`；手动跑 CLI 时把 `config.ini` 的 `local_url` 指过来 |
| `opencode_e2e.py` | 真实 OpenCode CLI 7 轮端到端（记住→纠正→跨会话召回→回溯→忘记→提示注入） | `python3 test/scripts/opencode_e2e.py --opencode opencode --project <已配置 MCP 的 OpenCode 项目> --model <provider>/<model>` | 需 OpenCode CLI 与已配置好的项目（mcp.servers 指向 `edge-mem mcp`）；配 mock LLM 约 3 分钟 |

公共参数：`--bin <edge-mem 路径>`、`--embedding-model <onnx>`、`--tokenizer <tokenizer.json>`；默认值分别为
`build/edge-mem`、`/opt/models/bge-small-zh/model_int8.onnx`、`/opt/models/bge-small-zh/tokenizer.json`。

## legacy/（已移出构建，仅参考）

10 个旧 v1/P3–P4 测试（`test_memory_orchestrator` / `test_retrieval_eval` / `test_system_initialization` /
`test_embedding_comprehensive` / `test_embedding_functionality` / `test_chat_with_model` /
`test_chat_with_auto_capture` / `test_clip_processor` / `test_initialize_memories` / `test_real_multimodal_demo`）
依赖已移入 `src/legacy/` 的旧代码，不再编译；对应功能由 Q1–Q9 闸门测试覆盖。
