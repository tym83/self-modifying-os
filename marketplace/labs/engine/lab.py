"""One exercise: a world of tests/protocol/sim.py and what a learner does to it.

The protocol is the project's, compiled from Amae. The world around it is
simulated, as sim.py says: the clock, the builds and the checks. The lab adds
no rule of its own. It moves the clock, lets the learner disturb a kernel, and
judges by the lineage.
"""
import json
import sys

sys.path.insert(0, "/selfos/tests/protocol")
import sim  # noqa: E402
from sim import C, L, NAMES  # noqa: E402

WASM = "/selfos/build/protocol.wasm"
PATCHES = ("time-rule", "graph-rule", "graph-tune", "planted-sipi", "crash-30s", "mask-spin")
MASKS = {"time": 1, "graph": 2, "graph-b": 4}
SECOND = 1_000_000_000

world = None


def text(r, field="reason"):
    return r[field][:r[field + "_length"]].decode(errors="replace")


def recs(kind, **match):
    return [r for r in world.chain if r["kind"] == C[kind] and all(r[k] == v for k, v in match.items())]


class Behaviours:
    """How a generation behaves: as the change it was built from says."""

    def get(self, key):
        kernel, generation = key
        if generation == 1:
            return None
        made = recs("LIN_DECISION", kernel=kernel, generation=generation, decision=C["DECIDE_ACCEPT"])[-1]
        patch = text(recs("LIN_BUILD", round=made["round"], decision=C["ROLE_AUTHOR"])[-1])
        return patch if patch in ("crash-30s", "mask-spin") else None


def start(tasks):
    """TASKS: a list of [kernel, patch]. The user's wishes, written to the
    lineage before the machine starts."""
    global world
    bad = [p for _, p in tasks if p not in PATCHES]
    if bad:
        raise ValueError(f"There is no change called {bad[0]}.")
    if len({(k, p) for k, p in tasks}) < len(tasks):
        # The real patch does not apply to sources that have it already.
        raise ValueError("The same change of the same kernel is in the list twice.")
    world = sim.World(WASM, [(MASKS[k], {"patch": p, "class": 1, "limit": 300,
                                         "probation": 60 if p in ("crash-30s", "mask-spin") else 20})
                             for k, p in tasks],
                      reject={"planted-sipi"}, behaviours=Behaviours(), quiet=True)
    return report(0)


def forward(seconds, until_record):
    """Moves the clock. With UNTIL_RECORD it stops at the next record."""
    said, chain = len(world.log), len(world.chain)
    world.run(int(seconds * 1000), stop=(lambda w: len(w.chain) > chain) if until_record else None)
    return report(said)


def disturb(action, kernel):
    said, k = len(world.log), NAMES.index(kernel)
    if not world.kernels[k].alive or world.copies[k].dead or world.copies[k].frozen:
        raise ValueError(f"{kernel} is stopped already.")
    if action == "halt":
        world.halt(k)
    elif action == "freeze":
        world.copies[k].frozen = True
        world.say(k, 0, "its protocol stops answering; the kernel goes on beating")
    else:
        raise ValueError(action)
    return report(said)


def report(said):
    records = []
    for r in world.chain:
        kind = L.KINDS[r["kind"]]
        records.append({"index": r["index"], "kind": kind, "round": r["round"],
                        "kernel": NAMES[r["kernel"]] if kind != "TASK" else
                        ", ".join(n for n, m in MASKS.items() if r["kernel"] & m),
                        "generation": r["generation"], "author": NAMES[r["author"]], "witness": NAMES[r["witness"]],
                        "writer": NAMES[r["writer"]], "decision": r["decision"], "reason": text(r),
                        "trust": text(r, "trust"), "line": L.describe(r)})
    head = world.chain[-1]
    return json.dumps({
        "time": world.t / SECOND, "records": records, "leader": NAMES[head["sum_leader"]],
        "open": bool(head["sum_open"]), "generations": dict(zip(NAMES, head["sum_generation"])),
        "kernels": {NAMES[k]: "halted" if not world.kernels[k].alive or world.copies[k].dead else
                    "frozen" if world.copies[k].frozen else "running" for k in range(3)},
        "said": [[t / SECOND, NAMES[k], s, x] for t, k, s, x in world.log[said:]]})


# ---- goals. Each returns "" when it is reached, else what is missing.
def all_new():
    old = [n for n, g in zip(NAMES, world.chain[-1]["sum_generation"]) if g < 2]
    if old:
        return f"{' and '.join(old)} still {'runs' if len(old) == 1 else 'run'} generation 1."
    if len(recs("LIN_PROBATION", decision=C["PROBATION_PASSED"])) < 3:
        return "The last new kernel is still on probation."
    return ""


def forgiven():
    if not recs("LIN_DECISION", decision=C["DECIDE_REJECT"]):
        return "No change was rejected yet."
    author = recs("LIN_DECISION", decision=C["DECIDE_REJECT"])[0]["author"]
    for r in recs("LIN_PROBATION", decision=C["PROBATION_PASSED"]):
        t = json.loads(text(r, "trust") or "null")
        if t and t["of"] == NAMES[author] and t["state"].get("forgiven"):
            return ""
    return f"{NAMES[author]}, the author of the rejected change, is not forgiven yet."


def aborted():
    for d in recs("LIN_DECISION", decision=C["DECIDE_ABORT"]):
        if "step limit" in text(d) and d["writer"] == d["author"]:
            return ""
    if recs("LIN_DECISION"):
        return "The round was decided, and not aborted at its time limit. Start over and freeze a kernel sooner."
    return "No round was aborted at its time limit yet."


def taken_over():
    leads = [r for r in recs("LIN_LEAD") if text(r) == "leader silent"]
    if not leads:
        return "Nobody took the lead from a silent leader yet."
    before = [r for r in recs("LIN_ROUND") if r["index"] < leads[0]["index"]]
    if not before or any(r["round"] == before[-1]["round"] and r["index"] < leads[0]["index"]
                         for r in recs("LIN_DECISION")):
        return "The leader was replaced, but no round was open at that moment."
    decided = recs("LIN_DECISION", round=before[-1]["round"])
    if not decided:
        return f"Round {before[-1]['round']} is not decided yet."
    return ""


def rolled_back():
    back = recs("LIN_PROBATION", decision=C["PROBATION_ROLLED_BACK"])
    if not back:
        return "No new kernel failed its probation yet."
    failed = {text(b) for r in back for b in recs("LIN_BUILD", round=r["round"], decision=C["ROLE_AUTHOR"])}
    if "mask-spin" not in failed:
        return "That kernel fell silent, and its heartbeat with it. Start over with another change."
    if not world.lines("rollback-by-init status=0"):
        return "The old kernel is not started again yet."
    return ""


GOALS = {"cycle": all_new, "trust": forgiven, "silent": aborted, "leader": taken_over, "probation": rolled_back}


def check(lab):
    if world is None:
        return "Start the machine first."
    return GOALS[lab]()
