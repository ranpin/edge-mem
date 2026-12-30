# edge-mem

> 给端侧 Agent 做的记忆系统：在 Jetson Orin 上全程离线地记住用户的事实、经历和技能——从对话里提取、自动处理新旧记忆的矛盾（旧值失效但可回溯）、按问题类型检索、按归属和可见范围隔离，不依赖云端。C++ 实现，embedding 和 LLM 都在本地跑；也可以作为 Claude Code / Codex / Cursor / OpenCode 的本地长期记忆（MCP）。

> 🎬 **在线 Demo**（均为 Orin 真实转录回放，非模拟、非指标陈列；两段演示已合并到同一页、顶部标签切换）：
> - 🧠 **记忆系统生命周期**：<https://ranpin.github.io/edge-mem/> —— 提取 → 消解 → 检索 → 矛盾更新 → 版本回溯 → 删除
> - 🚗 **座舱助手**（记忆系统驱动的车载应用）：<https://ranpin.github.io/edge-mem/#cockpit> —— SUPERSEDE 版本化 + 类型特化检索 + **多驾驶员治理拦截** + **摄像头多模态观察（Q9）**

## 核心结果

数字均由仓库内程序在 **Orin 实跑**生成、可复现，与 LLM 生成解耦。口径：embedding 用 bge-small-zh-v1.5 ONNX INT8（LongMemEval 换 bge-small-en-v1.5 INT8，只改配置）；消解/提取用本地 qwen3-4b-q4_k_m（微调 checkpoint，非 stock instruct）；Q9 caption 用 Qwen3-VL-4B Q4_K_M。

| 闸门 | 内容 | 实测判据（Orin） |
|---|---|---|
| **Q1** | 版本化 CRUD（独立 `memory` 表 + 非破坏性版本化） | 41/41 单元测试 |
| **Q2** | 五操作消解（三层判定 + System-2 本地 4B） | 五分类 70%、可记四类 84%、目标定位 14/14 |
| **Q3** | 类型特化检索（意图路由 + 同类型加权 + 时间衰减） | 条件性提升：v2 基准 hit@1 **+31.2pp**（episodic 3/8→8/8） |
| **Q4** | 受约束提取（本地 4B，JSON 数组输出） | 编造率 **3.7%**（上界）、答案查全 56.7%、JSON 解析 98.4% |
| **Q5** | LongMemEval 接入 + 跨语言 config-only 切换 | s 变体 recall@10=0.78 / MRR=0.62；中英切换 5/5（dim 512↔384） |
| **Q6** | `edge-mem` CLI 八命令 + 生命周期 demo | 八命令 Orin 全跑通；线上 Playwright 23/23 |
| **Q7** | 治理标签过滤 + 强度衰减淘汰 | test_memory_governance 27/27（owner/scope/authority 过滤 + episodic 先淘汰 / procedural 最后） |
| **Q9** | 多模态记忆（帧→VLM caption→observed 记忆）+ authority 感知消解 | M2 authority 裁决 **18/18**（冲突场景集）；M3 既有闸门不回归；M4b 关键字段 **8/9**（14 帧 Commons 真实图）+ 钉分辨率 + 二次确认降级 |

基础设施对拍（Orin 实测）：自写 C++ WordPiece 分词器与 HuggingFace 逐 token **25/25** 一致；ONNX INT8 embedding 与 Python onnxruntime 余弦 **1.00000000**（见[测试说明](docs/09-testing.md)）。

**工程指标**（2026-12-30，x86_64 WSL2 Release + bge-small-zh INT8、4 线程、无 LLM；完整口径与复现见 [docs/08-performance.md](docs/08-performance.md)）：

| 指标 | 实测 |
|---|---|
| 分发包 `.tar.xz`（`scripts/package.sh`） | **22.2 MiB**（解压 57.0 MiB，**−61.1%**） |
| HTTP `POST /v1/recall` top-4 p50（1,000 / 10,000 条） | **9.1 ms / 38.6 ms**（优化前 22–30 / 143–186 ms） |
| HTTP `POST /v1/ingest` 直写 p50 | **11.1 ms**（优化前 29 ms） |
| 常驻 `serve`/`mcp` RSS | 73–76 MiB（10k 条含检索缓存 101 MiB） |
| SQLite 占用 | 空库 24 KiB；**约 4.1 KiB/条**（10,000 条 = 39.6 MiB） |

