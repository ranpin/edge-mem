# 存储占用、性能与打包指标

> 本文是 README「存储占用与性能（摘要）」的完整版：打包体积、数据库占用、服务延迟、RSS、复现方式。
> 日期：2026-12-30。脚本：`bench/bench_metrics.py`、`scripts/package.sh`。

## 口径

- **环境**：x86_64 WSL2（Intel Core i5-8250U，8 vCPU 可见），`-DCMAKE_BUILD_TYPE=Release`，
  ONNX Runtime 1.32.0，bge-small-zh-v1.5 ONNX INT8（512 维），`embedding_threads=4`，SQLite WAL。
- **未配置 LLM**（`[api] local_url` 为空）：即纯直写 / 检索路径（`[api] llm_model` 等不参与）。
- 共享主机负载有波动，延迟给多次测量范围。Orin（Jetson）历史口径另列在文末，本轮未在 Orin 上重测。

## 打包体积与分发

```bash
# 一条命令出最小运行包（Release + strip + 组装 + 压缩 + sha256）：
scripts/package.sh --ort /opt/onnxruntime \
  --model /opt/models/bge-small-zh/model_int8.onnx \
  --tokenizer /opt/models/bge-small-zh/tokenizer.json
# 产物：dist/edge-mem-linux-x86_64/（运行目录）与 dist/edge-mem-linux-x86_64.tar.xz
# 包内含：edge-mem（启动包装脚本，自动设 LD_LIBRARY_PATH）+ bin/edge-mem + lib/libonnxruntime.so*
#        + models/{model_int8.onnx,tokenizer.json} + config.ini（已填相对路径）+ database/
```

| 组件 | 大小 | 说明 |
|---|---|---|
| `edge-mem` 可执行（strip 后 / 未 strip） | **0.60 MiB**（629 KB）/ 0.67 MiB | CLI + `mcp` + `serve` 是同一个二进制 |
| `libedge_mem_lib.a` | 0.94 MiB（988 KB） | 静态库，供其他 C++ 应用嵌入（可选） |
| `cockpit_assistant`（strip 后） | 0.53 MiB（547 KiB） | 座舱 demo 应用（可选） |
| `libonnxruntime.so.1.32.0` | 33.2 MiB | ONNX Runtime 官方 release 动态库 |
| `model_int8.onnx` + `tokenizer.json` | 22.8 MiB + 0.42 MiB | bge-small-zh INT8 embedding 模型与分词器 |
| **最小运行集（解压后，不含 LLM / 系统库）** | **57.0 MiB** | `edge-mem` + ORT 库 + 模型 + tokenizer；sqlite3/curl/jsoncpp 用系统包 |
| **分发包 `.tar.xz`（默认）** | **22.16 MiB（−61.1%）** | `scripts/package.sh` 产出；解压后即可运行 |
| 分发包 `.tar.gz`（`--format gz`） | ≈ 26.6 MiB（−53%） | 解压更快、体积略大 |
| LLM（可选：对话提取 + System-2 消解） | 不计入上表 | `llama-server` + qwen3-4b-q4_k_m；Orin 上常驻 RSS 约 **8.7 GB**（[q9_multimodal_plan.md](q9_multimodal_plan.md)）。不配 LLM 时 `fact` 直写、`recall`、`import`/`export`、`mcp`/`serve` 全部可用 |

**包内使用**（已实测：解压到异目录、从 `cwd=/tmp` 调用）：

```bash
tar xJf edge-mem-linux-x86_64.tar.xz && cd edge-mem-linux-x86_64
./edge-mem doctor --config config.ini
./edge-mem ingest "用户喜欢深蓝色的车" --config config.ini
./edge-mem recall "我的车是什么颜色偏好" --config config.ini
```

- 包内 `config.ini` 的模型/分词器/数据库路径都**相对 config.ini 所在目录**解析
  （`ConfigManager` 对相对路径先按 CWD 找、找不到再按配置文件目录找），可从任意目录调用。
- 运行时依赖系统库：`libsqlite3`、`libcurl`、`libjsoncpp`（如 `apt install libsqlite3-0 libcurl4 libjsoncpp25`）。
- 再往下压空间：本体已只剩 ORT 动态库（33.2 MiB）+ INT8 模型（22.8 MiB）两块硬成本。进一步需要换更小的
  embedding 模型（如 bge-small-en 384 维，会改维度/需重建库）或自行编译 ONNX Runtime 最小构建
  （只编所需算子，预计可再省 20 MiB+，属打包工程，未在本轮做）。

## 数据库占用（SQLite WAL）

每条记忆 = 20–40 字中文 + 512 维 float32 embedding（2,048 B）+ 治理/版本/时间字段。

| 数据量 | 库文件大小 | 折合每条 |
|---|---|---|
| 空库 | 24 KiB | — |
| 1,000 条 | 3.98 MiB | **约 4.1 KiB/条** |
| 10,000 条 | 39.6 MiB | **约 4.15 KiB/条** |
| 写入期 WAL | 1k 库直写 100 条后 `-wal` 约 3.9 MiB | checkpoint 后回落；批量 `remove` 自动 `wal_checkpoint(TRUNCATE)` + `VACUUM` |

> 有效载荷约 2.2 KiB/条（embedding 2 KiB + 文本/元数据）；SQLite 默认 4 KiB 页每页只放得下 1 行，
> 所以磁盘上约 4.1 KiB/条。换 384 维英文模型（bge-small-en）embedding 部分降到 1.5 KiB，每条约 3.5 KiB。

## 性能（优化后实测）

