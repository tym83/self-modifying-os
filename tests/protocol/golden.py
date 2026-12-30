#!/usr/bin/env python3
"""Golden tests of the protocol module, outside any kernel (design section
15): voting, trust, wounds and forgiveness, a silent role, a halted leader,
a migration between two steps, and failed probations. Each scenario runs the
three copies of build/protocol.wasm in tests/protocol/sim.py and checks the
lineage the owner kept, with tools/lineage.py's rules, not the module's
console. Prints one PASS or FAIL line per check; exit 0 when all pass."""
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import sim  # noqa: E402
from sim import C, L, NAMES  # noqa: E402

WASM = sys.argv[1] if len(sys.argv) > 1 else os.path.join(sim.ROOT, "build", "protocol.wasm")
results = []


def task(mask, patch, probation=20, limit=1800):
    return (mask, {"patch": patch, "class": 1, "limit": limit, "probation": probation})


def report(name, ok, detail):
    results.append(ok)
    print(f"{'PASS' if ok else 'FAIL'} {name}: {detail}", flush=True)


def recs(w, kind, **m):
    return [r for r in w.chain if r["kind"] == C[kind] and all(r[k] == v for k, v in m.items())]


def text(r, f="reason"):
    return r[f][:r[f + "_length"]].decode(errors="replace")


def trust_of(r):
    t = text(r, "trust")
    return json.loads(t) if t else None


def verified(w):
    """The owner's chain checked again record by record by the oracle."""
    chain = []
    for r in w.chain:
        if L.rule(chain, r) is not None or L.summary(chain[-1] if chain else None, r)["sum_round"] != r["sum_round"]:
            return False
        chain.append(r)
    return True


def one_decision_per_round(w):
    rounds = {}
    for r in recs(w, "LIN_DECISION"):
        rounds[r["round"]] = rounds.get(r["round"], 0) + 1
    return all(n == 1 for n in rounds.values()), rounds


def cycle():
    w = sim.World(WASM, [task(2, "graph-rule"), task(4, "graph-rule"), task(1, "time-rule")], quiet=True)
    w.run(1800_000, stop=lambda w: len(recs(w, "LIN_PROBATION")) >= 3)
    acc = recs(w, "LIN_DECISION", decision=C["DECIDE_ACCEPT"])
    passed = recs(w, "LIN_PROBATION", decision=C["PROBATION_PASSED"])
    lead = recs(w, "LIN_LEAD")
    gens = w.chain[-1]["sum_generation"]
    once, rounds = one_decision_per_round(w)
    order = [NAMES[r["kernel"]] for r in recs(w, "LIN_ROUND")]
    ok = (verified(w) and len(acc) == 3 and len(passed) == 3 and gens == [2, 2, 2] and once and lead
          and text(lead[0]).startswith("planned") and lead[0]["writer"] == 0
          and [r for r in recs(w, "LIN_ROUND", kernel=0) if r["index"] > lead[0]["index"]]
          and all(r["author"] != r["witness"] for r in acc))
    report("full cycle, the lead included", ok,
           f"rounds rebuilt {', '.join(order)}; generations {gens}; the lead moved by a planned LEAD record "
           f"(writer {NAMES[lead[0]['writer']] if lead else None}, new leader "
           f"{NAMES[lead[0]['author']] if lead else None}) before time's round; one decision per round {rounds}")
    conflicts = [x for x in w.writes if x[1] == C["LIN_DECISION"] and x[2] == -C["LINEAGE_ECONFLICT"]]
    report("both deciders write, one CAS decision lands", once and len(conflicts) >= 1,
           f"{len(conflicts)} DECISION writes answered ECONFLICT, {len(acc)} landed")