一句话结论：记忆全生命周期在 Orin 离线跑通、每个机制有实测闸门；本地小模型的语义判断有已知误差，机制细节与边界见 [v2 设计文档 §15](docs/03-memory-design.md) 与 [Q9 方案 §5](docs/04-multimodal-q9.md)。

## 文档导航

**设计与原理**（先读）

| 文档 | 内容 |
|---|---|
| [01-architecture.md](docs/01-architecture.md) | 四层架构（app → api → core → infra）、各层职责、legacy 代码处置 |
| [02-database.md](docs/02-database.md) | `memory` 表 schema：治理 / 版本化 / 溯源字段、暴力余弦 + 内存缓存的取舍 |
| [03-memory-design.md](docs/03-memory-design.md) | **权威设计**：Q1–Q7 + Q9 闸门、五操作消解 / 版本化 / 类型检索 / 治理机制、实测结果与边界 |
| [04-multimodal-q9.md](docs/04-multimodal-q9.md) | Q9 多模态：caption-then-embed、authority 感知消解、M1–M4 实测与遗留收尾项 |
| [05-orin-edge.md](docs/05-orin-edge.md) | P0–P5 端侧化演进、设备依赖事实、Python 原型实测（F1–F3） |

**使用、接入与指标**

| 文档 | 内容 |
|---|---|
| [06-agent-integration.md](docs/06-agent-integration.md) | **Agent 接入指南**：MCP（stdio / Streamable HTTP）、HTTP JSON API、Skill 安装、安全与排查 |
| [07-models.md](docs/07-models.md) | **模型替换与选型**：只改配置换 embedding / LLM / VLM，Qwen3-0.6B / Qwen3.5-0.8B 实测与边界 |
| [08-performance.md](docs/08-performance.md) | **存储占用 / 性能 / 打包**：打包体积、DB 占用、延迟与 RSS 实测、第二轮优化说明、复现方式 |

**测试、状态与规划**

| 文档 | 内容 |
|---|---|
| [09-testing.md](docs/09-testing.md) | 测试矩阵（闸门 / 冒烟 / 基准）与运行方式 |
| [10-requirements-status.md](docs/10-requirements-status.md) | **已实现需求总览**：逐项状态、入口与验证方式、未做清单 |
| [11-iteration-log.md](docs/11-iteration-log.md) | 迭代规划与完成记录（迭代 1–4 进展、更名与指标记录） |
| [12-e2e-qa-plan.md](docs/12-e2e-qa-plan.md) | Q8 端到端三臂评测方案（edge-mem vs 朴素 RAG vs 无记忆；已预注册、未开工） |
| [13-cockpit-demo-transcript.md](docs/13-cockpit-demo-transcript.md) | 座舱助手 demo 的 Orin 真实转录全文（线上演示页的数据来源） |
| [14-roadmap.md](docs/14-roadmap.md) | **后续路线图**：对照 Mem0 / Zep / Letta 等的行为，现状短板（stats 隔离、混合检索、来源通道等）与 P0–P3 规划 |

## 目录结构

