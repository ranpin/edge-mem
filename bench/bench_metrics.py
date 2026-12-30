#!/usr/bin/env python3
"""edge-mem 存储/性能实测脚本（README「存储占用与性能」数字的可复现来源）。

测什么：
  - SQLite 体积：空库、1k 条、1万条（~20-40 字中文 + 512 维 embedding）→ 每条记忆占用
  - 导入吞吐：`edge-mem import` 生成 1k / 1万条（含 embedding 计算 + 写库）
  - CLI 冷启动：`edge-mem stats` 的 wall time 与峰值 RSS（/usr/bin/time -v）
  - 常驻服务 RSS 与 HTTP 延迟：`edge-mem serve` 的 /v1/recall（空库 / 1k / 1万）
    与 /v1/ingest（直写，无 LLM 配置）
  - MCP stdio：启动到 initialize 完成耗时、进程 RSS、memory_search 往返延迟
前提：Release 构建好的 edge-mem、可用的 bge-small-zh INT8 模型与 tokenizer（不需要 LLM / GPU）。
用法：
  python3 bench/bench_metrics.py --bin build/edge-mem \\
      --embedding-model /opt/models/bge-small-zh/model_int8.onnx \\
      --tokenizer /opt/models/bge-small-zh/tokenizer.json
注意：脚本会清空 --work-dir（默认 /tmp/edge-mem-bench），耗时约 3–4 分钟（1 万条导入约 2 分钟）。
"""
import argparse
import json
import random
import os
import shutil
import socket
import subprocess
import sys
import time
import urllib.request

BIN = ""
WORK = ""
CFG = ""


def free_port():
    s = socket.socket(); s.bind(("127.0.0.1", 0)); p = s.getsockname()[1]; s.close(); return p


def http_json(url, method="GET", body=None, timeout=60):
    data = None
    headers = {}
    if body is not None:
        data = json.dumps(body, ensure_ascii=False).encode("utf-8")
        headers["Content-Type"] = "application/json"
    req = urllib.request.Request(url, data=data, headers=headers, method=method)
    t0 = time.perf_counter()
    with urllib.request.urlopen(req, timeout=timeout) as r:
        raw = r.read()
    dt = (time.perf_counter() - t0) * 1000.0
    return dt, json.loads(raw.decode("utf-8"))


def pct(xs, q):
    s = sorted(xs)
    if not s:
        return 0.0
    idx = min(len(s) - 1, max(0, int(round(q * (len(s) - 1)))))
    return s[idx]


def rss_kb(pid):
    try:
        with open(f"/proc/{pid}/status", encoding="utf-8") as f:
            for line in f:
                if line.startswith("VmRSS:"):
                    return int(line.split()[1])
    except OSError:
        pass
    return 0


def wait_http(url, timeout=60):
    end = time.time() + timeout
    while time.time() < end:
        try:
            http_json(url, timeout=2)
            return True
        except Exception:
            time.sleep(0.1)
    return False


def run(cmd, cwd=None, timeout=600):
    t0 = time.perf_counter()
    p = subprocess.run(cmd, cwd=cwd or WORK, capture_output=True, text=True,
                       encoding="utf-8", errors="replace", timeout=timeout)
    return p, time.perf_counter() - t0


def synth_facts(n):
    cities = ["北京", "上海", "广州", "深圳", "杭州", "成都", "南京", "武汉", "西安", "苏州"]
    colors = ["白色", "黑色", "银色", "红色", "蓝色", "灰色", "绿色", "棕色"]
    fruits = ["苹果", "香蕉", "橙子", "葡萄", "西瓜", "草莓", "芒果", "蓝莓"]
    sports = ["游泳", "跑步", "骑行", "爬山", "羽毛球", "篮球", "瑜伽", "滑雪"]
    out = []
    for i in range(n):
        k = i % 4
        if k == 0:
            out.append(f"记忆条目 {i}：用户住在{cities[i % 10]}，喜欢{fruits[(i // 10) % 8]}，常去{cities[(i // 7) % 10]}出差。")
        elif k == 1:
            out.append(f"记忆条目 {i}：用户有一辆{colors[(i // 3) % 8]}的车，车牌尾号 {1000 + i % 9000}，周末喜欢{sports[(i // 5) % 8]}。")
        elif k == 2:
            out.append(f"记忆条目 {i}：用户每周{(i % 7) + 1}去{sports[(i // 2) % 8]}，预算约 {i * 13 % 5000} 元，偏好{colors[(i // 11) % 8]}装备。")
        else:
            out.append(f"记忆条目 {i}：项目编号 P{i:05d} 的负责人是成员{i % 97}，常用工具是第 {i % 50} 号方案，截止日期 {1 + i % 28} 日。")
    return out


