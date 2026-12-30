#!/usr/bin/env python3
"""edge-mem CLI 回归冒烟（自带 mock OpenAI 服务，不需要真实 4B LLM / GPU）。

用法:
  python3 test/scripts/cli_smoke.py [--bin build/edge-mem]
                           [--embedding-model /opt/models/bge-small-zh/model_int8.onnx]
                           [--tokenizer /opt/models/bge-small-zh/tokenizer.json]

覆盖：doctor / remember 两轮（CREATE → SUPERSEDE）/ history / list / recall（类型特化与 --flat）/
      治理过滤与 owner-scope / --db 覆盖 / export / import（空库恢复、重复导入、非空库重排 id、
      owner 覆盖、dry-run、特殊字符往返、坏文件全回滚）/ remove 批量删除 + dry-run /
      失败路径（空 embedding、embed_model 失配、LLM 不可达、配置缺失、参数错误）。
退出码 0 = 全部通过。
"""
import argparse
import json
import os
import shutil
import socket
import sqlite3
import subprocess
import sys
import tempfile
import time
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


def wait_http(url, timeout=15):
    deadline = time.time() + timeout
    while time.time() < deadline:
        try:
            with urllib.request.urlopen(url, timeout=2) as r:
                if r.status == 200:
                    return True
        except Exception:
            pass
        time.sleep(0.1)
    return False


class Cli:
    def __init__(self, bin_path, cwd):
        self.bin = bin_path
        self.cwd = cwd

    def run(self, *args, timeout=120, env_extra=None):
        env = dict(os.environ)
        if env_extra:
            env.update(env_extra)
        return subprocess.run([self.bin] + list(args), cwd=self.cwd, capture_output=True,
                              text=True, encoding="utf-8", errors="replace",
                              timeout=timeout, env=env)

    def ok(self, *args, **kw):
        r = self.run(*args, **kw)
        if r.returncode != 0:
            raise AssertionError(f"command failed ({r.returncode}): {args}\nstdout={r.stdout}\nstderr={r.stderr}")
        return r

    def json(self, *args, **kw):
        r = self.ok(*args, "--json", **kw)
        try:
            return json.loads(r.stdout)
        except ValueError as e:
            raise AssertionError(f"stdout not JSON: {e}\nstdout={r.stdout[:500]}\nstderr={r.stderr[:500]}")


def write_config(path, mock_port, model, tokenizer, db_path="cli.db", timeout_sec=20):
    with open(path, "w", encoding="utf-8") as f:
        f.write(
            "[api]\n"
            f"local_url=http://127.0.0.1:{mock_port}\n"
            "vlm_url=\n"
            f"timeout_sec={timeout_sec}\n"
            "\n[database]\n"
            f"db_path={db_path}\n"
            "\n[edge]\n"
            f"embedding_model_path={model}\n"
            f"tokenizer_path={tokenizer}\n"
            "embedding_threads=2\n"
        )