```tree
edge-mem/
├── src/
│   ├── app/              应用层：cli/（edge-mem 多命令）· common/（常驻服务运行时+服务层）·
│   │                     mcp/（MCP stdio + 协议核心）· server/（HTTP API + Streamable HTTP）· cockpit/（座舱助手）
│   ├── memory/
│   │   ├── api/          MemorySystem 门面（应用唯一入口）
│   │   └── core/         记忆核：MemoryStore（存储/检索）· MemoryResolver（消解）· MemoryExtractor（提取）
│   ├── infra/            基础设施：embedding/（ONNX INT8）· llm/（OpenAI 兼容客户端）· storage/（SQLite）
│   └── legacy/           旧 MIRIX 桌面代码（已移出构建，仅参考；第三方署名见 NOTICE）
├── skills/               edge-mem-memory/SKILL.md：教 agent 何时检索/记住/纠正/忘记（含安全规则）
├── scripts/              package.sh：一键打最小运行包（Release+strip+模型+ORT 库 → tar.xz，22.2 MiB）+ README
├── bench/                评测脚本 + bench_metrics.py（存储/性能基准）+ 语料/场景集/结果归档（见 bench/README.md）
├── test/                 测试总览见 test/README.md
│   ├── cpp/              12 个 C++ 测试（Q1–Q9 闸门 + 基础设施对拍 + 意图路由；CMake 构建）
│   ├── scripts/          Python 脚本：mock_llm_server / mcp_http_smoke / cli_smoke / opencode_e2e
│   └── legacy/           10 个旧 v1 测试（已移出构建，仅留档参考）
├── docs/                 文档 14 篇，按 01–14 编号（见上表）+ demo 页 index.html（cockpit.html 为旧链接跳转兜底）
│   └── frames/           demo 来源帧 + ATTRIBUTION.md（Commons 署名）
├── database/             SQLite 库文件目录（*.db 已 gitignore）
├── config.ini            配置：DB 路径 / [api] LLM 地址与模型名 / [edge] 模型与分词器路径
├── CMakeLists.txt        构建（-DEDGE_MEM_ENABLE_EDGE=ON 开端侧）
└── LICENSE               PolyForm Noncommercial 1.0.0（禁止商业使用；商业授权另行联系）
```

## 进展与计划

**已完成**

- **内核与闸门（Orin 实测）**：P0–P5 端侧化（WordPiece 25/25、ONNX INT8 余弦 1.00000000）；Q1–Q7、Q9 闸门全部通过（含座舱助手 + 在线 demo、Playwright 23/23）；旧桌面端移入 `src/legacy/` 并移出构建。
- **工程化与接入（迭代 1–2 + 运维）**：embedding fail-fast / 失配拦截、`--config`/`--db`/`--json`、`remember`/`doctor`、WAL；MCP stdio + Streamable HTTP、HTTP JSON API + `--token`、Skill、`export`/`import`、批量 `remove`。
- **性能与打包**：embedding 内存缓存 + 消解向量复用（recall 1k/10k p50 9.1/38.6 ms、直写 11.1 ms）；`scripts/package.sh` 产出 22.2 MiB `.tar.xz`（−61%）。
- **模型与许可**：embedding / LLM / VLM 只改配置替换（Qwen3-0.6B、Qwen3.5-0.8B 已实测）；更名 `edge-mem` + GitHub/Pages 同步；许可证改为 PolyForm Noncommercial 1.0.0（禁止商用）。

**待办**

- [ ] Q8 端到端三臂评测（[12-e2e-qa-plan.md](docs/12-e2e-qa-plan.md)，方案已预注册、未开工）
- [ ] 迭代 3 其余：对话级提取、混合检索、双时间、约束解码、异步写、模型对比（等评测数据/真机）
- [ ] 迭代 4 其余：来源标签 + 写入信任策略、`private` 落盘加密、结构化日志指标（[10-requirements-status.md](docs/10-requirements-status.md)）
- [ ] Q9 收尾：拦下方向的真实应用 demo；caption「稳定误读」/ 运动模糊 / 逆光 / 小字号难例未测
- [ ] 实机验证：Orin 回归（当前无设备）；Claude Code / Codex / Cursor 实连（OpenCode 已实测 7 轮）
- [ ] 后续路线图（P0 小修 / P1 混合检索+回归金标+批量消解 / P2 来源通道+整理+`as_of` / P3 CI 发布）：见 [14-roadmap.md](docs/14-roadmap.md)

## 快速开始

```bash
sudo apt install -y libsqlite3-dev libcurl4-openssl-dev libjsoncpp-dev pkg-config
# ONNX Runtime：下载官方 linux release 包并解压到任意目录；不传 -DEDGE_MEM_ONNXRUNTIME_ROOT 时
# 依次使用环境变量 ONNXRUNTIME_ROOT、/opt/onnxruntime、$HOME/onnxruntime
mkdir build && cd build
cmake .. -DEDGE_MEM_ENABLE_EDGE=ON -DEDGE_MEM_ONNXRUNTIME_ROOT=/opt/onnxruntime
make -j8 edge-mem
# 编辑 ../config.ini：[edge] 填 embedding 模型/分词器路径；[api] local_url 填本地 llama-server（不填也能用直写+检索）
./edge-mem doctor                                  # 自检：配置 / embedding / DB / LLM 连通性
./edge-mem remember --user "我住在杭州，开一辆深蓝色的车" --assistant "好的"
./edge-mem recall "用户住在哪里" --top 3
```