def synth_jsonl(path, facts, start_id=1):
    with open(path, "w", encoding="utf-8") as f:
        f.write(json.dumps({"format": "edge-mem-export", "version": 1, "embed_model": "model_int8.onnx", "dim": 512}, ensure_ascii=False) + "\n")
        for idx, text in enumerate(facts, start=start_id):
            f.write(json.dumps({"id": idx, "type": "semantic", "content": text, "owner": "user", "scope": "private",
                                "authority": "asserted", "strength": 1.0, "access_count": 0,
                                "valid_from": "2026-12-30 00:00:00", "valid_until": "",
                                "created_at": "2026-12-30 00:00:00", "updated_at": "2026-12-30 00:00:00"},
                               ensure_ascii=False) + "\n")


def main():
    global BIN, WORK, CFG
    ap = argparse.ArgumentParser(description="edge-mem 存储/性能实测")
    ap.add_argument("--bin", default=os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                                                  "build", "edge-mem"))
    ap.add_argument("--embedding-model", default="/opt/models/bge-small-zh/model_int8.onnx")
    ap.add_argument("--tokenizer", default="/opt/models/bge-small-zh/tokenizer.json")
    ap.add_argument("--work-dir", default="/tmp/edge-mem-bench")
    args = ap.parse_args()
    BIN = os.path.abspath(args.bin)
    WORK = args.work_dir
    CFG = os.path.join(WORK, "config.ini")
    for p in (BIN, args.embedding_model, args.tokenizer):
        if not os.path.isfile(p):
            sys.exit(f"文件不存在: {p}")

    if os.path.isdir(WORK):
        shutil.rmtree(WORK)
    os.makedirs(WORK)
    with open(CFG, "w", encoding="utf-8") as f:
        f.write("[api]\nlocal_url=\nvlm_url=\ntimeout_sec=10\n\n[database]\ndb_path=default.db\n\n[edge]\n"
                f"embedding_model_path={args.embedding_model}\n"
                f"tokenizer_path={args.tokenizer}\nembedding_threads=4\n")
    res = {}

    # ---- 空库 / 导入 1k / 10k ----
    empty_db = os.path.join(WORK, "empty.db")
    subprocess.run([BIN, "stats", "--config", CFG, "--db", empty_db, "--json"], cwd=WORK, capture_output=True)
    res["empty_db_bytes"] = os.path.getsize(empty_db)

    import_results = {}
    for n in (1000, 10000):
        facts = synth_facts(n)
        jl = os.path.join(WORK, f"facts{n}.jsonl")
        synth_jsonl(jl, facts)
        db = os.path.join(WORK, f"db{n}.db")
        p, dt = run([BIN, "import", jl, "--config", CFG, "--db", db, "--json"], timeout=900)
        if p.returncode != 0:
            print("import failed:", p.stderr[:500]); sys.exit(1)
        summary = json.loads(p.stdout.strip().splitlines()[-1])
        size = os.path.getsize(db)
        import_results[str(n)] = {"import_sec": round(dt, 2), "imported": summary["imported"],
                                  "db_bytes": size, "bytes_per_record": round(size / n, 1),
                                  "embed_plus_insert_ms_per_record": round(dt * 1000 / n, 2)}
    res["import"] = import_results

    # ---- CLI 冷启动：/usr/bin/time -v edge-mem stats ----
    cli_times, cli_rss = [], []
    for _ in range(3):
        p = subprocess.run(["/usr/bin/time", "-v", BIN, "stats", "--config", CFG,
                            "--db", os.path.join(WORK, "db1000.db"), "--json"],
                           cwd=WORK, capture_output=True, text=True, encoding="utf-8", errors="replace")
        for line in p.stderr.splitlines():
            if "Maximum resident set size" in line:
                cli_rss.append(int(line.split(":")[-1].strip()))
            if "Elapsed (wall clock) time" in line:
                t = line.split("):")[-1].strip()
                parts = [float(x) for x in t.split(":")]
                sec = parts[0] * 60 + parts[1] if len(parts) == 2 else parts[0]
                cli_times.append(sec * 1000)
    res["cli_cold_start"] = {"stats_wall_ms_median": round(pct(cli_times, 0.5), 1),
                             "max_rss_mb_median": round(pct(cli_rss, 0.5) / 1024, 1), "runs": len(cli_times)}

    p, dt = run([BIN, "recall", "用户住在哪里", "--top", "4", "--config", CFG,
                 "--db", os.path.join(WORK, "db10000.db"), "--json"])
    res["cli_recall_10k"] = {"wall_ms": round(dt * 1000, 1), "exit": p.returncode}

    # ---- 长驻 serve：RSS + HTTP 延迟 ----
    queries = ["用户住在哪里", "用户开什么颜色的车", "用户喜欢吃什么水果", "用户周末做什么运动",
               "用户的预算大概多少", "项目负责人是谁", "用户常用什么工具", "用户的车牌尾号是多少",
               "用户常去哪里出差", "用户每周几去运动", "用户的装备偏好什么颜色", "项目截止日期是哪天"]

    def bench_serve(db, n_queries=48, ingest_n=0, port=None):
        port = port or free_port()
        proc = subprocess.Popen([BIN, "serve", "--config", CFG, "--db", db, "--host", "127.0.0.1",
                                 "--port", str(port), "--owner", "user", "--scope", "private"],
                                cwd=WORK, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        base = f"http://127.0.0.1:{port}"
        if not wait_http(base + "/health", timeout=60):
            raise RuntimeError("serve not ready")
        out = {"rss_mb": round(rss_kb(proc.pid) / 1024, 1)}
        # warmup
        for _ in range(3):
            http_json(base + "/v1/recall", "POST", {"query": "预热查询", "top_k": 4})
        lat = []
        for i in range(n_queries):
            dt, _ = http_json(base + "/v1/recall", "POST", {"query": queries[i % len(queries)], "top_k": 4})
            lat.append(dt)
        out["recall_ms"] = {"p50": round(pct(lat, 0.5), 2), "p95": round(pct(lat, 0.95), 2), "n": n_queries}
        out["rss_after_recall_mb"] = round(rss_kb(proc.pid) / 1024, 1)   # 含 embedding 检索缓存
        if ingest_n:
            ing = []
            used_llm = 0
            rnd = random.Random(20261230)
            created = 0
            for i in range(ingest_n):
                words = ["".join(rnd.choice("bcdfghjklmnpqrstvwxz") + rnd.choice("aeiouy") for _ in range(3))
                         for _ in range(6)]
                text = " ".join(words)
                dt, body = http_json(base + "/v1/ingest", "POST", {"text": text, "type": "semantic"})
                if i == 0:
                    out["ingest_first"] = {k: body["results"][0].get(k) for k in ("action", "similarity", "used_llm", "reason")}
                ing.append(dt)
                try:
                    if body["results"][0].get("used_llm"):
                        used_llm += 1
                    if body["results"][0].get("action") == "CREATED":
                        created += 1
                except Exception:
                    pass
            out["ingest_created"] = created
            out["ingest_ms"] = {"p50": round(pct(ing, 0.5), 2), "p95": round(pct(ing, 0.95), 2),
                                "n": ingest_n, "used_llm": used_llm}
            out["rss_after_mb"] = round(rss_kb(proc.pid) / 1024, 1)
            out["db_files"] = {os.path.basename(p): os.path.getsize(p)
                               for p in [db, db + "-wal", db + "-shm"] if os.path.exists(p)}
        proc.terminate()
        try:
            proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            proc.kill()
        return out

    res["serve_empty"] = bench_serve(empty_db, n_queries=24)
    res["serve_1k"] = bench_serve(os.path.join(WORK, "db1000.db"), n_queries=48, ingest_n=100)
    res["serve_10k"] = bench_serve(os.path.join(WORK, "db10000.db"), n_queries=48)

    # ---- MCP stdio：启动耗时、RSS、tools/call 延迟 ----
    port_cfg = CFG
    proc = subprocess.Popen([BIN, "mcp", "--config", port_cfg, "--db", os.path.join(WORK, "db1000.db"),
                             "--owner", "user", "--scope", "private"],
                            cwd=WORK, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                            text=True, encoding="utf-8", bufsize=1)
    t0 = time.perf_counter()
    proc.stdin.write(json.dumps({"jsonrpc": "2.0", "id": 1, "method": "initialize",
                                 "params": {"protocolVersion": "2025-06-18", "capabilities": {},
                                            "clientInfo": {"name": "bench", "version": "0"}}}) + "\n")
    proc.stdin.flush()
    line = proc.stdout.readline()
    init_ms = (time.perf_counter() - t0) * 1000
    proc.stdin.write(json.dumps({"jsonrpc": "2.0", "method": "notifications/initialized"}) + "\n")
    mcp_lat = []
    for i in range(30):
        rid = 100 + i
        t1 = time.perf_counter()
        proc.stdin.write(json.dumps({"jsonrpc": "2.0", "id": rid, "method": "tools/call",
                                     "params": {"name": "memory_search",
                                                "arguments": {"query": queries[i % len(queries)], "top_k": 4}}}) + "\n")
        proc.stdin.flush()
        proc.stdout.readline()
        mcp_lat.append((time.perf_counter() - t1) * 1000)
    mcp_rss = round(rss_kb(proc.pid) / 1024, 1)
    proc.stdin.close()
    proc.wait(timeout=10)
    res["mcp_stdio"] = {"startup_ms": round(init_ms, 1), "rss_mb": mcp_rss,
                        "memory_search_ms": {"p50": round(pct(mcp_lat, 0.5), 2), "p95": round(pct(mcp_lat, 0.95), 2), "n": 30}}

    with open(os.path.join(WORK, "result.json"), "w", encoding="utf-8") as f:
        json.dump(res, f, ensure_ascii=False, indent=1)
    print(json.dumps(res, ensure_ascii=False, indent=1))


if __name__ == "__main__":
    main()
