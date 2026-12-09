#!/usr/bin/env python3
"""Turn the measurement results into the table of docs/models.md.

  report.py RESULTS_DIR PINS_JSON > table.md

Per model: family, file size, peak resident memory of llama-server with a
4096-token context (weights read, not mapped), prompt and generation speed of
llama-bench at 2 and 4 threads, and the task score (applied / built / passed
of 20), plus the per-kind pass counts.
"""
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from tasks import TASKS  # noqa: E402


def main():
    res, pins = sys.argv[1], json.load(open(sys.argv[2]))
    cands = json.load(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "candidates.json")))
    rows = []
    for c in cands:
        d = os.path.join(res, c["id"])
        if not os.path.exists(os.path.join(d, "score.json")):
            continue
        bench = json.load(open(os.path.join(d, "bench.json")))
        sp = {}
        for b in bench:
            key = ("pp" if b["n_prompt"] else "tg") + str(b["n_threads"])
            sp[key] = b["avg_ts"]
        run = json.load(open(os.path.join(d, "run.json")))
        sc = json.load(open(os.path.join(d, "score.json")))
        kinds = {}
        for t in TASKS:
            kinds.setdefault(t["kind"], 0)
            kinds[t["kind"]] += sc["tasks"][t["id"]]["passes"]
        secs = sum(v["seconds"] for k, v in run.items() if not k.startswith("_"))
        p = pins[c["id"]]
        rows.append((c, p, sp, run["_peak_rss_mib"], sc["total"], kinds, secs))
    print("| Model | Family | Quant, MiB | Peak RSS, MiB | pp t2 / t4, tok/s | tg t2 / t4, tok/s | "
          "applied / built / passed | C, Lisp, Amae, diff passed | 20 tasks, s |")
    print("|---|---|---|---|---|---|---|---|---|")
    for c, p, sp, rss, tot, kinds, secs in rows:
        q = c["file"].rsplit("-", 1)[-1].replace(".gguf", "").upper().replace("Q", "Q", 1)
        print(f"| {c['id']} | {c['family']} | {q}, {p['size'] // 2**20} | {rss} | "
              f"{sp['pp2']:.0f} / {sp['pp4']:.0f} | {sp['tg2']:.1f} / {sp['tg4']:.1f} | "
              f"{tot['applies']} / {tot['builds']} / {tot['passes']} | "
              f"{kinds['c']}, {kinds['lisp']}, {kinds['amae']}, {kinds['diff']} | {secs:.0f} |")


if __name__ == "__main__":
    main()