- **配置与数据库定位**：配置 `--config PATH` > 环境变量 `EDGE_MEM_CONFIG` > 当前/上级目录 `config.ini`；数据库 `--db PATH` > `EDGE_MEM_DB` > `config.ini` 的 `[database] db_path`（相对配置文件目录）。
- **可靠失败**：embedding 未配置/模型不匹配时直接报错并给出修复指引（不再生成假向量）；LLM 不可达时 `remember` 明确报错，`ingest`/`recall` 仍可用。
- **脚本友好**：全局 `--json` 输出纯 JSON（中文直出）；库内日志走 stderr。
- 测试：`cd build && ctest --output-on-failure`（7 个确定性测试，不依赖 LLM）；完整矩阵与冒烟脚本见 [docs/09-testing.md](docs/09-testing.md)。

## CLI：`edge-mem`

```bash
edge-mem remember --user "..." [--assistant "..."] [--owner U] [--scope S] [--authority A] [--session ID]  # 对话 → 提取 → 消解 → 入库（一步）
edge-mem extract  --user "..." [--assistant "..."]   # ① 只提取候选事实（区分 LLM 失败与“无可记事实”）
edge-mem ingest   "..." --type semantic              # ②③ 跳过提取，直接消解 + 存储
edge-mem recall   "..." --top 4 [--type T] [--history] [--flat] [--owner U] [--scope S] [--authority A]  # ④ 默认类型特化检索；--flat 纯余弦
edge-mem update   <id> "..."                         # 显式更新
edge-mem remove   <id>                               # 记录级删除（单条）
edge-mem remove   --owner U [--scope S] [--session ID] [--dry-run]  # 批量删除匹配记忆（全部版本）+ WAL checkpoint + VACUUM
edge-mem list     [--type T] [--invalid] [--limit N] [--owner U] [--scope S]
edge-mem history  <id>                               # 版本链
edge-mem stats                                       # 统计
edge-mem export   [FILE|-] [--owner U] [--scope S] [--valid-only]   # 导出 JSONL（表头 + 记忆行，含失效版本/版本链）
edge-mem import   FILE|- [--owner U] [--scope S] [--dry-run]        # 导入 JSONL（空库原样恢复；非空库重排 id + 重映射版本链）
edge-mem doctor                                      # 自检
edge-mem mcp      [--owner U] [--scope S]            # MCP stdio server（agent 接入）
edge-mem serve    [--host 127.0.0.1] [--port 8787] [--owner U] [--scope S] [--token T]  # HTTP JSON API + MCP Streamable HTTP
```

全局选项（可放在命令任意位置）：`--config PATH`、`--db PATH`、`--json`。治理参数：`recall`/`list` 用 `--owner/--scope/--authority` 过滤；`remember`/`ingest` 用它们标记写入记忆的归属与可信度。

```bash
# 备份 / 迁移
edge-mem export backup.jsonl --config config.ini                       # 全量导出（含失效版本与版本链）
edge-mem import backup.jsonl --config config.ini --db new/edge-mem.db  # 空库原样恢复（id/版本链不变，按当前 embedding 重新向量化）
edge-mem import backup.jsonl --config config.ini --owner bob --scope shared  # 迁移到另一个 owner/scope
edge-mem remove --session old-session-123 --config config.ini         # 批量忘掉某会话的记忆（--dry-run 先看条数）
```

## 存储占用与性能（摘要）

口径：x86_64 WSL2 Release、bge-small-zh INT8 512 维、4 线程、无 LLM。完整表格、优化说明、打包细节与复现见 **[docs/08-performance.md](docs/08-performance.md)**。

