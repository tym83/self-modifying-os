#!/usr/bin/env python3
"""Acceptance test of milestone 1 part B (docs/briefs/m1b.md), run by tests/m1b.sh.

The machine of part A (UEFI boot disk, virtio-blk lineage disk, the build
service) now runs the real protocol: build/protocol.wasm, the Amae program
in protocol/, is the protocol module of every kernel, and the lineage disk
carries the user's tasks as TASK records. Nothing in a scenario tells the
protocol what to do: the tasks say what may change, and the protocol picks
targets, authors and witnesses, votes, decides, starts, watches probation
and restores. Every verdict rests on evidence from outside the guest: the
lineage disk read by the stand with tools/lineage.py, guest memory over QMP,
the build service's store and the serial logs.
"""
import json
import os
import re
import shutil
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import m0  # noqa: E402
import m1a  # noqa: E402
from m1a import L, S, BUILD, ROOT  # noqa: E402

PROTOCOL = os.path.join(BUILD, "protocol.wasm")
m1a.STORE = os.path.join(BUILD, "m1b-store")
results = m0.results
NAMES = L.NAMES


def task(mask, patch, probation=20, limit=1800):
    return f"{mask}:" + json.dumps({"patch": patch, "class": 1, "limit": limit, "probation": probation})


class Machine(m1a.Machine):
    """A part-A machine whose lineage disk holds the protocol and tasks."""

    def __init__(self, name, tasks, stall=None, time_image=None):
        self.dir = os.path.join(BUILD, "m1b-run", name)
        shutil.rmtree(self.dir, ignore_errors=True)
        os.makedirs(self.dir)
        # every scenario has a store of its own, so scenarios may run side by side
        m1a.STORE = os.path.join(BUILD, "m1b-store", name)
        shutil.rmtree(m1a.STORE, ignore_errors=True)
        self.disk = os.path.join(self.dir, "lineage.img")
        args = [sys.executable, os.path.join(ROOT, "tools", "mkdisk.py"), "lineage", self.disk,
                "--image", "time=" + (time_image or os.path.join(BUILD, "time.elf")),
                "--image", "graph=" + os.path.join(BUILD, "graph-g1.elf"),
                "--image", "graphb=" + os.path.join(BUILD, f"{m0.THIRD_IMAGE}-g1.elf"),
                "--protocol", PROTOCOL, "--source-hash", m1a.tree_hash()]
        for t in tasks:
            args += ["--task", t]
        subprocess.run(args, check=True)
        shutil.copy(os.path.join(BUILD, "m1a", "boot.img"), os.path.join(self.dir, "boot.img"))
        shutil.copy(m1a.OVMF_VARS, os.path.join(self.dir, "vars.fd"))
        self.service_on = True
        self.stall = stall
        self.boots = 0
        self.vm = self.svc = None

    def start(self):
        m = super().start()
        if self.stall is not None and self.svc:
            # the same service, with one kernel's builder hung (a test fault)
            self.svc.terminate()
            self.svc.wait()
            self.svc = subprocess.Popen([sys.executable, os.path.join(ROOT, "tools", "build-service.py"), "--ram",
                                         self.ram, "--store", m1a.STORE, "--image",
                                         os.path.join(BUILD, "graph-g2.elf"), "--stall", str(self.stall)],
                                        stdout=self.svc_log, stderr=subprocess.STDOUT)
        return m

    def said(self, pattern):
        """Lines the protocol said on any console, matching PATTERN."""
        out = []
        for n in (1, 2, 3):
            for t, l in self.com[n].items:
                if "says " in l:
                    mm = re.search(pattern, l)
                    if mm:
                        out.append((t, n, l, mm))
        return sorted(out, key=lambda x: x[0])

    def until(self, check, timeout, what):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            if check():
                return True
            if self.vm and self.vm.poll() is not None:
                break
            time.sleep(2)
        m0.log(f"{what}: not reached in {timeout} s")
        return False

    def live_chain(self):
        try:
            return L.read_chain(self.disk)[0]
        except Exception:
            return []


def recs(chain, kind, **m):
    return [r for r in chain if r["kind"] == S[kind] and all(r[k] == v for k, v in m.items())]


def text(r, f="reason"):
    return r[f][:r[f + "_length"]].decode(errors="replace")


def trust_of(r):
    t = text(r, "trust")
    try:
        return json.loads(t) if t else None
    except ValueError:
        return None


def one_per_round(chain):
    n = {}
    for r in recs(chain, "LIN_DECISION"):
        n[r["round"]] = n.get(r["round"], 0) + 1
    return all(v == 1 for v in n.values()), n


def passed(m, n):
    return lambda: len(recs(m.live_chain(), "LIN_PROBATION")) >= n


# ---- scenarios -------------------------------------------------------------

