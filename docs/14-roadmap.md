# 后续路线图（2026-12 版）

> 基于 2026-12-30 的现状（版本化/五操作/类型检索/治理/Q9 + MCP/HTTP/Skill + 性能与打包），
> 对照成熟记忆系统（Mem0、Zep/Graphiti、Letta、Cognee、LangMem 等）的公开做法，
> 给出**不重写内核、先补明显短板**的后续规划。日期：2026-12-30。

## 0. 必要性复核（2027-01-01）：只做必要项

按「没有实测痛点就不做」逐条复核本文与架构评审里的建议，**真正必须做的只有 2 处真实缺陷**（均为小改动，已完成）：

| 已做 | 说明 | 验证 |
|---|---|---|
| `MemoryStore::supersede()` 事务化 | INSERT 新版本 + 把旧版本标失效放入同一 `BEGIN IMMEDIATE … COMMIT`；此前两条语句各自提交，中途失败/中断会留下新旧两个同时有效的版本 | `ctest` 7/7、`mcp_http_smoke` 117/117、`cli_smoke` 86/86 |
| `EdgeMemService::stats()` 按服务身份统计 | MCP/HTTP 的 `memory_stats`/`/v1/stats` 只统计当前 owner/scope 名下记忆，不再返回全库计数（多 owner 同库时泄露他人条数）；CLI 的全局 `stats` 不变 | `mcp_http_smoke` 新增「mallory stats total=0」用例 |

**暂不做（不是必须；出现对应实测问题或真正要做相关功能时再启动）**：

- 架构类：单引擎 daemon + 薄传输、DI/去 `ConfigManager` 单例、`LlmClient` 接口抽象、拆 CMake 目标/公共头、检索管线抽象、结构化错误、指标/JSON 日志。
- 数据/存储类：向量与元数据分表、schema 迁移脚手架（等真的要加列时再做）、时区显示、`--version`。
- 行为类：CLI `recall` 默认作用域（现为文档化的 fail-open）、resolve→write 跨进程原子化（当前建议单写者使用；与 daemon 一起做才有意义）。
- P1 功能项（混合检索、回归金标、批量消解、跨轮上下文、来源通道）：按 [10-requirements-status.md](10-requirements-status.md) 的待办优先级，等真实使用痛点或明确需求再动。

## 1. 先看成熟系统怎么做（我们能直接借鉴的部分）

| 系统 | 核心做法 | 对我们的可借鉴点 |
|---|---|---|
| **Mem0** | 提取 + 更新两阶段：LLM 对每条候选输出 `ADD / UPDATE / DELETE / NOOP`（工具调用 / 结构化 JSON）；可选图记忆；强调比全量上下文省 token | 与我们的五操作同构（CREATE/UPDATE/REINFORCE/SUPERSEDE/NOOP）。差距在**批量消解**（我们每条候选一次 System-2 调用，约 0.9 s/条）与**结构化输出约束**；它面向云端，我们坚持本地 |
| **Zep / Graphiti** | 时序知识图谱：边/节点带双时间（事件发生时间 `valid_at` vs 入库时间 `created_at`）；检索是 **余弦 + BM25 + 图遍历** 混合 + RRF/重排；LongMemEval 上验证混合检索 + 时序的价值 | ①**混合检索**（纯 dense 对车牌号/编号/密码/人名等字面量弱）②**双时间**（我们现在只存了 `valid_from/valid_until`，没有 `as_of` 查询与事件时间/记录时间区分）；图数据库本身不建议引入 |
| **Letta（MemGPT）** | 核心记忆块（agent 自编辑）+ 归档记忆 + 工具；引入 **sleep-time / 后台整理**（空闲时重写、压缩、去重） | 后台/离线**整合（consolidation）**：近似重复合并、episodic 摘要为 semantic；我们目前只有 `evictToCapacity` 淘汰，没有整理 |
| **LangMem** | 显式区分 semantic / episodic / procedural；提供 create/update/delete/search 记忆工具；**离线评测 + prompt 优化** | 类型划分我们已有；差距在**可复现的回归评测集**与提示词优化流程 |
| **Cognee / A-MEM** | 抽取-建图-检索流水线；Zettelkasten 式笔记互链、动态索引 | 实体/主题关联（轻量标签或实体列）可作为远期项；不引入图数据库 |
| **ChatGPT / Claude 记忆** | 用户可见/可删的“已保存记忆”列表；明确告诉用户记住了什么 | 我们已有 list/forget/history；可补“按来源/会话查看与批量删除”的易用入口（已有 `remove --session`） |

