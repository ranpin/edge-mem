# 模型替换与选型（只改配置）

> 三类模型（embedding / LLM / VLM）都通过 `config.ini` 配置，换模型**不需要改代码、不需要重新编译**。
> 日期：2026-12-30。相关配置示例见仓库根目录 `config.ini` 的注释。

## 1. 总览

| 角色 | 配置项（`config.ini`） | 默认 / 已验证 | 可替换为 |
|---|---|---|---|
| Embedding（检索向量） | `[edge] embedding_model_path` `tokenizer_path` `embedding_threads` | bge-small-zh-v1.5 ONNX INT8（512 维，22.8 MiB） | 任意 BERT/WordPiece 结构的 ONNX + `tokenizer.json`（如 bge-small-en-v1.5 384 维、bge-base-zh 768 维）；路径可相对 `config.ini` 所在目录 |
| LLM（对话提取 + System-2 消解 + 座舱对话） | `[api] local_url` `llm_model` `no_think` `extract_no_think` `enable_thinking` `timeout_sec` | qwen3-4b-q4_k_m（「Checkpoint 500 Merged」微调） | 任意 OpenAI 兼容 `/v1/chat/completions` 服务（llama-server / Ollama / vLLM / 云端 DashScope），含 **Qwen3-0.6B、Qwen3.5-0.8B** 等小模型 |
| VLM（Q9 座舱 caption） | `[api] vlm_url` `vlm_model` | Qwen3-VL-4B-Instruct Q4_K_M | 任意 OpenAI 兼容视觉服务（`/v1/chat/completions` 带 image_url） |

## 2. 换 LLM 的步骤（llama.cpp 示例）

```bash
# ① 用 llama-server 加载新 GGUF（示例为 Qwen3.5-0.8B Q4_K_M，约 0.54 GB）
llama-server -m Qwen3.5-0.8B-Q4_K_M.gguf --port 8099 -c 4096 -t 4
# ② 改 config.ini（按模型家族三选一）：
#    [通用/思考型 Qwen3.5-0.8B]              [Qwen3-0.6B]                 [默认 qwen3-4b 微调]
#    local_url=http://127.0.0.1:8099         local_url=...                保持默认
#    llm_model=qwen3.5-0.8b                  llm_model=qwen3-0.6b         llm_model=qwen3-4b
#    enable_thinking=0   # 关思考(模板参数)    enable_thinking=auto         enable_thinking=auto
#    no_think=0          # 不用 /no_think      no_think=0                   no_think=1
#    extract_no_think=0                      extract_no_think=0           extract_no_think=0
# ③ 自检 + 试一轮
edge-mem doctor --config config.ini
edge-mem extract --user "我住在杭州，开一辆深蓝色的车" --config config.ini
```

### 配置项说明

- **`[api] local_url`**：本地/远程 OpenAI 兼容服务地址（`http://host:port`，请求打到 `/v1/chat/completions`）。
  留空且没有 `DASHSCOPE_API_KEY` / `[api] key` 时，System-2 直接快速失败并回退 CREATE（`fact` 直写、`recall`、
  `import`/`export`、`mcp`/`serve` 全部可用，**不需要 LLM**）；未配置 LLM 时不会向云端发空请求。
- **`[api] llm_model`**（默认 `qwen3-4b`）：请求体里的 `model` 字段。llama-server 忽略它（用启动时加载的模型）；
  Ollama / vLLM 等按它选模型，换模型时填服务端对应的模型名。**名字不要含 `omni`**——`QwenAPI` 见到含 `omni`
  的模型名会走流式解析分支（默认名不含，或保持默认名即可，llama-server 忽略）。
- **`[api] no_think`**（默认 `1`）：`1` = 在消解 / 座舱提示前加 `/no_think`（Qwen3 系列软开关，关闭思考）；
  `0` = 不加（Qwen3.5 等不支持该软开关的模型）。
- **`[api] extract_no_think`**（默认 `0`）：`1` = 提取提示前也加 `/no_think`。默认微调 qwen3-4b 的提取提示不加；
  换 Qwen3 系列通用模型时可试。
- **`[api] enable_thinking`**（默认 `auto`）：`0` / `1` 时在请求体附带
  `chat_template_kwargs: {"enable_thinking": false/true}`（llama-server / vLLM 支持）；`auto` 不发送、保持原行为。
- **`[api] vlm_model`**（默认 `qwen3vl`）：Q9 座舱 VLM 请求的 `model` 字段。
- **`[api] vlm_url`**：VLM 的独立服务地址（可与文本 LLM 分开）。
- **`[api] timeout_sec`**（默认 120）：LLM/embedding HTTP 超时（秒）。