def scenario_cycle():
    """Check 12: every kernel, the lead included, rebuilt by the protocol."""
    m = Machine("cycle", [task(1, "time-rule"), task(2, "graph-rule"), task(4, "graph-rule")]).start()
    try:
        m.until(passed(m, 3), 3 * 3600, "three probations")
        time.sleep(5)
        greet = {k: m.com[n].find(rf"^GREET kernel={k} gen=2 ") for n, k in ((1, "time"), (2, "graph"),
                                                                             (3, m0.THIRD))}
        hand = m.said(r"LEAD kernel=(\S+) hands the lead to (\S+)")
        took = [l for n in (1, 2, 3) for l in m.com[n].lines() if "took the lead as planned: disk 0" in l]
    finally:
        m.stop()
    chain, problem = m.chain()
    lead, cells = m.cells()
    once, per = one_per_round(chain)
    rounds = [(NAMES[r["kernel"]], NAMES[r["author"]], NAMES[r["witness"]]) for r in recs(chain, "LIN_ROUND")]
    planned = [r for r in recs(chain, "LIN_LEAD") if text(r).startswith("planned")]
    acc = recs(chain, "LIN_DECISION", decision=S["DECIDE_ACCEPT"])
    ok_pass = recs(chain, "LIN_PROBATION", decision=S["PROBATION_PASSED"])
    gens = chain[-1]["sum_generation"] if chain else None
    # every planned switch is followed by the round of the kernel that gave the lead away
    rounds_ = recs(chain, "LIN_ROUND")
    lead_first = all(any(r["index"] > p["index"] and r["kernel"] == p["writer"] for r in rounds_) for p in planned)
    lead_rebuilt = any(r["kernel"] == 0 for r in rounds_) and any(p["writer"] == 0 for p in planned)
    seen = {k: bool(v) for k, v in greet.items()}
    ok = (problem is None and gens == [2, 2, 2] and len(acc) == 3 and len(ok_pass) == 3 and once and planned
          and lead_first and lead_rebuilt and all(seen.values()) and len(took) == len(planned))
    m0.report(f"12 full cycle: time, graph and {m0.THIRD} rebuilt by protocol rounds, the lead included", ok,
              f"rounds (target, author, witness): {rounds}; generations {gens}; planned lead switches "
              f"{[(NAMES[r['writer']], NAMES[r['author']]) for r in planned]} each before the lead's own round "
              f"({len(took)} took the disk); the new generations greet: {seen}; one decision per round {per}; "
              f"lead cell leader={lead and NAMES.get(lead['leader'])}; chain "
              f"{'verifies' if problem is None else problem}; protocol said: "
              f"{' | '.join(x[2].split('says ')[1] for x in hand)}")
    conflict = m.said(r"WRITE kernel=\S+ decision conflict status=-17")
    consents = {}
    for _, n, _, mm in m.said(r"CONSENT kernel=(\S+) round=(\d+) accept"):
        consents.setdefault(int(mm.group(2)), set()).add(mm.group(1))
    both = all(len(consents.get(r["round"], ())) == 2 for r in acc)
    m0.report("3a with the protocol: both deciders reach the verdict, one decision lands per round",
              once and both and len(acc) == 3,
              f"consent by round {dict((k, sorted(v)) for k, v in consents.items())}; decisions per round {per}; "
              f"{len(conflict)} second DECISION writes answered ECONFLICT (a decider that reads the decision "
              f"first does not write; the golden tests force the race)")


def scenario_reject():
    """Checks 13 and 5 with the protocol: the planted SIPI candidate is
    rejected, its author's trust falls, and is forgiven after the author's
    later generation passes probation."""
    m = Machine("reject", [task(2, "planted-sipi"), task(2, "graph-rule"), task(2, "graph-tune")]).start()
    try:
        m.until(passed(m, 2), 3 * 3600, "two probations after the rejection")
        forgive = m.said(r"TRUST kernel=\S+ forgives (\S+) scars=(\d+)")
    finally:
        m.stop()
    chain, problem = m.chain()
    rej = recs(chain, "LIN_DECISION", decision=S["DECIDE_REJECT"])
    author = NAMES[rej[0]["author"]] if rej else None
    tr = trust_of(rej[0]) if rej else None
    later = [r for r in recs(chain, "LIN_PROBATION", decision=S["PROBATION_PASSED"])
             if trust_of(r) and trust_of(r)["of"] == author]
    st = trust_of(later[-1])["state"] if later else {}
    chk = recs(chain, "LIN_CHECK", decision=S["CHECK_REJECT"])
    hist = os.path.join(m1a.STORE, "corpus", "HISTORY")
    entries = open(hist).read().split() if os.path.exists(hist) else []
    cand = chk[0]["image_hash"].hex()[:16] if chk else ""
    authors = [NAMES[r["author"]] for r in recs(chain, "LIN_ROUND")]
    ok = (problem is None and rej and "invariant 2" in text(rej[0]) and tr and tr["of"] == author
          and tr["state"]["scars"] == 1 and f"rejected-{cand}" in entries and later
          and len(st.get("forgiven", [])) >= 1 and chain[-1]["sum_generation"][1] == 3)
    m0.report("13 worse generation rejected, the author's trust falls and is forgiven later", bool(ok),
              f"round 1 by {author}: DECISION reject '{text(rej[0]) if rej else None}', the lineage's trust for "
              f"{author}: health {tr and tr['state']['health']}, scars {tr and tr['state']['scars']}; candidate "
              f"{cand} in the corpus ({len(entries)} entries); authors by round {authors}; after {author}'s "
              f"accepted generation passed probation: forgiven {len(st.get('forgiven', []))}, health "
              f"{st.get('health')} ({forgive and forgive[-1][2].split('says ')[1]}); graph generation "
              f"{chain[-1]['sum_generation'][1] if chain else None}")
    m0.report("5 planted SIPI rejected by the protocol", bool(ok and chk),
              f"witness CHECK: {text(chk[0]) if chk else None}; nothing of the candidate ran")