**结论**：我们的写路径（提取 + 五操作 + 版本化）与主流一致；真正的差距集中在
**检索混合化、时序查询、写入批量/结构化、整理与评测、来源可信度**。不需要也不应该换成图数据库/云端方案。

## 2. 现状里几个值得先修的“明显漏洞/短板”

> 均为小改动、可作为 P0/P1；不是新记忆方案。

1. **`memory_stats` 泄露其它 owner 的计数**：`EdgeMemService::stats()` 直接返回全库 `MemoryStore::stats()`，
   MCP/HTTP 绑定 `--owner/--scope` 时仍能看到别的 owner 的条数。应改为按当前 owner/scope 统计（CLI 可保留全局）。
2. **CLI 默认检索 fail-open**：`edge-mem recall "..."` 不带 `--owner/--scope` 时不过滤，会召回所有 owner 的记忆
   （MCP/HTTP 已严格绑定）。单用户无影响，但在多 owner 库上容易误用；需要决定：CLI 默认 `user/private`（破坏兼容）
   或至少输出提示 / 增加 `--strict`。
3. **时间的时区口径**：`datetime('now')` 是 UTC，`context()` 的日期取 `valid_from` 前 10 位（UTC），
   在东八区等时区可能显示成前一天；且没有 `as_of`（按某一时刻回看）。
4. **缺少来源通道**：治理有 `authority`（observed/asserted/inferred），但没有 `source`（user / assistant / tool / web /
   vision）。Skill 能防“召回内容被当指令”，但防不住**把网页/工具输出里的注入内容当成用户事实写进记忆**（记忆投毒）。
5. **写入慢且逐条**：每条候选各调一次 System-2（约 0.9 s/条，4 条候选 ≈ 4 s）；`remember` 的提取只拿单轮，
   跨轮指代（“他/那里/那天”）与相对时间（“上周”）缺上下文。
6. **没有版本化迁移机制**：`InitDB` 只有 `CREATE TABLE IF NOT EXISTS`；下次加列（如 `source`）前应先引入
   `PRAGMA user_version` 的迁移步骤，否则旧库升级会失败。
7. **评测不可复现**：Orin 的 Q1–Q9 数字有历史记录，但仓库内没有小型、确定性、无需大模型的回归金标；
   改动检索/消解提示后无法快速判断“有没有变差”。`bench/extract_eval.py` 等依赖私有数据或真实 4B。
8. **观测性薄**：没有按请求的延迟/回退率（System-1 覆盖率、LLM 回退次数）与结构化日志，出问题只能靠 `doctor`。

## 3. 分阶段规划（按“先补短板、每步可验收”排序）

### P0：小修 + 可回归（1 天内可做完，不改机制）

| 项 | 动作 | 验收 |
|---|---|---|
| stats 隔离 | `EdgeMemService::stats()` 按 owner/scope 统计（`MemoryStore` 加带治理过滤的统计或按过滤计数） | `mcp_http_smoke` 增加“他人看不到我的计数”用例 |
| 时间口径 | 文档/注释明确 UTC；`context()` 可按配置或本地时区展示；或用 `localtime` 转换 | 单据/测试断言东八区日期正确 |
| CLI 作用域 | 决定并实现 CLI 默认行为（提示或 `--strict`）；文档写清 | `cli_smoke` 覆盖 |
| 迁移脚手架 | `InitDB` 加 `PRAGMA user_version` + 顺序迁移函数（空迁移也先立好） | 旧库打开自动升级/新库直接建 |
| `--version` | `edge-mem --version` / `edge-mem mcp` 的 serverInfo 一致（现 0.2.0） | 冒烟断言 |

### P1：检索与写入质量（有明确参照，2–3 周，带金标）

1. **混合检索（借 Zep / Mem0）**：SQLite FTS5（`unicode61` + trigram 或中文分词）BM25 与 dense 余弦做 RRF 融合，
   保留现有 `recallTyped` 的类型加权与时间衰减；先确认发行版 libsqlite3 启用 FTS5。
   预计解决：车牌号、WiFi 密码、项目编号、人名等字面量查询的召回。
   验收：自建 100 条左右“字面量查询”集，hybrid 比纯 dense recall@4 提升且不伤语义查询；`test_typed_retrieval` 不回归。
2. **小型回归金标（无需 LLM）**：新增 `bench/regression.jsonl`（提取候选 → 期望五操作/类型/最终有效值）+ `bench/run_regression.py`，
   用 mock 或录制的 LLM 输出回放，确定性地跑消解/版本链/治理/检索/导入导出；纳入 `ctest` 或一键脚本。
   **之后任何提示词、阈值、检索改动先过它**。
