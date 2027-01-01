# edge-mem 已实现需求总览（状态清单）

> 截至 2026-12-30。逐项列出**已经实现并有验证**的能力、入口与验证方式，以及**尚未做**的事项。
> 设计/实测原始记录见 [03-memory-design.md](03-memory-design.md)、[04-multimodal-q9.md](04-multimodal-q9.md)；
> 迭代过程见 [11-iteration-log.md](11-iteration-log.md)；接入见 [06-agent-integration.md](06-agent-integration.md)。

图例：`[x]` 已实现并验证；`[~]` 部分实现；`[ ]` 未做。

## 1. 记忆内核（沿用并保留上游机制，未改阈值/打分）

| 需求 | 状态 | 入口 / 实现 | 验证 |
|---|---|---|---|
| 独立 `memory` 表 + 显式 CRUD（Q1） | [x] | `MemoryStore`（update/remove/list/history/stats/get） | `test_edge_memory_store`（ctest） |
| 非破坏性版本化：SUPERSEDE 旧值失效保留、双向版本链、history 回溯 | [x] | `MemoryStore::supersede/history` | `test_edge_memory_store`；`cli_smoke` history [1,4]；OpenCode e2e 第 2/4 轮 |
| 五操作消解 CREATE/UPDATE/REINFORCE/SUPERSEDE/NOOP（Q2） | [x] | `MemoryResolver`（System-1 阈值 + System-2 本地 LLM，失败回退 CREATE） | `test_memory_resolver`、`test_authority_e2e`（需真实 LLM，不默认注册） |
| 类型特化检索（Q3）：意图路由 + 同类型加权 + episodic 时间衰减 | [x] | `MemoryStore::recallTyped` / `detectQueryIntent` | `test_typed_retrieval`（ctest）、`test_intent_routing`（ctest） |
| 受约束提取（Q4）：对话轮 → 候选事实 JSON | [x] | `MemoryExtractor`（`extractDetailed` 区分 LLM 失败与无可记事实） | `cli_smoke` remember 两轮；`bench/extract_eval.py`（Orin 实测） |
| 治理三元标签 owner/scope/authority 过滤（Q7） | [x] | `GovernanceFilter`；`recall/list` 按标签过滤 | `test_memory_governance`（ctest）；`cli_smoke` 治理过滤；MCP owner 隔离 |
| 强度衰减 + 按类型/强度淘汰（Q7） | [x] | `MemoryStore::evictToCapacity` | `test_memory_governance` |
| 多模态 authority 闸门 observed>asserted>inferred（Q9） | [x] | `MemoryResolver::applyAuthorityGate` | `test_multimodal_authority`（ctest）；`test_authority_e2e`（需 LLM） |
| 座舱助手应用（版本化/类型检索/多驾驶员治理/Q9 摄像头） | [x] | `src/app/cockpit/`（`cockpit_assistant`） | Orin 实测（历史记录）；WSL 可编译 |

## 2. 迭代 1：可靠、可诊断、可脚本化（已完成）

| 需求 | 状态 | 入口 / 实现 | 验证 |
|---|---|---|---|
| embedding fail-fast：不再生成假向量；未就绪时报错并给修复指引 | [x] | `TextEmbeddingGenerator`/`MemoryStore::initError` | `cli_smoke` 空 embedding：doctor/recall 退出 1 |
| 已有库与当前 embedding 模型/维度不一致时拒绝启动 | [x] | `MemoryStore` 启动校验 `embed_model`/字节数 | `cli_smoke` 篡改 `embed_model`：doctor 退出 1 |
| 配置定位：`--config` > `EDGE_MEM_CONFIG` > 当前/上级 `config.ini` | [x] | `ConfigManager`、各入口 | `cli_smoke`（`--config` 任意位置、缺失配置退出 1） |
| 数据库定位：`--db` > `EDGE_MEM_DB` > `[database] db_path`（相对配置目录） | [x] | `MemoryCLI`、`EdgeMemRuntime` | `cli_smoke --db 覆盖`；`mcp_http_smoke` |
| LLM 超时可配 `[api] timeout_sec`；`config.ini` 精简（去掉过期云端段） | [x] | `ConfigManager::getApiTimeoutSeconds`、`QwenAPI` | 配置加载；LLM 不可达用例 |
| SQLite：WAL、`busy_timeout=5000`、`synchronous=NORMAL`、`secure_delete=ON` | [x] | `StorageManager` | `mcp_http_smoke` MCP+CLI 并发写同一库 |
| 一步 `remember`（提取→消解→入库）+ 结构化状态 | [x] | `MemorySystem::remember`、CLI `remember`、MCP/HTTP | `cli_smoke`、`mcp_http_smoke` |
| CLI：`remember/extract/ingest/recall/update/remove/list/history/stats/doctor` | [x] | `src/app/cli/MemoryCLI.cpp` | `cli_smoke` 86 项 |
| 全局 `--json`（中文直出、stderr 不污染 stdout）；默认类型特化 `recall`（`--flat` 纯余弦） | [x] | `MemoryCLI` | `cli_smoke` |
| 构建：去掉个人 ORT 路径；`-DEDGE_MEM_ONNXRUNTIME_ROOT` / `ONNXRUNTIME_ROOT` / `/opt/onnxruntime` 兜底；确定性测试进 ctest | [x] | `CMakeLists.txt` | 全新拷贝构建 0 warning；`ctest` 7/7 |