def scenario_probation(name, patch, label):
    """Checks 16, 17 and 24 with the protocol: a generation that fails its
    probation is rolled back through INIT by the protocol."""
    m = Machine(name, [task(2, patch, probation=60)]).start()
    try:
        m.until(lambda: m.said(r"rollback-by-init status=(-?\d+)"), 2 * 3600, "rollback")
        rb = m.said(r"rollback-by-init status=(-?\d+)")
        fail = m.said(r"PROBATION kernel=\S+ graph generation 2 failed \(([^)]*)\)")
        i_b2, _ = m.com[2].wait(r"^BOOT kernel=graph gen=2 ", 5)
        _, b1 = m.com[2].wait(r"^BOOT kernel=graph gen=1 ", 120, start=(i_b2 or 0) + 1)
        _, hb1 = m.com[2].wait(r"^HB kernel=graph ", 60, start=0)
        time.sleep(3)
        img = m1a.running_image(m.qmp, open(os.path.join(BUILD, "graph-g1.elf"), "rb").read())
    finally:
        m.stop()
    chain, problem = m.chain()
    lead, cells = m.cells()
    pr = recs(chain, "LIN_PROBATION", decision=S["PROBATION_ROLLED_BACK"])
    tr = trust_of(pr[0]) if pr else None
    ok = (problem is None and rb and rb[-1][3].group(1) == "0" and fail and b1 and pr and img[0]
          and cells[1]["active"] == 0 and chain[-1]["sum_generation"][1] == 1)
    for lbl in label:
        m0.report(lbl, bool(ok),
                  f"the protocol judged generation 2 failed ({fail and fail[0][3].group(1)}), wrote PROBATION "
                  f"rolled back to gen 1 ('{text(pr[0]) if pr else None}', author's trust {tr and tr['state']['health']})"
                  f" and restored it through INIT (status {rb and rb[-1][3].group(1)}); graph booted gen 1 again; QMP:"
                  f" graph partition holds graph-g1: {img[0]}; slot cell active={cells[1]['active']}")


def scenario_reaccept():
    """Check 16b: after a rollback the next accepted round gets the same
    generation number with another image. The kernel starts that image, not
    the rolled-back one that still sits in the inactive slot (scenario 15,
    run 6: an accepted strcmp booted the rolled-back memmove image)."""
    m = Machine("reaccept", [task(2, "crash-30s", probation=60), task(2, "graph-rule")]).start()
    try:
        m.until(lambda: m.said(r"rollback-by-init status=(-?\d+)"), 2 * 3600, "rollback")
        m.until(lambda: recs(m.live_chain(), "LIN_PROBATION", decision=S["PROBATION_PASSED"]), 2 * 3600,
                "the second generation 2 passes probation")
        _, greet = m.com[2].wait(r"^GREET kernel=graph gen=2 rule=shell-greet", 30)
        acc = recs(m.live_chain(), "LIN_DECISION", decision=S["DECIDE_ACCEPT"])
        cand = m1a.store_image(acc[-1]["image_hash"].hex()) if len(acc) == 2 else None
        img = m1a.running_image(m.qmp, cand) if cand else (False, None, None)
    finally:
        m.stop()
    chain, problem = m.chain()
    lead, cells = m.cells()
    acc = recs(chain, "LIN_DECISION", decision=S["DECIDE_ACCEPT"])
    rb = recs(chain, "LIN_PROBATION", decision=S["PROBATION_ROLLED_BACK"])
    ok_pass = recs(chain, "LIN_PROBATION", decision=S["PROBATION_PASSED"])
    two = len(acc) == 2 and all(r["generation"] == 2 for r in acc) and acc[0]["image_hash"] != acc[1]["image_hash"]
    ok = (problem is None and two and rb and ok_pass and greet and img[0]
          and chain[-1]["sum_generation"][1] == 2 and cells[1]["probation"] == 0)
    m0.report("16b a generation number reused after a rollback starts its own image", bool(ok),
              f"accepted generations {[r['generation'] for r in acc]} with images "
              f"{[r['image_hash'].hex()[:16] for r in acc]}; rolled back {len(rb)}, passed {len(ok_pass)}; "
              f"{greet and greet.group(0)}; QMP: graph partition holds the second image: {img[0]}; slot cell "
              f"active={cells[1]['active']} generations={cells[1]['generation']}")