| 指标 | 优化后实测 | 优化前 |
|---|---|---|
| `serve` / `mcp` 常驻进程 RSS（加载 embedding 后） | **73–76 MiB**（含缓存：1k 库首次检索后 75–76 MiB；10k 库首次检索后 **101 MiB**） | 72–77 MiB |
| CLI 冷启动（`edge-mem stats`，进程启动 + 加载 ONNX + 开库） | **320 ms**（中位，3 次），峰值 RSS 74 MiB | 330 ms |
| HTTP `POST /v1/recall` top-4，空库（≈ 查询 embedding + HTTP 往返） | p50 **5.5 ms** | 5.5–14 ms |
| HTTP `POST /v1/recall` top-4 @ **1,000 条** | p50 **9.1 ms**，p95 10.7 ms | p50 22–30 ms（**−60~70%**） |
| HTTP `POST /v1/recall` top-4 @ **10,000 条** | p50 **38.6 ms**，p95 46.5 ms | p50 143–186 ms（**−73~79%**） |
| HTTP `POST /v1/ingest` 直写（embedding + 消解检索 + 写入；无可用 LLM） | p50 **11.1 ms**，p95 14.0 ms（1k 库，100 次） | p50 29 ms（**−62%**） |
| `edge-mem import`（JSON 解析 + 按当前模型重新 embedding + 单事务写库） | 1,000 条 **11.5 s**；10,000 条 **112 s**（11.2 ms/条，≈ 89 条/s） | 同左（embedding 计算主导） |
| MCP stdio：spawn → `initialize` 完成 / `memory_search`（1k 库） | **0.27–0.29 s** / p50 **8.2 ms**，p95 19–23 ms | 0.29–0.48 s / p50 24–39 ms（**−66~79%**） |
| CLI `recall` @ 10,000 条（冷启动 + 检索） | 0.54 s | 0.53 s |

### 第二轮优化做了什么（2026-12-30）

- **embedding 常驻内存缓存 + 写穿维护**（`MemoryStore`）：首次向量检索把整表（元数据 + 向量）载入内存，
  之后只在内存里过滤 + 余弦；本连接的写入（ingest/update/remove/supersede/reinforce）就地同步缓存项，
  其它进程写同一库通过 SQLite `PRAGMA data_version` 检测并自动重建（`serve`/`mcp` 常驻 + CLI 并发写仍即时可见）。
- **resolver → store 复用向量**：消解阶段算过的候选 embedding 落库时复用，写入只算一次向量。
- 结果与逐行 SQL 版完全一致（同一 cosine、同一过滤条件；`ctest` 7/7 + MCP 116 项 + CLI 86 项复测全过）。
- 代价：检索缓存约 **+2 KiB/条**（10k 条 RSS 73→101 MiB）。**用 27 MiB 内存换 3–4 倍检索速度**。

### 怎么读这些数字

- **只占几十 MB 内存、22 MiB 分发包**就能跑起「embedding + SQLite + 版本化/治理 + 三种接入方式」；LLM 是可选的大头，按需单独部署。
- **检索**：1k 条 9 ms、1 万条 39 ms，其中查询 embedding 本身约 5–6 ms（空库 recall 即 5.5 ms）；缓存后扫描成本
  10k 条只剩约 33 ms（含把全部命中元数据组装成 Memory 供类型重排）。数据量再大一个量级（10 万+）前可进一步
  只保留轻量字段（id/type/时间/score）做重排、或上 SIMD，本轮先不做。
- **写入**：无 LLM 时直写单条约 11 ms（向量计算约 5 ms + 一次库写入），批量导入约 11 ms/条（瓶颈是 embedding 计算）；
  若配置了本地 LLM，落在模糊带（0.50 ≤ 相似度 < 0.999）的写入会调用 System-2 消解，单次约 **900 ms**（Orin 文档实测）。
- **常驻 vs 一次性 CLI**：缓存建在进程内——常驻的 `serve`/`mcp` 只建一次，之后检索 8–39 ms；一次性 CLI `edge-mem recall`
  每次进程都要重新加载 ONNX 并现建缓存（10k 条约 0.54 s，其中冷启动 0.32 s + 建缓存约 0.1 s）。
  脚本/agent 高频检索请走 `serve`/`mcp`；批量脚本也可在一个进程里连续请求 HTTP API。
- **对话提取 `remember --user/--assistant`（或 MCP 对话模式）**：耗时由本地 LLM 主导 —— 实测
  qwen3-4b-q4_k_m 单次生成约 **920 ms**、端到端对话闭环均值 **929 ms**（Orin；[memory_v2_design.md](memory_v2_design.md)、
  [orin_edge_plan.md](orin_edge_plan.md) F3）；小模型实测见 [models.md](models.md)。
- **Orin 实机参考（历史实测，见 [orin_edge_plan.md](orin_edge_plan.md)）**：embedding INT8 4.11 ms/条（4 线程；1 线程 10.79 ms / 8 线程 3.02 ms），
  embedding 模型 23.9 MB、RSS 增量 42–46 MB；qwen3-4b 常驻 RSS 约 8.7 GB；原型 numpy 矩阵余弦检索 10k 条 0.79 ms
  （口径与当前 C++ 逐行实现不同）。

## 复现

```bash
python3 bench/bench_metrics.py --bin build/edge-mem \
  --embedding-model /opt/models/bge-small-zh/model_int8.onnx \
  --tokenizer /opt/models/bge-small-zh/tokenizer.json
# 约 3–4 分钟（1 万条导入约 2 分钟），输出 JSON + 写入 /tmp/edge-mem-bench/result.json；不需要 LLM/GPU

# 打包体积复现：
scripts/package.sh --ort /opt/onnxruntime \
  --model /opt/models/bge-small-zh/model_int8.onnx \
  --tokenizer /opt/models/bge-small-zh/tokenizer.json
```