def reject_and_forgive():
    w = sim.World(WASM, [task(2, "planted-sipi"), task(2, "graph-rule"), task(2, "graph-tune")],
                  reject={"planted-sipi"}, quiet=True)
    w.run(2400_000, stop=lambda w: len(recs(w, "LIN_PROBATION")) >= 2)
    rej = recs(w, "LIN_DECISION", decision=C["DECIDE_REJECT"])
    author = NAMES[rej[0]["author"]] if rej else None
    tr = trust_of(rej[0]) if rej else None
    later = [r for r in recs(w, "LIN_PROBATION", decision=C["PROBATION_PASSED"]) if trust_of(r)
             and trust_of(r)["of"] == author]
    st = trust_of(later[-1])["state"] if later else {}
    authors = [NAMES[r["author"]] for r in recs(w, "LIN_ROUND")]
    ok = (verified(w) and rej and tr and tr["of"] == author and tr["state"]["scars"] == 1
          and later and len(st.get("forgiven", [])) == 1 and w.chain[-1]["sum_generation"][1] == 3)
    report("rejected candidate, the author's trust falls, then it is forgiven", bool(ok),
           f"round 1 author {author} rejected ({text(rej[0]) if rej else None}); its trust in the DECISION: "
           f"health {tr and tr['state']['health']}, scars {tr and tr['state']['scars']}; authors by round "
           f"{authors}; after {author}'s later generation passed probation its standing has "
           f"{len(st.get('forgiven', []))} forgiven scar(s), health {st.get('health')}")


def silent_witness():
    w = sim.World(WASM, [task(2, "graph-rule", limit=300)], quiet=True)
    rnd = lambda w: recs(w, "LIN_ROUND")  # noqa: E731

    def stop(w):
        if rnd(w) and not getattr(w, "froze", False):
            w.froze = True
            wit = rnd(w)[0]["witness"]
            w.copies[wit].frozen = True
            w.say(wit, 0, "the witness's protocol stops answering")
        return bool(recs(w, "LIN_DECISION"))
    w.run(1200_000, stop=stop)
    d = recs(w, "LIN_DECISION")
    tr = trust_of(d[0]) if d else None
    wit = NAMES[rnd(w)[0]["witness"]] if rnd(w) else None
    ok = (verified(w) and len(d) == 1 and d[0]["decision"] == C["DECIDE_ABORT"] and d[0]["writer"] == d[0]["author"]
          and tr and tr["of"] == wit and w.chain[-1]["sum_generation"][1] == 1)
    report("silent witness: the author aborts on the step limit and wounds it", bool(ok),
           f"DECISION abort by {NAMES[d[0]['writer']] if d else None}: '{text(d[0]) if d else None}', wound to "
           f"{tr and tr['of']} (scars {tr and tr['state']['scars']}); generations {w.chain[-1]['sum_generation']}")


def halted_leader():
    w = sim.World(WASM, [task(4, "graph-rule")], quiet=True)

    def stop(w):
        if recs(w, "LIN_BUILD") and not getattr(w, "halted", False):
            w.halted = True
            w.halt(0)
        return bool(recs(w, "LIN_PROBATION")) or (recs(w, "LIN_DECISION") and
                                                    recs(w, "LIN_DECISION")[-1]["decision"] != 1)
    w.run(2400_000, stop=stop)
    once, rounds = one_decision_per_round(w)
    d = recs(w, "LIN_DECISION")
    lead = recs(w, "LIN_LEAD")
    ok = verified(w) and once and len(d) == 1 and lead and lead[-1]["author"] == 1
    how = ("finished: " + ("accepted and passed probation" if recs(w, "LIN_PROBATION") else "accepted")
           if d and d[0]["decision"] == 1 else f"aborted: {text(d[0]) if d else None}")
    report("leader halted mid-round, the standby finishes or aborts it", bool(ok),
           f"time halted after the round's first BUILD; graph took the lead (LEAD by "
           f"{NAMES[lead[-1]['writer']] if lead else None}); the round was {how}; decisions per round {rounds}")


def build_fails():
    """The author's builder cannot build the task's change: the author aborts
    the round once, takes the wound, and does not ask for the build again."""
    w = sim.World(WASM, [task(2, "does-not-apply")], quiet=True)
    w.run(600_000, stop=lambda w: recs(w, "LIN_DECISION"))
    d = recs(w, "LIN_DECISION")
    # the build requests of round 1, up to its decision (an aborted task is
    # tried again in a later round)
    builds = [x for x in w.writes if x[1] == C["LIN_BUILD"]]
    tr = trust_of(d[0]) if d else None
    rnd = recs(w, "LIN_ROUND")
    author = NAMES[rnd[0]["author"]] if rnd else None
    ok = (verified(w) and len(d) == 1 and d[0]["decision"] == C["DECIDE_ABORT"] and text(d[0]).startswith(
        "build failed") and d[0]["writer"] == rnd[0]["author"] and tr and tr["of"] == author and len(builds) == 1)
    report("a build that fails aborts the round once", bool(ok),
           f"DECISION abort by {NAMES[d[0]['writer']] if d else None}: '{text(d[0]) if d else None}'; wound to "
           f"{tr and tr['of']} (scars {tr and tr['state']['scars']}); BUILD requests {len(builds)}")