def scenario_silent_witness():
    """Checks 22 and 23 with the protocol: the witness's builder hangs; the
    author aborts the round on the step limit and wounds the witness; no
    generation is accepted by one kernel."""
    # graph is the target; the stable matching gives the author role to
    # graph-b and the witness role to time (spec: ties go to the next kernel)
    m = Machine("silent", [task(2, "graph-rule", limit=300)], stall=0).start()
    try:
        m.until(lambda: recs(m.live_chain(), "LIN_DECISION"), 3600, "decision")
        time.sleep(3)
    finally:
        m.stop()
    chain, problem = m.chain()
    d = recs(chain, "LIN_DECISION")
    rnd = recs(chain, "LIN_ROUND")
    tr = trust_of(d[0]) if d else None
    wit = NAMES[rnd[0]["witness"]] if rnd else None
    ok = (problem is None and len(d) == 1 and d[0]["decision"] == S["DECIDE_ABORT"] and rnd
          and d[0]["writer"] == rnd[0]["author"] and tr and tr["of"] == wit and chain[-1]["sum_generation"][1] == 1
          and "step limit" in text(d[0]))
    m0.report("22 silent witness: the author aborts the round on the step limit", bool(ok),
              f"witness {wit}'s builder hung; DECISION abort by {d and NAMES[d[0]['writer']]}: "
              f"'{text(d[0]) if d else None}'; wound in the lineage: {tr and tr['of']} scars "
              f"{tr and tr['state']['scars']}, health {tr and tr['state']['health']}; generations "
              f"{chain[-1]['sum_generation'] if chain else None}")
    m0.report("23 no generation accepted without two independent kernels", bool(ok),
              "with one deciding kernel silent the protocol never asks for an accept: acceptance needs the "
              "consent of the author and the witness and both their builds in the lineage, and the owner refuses "
              "any accept without them (part A, check 23); the only decision is the abort")


def scenario_halted_leader():
    """Check 18 and the brief's halted leader: time, leader and author of a
    round of graph-b, halts after its BUILD; graph takes the machine over,
    restarts time, and the round is finished or aborted exactly once."""
    m = Machine("halted", [task(4, "graph-rule")]).start()
    try:
        m.until(lambda: recs(m.live_chain(), "LIN_BUILD"), 3600, "author's build")
        n1 = len(m.com[1].items)
        m.send(1, "halt\r")
        _, halted = m.com[1].wait(r"^HALT kernel=time index=", 30, n1)
        _, tk = m.com[2].wait(r"^TAKEOVER kernel=graph peer=time .*leader=graph", 180)
        m.until(lambda: recs(m.live_chain(), "LIN_PROBATION") or any(
            r["decision"] != S["DECIDE_ACCEPT"] for r in recs(m.live_chain(), "LIN_DECISION")), 2 * 3600,
                "the round's end")
        time.sleep(3)
    finally:
        m.stop()
    chain, problem = m.chain()
    once, per = one_per_round(chain)
    d = recs(chain, "LIN_DECISION")
    lead = recs(chain, "LIN_LEAD")
    how = (("accepted, probation " + ("passed" if recs(chain, "LIN_PROBATION", decision=S["PROBATION_PASSED"])
                                      else "open")) if d and d[0]["decision"] == S["DECIDE_ACCEPT"]
           else f"aborted: {text(d[0]) if d else None}")
    ok = problem is None and halted and tk and once and len(d) == 1 and lead and lead[-1]["author"] == 1
    m0.report("18 lead halted mid-round, the standby takes over and the round ends once", bool(ok),
              f"{halted and halted.group(0)} after the round's first BUILD | {tk and tk.group(0)} | LEAD by "
              f"{lead and NAMES[lead[-1]['writer']]} | the round was {how}; decisions per round {per}; chain "
              f"{'verifies' if problem is None else problem}")


JSMALL_ENTRIES, SEGMENTS = 256, 3  # kernels/time/journal.c with JOURNAL_SMALL
REPLAY_RX = (r"^REPLAY kernel=time entries=(\d+) journal=(\d+) published=([0-9a-f]{64}) replayed=([0-9a-f]{64}) "
             r"match=(\w+) checkpoint=(\d+) segment=(\d+) ms=(\d+)")