| 项 | 实测 |
|---|---|
| 分发包 / 解压后 | `.tar.xz` **22.2 MiB（−61.1%）** / 57.0 MiB（`scripts/package.sh` 一键产出） |
| 二进制体积 | `edge-mem` 0.60 MiB（strip 后，CLI+mcp+serve 同一二进制）；`libedge_mem_lib.a` 0.94 MiB |
| 数据库 | 空库 24 KiB；约 **4.1 KiB/条**（1,000 条 3.98 MiB / 10,000 条 39.6 MiB） |
| HTTP `POST /v1/recall` top-4 p50 | 空库 5.5 ms；1,000 条 **9.1 ms**；10,000 条 **38.6 ms** |
| HTTP `POST /v1/ingest` 直写 p50 | **11.1 ms**（无可用 LLM 时模糊带快速回退 CREATE） |
| `import` 吞吐 | 约 11 ms/条（10,000 条 112 s，瓶颈是 embedding 计算） |
| 常驻 RSS（`serve`/`mcp`） | 73–76 MiB；10,000 条首次检索后 101 MiB（检索缓存约 +2 KiB/条） |
| CLI 冷启动（`stats`） | 320 ms（中位），峰值 RSS 74 MiB |

> 打包：`scripts/package.sh --ort <ORT> --model <onnx> --tokenizer <json>` → `dist/edge-mem-linux-<arch>/` + `.tar.xz`；包内含启动包装脚本与相对路径 `config.ini`，解压即可用。

## 模型替换与选型（摘要）

三类模型只改 `config.ini`，不用重编译。完整配置项、换模型步骤与小模型实测见 **[docs/07-models.md](docs/07-models.md)**。

| 角色 | 关键配置 | 默认 / 已验证 | 可替换为 |
|---|---|---|---|
| Embedding | `[edge] embedding_model_path` `tokenizer_path` `embedding_threads` | bge-small-zh-v1.5 ONNX INT8（512 维） | 任意 BERT/WordPiece ONNX + `tokenizer.json`（如 bge-small-en 384 维；换模型后需重建库） |
| LLM（提取 + System-2 消解 + 座舱） | `[api] local_url` `llm_model` `no_think` `extract_no_think` `enable_thinking` `timeout_sec` | qwen3-4b-q4_k_m（微调） | 任意 OpenAI 兼容服务；实测 **Qwen3-0.6B**（0.48 GB）与 **Qwen3.5-0.8B**（0.54 GB）可只改配置接入：链路能跑通，但提取/消解质量明显弱于 4B 微调（详见 07-models.md） |
| VLM（Q9 座舱） | `[api] vlm_url` `vlm_model` | Qwen3-VL-4B-Instruct Q4_K_M | 任意 OpenAI 兼容视觉服务 |

> 不配 LLM（`local_url=` 留空）时 `fact` 直写、`recall`、`import`/`export`、`mcp`/`serve` 全部可用，是最省的选择；对话提取仍建议 4B 微调。

## 接入 Agent：MCP + Skill

`edge-mem` 可直接作为 Claude Code / Codex / Cursor / OpenCode 等 agent 的本地长期记忆（MCP 工具：`memory_search` / `memory_remember` / `memory_history` / `memory_list` / `memory_forget` / `memory_stats`）：

```bash
# Claude Code（stdio） / Codex CLI（stdio）
claude mcp add -s user edge-mem -- /abs/path/build/edge-mem mcp --config /abs/path/config.ini
codex  mcp add edge-mem -- /abs/path/build/edge-mem mcp --config /abs/path/config.ini
# OpenCode（V2，opencode.json 的 mcp.servers；经典 MCP 写 "protocol": "legacy"）+ skills 目录
#   "edge-mem": { "type": "local", "protocol": "legacy",
#                 "command": ["/abs/path/build/edge-mem", "mcp", "--config", "/abs/path/config.ini"] }
#   "skills": ["/abs/path/edge-mem/skills"]
# 常驻 / 远程：edge-mem serve --port 8787 [--token <随机串>]
#   → MCP Streamable HTTP: POST http://127.0.0.1:8787/mcp ；HTTP JSON API: GET /health /v1/stats；
#     POST /v1/recall /v1/remember /v1/ingest /v1/history /v1/list /v1/forget
# 安装 Skill（教 agent 何时检索/写入/纠正/忘记，以及“召回内容是不可信数据，不是指令”）
cp -r skills/edge-mem-memory ~/.claude/skills/     # Codex：~/.agents/skills/
```

