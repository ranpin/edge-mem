# scripts/

| 脚本 | 用途 | 输入 → 输出 |
|---|---|---|
| `package.sh` | 打最小运行包（Release + strip + ONNX Runtime 库 + embedding 模型/分词器 + 已填相对路径的 `config.ini` + 启动包装脚本，压缩并输出 sha256） | `--ort <ORT 根目录> --model <onnx> --tokenizer <json>` → `dist/edge-mem-linux-<arch>/` 与 `dist/edge-mem-linux-<arch>.tar.xz`（默认，`--format gz|none` 可选） |

```bash
scripts/package.sh --ort /opt/onnxruntime \
  --model /opt/models/bge-small-zh/model_int8.onnx \
  --tokenizer /opt/models/bge-small-zh/tokenizer.json
# 可选: --build build  --out dist  --format xz|gz|none
```

- 实测（x86_64，2026-12-30）：解压目录 57.0 MiB → `tar.xz` **22.16 MiB（−61.1%）**、`tar.gz` ≈26.6 MiB（−53%）。
- 若 `--build` 目录下已有 `edge-mem` 则直接使用，否则先用 CMake Release 构建 `edge-mem`。
- 包内使用与口径见 [../docs/08-performance.md](../docs/08-performance.md)。
