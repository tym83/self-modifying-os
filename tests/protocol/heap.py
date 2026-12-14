#!/usr/bin/env python3
"""The protocol module's heap over a long run, outside any kernel.

    deps/venv/bin/python tests/protocol/heap.py [build/protocol.wasm] [ROUNDS]

Three copies of the module run in tests/protocol/sim.py through many rounds
of every kind the stand sees: accepted and rejected candidates, lead
switches, takeovers by the standby that open a mediation over the lead, and
cold restarts of a copy, which then reads the whole lineage again (the start
that ran out of memory in scenario 15, run 5). Every copy logs its heap once
a minute of event time (HEAP lines, protocol/platform.c); the test reads them
and checks that the live heap stays bounded: what a copy holds after the
last rounds is not more than after the first ones plus a small margin, and
no step comes near the module's memory limit. Prints one PASS or FAIL line
per check; exit 0 when all pass."""
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import sim  # noqa: E402
from sim import C, NAMES  # noqa: E402

WASM = sys.argv[1] if len(sys.argv) > 1 else os.path.join(sim.ROOT, "build", "protocol.wasm")
ROUNDS = int(sys.argv[2]) if len(sys.argv) > 2 else 30
LIMIT = 32 * 65536  # PROTOCOL_PAGES, as tests/protocol/sim.py starts the copies
HEAP = re.compile(r"HEAP t=(\d+) live=(\d+) blocks=(\d+) peak=(\d+) heap=(\d+) largest=(\d+) pages=(\d+)/(\d+)")
results = []


def report(name, ok, detail):
    results.append(ok)
    print(f"{'PASS' if ok else 'FAIL'} {name}: {detail}", flush=True)


def heap_lines(w):
    """(time, kernel, live, peak, pages) of every HEAP line, in order."""
    out = []
    for t, k, _, text in w.log:
        m = HEAP.search(text)
        if m:
            out.append((t, k, int(m.group(2)), int(m.group(4)), int(m.group(7))))
    return out


def decided(w):
    return [r for r in w.chain if r["kind"] == C["LIN_DECISION"]]