def scenario_journal():
    """The time kernel's journal is bounded. With the small journal
    (build/time-jsmall.elf) time wraps its segments many times; then time,
    the leader, halts in the middle of a round; graph takes over and
    restarts it; time replays from its latest checkpoint to the hash it
    published, writes checkpoints again, and the round ends exactly once."""
    m = Machine("journal", [task(4, "graph-rule")], time_image=os.path.join(BUILD, "time-jsmall.elf")).start()
    cp_rx = r"^CHECKPOINT kernel=time segment=(\d+) index=(\d+) bytes=(\d+)"
    try:
        m.until(lambda: recs(m.live_chain(), "LIN_BUILD") and len(m.com[1].find(cp_rx)) >= 4 * SEGMENTS, 3600,
                "the author's build after the journal wrapped four times")
        before = m.com[1].find(cp_rx)
        n1 = len(m.com[1].items)
        m.send(1, "halt\r")
        _, halted = m.com[1].wait(r"^HALT kernel=time index=(\d+) hash=([0-9a-f]{64})", 30, n1)
        _, tk = m.com[2].wait(r"^TAKEOVER kernel=graph peer=time .*leader=graph", 180)
        i_rp, rp = m.com[1].wait(REPLAY_RX, 600, n1)
        m.until(lambda: recs(m.live_chain(), "LIN_PROBATION") or any(
            r["decision"] != S["DECIDE_ACCEPT"] for r in recs(m.live_chain(), "LIN_DECISION")), 2 * 3600,
                "the round's end")
        m.com[1].wait(cp_rx, 300, i_rp or n1)
        time.sleep(3)
        after = [x for x in m.com[1].items[(i_rp or n1):] if re.search(cp_rx, x[1])]
        full = [l for n in (1, 2, 3) for l in m.com[n].lines() if "PANIC" in l or "journal segment full" in l]
    finally:
        m.stop()
    chain, problem = m.chain()
    once, per = one_per_round(chain)
    d = recs(chain, "LIN_DECISION")
    wrapped = before and int(before[-1][1].group(1)) >= 4 * SEGMENTS
    ok_replay = bool(halted and rp) and rp.group(5) == "yes" and rp.group(3) == rp.group(4) == halted.group(2) \
        and int(rp.group(1)) == int(halted.group(1)) and int(rp.group(6)) > 0 \
        and int(rp.group(1)) - int(rp.group(6)) <= 2 * JSMALL_ENTRIES + 64
    ok = bool(wrapped and ok_replay and tk and after and not full and problem is None and once and len(d) == 1)
    m0.report("journal: the bounded journal wraps, replay starts from the latest checkpoint and rounds go on", ok,
              f"{len(before)} checkpoints before the halt, last {before and before[-1][1].group(0)} "
              f"({SEGMENTS} segments of {JSMALL_ENTRIES} entries) | {halted and halted.group(0)} | "
              f"{tk and tk.group(0)} | {rp and rp.group(0)} | checkpoints after the restart: {len(after)} | "
              f"panics: {full[:2]} | decisions per round {per}; the round "
              f"{'ended: ' + ('accepted' if d and d[0]['decision'] == S['DECIDE_ACCEPT'] else 'not accepted') if d else 'did not end'}; "
              f"chain {'verifies' if problem is None else problem}")


def scenario_deaf():
    """A leader that beats but answers nothing is replaced (the stand's
    scenario 15 lost the lead this way): time, the leader, stops serving the
    machine requests of graph and graph-b ("deaf" on its console) and goes on
    beating. Their forwarded requests are given up instead of filling the
    request tables, the leader is judged deaf, the successor takes over and
    restarts time, and the lead stays with the kernels that answer."""
    m = Machine("deaf", []).start()
    try:
        m.com[2].wait(r"^PROTOCOL kernel=graph start rc=0", 900)
        m.com[3].wait(rf"^PROTOCOL kernel={m0.THIRD} start rc=0", 900)
        time.sleep(60)
        n = {k: len(m.com[k].items) for k in (1, 2, 3)}
        m.send(1, "deaf\r")
        _, deaf = m.com[1].wait(r"^DEAF kernel=time ", 30, n[1])
        judged = {k: m.com[k].wait(r"^MACHINE kernel=\S+ leader=time deaf: no answer for (\d+) s", 600, n[k])[1]
                  for k in (2, 3)}
        tk = None
        end = time.monotonic() + 300
        while not tk and time.monotonic() < end:
            for k in (2, 3):
                hit = m.com[k].find(r"^TAKEOVER kernel=(\S+) peer=time gen=\d+ start rc=(\d+) leader=(\S+)")
                if hit:
                    tk = hit[-1][1]
            time.sleep(2)
        sil = [x[1].group(0) for k in (2, 3) for x in m.com[k].find(r"^SILENT kernel=\S+ peer=time .*leader=deaf")]
        _, rp = m.com[1].wait(REPLAY_RX, 600, n[1])
        time.sleep(90)
        refused = {k: len([l for l in m.com[k].lines()[n[k]:] if "REFUSED" in l]) for k in (2, 3)}
        given_up = [l for k in (2, 3) for l in m.com[k].lines()[n[k]:] if "unanswered for" in l and "given up" in l]
        hb = {k: m.com[k].find(rf"^HB kernel=\S+ t=\d+ .*hears=time,graph,{m0.THIRD}")[-1:] for k in (2, 3)}
    finally:
        m.stop()
    chain, problem = m.chain()
    lead = recs(chain, "LIN_LEAD")
    took = [r for r in lead if text(r) == "leader silent"]
    ok = bool(deaf and all(judged.values()) and tk and tk.group(2) == "2" and sil and rp and rp.group(5) == "yes"
              and took and took[-1]["author"] in (1, 2) and problem is None and chain[-1]["sum_leader"] in (1, 2)
              and all(v < 50 for v in refused.values()) and all(hb.values()))
    m0.report("deaf leader: a leader that beats but answers no request is replaced", ok,
              f"{deaf and deaf.group(0)} | " + " | ".join(f"COM{k}: {v and v.group(0)}" for k, v in judged.items())
              + f" | {sil[:1]} | {tk and tk.group(0)} | {rp and rp.group(0)} | lineage LEAD by "
              f"{[NAMES[r['writer']] for r in took]}, leader now {NAMES[chain[-1]['sum_leader']] if chain else None} | "
              f"REFUSED lines since 'deaf' {refused}; requests given up: {len(given_up)} | heartbeats after: "
              f"{ {k: bool(v) for k, v in hb.items()} } | chain {'verifies' if problem is None else problem}")