def read_jsonl(path):
    lines = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if line:
                lines.append(json.loads(line))
    return lines


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", default=os.path.join(REPO, "build", "edge-mem"))
    ap.add_argument("--embedding-model", default="/opt/models/bge-small-zh/model_int8.onnx")
    ap.add_argument("--tokenizer", default="/opt/models/bge-small-zh/tokenizer.json")
    args = ap.parse_args()

    bin_path = os.path.abspath(args.bin)
    if not os.path.isfile(bin_path):
        sys.exit(f"找不到 edge-mem 可执行文件: {bin_path}（--bin 指定）")
    for p in (args.embedding_model, args.tokenizer):
        if not os.path.isfile(p):
            sys.exit(f"找不到模型文件: {p}")

    tmp = tempfile.mkdtemp(prefix="edge-mem-cli-")
    mock_port = free_port()
    mock = subprocess.Popen(
        [sys.executable, os.path.join(HERE, "mock_llm_server.py"), str(mock_port)],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        if not wait_http(f"http://127.0.0.1:{mock_port}/health"):
            raise AssertionError("mock LLM 未就绪")
        cfg = os.path.join(tmp, "edge-mem-test.ini")
        write_config(cfg, mock_port, args.embedding_model, args.tokenizer)
        cli = Cli(bin_path, tmp)

        print("== doctor ==")
        doc = cli.json("doctor", "--config", cfg)
        check(doc["embedding"]["ready"] is True, "doctor: embedding ready")
        check(doc["db"]["ready"] is True and doc["config"]["loaded"] is True, "doctor: DB/配置就绪")
        check(doc["llm"]["probe_ok"] is True, "doctor: LLM 探活成功")

        print("== remember（第一轮 → CREATE，第二轮 → SUPERSEDE）==")
        r1 = cli.json("remember", "--config", cfg, "--user", "我住在杭州，开一辆深蓝色的车", "--assistant", "好的")
        check(r1["ok"] is True and len(r1["candidates"]) == 3, "remember1 提取 3 条候选")
        check([x["action"] for x in r1["results"]] == ["CREATED"] * 3, "remember1 三条 CREATED")
        check([x["id"] for x in r1["results"]] == [1, 2, 3], "remember1 id 为 1,2,3")
        r2 = cli.json("remember", "--config", cfg, "--user", "我搬到上海了，车也换成红色的", "--assistant", "好的")
        check(r2["ok"] is True and len(r2["candidates"]) == 2, "remember2 提取 2 条候选")
        check([x["action"] for x in r2["results"]] == ["SUPERSEDED"] * 2, "remember2 触发两条 SUPERSEDED")
        check([x["id"] for x in r2["results"]] == [4, 5], "remember2 新版本 id 为 4,5")

        print("== history / list / recall ==")
        h1 = cli.json("history", "1", "--config", cfg)
        check([x["id"] for x in h1["items"]] == [1, 4], "history 1 版本链 [1,4]")
        check(h1["items"][0]["valid"] is False and h1["items"][0]["superseded_by"] == 4, "旧版本失效并指向新版本")
        check(h1["items"][1]["content"] == "用户住在上海" and h1["items"][1]["valid"] is True, "新版本有效且为上海")
        lst = cli.json("list", "--config", cfg)
        check(lst["count"] == 3, "list 默认只含有效（3 条）")
        lst_all = cli.json("list", "--invalid", "--config", cfg)
        check(lst_all["count"] == 5, "list --invalid 含失效（5 条）")
        rec = cli.json("recall", "用户住在哪里", "--top", "3", "--config", cfg)
        check(rec["typed"] is True, "recall 默认走类型特化")
        check(rec["items"][0]["content"] == "用户住在上海", "recall 首条为最新值（上海）")
        check(all(m["content"] != "用户住在杭州" for m in rec["items"]), "recall 默认不返回旧值")
        rec_flat = cli.json("recall", "用户住在哪里", "--flat", "--history", "--top", "10", "--config", cfg)
        check(rec_flat["typed"] is False, "recall --flat 关闭类型特化")
        check(any(m["content"] == "用户住在杭州" for m in rec_flat["items"]), "recall --flat --history 含旧值")
        human = cli.ok("recall", "用户住在哪里", "--top", "2", "--config", cfg).stdout
        check("用户住在上海" in human, "recall 人类可读输出中文直出")

        print("== 治理过滤 / owner-scope ==")
        ing = cli.json("ingest", "团队共享车库在 3 号楼", "--type", "semantic", "--owner", "system",
                       "--scope", "shared", "--authority", "observed", "--config", cfg)
        check(ing["action"] in ("CREATED", "REINFORCED", "UPDATED"), "ingest owner=system scope=shared 成功")
        rsys = cli.json("recall", "车库在哪里", "--owner", "system", "--scope", "shared", "--config", cfg)
        check(rsys["items"][0]["owner"] == "system" and rsys["items"][0]["scope"] == "shared", "按 system/shared 能召回共享记忆")
        rdef = cli.json("recall", "车库在哪里", "--owner", "user", "--scope", "private", "--config", cfg)
        check(all(m["owner"] != "system" for m in rdef["items"]),
              "owner=user scope=private 过滤掉 system 记忆")
        rscope = cli.json("recall", "车库在哪里", "--owner", "user", "--scope", "shared", "--config", cfg)
        check(len(rscope["items"]) == 0, "owner=user scope=shared 看不到 system 记录")
        st = cli.json("stats", "--config", cfg)
        check(st["total"] == 6 and st["valid"] == 4 and st["invalid"] == 2, "stats: total=6 valid=4 invalid=2")
        check(st["dim"] > 0 and st["embed_model"] != "", "stats 报告 embedding 模型/维度")

        print("== 全局选项任意位置 / --db 覆盖 ==")
        st_pos = cli.json("stats", "--config", cfg, "--db", os.path.join(tmp, "cli.db"))
        check(st_pos["total"] == 6, "--db/--config 放在命令后仍生效")
        ov_db = os.path.join(tmp, "override.db")
        ov = cli.json("ingest", "独立库里的记忆", "--config", cfg, "--db", ov_db)
        check(ov["action"] == "CREATED" and os.path.isfile(ov_db), "--db 覆盖写入新库")
        check(cli.json("stats", "--config", cfg, "--db", ov_db)["total"] == 1, "新库只有 1 条")
        check(cli.json("stats", "--config", cfg)["total"] == 6, "原库未被影响")

        print("== export ==")
        exp_file = os.path.join(tmp, "export.jsonl")
        e1 = cli.json("export", exp_file, "--config", cfg)
        check(e1["ok"] is True and e1["count"] == 6 and e1["file"] == exp_file, "export 摘要 count=6")
        lines = read_jsonl(exp_file)
        header, records = lines[0], lines[1:]
        check(header["format"] == "edge-mem-export" and header["version"] == 1, "导出首行为格式表头")
        check(header["count"] == 6 and header["embed_model"] == st["embed_model"] and header["dim"] == st["dim"],
              "表头携带 count / embedding 模型 / 维度")
        check(len(records) == 6, "导出 6 条记录（含失效版本）")
        check(records[0]["id"] == 1 and records[0]["content"] == "用户住在杭州"
              and records[0]["valid"] is False and records[0]["valid_until"] != ""
              and records[0]["superseded_by"] == 4, "记录含失效标记/版本链（id=1 → superseded_by=4）")
        check(records[3]["id"] == 4 and records[3]["supersedes"] == 1 and records[3]["valid"] is True,
              "新版本记录含 supersedes=1（id=4）")
        # 输出到 stdout + 过滤
        r_stdout = cli.ok("export", "-", "--valid-only", "--config", cfg)
        out_lines = [json.loads(l) for l in r_stdout.stdout.splitlines() if l.strip()]
        check(out_lines[0]["count"] == 4 and out_lines[0].get("valid_only") is True, "export - --valid-only 仅 4 条有效")
        check(all(r["valid"] is True for r in out_lines[1:]) and len(out_lines) == 5, "stdout JSONL 只含有效记录")
        check("已导出" in r_stdout.stderr, "stdout 导出时摘要写 stderr（不污染 JSONL）")
        sys_file = os.path.join(tmp, "export_system.jsonl")
        es = cli.json("export", sys_file, "--owner", "system", "--scope", "shared", "--config", cfg)
        check(es["count"] == 1 and read_jsonl(sys_file)[1]["owner"] == "system", "export 按 owner/scope 过滤")

        print("== import：空库原样恢复 ==")
        imp_db = os.path.join(tmp, "imported.db")
        i1 = cli.json("import", exp_file, "--config", cfg, "--db", imp_db)
        check(i1["ok"] is True and i1["imported"] == 6 and i1["skipped"] == 0
              and i1["preserve_ids"] is True, "空库 import：6 条全部导入并保留 id")
        st_i = cli.json("stats", "--config", cfg, "--db", imp_db)
        check(st_i["total"] == 6 and st_i["valid"] == 4 and st_i["invalid"] == 2, "导入后 stats 与原库一致")
        hi = cli.json("history", "1", "--config", cfg, "--db", imp_db)
        check([x["id"] for x in hi["items"]] == [1, 4], "导入后 history 1 版本链仍为 [1,4]")
        check(hi["items"][1]["content"] == "用户住在上海", "导入后版本内容一致")
        ri = cli.json("recall", "用户住在哪里", "--top", "3", "--config", cfg, "--db", imp_db)
        check(ri["items"][0]["content"] == "用户住在上海", "导入后可检索到上海")
        check(all(m["content"] != "用户住在杭州" for m in ri["items"]), "导入后默认检索不返回旧值")
        i2 = cli.json("import", exp_file, "--config", cfg, "--db", imp_db)
        check(i2["imported"] == 0 and i2["skipped"] == 6
              and cli.json("stats", "--config", cfg, "--db", imp_db)["total"] == 6,
              "重复 import 幂等（0 导入 / 6 跳过）")

        print("== import：非空库重排 id + 重映射版本链 ==")
        i3 = cli.json("import", exp_file, "--config", cfg, "--db", ov_db)
        check(i3["imported"] == 6 and i3["preserve_ids"] is False
              and i3["target_count_after"] == 7, "非空库 import：重排 id，总数 7")
        ov_all = cli.json("list", "--invalid", "--limit", "50", "--config", cfg, "--db", ov_db)
        check(ov_all["count"] == 7, "非空库导入后 7 条")
        hi2 = cli.json("history", "2", "--config", cfg, "--db", ov_db)
        check([x["id"] for x in hi2["items"]] == [2, 5]
              and hi2["items"][0]["content"] == "用户住在杭州"
              and hi2["items"][1]["content"] == "用户住在上海",
              "非空库导入后旧 id=1 映射到 2，版本链 [2,5] 完整")
        check(hi2["items"][0]["superseded_by"] == 5 and hi2["items"][1]["supersedes"] == 2,
              "重排后 superseded_by/supersedes 双向重映射")
        r_ov = cli.json("recall", "用户住在哪里", "--top", "3", "--config", cfg, "--db", ov_db)
        check(r_ov["items"][0]["content"] == "用户住在上海", "非空库导入后可检索")

        print("== import：owner/scope 覆盖、dry-run ==")
        bob_db = os.path.join(tmp, "bob.db")
        ib = cli.json("import", exp_file, "--owner", "bob", "--scope", "shared", "--config", cfg, "--db", bob_db)
        check(ib["imported"] == 6, "import --owner bob --scope shared")
        bob_all = cli.json("list", "--invalid", "--limit", "50", "--owner", "bob", "--scope", "shared",
                           "--config", cfg, "--db", bob_db)
        check(bob_all["count"] == 6 and all(m["owner"] == "bob" and m["scope"] == "shared"
                                            for m in bob_all["items"]), "覆盖后的 owner/scope 生效")
        dry_db = os.path.join(tmp, "dry.db")
        idry = cli.json("import", exp_file, "--dry-run", "--config", cfg, "--db", dry_db)
        check(idry["dry_run"] is True and idry["records"] == 6 and idry["preserve_ids"] is True, "import --dry-run 只报告")
        check(cli.json("stats", "--config", cfg, "--db", dry_db)["total"] == 0, "dry-run 未写入任何记录")

        print("== 特殊字符 / 换行 / SQL 元字符 经 export→import 完整往返 ==")
        sp_db = os.path.join(tmp, "special.db")
        weird = "备注：\"双引号\" '单引号' 反斜杠\\ 换行\n第二行 '); DROP TABLE memory;-- emoji 🚗"
        cli.ok("ingest", weird, "--config", cfg, "--db", sp_db, "--json")
        sp_exp = os.path.join(tmp, "special.jsonl")
        cli.ok("export", sp_exp, "--config", cfg, "--db", sp_db, "--json")
        sp_imp = os.path.join(tmp, "special2.db")
        sp_sum = cli.json("import", sp_exp, "--config", cfg, "--db", sp_imp)
        check(sp_sum["imported"] == 1, "特殊字符记录导入")
        sp_items = cli.json("list", "--invalid", "--limit", "10", "--config", cfg, "--db", sp_imp)["items"]
        check(len(sp_items) == 1 and sp_items[0]["content"] == weird, "特殊字符/换行/SQL 元字符逐字节往返")
        check(cli.json("stats", "--config", cfg, "--db", sp_imp)["total"] == 1, "表结构未被 SQL 元字符破坏")

        print("== import：坏文件整份回滚 ==")
        bad = os.path.join(tmp, "bad.jsonl")
        with open(bad, "w", encoding="utf-8") as f:
            f.write(json.dumps({"format": "edge-mem-export", "version": 1}) + "\n")
            f.write(json.dumps({"id": 1, "type": "semantic", "content": "合法的一条"}, ensure_ascii=False) + "\n")
            f.write(json.dumps({"id": 2, "type": "bogus", "content": "非法类型"}, ensure_ascii=False) + "\n")
        rot_db = os.path.join(tmp, "rollback.db")
        rbad = cli.run("import", bad, "--config", cfg, "--db", rot_db)
        check(rbad.returncode == 1 and "type 非法" in rbad.stderr, "含非法记录的文件报错退出 1")
        check(cli.json("stats", "--config", cfg, "--db", rot_db)["total"] == 0, "失败时整份回滚（0 条写入）")
        badjson = os.path.join(tmp, "badjson.jsonl")
        with open(badjson, "w", encoding="utf-8") as f:
            f.write("{not json}\n")
        check(cli.run("import", badjson, "--config", cfg, "--db", rot_db).returncode == 1, "非 JSON 行退出 1")
        check(cli.run("import", os.path.join(tmp, "missing.jsonl"), "--config", cfg, "--db", rot_db).returncode == 1,
              "文件不存在退出 1")
        check(cli.run("import", exp_file, "--db", rot_db).returncode == 1, "缺少 config（embedding 未配置）退出 1")
        check(cli.run("import", "--config", cfg, "--db", rot_db).returncode == 2, "import 缺文件参数退出 2")

        print("== remove 批量删除 + dry-run ==")
        for text, sess in (("会话一记忆甲", "sA"), ("会话一记忆乙", "sA"), ("会话二记忆", "sB")):
            cli.ok("ingest", text, "--owner", "tmpuser", "--scope", "private", "--session", sess,
                   "--config", cfg, "--json")
        before = cli.json("stats", "--config", cfg)["total"]
        check(before == 9, "批量删除前 total=9")
        rm_dry = cli.json("remove", "--session", "sA", "--dry-run", "--config", cfg)
        check(rm_dry["dry_run"] is True and rm_dry["matched"] == 2, "remove --dry-run 匹配 2 条且不删除")
        check(cli.json("stats", "--config", cfg)["total"] == 9, "dry-run 后总数不变")
        rm1 = cli.json("remove", "--session", "sA", "--config", cfg)
        check(rm1["ok"] is True and rm1["deleted"] == 2 and rm1["vacuumed"] is True, "按 session 删除 2 条并 VACUUM")
        left = cli.json("list", "--invalid", "--limit", "50", "--owner", "tmpuser", "--config", cfg)
        check(left["count"] == 1 and left["items"][0]["source_session"] == "sB", "仅剩 sB 的记录")
        rm2 = cli.json("remove", "--owner", "tmpuser", "--config", cfg)
        check(rm2["deleted"] == 1, "按 owner 删除剩余 1 条")
        check(cli.json("list", "--invalid", "--limit", "50", "--owner", "tmpuser", "--config", cfg)["count"] == 0,
              "tmpuser 已清空")
        rm3 = cli.json("remove", "--owner", "user", "--scope", "private", "--db", imp_db, "--config", cfg)
        check(rm3["deleted"] == 5, "按 owner=user scope=private 批量删除 5 条（含失效版本）")
        st_after = cli.json("stats", "--config", cfg, "--db", imp_db)
        check(st_after["total"] == 1 and st_after["semantic"] == 1, "共享的 system 记忆保留（剩 1 条）")
        check(cli.run("remove", "--scope", "shared", "--config", cfg).returncode == 2, "只给 --scope 拒绝批量删除（退出 2）")
        check(cli.run("remove", "--dry-run", "--config", cfg).returncode == 2, "无条件批量删除被拒绝（退出 2）")
        single = cli.json("remove", "3", "--config", cfg)
        check(single["ok"] is True and single["id"] == 3, "原有单条 remove <id> 仍可用")
        check(cli.run("remove", "999999", "--config", cfg).returncode == 1, "删除不存在的 id 退出 1")

        print("== 失败路径 ==")
        bad_cfg = os.path.join(tmp, "bad.ini")
        write_config(bad_cfg, mock_port, "", "", db_path="bad.db")
        d_bad = cli.run("doctor", "--config", bad_cfg, "--json")
        check(d_bad.returncode == 1 and json.loads(d_bad.stdout)["embedding"]["ready"] is False,
              "空 embedding：doctor 退出 1")
        r_bad = cli.run("recall", "x", "--config", bad_cfg)
        check(r_bad.returncode == 1 and "store 未就绪" in r_bad.stderr, "空 embedding：recall 退出 1 并说明原因")

        mm_db = os.path.join(tmp, "mismatch.db")
        shutil.copyfile(os.path.join(tmp, "cli.db"), mm_db)
        con = sqlite3.connect(mm_db)
        con.execute("UPDATE memory SET embed_model='other-model.onnx' WHERE id=1")
        con.commit()
        con.close()
        mm_cfg = os.path.join(tmp, "mismatch.ini")
        write_config(mm_cfg, mock_port, args.embedding_model, args.tokenizer, db_path="mismatch.db")
        d_mm = cli.run("doctor", "--config", mm_cfg, "--json")
        check(d_mm.returncode == 1 and json.loads(d_mm.stdout)["embedding"]["ready"] is False,
              "embed_model 失配：doctor 退出 1")

        ld_cfg = os.path.join(tmp, "llmdown.ini")
        write_config(ld_cfg, free_port(), args.embedding_model, args.tokenizer, db_path="llmdown.db", timeout_sec=3)
        r_ld = cli.run("remember", "--config", ld_cfg, "--user", "我住在杭州", "--assistant", "好", "--json")
        ld = json.loads(r_ld.stdout) if r_ld.stdout.strip() else {}
        check(r_ld.returncode == 1 and ld.get("ok") is False and ld.get("error")
              and ld.get("results") == [], "LLM 不可达：remember 退出 1，结构化 ok=false + error + 空 results")
        w_ld = cli.run("ingest", "LLM 不可达时直写仍可用", "--config", ld_cfg, "--json")
        check(w_ld.returncode == 0 and json.loads(w_ld.stdout)["action"] == "CREATED",
              "LLM 不可达时 ingest 直写仍可用")

        check(cli.run("stats", "--config", os.path.join(tmp, "missing.ini")).returncode == 1, "配置文件不存在退出 1")
        check(cli.run("mcp", "--scope", "bogus").returncode == 2, "mcp 非法 --scope 退出 2")
        check(cli.run("export", os.path.join(tmp, "no-such-dir", "x", "out.jsonl"), "--config", cfg).returncode == 1,
              "export 写入不存在目录失败退出 1")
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