## 3. 小模型实测（2026-12-30，x86_64 WSL，llama.cpp b13815，GGUF Q4_K_M，4 线程 CPU）

| 模型 | Q4_K_M 大小 | 思考模式 / 配置 | 实测结果 |
|---|---|---|---|
| **qwen3-4b-q4_k_m**（当前默认） | ~2.5 GB | `/no_think` 软开关；微调 checkpoint；默认配置 | 五分类 70%、可记四类 84%（Orin，见 [memory_v2_design.md](memory_v2_design.md)） |
| **Qwen3-0.6B**（`Qwen_Qwen3-0.6B-Q4_K_M.gguf`） | **0.48 GB** | 保持 `no_think=0, extract_no_think=0`（**开思考**）。加 `/no_think` 时实测提取直接返回 `[]`；`enable_thinking=0` 同样弱 | 可配置接入并跑通 `doctor`/`extract`/`remember`。开思考时首次提取输出过错误 JSON（`{"text": "location": "杭州"...` → 明确报“不是合法 JSON 数组”），后续能出 JSON 但中英混杂、误译（如 香菜→scallion）、类型标错；System-2 一次解析失败回退 CREATE。**不建议依赖其提取/消解质量**，适合轻量对话或只接 `fact` 直写 |
| **Qwen3.5-0.8B**（`Qwen3.5-0.8B-Q4_K_M.gguf`） | 0.54 GB | **必须** `enable_thinking=0, no_think=0, extract_no_think=0`（默认思考且无 `/no_think` 软开关） | 不关思考：思考内容占满 `max_tokens`、`content` 为空（实测 60 s 超时 / “LLM 返回空响应”）；设 `enable_thinking=0` 后：`extract` 5–7 s、`remember` 5–13 s，返回合法 JSON（把“住杭州+开深蓝车”合并成 1 条、类型全标 semantic）；纠正轮把“车换红色+吃香菜”合并成 1 条并 UPDATED 了错的旧记录、漏掉“搬到上海”。**链路可用，质量明显弱于 4B 微调** |
| Qwen3-1.7B / Qwen3-4B（通用 stock） | ~1.1 / ~2.5 GB | `/no_think` | 未在本轮实测；同系列中间档/通用版，替换微调 4B 时建议 `extract_no_think=1` 并实测 |

**诚实边界**：

- 0.6B/0.8B 的场景是「只改配置就能换、省资源」——**只改 `config.ini` 即可接入**（上表已实跑验证，llama-server +
  llama.cpp b13815）；但受约束提取与五操作消解的准确率明显低于 4B 微调版（4B 的五分类 70%、编造率 3.7% 本身也非完美）。
- 若不做对话提取/System-2 消解，**不配 LLM 也完全可用**（`fact` 直写 / MCP `memory_remember {"fact"}` / `recall` /
  `import`），这是比 0.6B 更省的选择；需要对话提取时建议仍用 4B 微调，或先用 `bench/extract_eval.py` / 自己的样本
  验证小模型。
- 小模型换上后延迟以实测为准：0.6B 开思考每次 10 s 量级、3.5-0.8B 关思考 5–13 s（x86 4 线程 CPU）；GPU/Orin 上
  会不同。

## 4. 换 embedding 模型

- 只改 `[edge] embedding_model_path`、`tokenizer_path`（可选 `embedding_threads`）。路径支持相对 `config.ini`
  所在目录解析。
- 模型文件需为 BERT/WordPiece 结构的 ONNX + `tokenizer.json`（如中英 bge-small 系列；`test_embed_parity` 可用于
  与 Python onnxruntime 对拍）。
- **换模型后旧库不能混用**：每行 `embed_model` 记的是模型文件名，启动时若与当前模型/向量维度不一致会拒绝启动并
  提示。用 `edge-mem import backup.jsonl --db new.db`（按当前模型重新向量化）或重新 `ingest` 建新库。
- 已知口径：bge-small-zh-v1.5 INT8 512 维（默认）；bge-small-en-v1.5 INT8 384 维（英文评测 config-only 切换，
  Q5 5/5）。向量维度变化后每条的 DB 占用约 = 4×维度 字节（512 维 ≈ 4.1 KiB/条，384 维 ≈ 3.5 KiB/条）。

## 5. 换 VLM（Q9 座舱）

- `[api] vlm_url` 指向另一个 OpenAI 兼容服务（带图像理解），`[api] vlm_model` 填模型名；`CockpitAssistant` 的
  caption 请求只依赖这两个配置。默认 `qwen3vl`（对应 Qwen3-VL-4B-Instruct Q4_K_M）。
