#!/usr/bin/env bash
# ============================================================================
# edge-mem 最小运行包打包脚本（Linux x86_64 / aarch64 通用，按本机架构）
# ----------------------------------------------------------------------------
# 产出：dist/edge-mem-<platform>/ 目录 + dist/edge-mem-<platform>.tar.xz（默认）或 .tar.gz
# 包内容：
#   edge-mem                       启动包装脚本（把包内 lib/ 加入 LD_LIBRARY_PATH 后执行 bin/edge-mem）
#   bin/edge-mem                   主程序（Release + strip；CLI / mcp / serve 同一二进制）
#   lib/libonnxruntime.so.*        ONNX Runtime 动态库（from --ort）
#   models/<embedding>.onnx        本地 embedding 模型
#   models/tokenizer.json          分词器
#   config.ini                     已填好相对路径（相对 config.ini 所在目录解析）的最小配置
#   database/                      空目录（SQLite 库默认落在这里）
#   README.txt                     包内使用说明
# 用法：
#   scripts/package.sh --ort /opt/onnxruntime \
#       --model /opt/models/bge-small-zh/model_int8.onnx \
#       --tokenizer /opt/models/bge-small-zh/tokenizer.json \
#       [--build build] [--out dist] [--format xz|gz|none]
# ============================================================================
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="$ROOT/build"
OUT_DIR="$ROOT/dist"
ORT_ROOT="${ONNXRUNTIME_ROOT:-/opt/onnxruntime}"
MODEL=""
TOKENIZER=""
FORMAT="xz"

usage() {
    sed -n '2,20p' "$0" | sed 's/^# \{0,1\}//'
    exit "${1:-0}"
}

while [ $# -gt 0 ]; do
    case "$1" in
        --ort) ORT_ROOT="$2"; shift 2 ;;
        --model) MODEL="$2"; shift 2 ;;
        --tokenizer) TOKENIZER="$2"; shift 2 ;;
        --build) BUILD_DIR="$2"; shift 2 ;;
        --out) OUT_DIR="$2"; shift 2 ;;
        --format) FORMAT="$2"; shift 2 ;;
        -h|--help) usage 0 ;;
        *) echo "未知参数: $1" >&2; usage 2 ;;
    esac
done

[ -n "$MODEL" ] && [ -n "$TOKENIZER" ] || { echo "需要 --model 与 --tokenizer" >&2; usage 2; }
[ -f "$MODEL" ] || { echo "模型不存在: $MODEL" >&2; exit 1; }
[ -f "$TOKENIZER" ] || { echo "分词器不存在: $TOKENIZER" >&2; exit 1; }
ORT_LIB_DIR="$ORT_ROOT/lib"
ORT_LIB="$(ls -1 "$ORT_LIB_DIR"/libonnxruntime.so.*.* 2>/dev/null | head -n 1 || true)"
[ -n "$ORT_LIB" ] || { echo "找不到 $ORT_LIB_DIR/libonnxruntime.so.*.*（--ort 指定 ONNX Runtime 根目录）" >&2; exit 1; }

# ---- 1. Release 构建 edge-mem（不存在则构建）----
if [ ! -x "$BUILD_DIR/edge-mem" ]; then
    echo "构建 Release edge-mem → $BUILD_DIR"
    cmake -S "$ROOT" -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Release -DEDGE_MEM_ENABLE_EDGE=ON \
          -DEDGE_MEM_ONNXRUNTIME_ROOT="$ORT_ROOT" >/dev/null
    cmake --build "$BUILD_DIR" -j"$(nproc)" --target edge-mem
fi

# ---- 2. 组装目录 ----
ARCH="$(uname -m)"
NAME="edge-mem-linux-${ARCH}"
STAGE="$OUT_DIR/$NAME"
rm -rf "$STAGE"
mkdir -p "$STAGE/bin" "$STAGE/lib" "$STAGE/models" "$STAGE/database"

cp "$BUILD_DIR/edge-mem" "$STAGE/bin/edge-mem"
strip "$STAGE/bin/edge-mem" 2>/dev/null || true
chmod 755 "$STAGE/bin/edge-mem"

ORT_REAL="$(basename "$ORT_LIB")"                       # e.g. libonnxruntime.so.1.32.0
cp "$ORT_LIB_DIR/$ORT_REAL" "$STAGE/lib/$ORT_REAL"
ln -sf "$ORT_REAL" "$STAGE/lib/libonnxruntime.so.1"
ln -sf "libonnxruntime.so.1" "$STAGE/lib/libonnxruntime.so"