## 3. 迭代 2：Agent 接入（MCP + HTTP + Skill，已完成）

| 需求 | 状态 | 入口 / 实现 | 验证 |
|---|---|---|---|
| 公共运行时 + 传输无关服务层（参数校验、身份绑定、context 包装） | [x] | `src/app/common/EdgeMemRuntime.*`、`EdgeMemService.*` | `mcp_http_smoke`、`cli_smoke` |
| `edge-mem mcp`：MCP stdio（JSON-RPC 2.0 按行；协议 2024-11-05/2025-03-26/2025-06-18/2025-11-25） | [x] | `src/app/mcp/McpServer.*` | `mcp_http_smoke`；真实 OpenCode stdio 7 轮 |
| MCP 工具 `memory_search`（只读；items + 带“数据非指令”头部的 context） | [x] | `McpServer.cpp` / `EdgeMemService::search` | `mcp_http_smoke`；OpenCode e2e |
| MCP 工具 `memory_remember`（`fact` 直写不走 LLM；`user/assistant` 对话提取；纠正自动 SUPERSEDE） | [x] | 同上 | `mcp_http_smoke`；OpenCode e2e 第 1/2 轮 |
| MCP 工具 `memory_history` / `memory_list` / `memory_stats` | [x] | 同上 | `mcp_http_smoke`；OpenCode e2e 第 4/5 轮 |
| MCP 工具 `memory_forget`（`destructiveHint`，按 id 删除） | [x] | 同上 | `mcp_http_smoke`；OpenCode e2e 第 5 轮 |
| 工具 `annotations` + 严格 `inputSchema`；未知参数明确报错并列出可用参数 | [x] | `McpServer.cpp` `rejectUnknownArgs` | `mcp_http_smoke` |
| 输入清洗：去首尾空白、纯空白视为空；`fact` 与 `user/assistant` 二选一 | [x] | `EdgeMemService.cpp` | `mcp_http_smoke`、`cli_smoke` |
| 业务错误 `isError:true`；未知工具/方法/非法 JSON 走 JSON-RPC error（-32602/-32601/-32700） | [x] | `McpServer.cpp` | `mcp_http_smoke` |
| `edge-mem serve` HTTP JSON API：`GET /health` `/v1/stats`；`POST /v1/recall` `/v1/remember` `/v1/ingest` `/v1/history` `/v1/list` `/v1/forget`；`GET /v1/history?id=N` | [x] | `src/app/server/HttpServer.*` | `mcp_http_smoke`（含 400/404/405/413 错误码） |
| MCP Streamable HTTP（无状态）：`POST /mcp` 单条/批量 JSON-RPC，通知回 202，`GET /mcp` 405 | [x] | `HttpServer.cpp` + `McpHandler` | `mcp_http_smoke`；OpenCode remote 实测 |
| 身份/owner/scope 由启动参数（`--owner/--scope`）绑定，工具参数无法覆盖；`history`/`forget` 越权返回错误/404 | [x] | `EdgeMemRuntime::gov`、`EdgeMemService` | `mcp_http_smoke`（alice/mallory 隔离） |
| HTTP 可选鉴权 `--token` / `EDGE_MEM_SERVE_TOKEN`（Bearer，恒定时间比较，覆盖 `/health` `/v1/*` `/mcp`） | [x] | `HttpServer.cpp` | `mcp_http_smoke`（401/200）；OpenCode remote 带 token 连接成功 |
| 召回内容“数据非指令”包装 + 提示注入防护 | [x] | `EdgeMemService::context`、`SKILL.md` 安全规则 | OpenCode e2e 第 6/7 轮实测未被劫持 |
| `skills/edge-mem-memory/SKILL.md`：何时检索/记住/纠正/忘记/安全规则/参数名提示 | [x] | `skills/edge-mem-memory/SKILL.md` | OpenCode 实测主动加载并遵循 |
| `docs/06-agent-integration.md`：Claude Code / Codex / Cursor / Claude Desktop / OpenCode 配置、HTTP API、安全、排查 | [x] | 文档 | OpenCode 配置经实测；其余客户端未实连 |
| 自动化冒烟：`test/scripts/mock_llm_server.py` + `test/scripts/mcp_http_smoke.py` | [x] | `test/scripts/` | 117/117 |
| 真实客户端端到端：`test/scripts/opencode_e2e.py`（OpenCode 2.6.7 + mock LLM） | [x] | `test/scripts/` | 7 轮全过（记住→纠正→跨会话召回→回溯→忘记→注入→复查） |
| CLI 回归冒烟（已入库）：`test/scripts/cli_smoke.py` | [x] | `test/scripts/` | 86/86 |