def scenario_ptrap():
    """A protocol module that faults is started again, and a kernel whose
    protocol stays down is not trusted with the lead (the stand's scenario
    15, run 5 lost its protocol to an out-of-memory trap for 50 hours).
    In the middle of a round, "ptrap" on the consoles of time (the leader)
    and graph makes the next step of each protocol module fault; each kernel
    logs the fault and starts its module again cold, which reads the lineage
    and finishes the round, which ends once. Then time's module faults until
    it stays down, past three restarts in an hour (the first fault counts);
    then time
    serves no request of the others, graph and graph-b judge it deaf, and
    the successor takes the lead over."""
    m = Machine("ptrap", [task(4, "graph-rule")]).start()
    rx_err = r"^PROTOCOL kernel={} error result=\d+ trap"
    rx_restart = r"^PROTOCOL kernel={} restart=(\d+) cold from the lineage rc=0"
    try:
        m.until(lambda: recs(m.live_chain(), "LIN_ROUND"), 3600, "the round's opening")
        n = {k: len(m.com[k].items) for k in (1, 2, 3)}
        m.send(1, "ptrap\r")
        m.send(2, "ptrap\r")
        faults = {k: m.com[k].wait(rx_err.format(NAMES[k - 1]), 120, n[k])[1] for k in (1, 2)}
        restarts = {k: m.com[k].wait(rx_restart.format(NAMES[k - 1]), 120, n[k])[1] for k in (1, 2)}
        again = {k: m.com[k].wait(r"^PROTOCOL kernel={} says START kernel=\S+ runs=1".format(NAMES[k - 1]), 120,
                                  n[k])[1] for k in (1, 2)}
        m.until(lambda: recs(m.live_chain(), "LIN_PROBATION") or any(
            r["decision"] != S["DECIDE_ACCEPT"] for r in recs(m.live_chain(), "LIN_DECISION")), 2 * 3600,
                "the round's end")
        ended = len(m.live_chain())
        # past the bound: the leader's module faults again until it stays
        # down; the fault of the round above already counts in the hour
        n = {k: len(m.com[k].items) for k in (1, 2, 3)}
        down = None
        for i in range(4):
            k0 = len(m.com[1].items)
            m.send(1, "ptrap\r")
            _, hit = m.com[1].wait(r"^PROTOCOL kernel=time (?:restart=\d+ cold|down: (\d+) restarts)", 120, k0)
            if hit and hit.group(1):
                down = hit
                break
            time.sleep(5)
        judged = {k: m.com[k].wait(r"^MACHINE kernel=\S+ leader=time deaf: no answer for (\d+) s", 600, n[k])[1]
                  for k in (2, 3)}
        tk = None
        end = time.monotonic() + 300
        while not tk and time.monotonic() < end:
            for k in (2, 3):
                hit = m.com[k].find(r"^TAKEOVER kernel=(\S+) peer=time gen=\d+ start rc=(\d+) leader=(\S+)")
                if hit:
                    tk = hit[-1][1]
            time.sleep(2)
        time.sleep(10)
    finally:
        m.stop()
    chain, problem = m.chain()
    once, per = one_per_round(chain)
    d = recs(chain, "LIN_DECISION")
    took = [r for r in recs(chain, "LIN_LEAD") if text(r) == "leader silent"]
    how = (("accepted, probation " + ("passed" if recs(chain, "LIN_PROBATION", decision=S["PROBATION_PASSED"])
                                      else "open")) if d and d[0]["decision"] == S["DECIDE_ACCEPT"]
           else f"not accepted: {text(d[0]) if d else None}")
    ok1 = bool(all(faults.values()) and all(restarts.values()) and all(again.values()) and once and len(d) == 1
               and problem is None)
    m0.report("protocol fault: a module that faults mid-round is restarted cold and the round ends once", ok1,
              " | ".join(f"COM{k}: {faults[k] and faults[k].group(0)}; {restarts[k] and restarts[k].group(0)}; "
                         f"{again[k] and again[k].group(0)}" for k in (1, 2))
              + f" | the round was {how}; decisions per round {per}; {ended} records when it ended; chain "
              f"{'verifies' if problem is None else problem}")
    ok2 = bool(down and down.group(1) == "3" and all(judged.values()) and tk and took and took[-1]["author"] in (1, 2)
               and chain and chain[-1]["sum_leader"] in (1, 2))
    m0.report("protocol down: past three restarts the module stays down and the kernel loses the lead", ok2,
              f"{down and down.group(0)} | " + " | ".join(f"COM{k}: {v and v.group(0)}" for k, v in judged.items())
              + f" | {tk and tk.group(0)} | lineage LEAD by {[NAMES[r['writer']] for r in took]}, leader now "
              f"{NAMES[chain[-1]['sum_leader']] if chain else None}")


def heap():
    """The protocol module's heap stays bounded over many rounds, takeovers,
    mediations and cold restarts (tests/protocol/heap.py)."""
    p = subprocess.run([sys.executable, os.path.join(HERE, "protocol", "heap.py"), PROTOCOL, "30"],
                       capture_output=True, text=True, timeout=4 * 3600)
    lines = [l for l in p.stdout.splitlines() if l.startswith(("PASS", "FAIL"))]
    for l in lines:
        name, _, detail = l[5:].partition(": ")
        m0.report("heap " + name, l.startswith("PASS"), detail)
    if not lines:
        m0.report("heap of the protocol module", False, (p.stdout + p.stderr)[-400:])