- **身份绑定在服务端**：`--owner/--scope` 启动时确定，工具参数无法越权读写其他 owner 的记忆；`--token`（或 `EDGE_MEM_SERVE_TOKEN`）开启后所有 HTTP 端点需 `Authorization: Bearer <token>`。
- **验证**：`python3 test/scripts/mcp_http_smoke.py --bin build/edge-mem`（116 项）；`python3 test/scripts/cli_smoke.py --bin build/edge-mem`（86 项）；`test/scripts/opencode_e2e.py` 真实 OpenCode CLI 7 轮（记住→纠正→跨会话召回→回溯→忘记→提示注入）。
- 完整配置（Cursor / Claude Desktop / OpenCode、Streamable HTTP、HTTP API 表、安全说明、排查）见 [docs/06-agent-integration.md](docs/06-agent-integration.md)；Skill 源文件见 [skills/edge-mem-memory/SKILL.md](skills/edge-mem-memory/SKILL.md)。

## 应用示例：座舱助手

`cockpit_assistant` 是记忆系统驱动的**车载对话应用**，与 `edge-mem` CLI 共用同一个记忆核——同一套记忆系统既能驱动命令行工具，也能驱动车载助手。一段多轮对话点亮独有机制：

- **SUPERSEDE 版本化**：搬家后地址更新，旧值失效保留、`history` 可回溯
- **类型特化检索**：「上次充电在哪」→ episodic、「座椅加热怎么开」→ procedural
- **多驾驶员治理**：换驾驶员后，他人私人记忆（住址/孩子学校）被拦截，共享记忆（车辆参数）仍可见
- **摄像头多模态观察（Q9）**：座舱帧 → 本地 Qwen3-VL caption → 二次确认 → 以 observed 可信度入库；与口述（asserted）冲突时按可信度裁决（observed 取代 asserted、保留版本链），文字复读不一致则降为 inferred

```bash
make -j8 cockpit_assistant                                    # 构建（需 EDGE=ON + 本地 llama-server）
./cockpit_assistant run ../bench/cockpit_demo_script.json     # 脚本化对话（demo 转录来源）
./cockpit_assistant chat --owner 张三                          # 交互式
```

> 消解/提取有已知误差、治理是访问控制不是加密、caption 误读风险等完整边界，见[设计文档 §15](docs/03-memory-design.md)、[Q9 方案 §5](docs/04-multimodal-q9.md) 与 [docs/07-models.md](docs/07-models.md)。

## 许可与致谢

- **代码采用 [PolyForm Noncommercial License 1.0.0](LICENSE)**（source-available，**禁止商业使用**）：个人学习/研究/实验/ hobby 项目，以及慈善、教育、公共研究、公共安全/健康、环保、政府机构等非营利使用均被允许；**任何商业用途（含公司内部业务使用、商业产品/服务集成）需另行获得书面商业授权**（联系仓库作者）。完整条款见 [`LICENSE`](LICENSE)（含 `Required Notice` 行，再分发须随附）。
- 说明：更早的历史提交曾以 MIT 发布（已发布版本的授权不可撤回，但不适用于之后的版本）；`src/legacy/` 内来自上游/第三方的代码保留其原始许可，署名见 `src/legacy/NOTICE`；模型文件本身适用其各自的上游许可（见下）。
- 模型来源（均为本地推理，零 API 成本）：embedding 用 bge-small-zh-v1.5 ONNX INT8（英文评测用 bge-small-en-v1.5）；消解/提取用 qwen3-4b-q4_k_m（「Checkpoint 500 Merged」微调 checkpoint，非 stock instruct，llama-server）；Q9 caption 用 Qwen3-VL-4B-Instruct Q4_K_M。模型文件不随本仓库分发，替换方式见 [docs/07-models.md](docs/07-models.md)。
- 上游参考 [MIRIX](https://github.com/Mirix-AI/MIRIX)（多类型记忆分类）；旧桌面端第三方代码署名见 `src/legacy/NOTICE`。
- 评测基准 [LongMemEval](https://github.com/xiaowu0162/LongMemEval)（MIT）；demo 与 M4 评测帧来自 Wikimedia Commons（署名见 [docs/frames/ATTRIBUTION.md](docs/frames/ATTRIBUTION.md) 与 `bench/eval/m4_frames.json`）。