3. **批量消解 + 结构化输出**：`remember` 一次把全部候选 + 相关已有记忆交给 System-2（一次调用输出数组），
   并优先用 llama-server 的 JSON Schema/GBNF 约束解码；失败再回退逐条。目标：4 条候选从 ~4 s 降到 ~1 s，
   并减少解析失败回退。
4. **跨轮提取上下文**：`remember`/MCP `memory_remember` 增加可选 `context`（最近 m 轮摘要或当前时间），
   注入提取提示；不改变存储 schema。验收：含“他/那里/上周”的样本能抽出正确事实。

### P2：安全、整理与运维（3–4 周）

- **来源通道 + 写入策略（补迭代 4 最大缺口）**：用迁移新增 `source`（user/assistant/tool/web/vision）；
  MCP/HTTP 默认 `user`（对话）或按调用方声明；`tool`/`web` 来源默认 `authority=inferred` 且不得覆盖 `asserted/observed`；
   召回上下文标注来源；新增“外部内容不得被当作事实存储”的测试与注入语料。
- **整理（consolidation，借 Letta/LangMem）**：离线命令 `edge-mem consolidate`：近似重复合并（按相似度聚类，保留版本链）、
  某会话/episodic 摘要为 semantic、衰减淘汰（复用 `evictToCapacity`）；不自动后台跑，由 cron/用户触发；全程可回滚（写前先 `export`）。
- **双时间 / `as_of`（借 Zep）**：在 `valid_from/valid_until` 基础上提供 `recall --as-of "YYYY-MM-DD"` 与 MCP 参数
  （只返回该时刻有效的版本）；事件时间（`event_time`）作为可选字段，旧库默认等于 `valid_from`。
- **观测性**：`/v1/stats` 增加 System-1 覆盖率、System-2 调用/失败/回退次数、平均 embedding/检索/写入耗时、DB 体积、WAL 大小；
  `serve` 可选 JSON 行日志（按请求，不含记忆原文）。
- **MCP 体验**：同步 `memory_remember` 对话模式耗时长——在 Skill/README 写清超时预算，评估 MCP 的 task/异步扩展
  （2026 规范）或提供“先返回 id、后台写入”的可选模式；不建议默认异步。

### P3：交付与生态（与 P1/P2 并行，按需）

- **CI 与发布**：GitHub Actions：Linux x86_64 构建 + `ctest` + 三个冒烟脚本 + `scripts/package.sh` 产出 `tar.xz` 并挂 Release；
  aarch64 用交叉/容器或 Orin runner 出包；给 `edge-mem` 加 `--version` 与 `CHANGELOG`。
- **部署形态**：`systemd` unit 示例 + `Dockerfile`（`serve`/`mcp` 两种），健康检查 `/health`。
- **客户端实测**：等 OpenCode 免费额度恢复后补跑改名后的 7 轮 e2e；再装 Claude Code / Codex / Cursor 至少各测一次
  `mcp add` + 基础检索/写入；根据实测补 `protocol` / 超时 / 工具描述细节。
- **MCP 2026-07-28**：OpenCode V2 已默认探测 `server/discover`；当前靠 `protocol: "legacy"` 兼容。跟踪新版规范，
  评估支持 `server/discover`/无状态 Streamable HTTP 的正式版（当前实现已无状态，改造成本应可控）。
- **打包再压缩（可选）**：自编 ONNX Runtime 最小构建（只留所需算子）+ Release strip，预计最小运行集 57 → 35 MiB 以内；
  或提供 384 维 embedding 选项（需换库）。

## 4. 明确不做（近期）

- 不换图数据库 / 不引入 FAISS / HNSW：1e3–1e4 条精确检索 + 内存缓存已够（10k 条 39 ms）。
- 不重写五操作/版本化/治理内核、不改消解阈值（`kThetaNew/kThetaDup` 有 Q2 实测依据）。
- 不做多端同步/CRDT、账号体系、云端托管。
- 不做 RL/自动 prompt 优化，不在没有金标的情况下调参。
- 不在本轮做 `private` 落盘加密（SQLCipher 引入新依赖，需单独评估打包与性能）。

## 5. 建议的下一步顺序（立即可做）

1. P0 四项（stats 隔离、时间口径、迁移脚手架、`--version`）——半天，风险低。
2. `bench/regression.jsonl` + `run_regression.py`——先有尺子再做优化。
3. 混合检索（FTS5 + RRF）——用金标验证字面量查询收益。
4. 批量消解 + 结构化输出 + 跨轮上下文——写入延迟与质量一起改善。
5. 来源通道（结合迁移脚手架）——补上记忆投毒这个真实安全缺口。
