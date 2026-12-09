#!/usr/bin/env python3
"""Ask one model every task of tasks.py through llama-server and keep the
answers.

  run.py --server BIN --model FILE --src TREE --out DIR [--threads N]

Greedy decoding (temperature 0, fixed seed), at most 768 new tokens, a 4096
token context, the chat template from the GGUF. Writes DIR/<task>.txt and
DIR/run.json with the timings llama-server reports for every task.
"""
import argparse
import json
import os
import subprocess
import sys
import time
import urllib.request

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import code as codemod  # noqa: E402
from tasks import AMAE_PRE, C_PRE, DIFF_PRE, LISP_PRE, TASKS  # noqa: E402

PORT = 18080
SYSTEM = "You are a careful systems programmer. Answer with code only, in one fenced code block."


def lang_of(t):
    """The language of the code a task changes: c, lisp, amae or make."""
    if t["kind"] != "diff":
        return t["kind"]
    ext = t["file"].rsplit(".", 1)[-1] if "." in t["file"] else "make"
    return {"c": "c", "lisp": "lisp", "amae": "amae", "make": "make"}[ext]


def prompt_of(t, src):
    kind = lang_of(t)
    pre = {"c": C_PRE, "lisp": LISP_PRE, "amae": AMAE_PRE, "make": "You are changing the Makefile of a "
           "research operating system."}[kind]
    parts = [pre]
    if t["file"] and t["show"]:
        text = open(os.path.join(src, t["file"])).read()
        for n in t["show"]:
            line, body = codemod.show(text, n, kind)
            parts.append(f"From {t['file']} (line {line}):\n```\n{body}\n```")
    parts.append("Task: " + t["ask"])
    if t["kind"] == "diff":
        parts.append(DIFF_PRE)
    elif kind == "c":
        parts.append("Answer with the complete C function (and any static helper it needs) in one ```c block.")
    elif kind == "lisp":
        parts.append("Answer with the complete defun in one ```lisp block.")
    else:
        parts.append("Answer with the complete ritual, from its `ritual` line to its `end`, in one ``` block.")
    return "\n\n".join(parts)


def post(path, body, timeout=1800):
    req = urllib.request.Request(f"http://127.0.0.1:{PORT}{path}", data=json.dumps(body).encode(),
                                 headers={"Content-Type": "application/json"})
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return json.load(r)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--server", required=True)
    ap.add_argument("--model", required=True)
    ap.add_argument("--src", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--threads", type=int, default=4)
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    srv = subprocess.Popen([a.server, "-m", a.model, "-c", "4096", "-t", str(a.threads), "--port", str(PORT),
                            "--jinja", "--no-webui", "-np", "1", "--seed", "1", "--load-mode", "none"],
                           stdout=open(os.path.join(a.out, "server.log"), "w"), stderr=subprocess.STDOUT)
    try:
        for _ in range(600):
            try:
                with urllib.request.urlopen(f"http://127.0.0.1:{PORT}/health", timeout=5) as r:
                    if json.load(r).get("status") == "ok":
                        break
            except Exception:
                pass
            if srv.poll() is not None:
                sys.exit("llama-server exited")
            time.sleep(1)
        runs = {}
        for t in TASKS:
            p = prompt_of(t, a.src)
            t0 = time.time()
            r = post("/v1/chat/completions", {
                "messages": [{"role": "system", "content": SYSTEM}, {"role": "user", "content": p}],
                "temperature": 0, "seed": 1, "max_tokens": 768,
                "chat_template_kwargs": {"enable_thinking": False}})
            dt = time.time() - t0
            text = r["choices"][0]["message"].get("content") or ""
            open(os.path.join(a.out, t["id"] + ".txt"), "w").write(text)
            open(os.path.join(a.out, t["id"] + ".prompt"), "w").write(p)
            tm = r.get("timings", {})
            runs[t["id"]] = dict(seconds=round(dt, 2), prompt_n=tm.get("prompt_n"), predicted_n=tm.get("predicted_n"),
                                 prompt_per_second=tm.get("prompt_per_second"),
                                 predicted_per_second=tm.get("predicted_per_second"))
            print(t["id"], runs[t["id"]], flush=True)
        # peak resident memory of the server: weights (read, not mapped), the
        # 4096-token KV cache and the compute buffers
        hwm = [ln for ln in open(f"/proc/{srv.pid}/status") if ln.startswith("VmHWM")][0]
        runs["_peak_rss_mib"] = round(int(hwm.split()[1]) / 1024)
        json.dump(runs, open(os.path.join(a.out, "run.json"), "w"), indent=1)
    finally:
        srv.terminate()
        srv.wait()


if __name__ == "__main__":
    main()