def abort_next_task():
    """A round the author aborts because it could not build the task's
    change is followed on the same target by the next task, not the same
    one again (design 6.10); a task the witness or a silent kernel aborted
    stays (silent_witness, halted_leader)."""
    w = sim.World(WASM, [task(2, "does-not-apply"), task(2, "graph-rule")], quiet=True)
    w.run(1800_000, stop=lambda w: len(recs(w, "LIN_DECISION")) >= 2)
    d = recs(w, "LIN_DECISION")
    rnd = recs(w, "LIN_ROUND")
    tasks = [text(r) for r in rnd]
    ok = (verified(w) and len(d) >= 2 and d[0]["decision"] == C["DECIDE_ABORT"] and len(rnd) >= 2
          and d[1]["decision"] == C["DECIDE_ACCEPT"] and tasks[0] != tasks[1])
    report("after the author cannot build a task, the next round takes the next task", bool(ok),
           f"rounds {tasks}; decisions {[text(x) for x in d]}")


def abort_pause():
    """Three aborted rounds in a row pause the rounds for six hours of the
    round clock (design 6.5): no round opens during the pause, the lead
    says it paused and later that it resumed, the next round opens after
    six hours, and its abort alone does not pause again."""
    # five tasks whose change does not apply: an aborted task is not taken
    # again, so every round takes the next one
    w = sim.World(WASM, [task(2, "does-not-apply") for _ in range(5)], quiet=True)
    w.run(3600_000, stop=lambda w: len(recs(w, "LIN_DECISION")) >= 3)
    d = recs(w, "LIN_DECISION")
    third = w.t // sim.MS
    w.run(30_000)
    paused = w.lines(" paused: three rounds in a row aborted")
    rounds_at_pause = len(recs(w, "LIN_ROUND"))
    w.run(6 * 3600_000 - 60_000)
    quiet = len(recs(w, "LIN_ROUND")) == rounds_at_pause and not w.lines(" resumed:")
    w.run(600_000, stop=lambda w: len(recs(w, "LIN_ROUND")) > rounds_at_pause)
    resumed = w.lines(" resumed: six hours after three aborted rounds")
    rnd = recs(w, "LIN_ROUND")
    opened = (rnd[-1]["index"] if len(rnd) > rounds_at_pause else None)
    t_open = w.t // sim.MS
    w.run(1800_000, stop=lambda w: len(recs(w, "LIN_DECISION")) >= 4)
    w.run(120_000)
    d4 = recs(w, "LIN_DECISION")
    ok = (verified(w) and len(d) >= 3 and all(x["decision"] == C["DECIDE_ABORT"] for x in d[:3]) and len(paused) == 1
          and quiet and len(resumed) == 1 and opened is not None and len(d4) >= 4
          and len(w.lines(" paused: three rounds in a row aborted")) == 1)
    report("three aborted rounds in a row pause the rounds for six hours", bool(ok),
           f"third abort at {third // 1000} s; paused lines {len(paused)}; no round opened in the next 6 h less "
           f"30 s: {quiet}; resumed lines {len(resumed)}; next ROUND record {opened} at "
           f"{t_open // 1000} s; decisions {len(d4)}, the last {text(d4[-1]) if d4 else None}")


def lead_dispute():
    """Mediation over the lead: time and graph keep taking the lead from each
    other (three takeovers); mediation opens, graph, the latecomer, yields,
    and the lead goes back to time by a planned switch."""
    w = sim.World(WASM, [], quiet=True)
    w.run(40_000)
    for k in (0, 1, 0):
        w.halt(k)
        w.run(90_000)
    w.run(300_000, stop=lambda w: [r for r in recs(w, "LIN_LEAD") if text(r).startswith("planned: mediation")])
    w.run(10_000)
    leads = recs(w, "LIN_LEAD")
    took = [NAMES[r["author"]] for r in leads if text(r) == "leader silent"]
    back = [r for r in leads if text(r).startswith("planned: mediation")]
    said = [x[3] for x in w.log if "MEDIATE" in x[3]]
    ok = (verified(w) and took == ["graph", "time", "graph"] and len(back) == 1 and back[0]["author"] == 0
          and back[0]["writer"] == 1 and w.chain[-1]["sum_leader"] == 0)
    report("lead dispute settled by mediation", bool(ok),
           f"takeovers by {took}; mediation said: {' | '.join(m.split('MEDIATE ')[1] for m in said)}; then "
           f"{text(back[0]) if back else 'no planned switch'} (writer "
           f"{NAMES[back[0]['writer']] if back else None}); leader now {NAMES[w.chain[-1]['sum_leader']]}")


