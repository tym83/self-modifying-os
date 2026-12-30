#!/usr/bin/env python3
"""Follows one run of the machine from outside and measures it.

    measure.py URL USER PASSWORD [--minutes N] [--scenario NAME] [--expect G,G,G] [--faults]

Reads the same /api the page reads. Prints the time of the first line, of the
first heartbeat of each kernel, of every record of the lineage, and of the end.
Fails when the rounds do not end in N minutes, when the chain does not verify,
when the generations are not the expected ones, or, without --faults, when a
kernel found another one silent.
"""
import argparse
import base64
import json
import sys
import time
import urllib.request

ap = argparse.ArgumentParser()
ap.add_argument("url")
ap.add_argument("user")
ap.add_argument("password")
ap.add_argument("--minutes", type=float, default=60)
ap.add_argument("--scenario")
ap.add_argument("--expect", default="2,2,2")
ap.add_argument("--faults", action="store_true", help="the run contains a planted fault, so a kernel may fall silent")
a = ap.parse_args()
AUTH = {"Authorization": "Basic " + base64.b64encode(f"{a.user}:{a.password}".encode()).decode()}


def get(path, body=None):
    data = None if body is None else json.dumps(body).encode()
    req = urllib.request.Request(a.url + path, data, AUTH | {"Content-Type": "application/json"})
    with urllib.request.urlopen(req, timeout=20) as r:
        return r.read().decode()


def state():
    for _ in range(60):
        try:
            return json.loads(get("/api/state"))
        except OSError:
            time.sleep(1)
    sys.exit("the page does not answer")


if a.scenario:
    before = state()["run"]
    get("/api/run", {"scenario": a.scenario})
    while state()["run"] == before:
        time.sleep(0.5)

end, seen, beats, s = time.time() + a.minutes * 60, 0, set(), None
while time.time() < end:
    s = state()
    for r in s["records"][seen:]:
        print(f"{r['t']:8.1f} {r['kind']} {r['verdict']} round={r['round']} kernel={r['kernel']} gen={r['generation']} "
              f"by={r['writer']} leader={r['leader']} {r['reason'][:100]}", flush=True)
    seen = len(s["records"])
    for k, v in s["kernels"].items():
        if v["beat"] and k not in beats:
            beats.add(k)
            print(f"{v['beat']:8.1f} {k} beats", flush=True)
    if s["phase"] in ("finished", "failed", "off"):
        break
    time.sleep(1)

log = get("/api/log").splitlines()
first = next((line for line in log if line[10:18].strip() in ("time", "graph", "graph-b")), "none")
takeovers = [line for line in log if "TAKEOVER" in line or "SILENT" in line]
rounds, out = {}, {"phase": s["phase"], "first line": first.strip()[:80], "takeovers": len(takeovers)}
for r in s["records"]:
    if r["kind"] == "ROUND":
        rounds[r["round"]] = r["t"]
    if r["ends"]:
        out[f"round {r['round']} ({r['kernel']}) seconds"] = round(r["t"] - rounds[r["round"]])
        out["last round ended at"] = r["t"]
out["generations"] = s["records"][-1]["generations"]
print("RESULT", json.dumps(out))
print("\n".join(takeovers[:10]))
good = (s["phase"] == "finished" and not s["problem"] and (a.faults or not takeovers)
        and out["generations"] == [int(g) for g in a.expect.split(",")])
if not good:
    print("\n".join(line for line in log[-60:]))
sys.exit(0 if good else 1)
