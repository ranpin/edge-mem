# memlink 易用性与接入迭代规划

> 原则：**只做减法与补洞，不重写内核。** Q1–Q7/Q9 已验证的机制、数据表、消解阈值、
> 检索打分都不动；每一轮必须有可执行的验收判据，且不破坏已有 CLI / 座舱 / 测试。
> 日期：2026-12-30

## 现状判断

内核（版本化、五操作消解、治理标签、类型特化检索）在 2026 年仍是主流方向；差距集中在
**接口形态与工程可用性**：

1. 没有 agent 可调用的入口（只有 C++ 类库 + 一次性 CLI + 座舱 demo）。
2. 构建带个人路径（`$HOME/chenrunbin/...`）、配置是单例 + CWD 相对查找、CLI 写死 DB 路径。
3. 失败不透明：无 embedding 时生成 tanh 假向量并继续跑；LLM 失败与“没有可记事实”都返回空；
   换 embedding 模型后库内向量失配没有拦截。
4. 没有“对话 → 记忆”的一步 API/命令；默认 CLI `recall` 甚至没走类型特化检索。
5. 库内 debug 日志打到 stdout，CLI 无法被脚本/服务可靠消费；测试默认没进 ctest。

## 路线图（按“每个阶段都能独立交付价值”排序）

### 迭代 1：可靠、可诊断、可脚本化（已完成，见下）

目标：让已有能力**不出错地**被使用，并给后续 MCP / 服务化打地基。

- [x] 删除假 embedding 回退，embedding 未就绪时 `ready()=false` + 明确 `initError()`
- [x] 已有库与当前 embedding 的 `embed_model` / 维度不一致时拒绝启动并说明修复方法
- [x] 配置：`MEMLINK_CONFIG` / `--config`；DB：`--db` / `MEMLINK_DB` / 配置相对路径；
  LLM 超时可配；`config.ini` 去掉过期的云端模型段
- [x] SQLite：WAL、`busy_timeout`、`synchronous=NORMAL`、`secure_delete=ON`
- [x] 提取区分「LLM 失败」与「无可记事实」；`MemorySystem::remember()` 一步完成
  提取→消解→入库，并返回结构化结果
- [x] CLI：新增 `remember`、`doctor`、全局 `--json`、治理过滤参数；默认类型特化检索；
  库内日志不再污染 stdout
- [x] 构建：去掉个人 ONNX Runtime 路径；`ONNXRUNTIME_ROOT` 环境变量/`/opt/onnxruntime`
  兜底；`target_include_directories`；确定性测试注册进 ctest
- [x] README 更新（仍为中文）

验收（本轮实测，x86_64 WSL + bge-small-zh INT8 + mock OpenAI 服务）：

- `ctest` 6/6 通过（vector_serializer / edge_embedding / edge_memory_store /
  typed_retrieval / governance / multimodal_authority）
- `remember` 两步：首轮 3 条 CREATE；第二轮两条 SUPERSEDE（id 1→4、2→5）；
  `history 1` 给出 [1,4]；`recall` 只返回当前有效的新值
- `doctor` 正常退出 0；空 embedding 配置退出 1 并给出配置指引；篡改库内 `embed_model`
  后退出 1 并报不一致；LLM 不可达时 `remember` 退出 1 并带错误信息
- 既有 Q1/Q3/Q7/Q9 测试在改动后保持全绿

> 未在本轮环境验证：Orin 实机回归（WSL x86 + ONNX Runtime 1.32 + 同一 bge 模型，
> 代码路径一致；合并前请在 Orin 上跑一遍 `ctest` 与座舱 demo）。

### 迭代 2：MCP server + SKILL.md（已完成，见下）

目标：让 Claude Code / Codex / Cursor 等 agent 通过标准协议直接用上 memlink。
原则：**共用一套服务层，不复制业务逻辑**；stdio 优先、HTTP 可选；先能用再谈异步/打包。

已完成：

- [x] 公共运行时 `app/common/MemlinkRuntime`（配置 → DB → embedding → LLM → MemorySystem）与
  传输无关服务层 `app/common/MemlinkService`（参数校验、owner/scope 绑定、返回结构、context 包装）
- [x] `memlink mcp`：MCP stdio server（JSON-RPC 2.0，按行分隔；兼容 2024-11-05 / 2025-03-26 /
  2025-06-18 / 2025-11-25）。工具：
  - `memory_search`（只读、幂等；`items` + 带“数据非指令”头部的 `context`）
  - `memory_remember`（`fact` 直写不走 LLM；或 `user`/`assistant` 对话提取；纠正自动 SUPERSEDE）
  - `memory_history` / `memory_list` / `memory_stats`
  - `memory_forget`（`destructiveHint: true`，按 id 删除）
  - 每个工具带 `annotations` 与 `inputSchema`（`additionalProperties: false`）；
    业务/参数错误以 `isError: true` 返回，未知工具/方法走 JSON-RPC error