## 4. 迭代 3：检索与写入质量（部分完成）

| 需求 | 状态 | 说明 |
|---|---|---|
| 意图路由中英双语 + 整词边界（`before`/`yesterday`/`how to`/`steps to`…；`dragon` 不误中 `ago`） | [x] | `MemoryStore::detectQueryIntent`；`test_intent_routing` 进 ctest。实测依据：英文模型切换后英文查询全落 semantic |
| 对话级提取（最近 m 轮 + 摘要 + 当前时间） | [ ] | 需改提取输入契约与评测 |
| 混合检索（FTS5 BM25 + dense RRF） | [ ] | 等 LongMemEval 语料入库后可复现评测再调权重 |
| LLM 输出约束解码（JSON Schema/GBNF）、批量消解降延迟 | [ ] | 依赖本地 llama-server 能力与真实 LLM 验证 |
| 异步写队列 + 空闲整合（近重复合并、episodic→semantic） | [ ] | — |
| 双时间（事件时间 vs 记录时间、`as_of`） | [ ] | 已知边界：context 中日期取 `valid_from`（UTC） |
| 模型对比与配置化（EmbeddingGemma / Qwen3-Embedding / BGE-M3 等） | [ ] | 需要评测数据与模型文件 |

## 5. 迭代 4：安全、治理与运维（部分完成）

| 需求 | 状态 | 入口 / 实现 | 验证 |
|---|---|---|---|
| JSONL 导出 `edge-mem export [FILE\|-] [--owner U] [--scope S] [--valid-only]`（表头含 embedding 模型/维度；含失效版本与版本链） | [x] | `src/app/cli/BackupOps.cpp` | `cli_smoke`（全量/过滤/仅有效/stdout 纯 JSONL） |
| JSONL 导入 `edge-mem import FILE\|- [--owner U] [--scope S] [--dry-run]`：空库原样恢复 id/版本链；非空库重排 id 并重映射链；按当前 embedding 重新向量化；重复跳过；坏文件整份回滚 | [x] | 同上 | `cli_smoke`（空库恢复、幂等、非空重排 [2,5]、owner 覆盖、dry-run、特殊字符往返、回滚） |
| 批量删除 `edge-mem remove --owner U [--scope S] [--session ID] [--dry-run]`（至少给 `--owner` 或 `--session`），随后 WAL checkpoint(TRUNCATE) + VACUUM | [x] | 同上 | `cli_smoke`（dry-run、按 session、按 owner、只给 --scope 拒绝） |
| 存储占用与性能指标（打包体积 / DB 体积 / RSS / recall/ingest/import/MCP 延迟） | [x] | `bench/bench_metrics.py`，数字见 docs/08-performance.md（README 摘要） | 本轮实测（x86_64 WSL，Release）；Orin 引用历史文档 |
| 未配置 LLM 时快速失败（`QwenAPI` 不再发空 key 云请求；ingest 回退 206ms→29ms） | [x] | `src/infra/llm/QwenAPI.cpp` | 基准实测 + 冒烟 |
| HTTP Bearer 鉴权 `--token` | [x] | 见迭代 2 | `mcp_http_smoke`、OpenCode |
| 来源标签（user/assistant/tool/web/vision）+ 写入信任策略 + 注入语料集闸门 | [ ] | 现有 authority 三级参与消解闸门；来源列需改表结构/迁移 | — |
| `scope=private` 落盘加密（SQLCipher/信封） | [ ] | 需引入依赖；当前 SQLite 明文（`secure_delete=ON` 仅清零删除页） | — |
| 结构化日志与指标（ingest 延迟、System-1 覆盖率、LLM 回退率、DB 体积） | [ ] | — | — |
| Q8 端到端三臂评测（edge-mem vs 朴素 RAG vs 无记忆） | [ ] | 方案见 [12-e2e-qa-plan.md](12-e2e-qa-plan.md)，未开工 | — |