def scenario_substitute():
    """Check 21 with the protocol: the previous image is substituted on the
    disk while the new generation is on probation; the protocol's restore is
    refused by the owner and nothing substituted runs."""
    m = Machine("substitute", [task(2, "crash-30s", probation=60)]).start()
    try:
        m.until(lambda: m.com[1].find(r"^SLOT kernel=time start subject=graph slot=1 gen=2"), 3 * 3600, "start")
        with open(m.disk, "r+b") as f:
            pos = (S["DISK_SLOT_LBA"] + 2 * S["DISK_SLOT_SECTORS"] + 1) * S["SECTOR_SIZE"] + 0x3000
            f.seek(pos)
            b = f.read(16)
            f.seek(pos)
            f.write(bytes(x ^ 0xA5 for x in b))
            f.flush()
            os.fsync(f.fileno())
        m.until(lambda: m.said(r"rollback-by-init status=(-?\d+)"), 600, "restore")
        res = m.said(r"rollback-by-init status=(-?\d+)")
        _, refuse = m.com[1].wait(r"^SLOT kernel=time refuse subject=graph slot=0 gen=1: image does not match", 30)
        time.sleep(3)
        img = m1a.running_image(m.qmp, open(os.path.join(BUILD, "graph-g1.elf"), "rb").read())
    finally:
        m.stop()
    reset = m.said(r"machine-rollback requested")
    ok = (res and int(res[-1][3].group(1)) == -S["LINEAGE_EINTEGRITY"] and refuse and not img[0] and not reset)
    m0.report("21 substituted previous image is not restored", bool(ok),
              f"{refuse and refuse.group(0)} | the protocol's restore status {res and res[-1][3].group(1)} "
              f"(EINTEGRITY), no machine reset asked; QMP: graph partition holds the substituted gen 1: {img[0]}")


def scenario_powercut():
    """Check 14 with the protocol: power cut at every step of the switch; on
    power-on the machine runs the last accepted generation and the protocol
    finishes the round from the lineage, without a second decision."""
    points = [("decision written", r"WRITE kernel=\S+ decision landed", 1),
              ("slot written, cell switched, on probation", r"^SLOT kernel=time install subject=graph", 1),
              ("new generation started, probation open", r"^SLOT kernel=time start subject=graph slot=1 gen=2", 1),
              ("probation passed", r"PROBATION kernel=\S+ graph generation 2 passed", 2)]
    out, ok = [], True
    for i, (what, pattern, expect) in enumerate(points):
        m = Machine(f"powercut{i}", [task(2, "graph-rule")]).start()
        try:
            cut = m.until(lambda: any(re.search(pattern, l) for n in (1, 2, 3) for l in m.com[n].lines()),
                          3 * 3600, what)
        finally:
            m.stop()
        m.start()
        try:
            _, b = m.com[2].wait(r"^BOOT kernel=graph gen=(\d+) ", 300)
            m.until(lambda: recs(m.live_chain(), "LIN_PROBATION", decision=S["PROBATION_PASSED"]), 3600,
                    "probation after power-on")
        finally:
            m.stop()
        chain, problem = m.chain()
        gen = int(b.group(1)) if b else None
        once, per = one_per_round(chain)
        fin = chain[-1]["sum_generation"][1] if chain else None
        good = cut and problem is None and gen == expect and once and fin == 2
        ok = ok and good
        out.append(f"cut {i + 1} ({what}): power-on runs graph gen {gen}, then the protocol "
                   f"{'finished the round' if fin == 2 else 'did not finish'} (generation {fin}), decisions {per}")
    m0.report("14 power cut at every step of the switch", ok, " | ".join(out))


def scenario_dispute():
    """Mediation over the lead on the machine. A round of time moves the lead
    to graph, with graph-b as standby; then graph and graph-b keep taking the
    lead from each other: graph halts, graph-b takes over; graph-b halts,
    graph takes over; graph halts, graph-b takes over. Mediation opens, the
    latecomer yields, and the lead goes back to graph by a planned switch.
    Every halt is the kernel's own shell command; every takeover is the
    machinery's (spec section 3)."""
    m = Machine("dispute", [task(1, "time-rule")]).start()
    out = []
    try:
        m.until(lambda: recs(m.live_chain(), "LIN_PROBATION"), 3 * 3600, "time's round")
        time.sleep(20)
        for n, k, other in ((2, "graph", m0.THIRD), (3, m0.THIRD, "graph"), (2, "graph", m0.THIRD)):
            start, ostart = len(m.com[n].items), len(m.com[5 - n].items)
            m.send(n, "halt\r")
            _, h = m.com[n].wait(rf"^HALT kernel={k} ", 30, start)
            _, tk = m.com[5 - n].wait(rf"^TAKEOVER kernel={other} peer={k} gen=\d+ start rc=", 240, ostart)
            _, up = m.com[n].wait(rf"^HB kernel={k} ", 300, start)
            out.append(f"{k} halted: {bool(h)}, {tk and tk.group(0)}, {k} beats again: {bool(up)}")
            time.sleep(60)
        m.until(lambda: [r for r in recs(m.live_chain(), "LIN_LEAD") if text(r).startswith("planned: mediation")],
                1800, "mediation")
        time.sleep(5)
        said = m.said(r"MEDIATE kernel=\S+ (.*)")
    finally:
        m.stop()
    chain, problem = m.chain()
    leads = recs(chain, "LIN_LEAD")
    took = [NAMES[r["author"]] for r in leads if text(r) == "leader silent"]
    back = [r for r in leads if text(r).startswith("planned: mediation")]
    ok = (problem is None and took == [m0.THIRD, "graph", m0.THIRD] and len(back) == 1 and back[0]["author"] == 1
          and back[0]["writer"] == 2 and chain[-1]["sum_leader"] == 1)
    m0.report(f"mediation: a lead dispute between graph and {m0.THIRD} is settled", bool(ok),
              f"{'; '.join(out)}; takeovers in the lineage by {took}; the protocol said: "
              f"{' | '.join(sorted(set(x[3].group(1) for x in said)))}; then '{text(back[0]) if back else None}' "
              f"written by {NAMES[back[0]['writer']] if back else None}; leader now "
              f"{NAMES[chain[-1]['sum_leader']] if chain else None}; chain "
              f"{'verifies' if problem is None else problem}")