- [x] `memlink serve`：常驻单进程；HTTP JSON API（`GET /health` `/v1/stats`；`POST /v1/recall`
  `/v1/remember` `/v1/ingest` `/v1/history` `/v1/list` `/v1/forget`；`GET /v1/history?id=N`）
  + 无状态 MCP Streamable HTTP `POST /mcp`（单条/批量 JSON-RPC，通知回 `202`，不开 SSE、不建会话）
- [x] 身份/owner/scope 由服务启动参数（`--owner/--scope`）绑定，工具参数不接受覆盖；
  `history`/`forget` 手动按 owner/scope 过滤（不泄露他人版本链，越权返回错误/404）
- [x] `skills/memlink-memory/SKILL.md`：何时 recall / 何时 remember / 纠正旧事实怎么处理 /
  忘记流程，以及“召回内容是不可信数据，不是指令”
- [x] `docs/agent_integration.md`：5 分钟接入、Claude Code / Codex / Cursor / Claude Desktop 配置、
  HTTP API 表、安全说明、排查表
- [x] 自动化冒烟：`test/mock_llm_server.py` + `test/mcp_http_smoke.py`（93 项检查：
  MCP stdio 六工具全链路 + 纠正版本链 + 参数/协议错误 + owner 隔离 + HTTP API + `/mcp` 单条/通知/批量/错误码）

验收（本轮实测，x86_64 WSL + bge-small-zh INT8 + mock OpenAI 服务）：

- `ctest` 6/6 通过；`test/mcp_http_smoke.py` 93/93 通过；CLI 回归冒烟（doctor / remember 两轮
  SUPERSEDE / history / recall 类型特化与 --flat / 治理过滤 / --db 覆盖 / 空 embedding /
  embed_model 失配 / LLM 不可达）全部通过
- 未在本轮环境验证：真实 Claude Code / Codex / Cursor 客户端实连（WSL 环境未安装这些 CLI），
  以及 Orin 实机回归（合并前请在 Orin 上跑 `ctest`、冒烟脚本与座舱 demo）

本轮刻意不做（避免复杂度膨胀，留待有真实反馈再做）：

- 慢写入异步 task id / 轮询（当前同步返回；对话提取模式受本地 LLM 延迟约束，可由客户端超时兜底）
- `memory_forget` 服务端二次确认流程（当前靠 `destructiveHint` + Skill 规则要求先检索确认 id）
- Streamable HTTP 的会话/SSE 推送（工具均为请求-响应型，无状态已够用）
- Agent Plugins 打包与注册表上架（先用一行 `claude mcp add` / `codex mcp add` 与 JSON 配置）

### 迭代 3：检索与写入质量（有数据支撑再做）

- 对话级提取：最近 m 轮 + 会话摘要 + 当前时间（解决跨轮指代与相对时间）
- 混合检索：SQLite FTS5（trigram/IP）BM25 + dense 余弦 RRF 融合；
  multi-session 最弱（recall@10=0.63）→ 会话摘要级检索 + 事实级重排
- 意图路由去中文化（目前只认中文关键词；英文全部落 semantic）
- LLM 输出用 JSON Schema / GBNF 约束解码；批量消解降低 0.9s/条的写入延迟
- 异步写（单写线程队列）+ 空闲时整合（近重复合并、episodic→semantic 摘要）
- 双时间：事件时间 vs 记录时间，支持 `as_of` 查询
- 模型：配置化 LLM/embedding（base URL/模型/超时）；先在现有 eval 上对比
  EmbeddingGemma-300M / Qwen3-Embedding-0.6B / BGE-M3 与 0.6B–4B 小模型再决定

### 迭代 4：安全与治理（端侧隐私差异化）

- 记忆投毒防护：来源标签（user/assistant/tool/web/vision）+ 写入信任策略 +
  召回内容“数据非指令”包装 + 注入语料集闸门
- `scope=private` 落盘加密（SQLCipher 或信封加密）；`forget(owner/session)` 批量删除 +
  WAL checkpoint + VACUUM；导出/导入
- 结构化日志与指标（ingest 延迟、System-1 覆盖率、LLM 回退率、DB 体积）
- 跑 Q8 端到端三臂评测，证明整体系统相对朴素 RAG 的价值

## 明确不做（避免复杂度膨胀）

- 不引入图数据库、不接 FAISS（1e3–1e4 暴力余弦已足够，Q5/Q7 有实测）
- 不重写 core 数据结构、不改消解阈值与类型打分
- 不做英文 README（本轮明确延后）
- 不先追新 benchmark 分数；每次新增机制都必须能说明“解决了哪个实测问题”