MODEL_BASE="$(basename "$MODEL")"
cp "$MODEL" "$STAGE/models/$MODEL_BASE"
cp "$TOKENIZER" "$STAGE/models/tokenizer.json"

cat > "$STAGE/edge-mem" <<'EOF'
#!/bin/sh
# edge-mem 启动包装：把包内 lib/ 加入动态库搜索路径，再执行 bin/edge-mem
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
LD_LIBRARY_PATH="$DIR/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" exec "$DIR/bin/edge-mem" "$@"
EOF
chmod 755 "$STAGE/edge-mem"

cat > "$STAGE/config.ini" <<EOF
# edge-mem 最小运行配置（模型/分词器/数据库路径都相对本文件所在目录解析）
[api]
# 本地 llama-server（对话提取 / System-2 消解用；留空则仅直写与检索，不需要 LLM）
local_url=
vlm_url=
timeout_sec=120
# 换模型只改这里：llm_model 为请求里的 model 字段（llama-server 忽略；Ollama/vLLM 按它选模型）
llm_model=qwen3-4b
vlm_model=qwen3vl
# Qwen3 系列 /no_think 软开关（Qwen3-0.6B 等默认思考模型：按需设 extract_no_think=1）
no_think=1
extract_no_think=0
# 思考开关（chat_template_kwargs.enable_thinking）：auto / 0 / 1；Qwen3.5-0.8B 设 0 + no_think=0
enable_thinking=auto

[database]
db_path=database/edge-mem.db

[edge]
embedding_model_path=models/$MODEL_BASE
tokenizer_path=models/tokenizer.json
embedding_threads=4
EOF

cat > "$STAGE/README.txt" <<'EOF'
edge-mem 最小运行包
==================
1) 自检：            ./edge-mem doctor --config config.ini
2) 直接写一条记忆：   ./edge-mem ingest "用户喜欢深蓝色的车" --config config.ini
3) 检索：            ./edge-mem recall "用户的车是什么颜色偏好" --config config.ini
4) 接 agent（MCP）：  command = ["/绝对路径/edge-mem", "mcp", "--config", "/绝对路径/config.ini"]
   或常驻 HTTP：      ./edge-mem serve --config config.ini --port 8787 [--token 随机串]

说明：
- 模型/分词器/数据库路径相对 config.ini 所在目录解析，可从任意目录调用 ./edge-mem。
- 对话提取（remember --user ... / MCP 对话模式）需要本地 llama-server：在 config.ini 的
  [api] local_url 填上地址（如 http://127.0.0.1:8099）；不配也能用 fact 直写与检索。
- 运行时依赖系统库：libsqlite3、libcurl、libjsoncpp（apt install libsqlite3-0 libcurl4 libjsoncpp25）。
EOF

# ---- 3. 压缩分发 ----
RAW_BYTES=$(du -sb "$STAGE" | awk '{print $1}')
ARCHIVE=""
case "$FORMAT" in
    xz)
        ARCHIVE="$OUT_DIR/$NAME.tar.xz"
        tar -C "$OUT_DIR" -cf - "$NAME" | xz -9e -c > "$ARCHIVE"
        ;;
    gz)
        ARCHIVE="$OUT_DIR/$NAME.tar.gz"
        tar -C "$OUT_DIR" -czf "$ARCHIVE" "$NAME"
        ;;
    none) ;;
    *) echo "--format 只能是 xz / gz / none" >&2; exit 2 ;;
esac
SUM=""
if [ -n "$ARCHIVE" ]; then
    SUM=$(sha256sum "$ARCHIVE" | awk '{print $1}')
fi

# ---- 4. 摘要 ----
mb() { awk -v b="$1" 'BEGIN { printf "%.2f MiB", b / 1048576 }'; }
echo "包目录:  $STAGE  ($(mb "$RAW_BYTES"))"
ls -l "$STAGE/bin/edge-mem" "$STAGE/lib/$ORT_REAL" "$STAGE/models/$MODEL_BASE" "$STAGE/models/tokenizer.json" \
    | awk '{printf "  %8.2f MiB  %s\n", $5/1048576, $9}'
if [ -n "$ARCHIVE" ]; then
    AB=$(stat -c %s "$ARCHIVE")
    echo "压缩包:  $ARCHIVE  ($(mb "$AB"), 相对包目录减少 $(awk -v a="$AB" -v r="$RAW_BYTES" 'BEGIN{printf "%.1f%%", (1-a/r)*100}'))"
    echo "sha256:  $SUM"
fi