def golden():
    p = subprocess.run([sys.executable, os.path.join(HERE, "protocol", "golden.py"), PROTOCOL],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    lines = [l for l in p.stdout.splitlines() if l.startswith(("PASS", "FAIL"))]
    for l in lines:
        name, _, detail = l[5:].partition(": ")
        m0.report("golden " + name, l.startswith("PASS"), detail)
    if not lines:
        m0.report("golden tests of the protocol module", False, p.stdout[-400:])


def regressions():
    log = open(os.path.join(BUILD, "m1b-m1a.log")).read() if os.path.exists(os.path.join(BUILD, "m1b-m1a.log")) else ""
    mm = re.search(r"m1a: (\d+)/(\d+) checks passed", log)
    m05 = open(os.path.join(BUILD, "m1a-m05.log")).read() if os.path.exists(os.path.join(BUILD, "m1a-m05.log")) else ""
    m0.report("1 milestones 0, 0.5 and 1 part A stay green",
              bool(mm and mm.group(1) == mm.group(2)) and "m0: 10/10 checks passed" in m05
              and "m05: 7/7 checks passed" in m05,
              f"m0 10/10 and m05 7/7 (tests/m05.sh); tests/m1a.sh: {mm and mm.group(0)}")
    same = open(os.path.join(BUILD, "m1a-repro.log")).read() if os.path.exists(os.path.join(BUILD, "m1a-repro.log")) else ""
    line = [l for l in same.splitlines() if l.endswith("build/protocol.wasm")]
    m0.report("2 protocol.wasm builds reproducibly", "repro ok" in same and bool(line) and "same" in line[0],
              f"tools/repro-check.sh: {line and line[0]}")


def scenario_19():
    res, s19 = m1a.checker_scenarios()
    # a fixture that was never built (tests/m0.sh builds them) is not a rejection
    res = {n: ok and os.path.exists(os.path.join(BUILD, "inv2", n + ".elf")) for n, ok in res.items()}
    rej = [r for r in results if r[0].startswith("5 planted")]
    m0.report("19 neighbour writes, VMX and LAPIC disabling rejected",
              all(res.get(n) for n in s19) and bool(rej and rej[0][1]),
              "checker rejects " + ", ".join(f"{n}={res.get(n)}" for n in s19) + "; the planted ICR write is "
              "rejected in a protocol round (check 5)")


def main():
    only = [x for x in os.environ.get("M1B_ONLY", "").split(",") if x]
    os.makedirs(os.path.join(BUILD, "m1b-run"), exist_ok=True)
    steps_ = [("regressions", regressions), ("golden", golden), ("cycle", scenario_cycle),
              ("reject", scenario_reject), ("s19", scenario_19),
              ("crash", lambda: scenario_probation("crash", "crash-30s", ["16 hang in probation, rolled back by "
                                                                          "the protocol through INIT"])),
              ("maskspin", lambda: scenario_probation("maskspin", "mask-spin", [
                  "17 beating but masked kernel rolled back by the protocol"])),
              ("version", lambda: scenario_probation("version", "letter-version", [
                  "24 letters of an unknown protocol version: the generation is rolled back"])),
              ("reaccept", scenario_reaccept),
              ("silent", scenario_silent_witness), ("halted", scenario_halted_leader),
              ("substitute", scenario_substitute), ("powercut", scenario_powercut),
              ("dispute", scenario_dispute), ("journal", scenario_journal), ("deaf", scenario_deaf),
              ("heap", heap), ("ptrap", scenario_ptrap)]
    for name, fn in steps_:
        if not only or name in only:
            try:
                fn()
            except Exception as e:  # a scenario that breaks is a failed check, and the others still run
                m0.report(f"{name} scenario", False, f"raised {e!r}")
    total = len(results)
    good = sum(1 for _, ok in results if ok)
    print(f"m1b: {good}/{total} checks passed", flush=True)
    return 0 if good == total else 1


if __name__ == "__main__":
    sys.exit(main())
