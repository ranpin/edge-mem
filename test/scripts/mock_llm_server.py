#!/usr/bin/env python3
"""本地 mock OpenAI 兼容服务（供 MCP / HTTP / CLI 冒烟测试用，无 GPU、无需真实 4B LLM）。

用法: python3 test/scripts/mock_llm_server.py [port]
实现 GET /health 与 POST /v1/chat/completions；按 prompt 关键字返回固定的
提取（memory-extraction module）与消解（消解器）JSON，其余请求返回普通文本。
"""
import json
import re
import sys
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

PORT = int(sys.argv[1]) if len(sys.argv) > 1 else 18099


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def _send(self, code, obj):
        body = json.dumps(obj, ensure_ascii=False).encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        if self.path == "/health":
            self._send(200, {"status": "ok"})
        else:
            self._send(404, {"error": "not found"})

    def do_POST(self):
        if self.path != "/v1/chat/completions":
            self._send(404, {"error": "not found"})
            return
        n = int(self.headers.get("Content-Length", "0"))
        req = json.loads(self.rfile.read(n).decode("utf-8"))
        prompt = "\n".join(
            m.get("content", "") if isinstance(m.get("content"), str) else ""
            for m in req.get("messages", [])
        )
        if "memory-extraction module" in prompt:
            if "上海" in prompt and "红色" in prompt:
                facts = [
                    {"text": "用户住在上海", "type": "semantic", "owner": "user", "scope": "private"},
                    {"text": "用户喜欢红色的车", "type": "semantic", "owner": "user", "scope": "private"},
                ]
            elif "杭州" in prompt:
                facts = [
                    {"text": "用户住在杭州", "type": "semantic", "owner": "user", "scope": "private"},
                    {"text": "用户喜欢深蓝色的车", "type": "semantic", "owner": "user", "scope": "private"},
                ]
                if "香菜" in prompt:
                    facts.append({"text": "用户不吃香菜", "type": "semantic", "owner": "user", "scope": "private"})
                else:
                    facts.append({"text": "用户家的 WiFi 密码是 abc12345", "type": "semantic", "owner": "user", "scope": "private"})
            elif "上次" in prompt:
                facts = [{"text": "用户上次是 2026 年 8 月去保养的车", "type": "episodic", "owner": "user", "scope": "private"}]
            else:
                facts = []
            content = json.dumps(facts, ensure_ascii=False)
        elif "消解器" in prompt:
            cm = re.search(r"候选记忆：「(.*?)」", prompt)
            cand = cm.group(1) if cm else ""
            pairs = [(int(i), t) for i, t in re.findall(r"\[id=(\d+)\]「(.*?)」", prompt)]
            tid = 0
            act = "NOOP"
            if "上海" in cand:
                for i, t in pairs:
                    if "杭州" in t:
                        tid, act = i, "SUPERSEDE"
                        break
            elif "红色" in cand:
                for i, t in pairs:
                    if "深蓝色" in t:
                        tid, act = i, "SUPERSEDE"
                        break
            elif "香菜" in cand and "不吃香菜" not in cand:
                for i, t in pairs:
                    if "不吃香菜" in t:
                        tid, act = i, "SUPERSEDE"
                        break
            if act == "NOOP":
                # 近重复（同一事实换个说法）→ REINFORCE；其余新事实返回未知动作，
                # 由消解器回退 CREATE（mock 专用，真实 4B 由模型自行判断）
                for i, t in pairs:
                    if cand == t or (len(cand) >= 4 and cand in t) or (len(t) >= 4 and t in cand):
                        tid, act = i, "REINFORCE"
                        break
                if act == "NOOP":
                    act = "CREATE"
            content = json.dumps({"action": act, "target_id": tid}, ensure_ascii=False)
        else:
            content = "好的，已记下。"
        self._send(200, {
            "id": "mock",
            "object": "chat.completion",
            "model": req.get("model", "mock"),
            "choices": [{
                "index": 0,
                "message": {"role": "assistant", "content": content},
                "finish_reason": "stop",
            }],
            "usage": {"prompt_tokens": 1, "completion_tokens": 1, "total_tokens": 2},
        })


if __name__ == "__main__":
    print(f"mock llm on :{PORT}", flush=True)
    ThreadingHTTPServer(("127.0.0.1", PORT), Handler).serve_forever()
