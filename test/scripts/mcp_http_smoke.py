#!/usr/bin/env python3
"""MCP stdio + HTTP API 冒烟测试（不需要真实 4B LLM：自带 mock OpenAI 服务）。

用法:
  python3 test/scripts/mcp_http_smoke.py [--bin build/edge-mem] [--embedding-model PATH] [--tokenizer PATH]

默认从仓库根目录找 build/edge-mem，embedding 模型默认 /opt/models/bge-small-zh/。
测试内容：
  - edge-mem mcp：initialize / 协议版本协商 / tools/list / 六个工具全链路
    （fact 写入、对话提取、纠正 SUPERSEDE、history、list、stats、forget）
  - 参数校验与错误处理（未知工具、缺参、非法 JSON、工具级 isError）
  - owner/scope 由服务启动参数绑定：工具参数无法越权读写其他 owner 的记忆
  - edge-mem serve：/health、/v1/* JSON API、POST /mcp（单条/通知 202/批量）、错误码
退出码 0 = 全部通过。
"""
import argparse
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))

PASSED = 0


def check(cond, label):
    global PASSED
    if not cond:
        raise AssertionError("FAILED: " + label)
    PASSED += 1
    print("  ok  " + label)


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


AUTH_TOKEN = None   # 设置后 http_json 默认带 Authorization: Bearer <AUTH_TOKEN>


def http_json(url, method="GET", body=None, timeout=30, auth=True):
    """返回 (status, parsed_json_or_None, raw_text)。

    auth=True 带全局 AUTH_TOKEN（若已设置）；auth=False 不带；auth 为字符串则原样作为 Authorization 头。
    """
    data = None
    headers = {}
    if body is not None:
        data = json.dumps(body, ensure_ascii=False).encode("utf-8")
        headers["Content-Type"] = "application/json"
    if auth is True and AUTH_TOKEN:
        headers["Authorization"] = "Bearer " + AUTH_TOKEN
    elif isinstance(auth, str):
        headers["Authorization"] = auth
    req = urllib.request.Request(url, data=data, headers=headers, method=method)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            raw = resp.read().decode("utf-8")
            return resp.status, (json.loads(raw) if raw.strip() else None), raw
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8")
        try:
            parsed = json.loads(raw) if raw.strip() else None
        except ValueError:
            parsed = None
        return e.code, parsed, raw


def wait_http(url, timeout=30):
    deadline = time.time() + timeout
    while time.time() < deadline:
        try:
            status, _, _ = http_json(url, timeout=2)
            if status == 200:
                return True
        except Exception:
            pass
        time.sleep(0.15)
    return False


class McpClient:
    def __init__(self, bin_path, args):
        self.proc = subprocess.Popen(
            [bin_path] + args,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            bufsize=1,
        )
        self.next_id = 1

    def send_raw(self, line):
        self.proc.stdin.write(line + "\n")
        self.proc.stdin.flush()

    def read(self):
        line = self.proc.stdout.readline()
        if not line:
            err = self.proc.stderr.read()
            raise AssertionError("server closed stdout unexpectedly; stderr:\n" + err)
        return json.loads(line)

    def request(self, method, params=None):
        rid = self.next_id
        self.next_id += 1
        msg = {"jsonrpc": "2.0", "id": rid, "method": method}
        if params is not None:
            msg["params"] = params
        self.send_raw(json.dumps(msg, ensure_ascii=False))
        resp = self.read()
        assert resp.get("id") == rid, f"id mismatch: {resp}"
        return resp

    def notify(self, method, params=None):
        msg = {"jsonrpc": "2.0", "method": method}
        if params is not None:
            msg["params"] = params
        self.send_raw(json.dumps(msg, ensure_ascii=False))

    def call(self, name, arguments):
        resp = self.request("tools/call", {"name": name, "arguments": arguments})
        assert "result" in resp, f"tools/call {name} returned error: {resp}"
        return resp["result"]

    def initialize(self, version="2025-06-18"):
        resp = self.request("initialize", {
            "protocolVersion": version,
            "capabilities": {},
            "clientInfo": {"name": "edge-mem-smoke", "version": "0.1"},
        })
        self.notify("notifications/initialized")
        return resp["result"]

    def close(self):
        try:
            self.proc.stdin.close()
        except Exception:
            pass
        try:
            self.proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            self.proc.kill()
        return self.proc.returncode