def migration():
    """A copy moves between two steps in the middle of a round: memory and
    debt go into a fresh instance (another store, as another kernel's
    engine would hold it), which goes on without amae_init."""
    def run(move):
        w = sim.World(WASM, [task(2, "graph-rule")], quiet=True)
        w.moved = None

        def stop(w):
            if move and w.moved is None and recs(w, "LIN_BUILD"):
                wit = recs(w, "LIN_ROUND")[0]["witness"]
                old = w.copies[wit]
                snap = old.snapshot()
                old.dead = True
                new = sim.Copy(w, wit, w.wasm, runs=old.runs, snapshot=snap)
                w.copies[wit] = new
                w.moved = (NAMES[wit], len(snap[0]), old.steps)
                w.say(wit, 0, f"MIGRATE {len(snap[0])} bytes of memory after {old.steps} steps")
            return bool(recs(w, "LIN_PROBATION"))
        w.run(1800_000, stop=stop)
        return w
    a, b = run(False), run(True)
    sa = [(r["kind"], r["round"], r["decision"], r["writer"], r["image_hash"]) for r in a.chain]
    sb = [(r["kind"], r["round"], r["decision"], r["writer"], r["image_hash"]) for r in b.chain]
    once, rounds = one_decision_per_round(b)
    ok = verified(b) and once and b.moved and sa == sb and b.chain[-1]["sum_generation"][1] == 2
    report("protocol copy migrates mid-round without a double decision", bool(ok),
           f"the witness ({b.moved and b.moved[0]}) was snapshotted between two steps after the author's BUILD "
           f"({b.moved and b.moved[1]} bytes of memory, {b.moved and b.moved[2]} steps) and restored into a fresh "
           f"instance; decisions per round {rounds}; the lineage equals the unmigrated run's record for record: "
           f"{sa == sb}")


def probation_fails():
    for name, behaviour, probation in (("crash 30 s after boot", "crash-30s", 60),
                                       ("masked spin, heartbeat keeps counting", "mask-spin", 60),
                                       ("letters of an unknown protocol version", "letter-version", 60)):
        w = sim.World(WASM, [task(2, behaviour, probation=probation)], behaviours={(1, 2): behaviour}, quiet=True)
        w.run(1800_000, stop=lambda w: bool(recs(w, "LIN_PROBATION")) and w.lines("rollback-by-init"))
        p = recs(w, "LIN_PROBATION")
        restored = w.lines("rollback-by-init status=0")
        ok = (verified(w) and p and p[0]["decision"] == C["PROBATION_ROLLED_BACK"] and p[0]["generation"] == 1
              and w.chain[-1]["sum_generation"][1] == 1 and restored and w.kernels[1].gen == 1)
        report(f"probation fails ({name}), the previous generation is restored", bool(ok),
               f"PROBATION rolled back: '{text(p[0]) if p else None}', author's trust "
               f"{trust_of(p[0])['state']['health'] if p and trust_of(p[0]) else None}; graph runs generation "
               f"{w.kernels[1].gen}")


if __name__ == "__main__":
    only = sys.argv[2:] or ["cycle", "reject_and_forgive", "silent_witness", "halted_leader", "migration",
                            "probation_fails", "lead_dispute", "build_fails", "abort_next_task", "abort_pause"]
    for n in only:
        try:
            globals()[n]()
        except Exception as e:  # a scenario that breaks is a failed check
            import traceback
            traceback.print_exc()
            report(n, False, f"raised {e!r}")
    print(f"golden: {sum(results)}/{len(results)} checks passed", flush=True)
    sys.exit(0 if all(results) else 1)