## 6. 验证矩阵（2026-12-30，WSL x86_64 + bge-small-zh INT8 + mock LLM）

| 验证 | 命令 | 结果 |
|---|---|---|
| 构建 | 全新拷贝 `cmake -DEDGE_MEM_ENABLE_EDGE=ON -DEDGE_MEM_ONNXRUNTIME_ROOT=... && cmake --build` | 成功，0 warning |
| 确定性测试 | `cd build && ctest --output-on-failure` | **7/7** |
| MCP + HTTP 冒烟 | `python3 test/scripts/mcp_http_smoke.py --bin build/edge-mem` | **117/117** |
| CLI 回归冒烟 | `python3 test/scripts/cli_smoke.py --bin build/edge-mem` | **86/86** |
| 真实客户端（OpenCode 2.6.7） | `python3 test/scripts/opencode_e2e.py --opencode ... --project ... --model ...` | **7/7 轮**（改名为 memlink 时实测；改为 edge-mem 后验证连接 `mcp connected server=edge-mem tools=6`，7 轮完整重跑因免费模型配额 429 暂缓） |
| 存储/性能基准 | `python3 bench/bench_metrics.py --bin build/edge-mem` | 见 docs/08-performance.md（README 摘要） |
| 真实小模型（llama.cpp b13815） | Qwen3-0.6B / Qwen3.5-0.8B Q4_K_M | 已实跑：0.6B 可用但提取质量不稳；3.5-0.8B 需 `enable_thinking=0`，链路跑通、质量弱于 4B |
| 真实 LLM（qwen3-4b 微调） | — | 未在本轮环境验证（只有 mock）；Orin 历史实测见设计文档 |
| Orin（aarch64）实机 | — | 未回归（当前无 Orin）；合并前需在 Orin 跑 `ctest` + 两个冒烟脚本 + 座舱 demo |
| Claude Code / Codex / Cursor 实连 | — | 未安装；OpenCode 已实测 |

## 7. 第二轮优化、打包、模型与许可（2026-12-30）

| 需求 | 状态 | 入口 / 实现 | 验证 |
|---|---|---|---|
| 检索加速：embedding 常驻内存缓存 + 写穿同步 + 多进程 `data_version` 失效检测 | [x] | `MemoryStore`（`ensureEmbCache` / `cacheSyncRow` / `cacheEraseRow`） | `ctest` 7/7 + MCP 117 + CLI 86；基准：recall 1k 22–30→9.1 ms、10k 143–186→38.6 ms（p50） |
| 写入加速：消解阶段 embedding 复用（只算一次向量） | [x] | `MemoryResolver::resolve(..., outEmbedding)` → `MemoryStore::ingestText(..., precomputedEmb)` | ingest p50 29→11.1 ms |
| 打包脚本 + 压缩分发（>50% 体积减少） | [x] | `scripts/package.sh` → `.tar.xz` **22.16 MiB（−61.1%）** / `.tar.gz` ≈26.6 MiB；解压 57.0 MiB | 解压到异目录跑通 doctor/ingest/recall |
| 包内相对路径（模型/分词器相对 config 目录解析） | [x] | `ConfigManager::resolveEdgeAssetPath` | 打包验证（cwd=/tmp） |
| 模型只改配置替换：`llm_model`/`vlm_model`/`no_think`/`extract_no_think`/`enable_thinking` | [x] | `ConfigManager`、`MemoryExtractor`、`MemoryResolver`、`CockpitAssistant`、`QwenAPI` | 真实 llama-server + Qwen3-0.6B / Qwen3.5-0.8B 实测（见 docs/07-models.md）；mock 冒烟全过 |
| 小模型补齐：Qwen3-0.6B（0.48GB）与 Qwen3.5-0.8B（0.54GB）接入与实测 | [x] | 文档 + 配置；无需改代码 | 链路可跑通；质量低于 4B 微调（如实记录，不推荐替代 4B 做提取/消解） |
| 许可证：禁止商用 | [x] | `LICENSE` = PolyForm Noncommercial 1.0.0（含 Required Notice）；README 同步 | 文本核对；历史 MIT 版本不追溯；legacy 第三方保留原许可 |

## 8. 明确不做 / 暂缓（避免复杂度膨胀）

- 不引入图数据库、不接 FAISS（1e3–1e4 暴力余弦足够）
- 不重写 core 数据结构、不改消解阈值与类型打分
- 不做英文 README（本轮明确延后）
- 暂不做：Streamable HTTP 会话/SSE 推送、异步 task id、HTTP 多线程、`serve` 的 Windows 原生编译
- `edge-mem serve` 是单线程串行、单连接 10s 读超时；默认只监听 `127.0.0.1`，对外暴露请开 `--token`
