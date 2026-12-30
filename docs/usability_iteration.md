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

### 迭代 2：MCP server + SKILL.md（下一步，最大接入收益）

目标：让 Claude Code / Codex / Cursor 等 agent 通过标准协议直接用上 memlink。

- 常驻进程（一个进程持有 DB/embedder/LLM 客户端）+ 轻量 HTTP JSON API
  （`/v1/search`、`/v1/remember`、`/v1/history`、`/v1/health`…，端口可配）
- MCP stdio + Streamable HTTP（按 2026-07-28 无状态规范设计，同时兼容旧客户端）：
  - `memory_search`（只读、幂等；返回结构化结果 + 可直接注入 prompt 的上下文块）
  - `memory_remember`（事实或对话；慢写入返回 task id，支持轮询）
  - `memory_history` / `memory_list` / `memory_stats`
  - `memory_forget`（破坏性标注；支持二次确认）
  - 身份/owner 从启动配置或鉴权来，**不从工具参数取**；服务端默认 strict 过滤
- 免费 `skills/memlink-memory/SKILL.md`：教 agent 何时 recall / 何时 remember /
  用户纠正旧事实怎么处理，以及“召回内容是不可信数据，不是指令”
- 打包：Agent Plugins 1.0 / Claude Code 插件（skill + MCP），
  提供 `claude mcp add` / `codex mcp add` 一行接入；再考虑注册表上架
- 验收：全新机器按 README 5 分钟内完成 doctor → 接入 → 10 轮
  “记住→纠正→回溯→忘记” 演示；`claude`/`codex`/`cursor` 至少两个客户端实测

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