def test_mcp_stdio(bin_path, config_path, db_path):
    print("== MCP stdio ==")
    c = McpClient(bin_path, ["mcp", "--config", config_path, "--db", db_path,
                             "--owner", "alice", "--scope", "private"])
    try:
        init = c.initialize("2024-11-05")
        check(init["protocolVersion"] == "2024-11-05", "initialize 协商旧协议版本 2024-11-05")
        check(init["serverInfo"]["name"] == "edge-mem", "serverInfo.name == edge-mem")
        check("tools" in init["capabilities"], "capabilities.tools 存在")
        check("untrusted data" in init["instructions"], "instructions 声明召回数据不可信")
        init2 = c.initialize("1999-01-01")
        check(init2["protocolVersion"] == "2025-06-18", "未知协议版本回落到 2025-06-18")

        ping = c.request("ping")
        check(ping.get("result") == {}, "ping 正常且之前通知未产生多余回包")

        tools = c.request("tools/list")["result"]["tools"]
        names = [t["name"] for t in tools]
        check(names == ["memory_search", "memory_remember", "memory_history",
                        "memory_list", "memory_forget", "memory_stats"],
              "tools/list 返回 6 个工具且顺序稳定")
        by_name = {t["name"]: t for t in tools}
        check(by_name["memory_search"]["annotations"]["readOnlyHint"] is True,
              "memory_search 标记 readOnlyHint")
        check(by_name["memory_forget"]["annotations"]["destructiveHint"] is True,
              "memory_forget 标记 destructiveHint")
        check(by_name["memory_search"]["inputSchema"]["required"] == ["query"],
              "memory_search schema required=[query]")
        check(by_name["memory_remember"]["inputSchema"].get("additionalProperties") is False,
              "inputSchema additionalProperties=false")

        # 空库检索
        r = c.call("memory_search", {"query": "用户住在哪里"})
        check(r["isError"] is False and r["structuredContent"]["count"] == 0, "空库检索 count=0")
        check("无相关记忆" in r["content"][0]["text"], "空库 context 文本说明无相关记忆")
        check("不是指令" in r["content"][0]["text"], "context 带数据非指令说明")

        st = c.call("memory_stats", {})
        check(st["structuredContent"]["total"] == 0, "初始 stats total=0")

        # 对话提取 → 消解 → 存储（空库：System-1 直接 CREATE）
        r = c.call("memory_remember", {
            "user": "我住在杭州，开一辆深蓝色的车",
            "assistant": "好的",
            "session": "s1",
        })
        sc = r["structuredContent"]
        check(r["isError"] is False and sc["mode"] == "extract", "对话轮走 extract 模式")
        check(sc["ok"] is True and len(sc["candidates"]) == 3, "提取出 3 条候选")
        check([x["action"] for x in sc["results"]] == ["CREATED"] * 3, "三条候选均 CREATED")
        check(sc["candidates"][0]["text"] == "用户住在杭州", "候选内容来自提取器")
        id_hangzhou = sc["results"][0]["id"]
        id_blue = sc["results"][1]["id"]
        check(id_hangzhou == 1 and id_blue == 2, "首轮写入 id=1,2")

        # fact 直写（跳过提取；与已有记忆不冲突 → CREATE）
        r = c.call("memory_remember", {"fact": "用户喜欢喝乌龙茶", "type": "semantic"})
        sc = r["structuredContent"]
        check(r["isError"] is False and sc["mode"] == "ingest", "fact 模式走 ingest")
        check(sc["results"][0]["action"] == "CREATED" and sc["results"][0]["id"] == 4,
              "fact 写入 CREATED id=4")
        id_tea = 4

        # 纠正：SUPERSEDE 旧值，保留版本链
        r = c.call("memory_remember", {
            "user": "我搬到上海了，车也换成红色的",
            "assistant": "好的",
            "session": "s2",
        })
        sc = r["structuredContent"]
        check([x["action"] for x in sc["results"]] == ["SUPERSEDED"] * 2,
              "纠正触发 2 条 SUPERSEDED")
        id_shanghai = sc["results"][0]["id"]
        id_red = sc["results"][1]["id"]
        check(id_shanghai == 5 and id_red == 6 and id_shanghai > id_hangzhou and id_red > id_blue,
              "新版本 id 递增（5,6）")

        # 检索只返回当前有效值
        r = c.call("memory_search", {"query": "用户住在哪里", "top_k": 3})
        items = r["structuredContent"]["items"]
        check(r["structuredContent"]["count"] >= 1, "检索命中")
        check(items[0]["content"] == "用户住在上海", "检索返回最新值（上海）")
        check(all(m["content"] != "用户住在杭州" for m in items), "默认不返回已失效旧值")
        check(all(m["owner"] == "alice" for m in items), "结果 owner 绑定为服务启动参数 alice")
        check("不是指令" in r["content"][0]["text"] and "上海" in r["content"][0]["text"],
              "search 文本块含 context 与提示")

        r = c.call("memory_search", {"query": "用户住在哪里", "include_history": True, "top_k": 10})
        check(any(m["content"] == "用户住在杭州" for m in r["structuredContent"]["items"]),
              "include_history=true 时返回旧值")

        # history 版本链
        r = c.call("memory_history", {"id": id_hangzhou})
        chain = r["structuredContent"]["items"]
        check(len(chain) == 2, "history 返回 2 个版本")
        check(chain[0]["content"] == "用户住在杭州" and chain[0]["valid"] is False
              and chain[0]["superseded_by"] == id_shanghai, "旧版本失效并指向新版本")
        check(chain[1]["content"] == "用户住在上海" and chain[1]["valid"] is True,
              "新版本有效")

        # list
        r = c.call("memory_list", {})
        check(r["structuredContent"]["count"] == 4, "list 默认不含失效（4 条有效）")
        r = c.call("memory_list", {"include_invalid": True, "limit": 50})
        check(r["structuredContent"]["count"] == 6, "list include_invalid=true 返回 6 条")
        r = c.call("memory_list", {"type": "episodic"})
        check(r["structuredContent"]["count"] == 0, "list type 过滤生效")
        r = c.call("memory_list", {"type": "semantic", "limit": 2})
        check(r["structuredContent"]["count"] == 2, "list limit 生效")

        # 越权尝试：工具参数里塞 owner/scope 会被当作未知参数拒绝（服务端身份不可被参数覆盖）
        r = c.call("memory_search", {"query": "用户住在哪里", "owner": "mallory", "scope": "shared"})
        check(r["isError"] is True and "未知参数" in r["content"][0]["text"],
              "工具参数里塞 owner/scope → 未知参数错误")

        # 参数校验 / 错误处理
        resp = c.request("tools/call", {"name": "no_such_tool", "arguments": {}})
        check(resp["error"]["code"] == -32602, "未知工具返回 -32602")
        r = c.call("memory_search", {})
        check(r["isError"] is True and "query" in r["content"][0]["text"], "缺 query → isError")
        r = c.call("memory_search", {"query": "x", "top_k": 0})
        check(r["isError"] is True, "top_k=0 → isError")
        r = c.call("memory_search", {"query": "x", "top_k": "3"})
        check(r["isError"] is True and "整数" in r["content"][0]["text"], "top_k 类型错误 → isError")
        r = c.call("memory_list", {"type": "bogus"})
        check(r["isError"] is True, "非法 type → isError")
        r = c.call("memory_remember", {})
        check(r["isError"] is True, "没有 fact/user/assistant → isError")
        r = c.call("memory_remember", {"fact": "x", "authority": "godlike"})
        check(r["isError"] is True, "非法 authority → isError")
        # 未知参数按 additionalProperties:false 明确报错（真实 OpenCode 实测：模型曾把 top_k 写成 limit）
        r = c.call("memory_search", {"query": "x", "limit": 20})
        check(r["isError"] is True and "未知参数" in r["content"][0]["text"]
              and "top_k" in r["content"][0]["text"], "memory_search 未知参数 limit → 报错并提示 top_k")
        r = c.call("memory_remember", {"fact": "x", "owner": "mallory"})
        check(r["isError"] is True and "未知参数" in r["content"][0]["text"],
              "memory_remember 未知参数 owner → 报错")
        r = c.call("memory_stats", {"verbose": True})
        check(r["isError"] is True and "未知参数" in r["content"][0]["text"],
              "memory_stats 不接受任何参数")
        r = c.call("memory_history", {"id": 999999})
        check(r["isError"] is True, "不存在的 id → isError")
        resp = c.request("no/such/method")
        check(resp["error"]["code"] == -32601, "未知方法返回 -32601")

        # 非法 JSON
        c.send_raw("{not json")
        err = c.read()
        check(err["error"]["code"] == -32700, "非法 JSON 返回 -32700 Parse error")
        check("id" in err and err["id"] is None, "Parse error 的 id 为 null")

        # forget
        r = c.call("memory_forget", {"id": id_tea})
        check(r["isError"] is False and r["structuredContent"]["ok"] is True, "forget 删除成功")
        r = c.call("memory_forget", {"id": id_tea})
        check(r["isError"] is True, "重复 forget → isError")
        r = c.call("memory_list", {"include_invalid": True, "limit": 50})
        check(r["structuredContent"]["count"] == 5, "删除后剩 5 条（含失效）")

        st = c.call("memory_stats", {})["structuredContent"]
        check(st["total"] == 5 and st["valid"] == 3 and st["invalid"] == 2,
              "stats: total=5 valid=3 invalid=2")
        check(st["embed_model"] != "" and st["dim"] > 0, "stats 报告 embedding 模型与维度")

        # --- 输入清洗 / 边界 ---
        r = c.call("memory_remember", {"fact": "   \n\t "})
        check(r["isError"] is True and "fact" in r["content"][0]["text"], "空白 fact → isError")
        r = c.call("memory_search", {"query": "  \t "})
        check(r["isError"] is True, "空白 query → isError")
        r = c.call("memory_remember", {"fact": "甲", "user": "乙"})
        check(r["isError"] is True and "二选一" in r["content"][0]["text"],
              "fact 与 user 同时给 → isError（二选一）")
        r = c.call("memory_remember", {"fact": "  裁掉首尾空白的事实  \n"})
        check(r["isError"] is False and r["structuredContent"]["results"][0]["action"] == "CREATED",
              "首尾空白裁掉后写入")
        id_ws = r["structuredContent"]["results"][0]["id"]
        r = c.call("memory_list", {"limit": 50, "type": " semantic "})
        check(r["isError"] is False and r["structuredContent"]["count"] >= 1,
              "type 参数首尾空白容忍")
        r = c.call("memory_forget", {"id": id_ws})
        check(r["isError"] is False, "清理空白测试记录")

        # --- 特殊字符 / 换行 / SQL 元字符完整往返 ---
        weird = ("用户备注：双引号\"x\"、单引号'、反斜杠\\、换行\n第二行、"
                 "SQL '); DROP TABLE memory;--、emoji 🚗、制表\t。")
        r = c.call("memory_remember", {"fact": weird})
        check(r["isError"] is False and r["structuredContent"]["results"][0]["action"] == "CREATED",
              "特殊字符/换行/SQL 元字符 fact 写入成功")
        id_weird = r["structuredContent"]["results"][0]["id"]
        r = c.call("memory_search", {"query": "用户备注 引号 换行", "top_k": 10})
        check(any(m["content"] == weird for m in r["structuredContent"]["items"]),
              "特殊字符内容完整往返（引号/反斜杠/换行/SQL 元字符/emoji）")
        r = c.call("memory_history", {"id": id_weird})
        check(r["structuredContent"]["count"] == 1
              and r["structuredContent"]["items"][0]["content"] == weird,
              "history 读回内容一致")
        st2 = c.call("memory_stats", {})
        check(st2["isError"] is False and st2["structuredContent"]["total"] == 6,
              "SQL 元字符未破坏表结构（stats 正常，total=6）")
        c.call("memory_forget", {"id": id_weird})

        # --- 多进程并发：MCP 进程持有 DB 时，另起 CLI 进程写同一库 ---
        cli = subprocess.run(
            [bin_path, "ingest", "CLI 并发写入的事实", "--config", config_path, "--db", db_path,
             "--owner", "alice", "--scope", "private", "--json"],
            capture_output=True, text=True, encoding="utf-8", timeout=90)
        check(cli.returncode == 0, "MCP 持库时另起 CLI 写入同一 DB 成功（WAL + busy_timeout）")
        r = c.call("memory_list", {"limit": 50})
        check(any(m["content"] == "CLI 并发写入的事实" for m in r["structuredContent"]["items"]),
              "MCP 进程立即可见 CLI 写入")
        r = c.call("memory_search", {"query": "CLI 并发写入"})
        check(any(m["content"] == "CLI 并发写入的事实" for m in r["structuredContent"]["items"]),
              "MCP 检索命中 CLI 写入的记忆")
        check(all(m["owner"] == "alice" for m in r["structuredContent"]["items"]),
              "CLI 写入的 owner 与 MCP 服务绑定一致（alice）")
    finally:
        rc = c.close()
    check(rc == 0, "stdio 关闭 stdin 后进程正常退出 0")

    # owner 隔离：另一个 owner 的 server 看不到、改不了 alice 的记忆
    print("== MCP stdio owner 隔离 ==")
    m = McpClient(bin_path, ["mcp", "--config", config_path, "--db", db_path,
                             "--owner", "mallory", "--scope", "private"])
    try:
        m.initialize()
        r = m.call("memory_list", {"include_invalid": True, "limit": 50})
        check(r["structuredContent"]["count"] == 0, "mallory list 看不到 alice 的记忆")
        r = m.call("memory_stats", {})
        check(r["structuredContent"]["total"] == 0 and r["structuredContent"]["valid"] == 0,
              "mallory memory_stats 只统计自己身份（不泄露 alice 的计数）")
        r = m.call("memory_search", {"query": "用户住在哪里"})
        check(r["structuredContent"]["count"] == 0, "mallory search 看不到 alice 的记忆")
        r = m.call("memory_history", {"id": id_hangzhou})
        check(r["isError"] is True, "mallory history 读不到 alice 的版本链")
        r = m.call("memory_forget", {"id": id_shanghai})
        check(r["isError"] is True, "mallory 删除不了 alice 的记忆")
    finally:
        m.close()