def main():
    # tasks for every kernel; every third candidate is rejected by the check
    tasks, reject = [], set()
    for i in range(ROUNDS + 6):
        mask = (1, 2, 4)[i % 3]
        patch = f"change-{i}"
        if i % 3 == 2:
            reject.add(patch)
        tasks.append((mask, {"patch": patch, "class": 1, "limit": 1800, "probation": 20}))
    w = sim.World(WASM, tasks, reject=reject, quiet=True)
    marks = []      # (decisions, time) when the run passed a milestone
    events = []
    disputes = restarted = 0
    while len(decided(w)) < ROUNDS:
        n = len(decided(w))
        # a round whose author or witness was halted ends at its step
        # limit (1800 s)
        if not w.run(2400_000, stop=lambda w, n=n: len(decided(w)) > n):
            events.append(f"no decision for 2400 s after decision {n}")
            for x in [x for x in w.log if re.search(r"ROUND|MEDIATE|LEAD|DECIDE|TAKEOVER|paused|idle|FAULT", x[3])][-25:]:
                print(f"  stalled: {NAMES[x[1]]} {x[3]}", flush=True)
            break
        n = len(decided(w))
        marks.append((n, w.t))
        last = {}
        for _, k, live, _, _ in heap_lines(w):
            last[k] = live
        print(f"  decision {n} at {w.t / 1e9:.0f} s: live heap " +
              ", ".join(f"{NAMES[k]} {v}" for k, v in sorted(last.items())), flush=True)
        # at decisions 3 and 13 the leader halts three times in a row: each
        # time the standby takes the lead over, and the takeovers back and
        # forth between two kernels open a mediation over the lead (a third
        # dispute would part the two, and the protocol pauses its rounds)
        if n % 10 == 3 and disputes < 2:
            disputes += 1
            for _ in range(3):
                # the next halt only once the standby has taken over and
                # the halted kernel runs again
                w.run(120_000, stop=lambda w: all(c and not c.dead for c in w.copies))
                leader = w.leader
                w.halt(leader)
                events.append(f"after decision {n} {NAMES[leader]} halted")
                w.run(120_000, stop=lambda w, old=leader: w.leader != old)
                w.run(60_000)
        # every seventh decision a copy that does not lead restarts cold and
        # reads the whole lineage again
        if n % 7 == 0 and restarted < 5:
            restarted += 1
            k = (w.leader + 1) % 3
            w.restart(k, w.chain[-1]["sum_generation"][k])
            events.append(f"after decision {n} {NAMES[k]} restarted cold")
    w.run(120_000)
    if os.environ.get("HEAP_LOG"):
        # the whole run, for reading a failure
        with open(os.environ["HEAP_LOG"], "w") as f:
            for t, k, stream, text in w.log:
                f.write(f"{t / 1e9:9.3f} {NAMES[k]:7s} {stream} {text}\n")
    lines = heap_lines(w)
    rounds = len(decided(w))
    takeovers = [r for r in w.chain if r["kind"] == C["LIN_LEAD"] and r["reason"][:r["reason_length"]] == b"leader silent"]
    mediations = [x[3] for x in w.log if "MEDIATE" in x[3]]
    traps = [x[3] for x in w.log if "out of memory" in x[3] or "amae_step" in x[3]]
    # what the heap held when memory ran out (the report the module makes
    # before it traps)
    for i, (t, k, _, text) in enumerate(w.log):
        if text.startswith("HEAP out of memory"):
            for t2, k2, _, text2 in w.log[i:i + 8]:
                if k2 == k and text2.startswith("HEAP"):
                    print(f"  {NAMES[k]} at {t / 1e9:.0f} s: {text2}")
    restarts = [e for e in events if "restarted cold" in e]
    report("the long run reaches its rounds", bool(rounds >= ROUNDS and not traps and takeovers and mediations
                                                   and restarts),
           f"{rounds} decisions, {len(w.chain)} lineage records, {len(takeovers)} takeovers, "
           f"{len(mediations)} mediation lines; {'; '.join(events)}; faults: {traps[:3]}")

    # the live heap of each copy in the second quarter of the decisions
    # (by then every kind of state exists: standing, a mediation, votes) and
    # in the last quarter, as the median of the HEAP lines of each window
    if not marks:
        report("the live heap stays bounded", False, "no decision was made")
        return
    q = max(1, len(marks) // 4)
    early_start, early_end = marks[q - 1][1], marks[2 * q - 1][1]
    late_start = marks[-q][1]
    worst_growth, detail = 0, []
    for k in range(3):
        early = sorted(live for t, kk, live, _, _ in lines if kk == k and early_start <= t <= early_end)
        late = sorted(live for t, kk, live, _, _ in lines if kk == k and t >= late_start)
        if not early or not late:
            continue
        # medians: within a round the heap rises and falls by a few records
        a, b = early[len(early) // 2], late[len(late) // 2]
        worst_growth = max(worst_growth, b - a)
        detail.append(f"{NAMES[k]} {a} -> {b} bytes")
    # what a copy holds rises and falls by a few records with the step the
    # round is at (the records of the open round, the last decision and
    # probation are kept), so a bound is a slope well below one record per
    # decision: the protocol that kept the lineage grew by about 50 KB
    per_round = worst_growth / max(1, rounds - 2 * q)
    report("the live heap stays bounded across rounds", per_round < 2048,
           f"median live heap in decisions {q}..{2 * q} and in the last {q}: {', '.join(detail)}; "
           f"growth {per_round:.0f} bytes per decision (allowed < 2048, the size of a record or two; what "
           f"grows for good is the vote's few numbers the Amae runtime keeps in Rel.heard and letters, about "
           f"100 bytes a vote, until its fix)")
    peak = max((p for _, _, _, p, _ in lines), default=0)
    pages = max((pg for _, _, _, _, pg in lines), default=0)
    report("no step comes near the memory limit", peak < LIMIT // 2,
           f"largest peak {peak} bytes, memory grew to {pages} of 32 pages ({LIMIT} bytes)")
    for t, k, _, text in w.log:
        if "HEAPMAP" in text and t >= late_start:
            print(f"  {NAMES[k]}: {text}")


if __name__ == "__main__":
    try:
        main()
    except Exception as e:  # noqa: BLE001
        import traceback
        traceback.print_exc()
        report("heap", False, f"raised {e!r}")
    print(f"heap: {sum(results)}/{len(results)} checks passed", flush=True)
    sys.exit(0 if results and all(results) else 1)