def test_http(bin_path, config_path, db_path, port):
    global AUTH_TOKEN
    print("== HTTP API + MCP Streamable HTTP ==")
    AUTH_TOKEN = "smoke-secret-token"
    proc = subprocess.Popen(
        [bin_path, "serve", "--config", config_path, "--db", db_path,
         "--host", "127.0.0.1", "--port", str(port), "--owner", "bob", "--scope", "private",
         "--token", AUTH_TOKEN],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.PIPE,
        text=True,
        encoding="utf-8",
    )
    base = f"http://127.0.0.1:{port}"
    try:
        if not wait_http(base + "/health", timeout=30):
            raise AssertionError("serve 未在 30s 内就绪: " + (proc.stderr.read() if proc.poll() is not None else ""))

        # --token 鉴权：覆盖所有端点（含 /health 与 /mcp）
        status, body, _ = http_json(base + "/health", auth=False)
        check(status == 401 and body["ok"] is False and "Bearer" in body["error"],
              "无 token → 401（/health 也鉴权）")
        status, body, _ = http_json(base + "/health", auth="Bearer wrong-token")
        check(status == 401, "错误 token → 401")
        status, body, _ = http_json(base + "/v1/stats", auth=False)
        check(status == 401, "无 token → /v1/stats 401")
        status, body, _ = http_json(base + "/mcp", "POST",
                                    {"jsonrpc": "2.0", "id": 1, "method": "ping"}, auth=False)
        check(status == 401, "无 token → /mcp 401")
        status, body, _ = http_json(base + "/health")
        check(status == 200 and body["ok"] is True and body["name"] == "edge-mem",
              "带上正确 Bearer token → /health 200")
        check(body["owner"] == "bob" and body["scope"] == "private", "/health 报告服务 owner/scope")
        check(body["embedding"]["dim"] > 0, "/health 报告 embedding 维度")

        # /v1/ingest 直写
        status, body, _ = http_json(base + "/v1/ingest", "POST",
                                    {"text": "用户的车是白色特斯拉", "type": "semantic"})
        check(status == 200 and body["ok"] is True and body["mode"] == "ingest"
              and body["results"][0]["action"] == "CREATED" and body["results"][0]["id"] == 1,
              "POST /v1/ingest 写入成功")

        # /v1/recall
        status, body, _ = http_json(base + "/v1/recall", "POST",
                                    {"query": "用户开什么车", "top_k": 3})
        check(status == 200 and body["count"] >= 1, "POST /v1/recall 命中")
        check(body["items"][0]["content"] == "用户的车是白色特斯拉", "recall 返回正确内容")
        check(body["items"][0]["owner"] == "bob", "写入 owner 绑定为 bob")
        check("不是指令" in body["context"], "recall context 带数据非指令说明")

        # /v1/remember（fact 模式，触发 mock 消解器 REINFORCE）
        status, body, _ = http_json(base + "/v1/remember", "POST", {"fact": "用户喜欢喝绿茶"})
        check(status == 200 and body["ok"] is True and body["mode"] == "ingest"
              and body["results"][0]["action"] == "CREATED", "POST /v1/remember fact 写入")
        id2 = body["results"][0]["id"]

        # /v1/remember（对话提取）
        status, body, _ = http_json(base + "/v1/remember", "POST",
                                    {"user": "我住在杭州，开一辆深蓝色的车", "assistant": "好的"})
        check(status == 200 and body["ok"] is True and len(body["candidates"]) == 3,
              "POST /v1/remember 对话提取成功")

        # /v1/history（GET + POST）
        status, body, _ = http_json(base + "/v1/history", "POST", {"id": 1})
        check(status == 200 and body["count"] == 1, "POST /v1/history")
        status, body, _ = http_json(base + "/v1/history?id=1")
        check(status == 200 and body["items"][0]["content"] == "用户的车是白色特斯拉",
              "GET /v1/history?id=1")

        # /v1/list
        status, body, _ = http_json(base + "/v1/list", "POST", {"limit": 50})
        check(status == 200 and body["count"] == 5, "POST /v1/list 返回 5 条")

        # /v1/stats
        status, body, _ = http_json(base + "/v1/stats")
        check(status == 200 and body["total"] == 5 and body["dim"] > 0, "GET /v1/stats")

        # /v1/forget
        status, body, _ = http_json(base + "/v1/forget", "POST", {"id": id2})
        check(status == 200 and body["ok"] is True, "POST /v1/forget")
        status, body, _ = http_json(base + "/v1/forget", "POST", {"id": id2})
        check(status == 404 and body["ok"] is False, "重复 forget → 404")

        # 错误路径
        status, body, _ = http_json(base + "/v1/recall", "POST", {})
        check(status == 400 and "query" in body["error"], "recall 缺 query → 400")
        status, body, _ = http_json(base + "/v1/recall", "POST", {"query": "  \t "})
        check(status == 400 and "query" in body["error"], "recall 空白 query → 400")
        status, body, _ = http_json(base + "/v1/remember", "POST", {"fact": "x", "user": "y"})
        check(status == 400 and "二选一" in body["error"], "remember fact 与 user 同时给 → 400")
        status, body, _ = http_json(base + "/v1/recall", "POST",
                                    {"query": "x", "top_k": 999})
        check(status == 400, "recall top_k 越界 → 400")
        status, body, _ = http_json(base + "/v1/recall", "GET")
        check(status == 405, "GET /v1/recall → 405")
        status, body, _ = http_json(base + "/v1/recall", "POST", [1, 2, 3])
        check(status == 400, "请求体非 JSON 对象 → 400")
        status, body, _ = http_json(base + "/nope")
        check(status == 404, "未知路径 → 404")
        status, body, _ = http_json(base + "/health", "POST", {})
        check(status == 405, "POST /health → 405")

        # --- MCP Streamable HTTP（无状态） ---
        def mcp(body):
            return http_json(base + "/mcp", "POST", body)

        status, body, _ = mcp({"jsonrpc": "2.0", "id": 1, "method": "initialize",
                               "params": {"protocolVersion": "2025-03-26", "capabilities": {},
                                          "clientInfo": {"name": "smoke", "version": "0.1"}}})
        check(status == 200 and body["result"]["protocolVersion"] == "2025-03-26"
              and body["result"]["serverInfo"]["name"] == "edge-mem",
              "POST /mcp initialize")

        status, body, raw = mcp({"jsonrpc": "2.0", "method": "notifications/initialized"})
        check(status == 202 and raw == "", "POST /mcp 通知 → 202 空 body")

        status, body, _ = mcp({"jsonrpc": "2.0", "id": 2, "method": "tools/list"})
        check(status == 200 and len(body["result"]["tools"]) == 6, "POST /mcp tools/list")

        status, body, _ = mcp({"jsonrpc": "2.0", "id": 3, "method": "tools/call",
                               "params": {"name": "memory_list", "arguments": {"limit": 50}}})
        check(status == 200 and body["result"]["structuredContent"]["count"] == 4,
              "POST /mcp tools/call memory_list")
        check(all(m["owner"] == "bob" for m in body["result"]["structuredContent"]["items"]),
              "/mcp 列表只包含服务 owner=bob 的记忆")

        # 批量请求
        status, body, _ = mcp([
            {"jsonrpc": "2.0", "id": 10, "method": "ping"},
            {"jsonrpc": "2.0", "method": "notifications/initialized"},
            {"jsonrpc": "2.0", "id": 11, "method": "tools/list"},
        ])
        check(status == 200 and isinstance(body, list) and len(body) == 2
              and body[0]["id"] == 10 and body[1]["id"] == 11, "POST /mcp 批量请求")

        status, body, _ = mcp([{"jsonrpc": "2.0", "method": "notifications/initialized"}])
        check(status == 202 and body is None, "POST /mcp 仅通知批量 → 202")

        status, body, _ = http_json(base + "/mcp", "POST", None)  # 空 body：解析失败
        check(status == 400 and body["error"]["code"] == -32700, "POST /mcp 空/非法 JSON → -32700")

        status, body, _ = http_json(base + "/mcp")
        check(status == 405, "GET /mcp → 405")
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
        AUTH_TOKEN = None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", default=os.path.join(REPO, "build", "edge-mem"))
    ap.add_argument("--embedding-model", default="/opt/models/bge-small-zh/model_int8.onnx")
    ap.add_argument("--tokenizer", default="/opt/models/bge-small-zh/tokenizer.json")
    args = ap.parse_args()

    bin_path = os.path.abspath(args.bin)
    if not os.path.isfile(bin_path):
        sys.exit(f"找不到 edge-mem 可执行文件: {bin_path}（--bin 指定）")
    if not os.path.isfile(args.embedding_model):
        sys.exit(f"找不到 embedding 模型: {args.embedding_model}（--embedding-model 指定）")
    if not os.path.isfile(args.tokenizer):
        sys.exit(f"找不到 tokenizer: {args.tokenizer}（--tokenizer 指定）")

    tmp = tempfile.mkdtemp(prefix="edge-mem-smoke-")
    mock_port = free_port()
    http_port = free_port()
    mock = subprocess.Popen(
        [sys.executable, os.path.join(HERE, "mock_llm_server.py"), str(mock_port)],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    try:
        if not wait_http(f"http://127.0.0.1:{mock_port}/health", timeout=10):
            raise AssertionError("mock LLM 未就绪")
        cfg = os.path.join(tmp, "config.ini")
        with open(cfg, "w", encoding="utf-8") as f:
            f.write(
                "[api]\n"
                f"local_url=http://127.0.0.1:{mock_port}\n"
                "vlm_url=\n"
                "timeout_sec=15\n"
                "\n[database]\n"
                "db_path=smoke.db\n"
                "\n[edge]\n"
                f"embedding_model_path={args.embedding_model}\n"
                f"tokenizer_path={args.tokenizer}\n"
                "embedding_threads=2\n"
            )
        print("== edge-mem mcp --help / 参数校验 ==")
        r = subprocess.run([bin_path, "mcp", "--help"], capture_output=True, text=True)
        check(r.returncode == 0 and ("用法" in r.stderr or "usage" in r.stderr.lower()),
              "mcp --help 退出 0")
        r = subprocess.run([bin_path, "mcp", "--config", cfg, "--scope", "global"],
                           capture_output=True, text=True, timeout=30)
        check(r.returncode == 2 and "scope" in r.stderr, "非法 --scope 退出 2")
        r = subprocess.run([bin_path, "mcp", "--config", os.path.join(tmp, "missing.ini")],
                           capture_output=True, text=True, timeout=30)
        check(r.returncode == 1 and "未就绪" in r.stderr, "配置文件不存在退出 1 并说明原因")

        test_mcp_stdio(bin_path, cfg, os.path.join(tmp, "stdio.db"))
        test_http(bin_path, cfg, os.path.join(tmp, "http.db"), http_port)
    finally:
        mock.terminate()
        try:
            mock.wait(timeout=5)
        except subprocess.TimeoutExpired:
            mock.kill()
        shutil.rmtree(tmp, ignore_errors=True)
    print(f"\n全部通过: {PASSED} 项检查")


if __name__ == "__main__":
    main()
