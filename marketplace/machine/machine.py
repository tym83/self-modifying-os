#!/usr/bin/env python3
"""Runs the machine of milestone 1B and shows it in a browser.

One QEMU guest at a time, started the way tests/m1a.py starts it: the UEFI boot
disk, the lineage disk with the user's tasks, seven processors under TCG, and
tools/build-service.py next to it on the guest's memory file. The programs of
the repository are used as they are; this file only starts them, keeps what
they print, and serves it.

Everything a visitor sees comes from three places outside the guest's control:
the serial ports as QEMU delivers them, the lineage disk read with
tools/lineage.py, and the log of the build service. Every line carries the time
at which it arrived, in seconds since power-on.

Settings come from the environment: SELFOS_ROOT, SELFOS_DATA, SELFOS_SCENARIO,
SELFOS_IDLE_MINUTES, SELFOS_USER, SELFOS_PASSWORD, SELFOS_PORT.
"""
import base64
import collections
import hmac
import http.server
import json
import os
import re
import secrets
import shutil
import signal
import socket
import subprocess
import sys
import threading
import time

ROOT = os.environ.get("SELFOS_ROOT", "/opt/selfos")
DATA = os.environ.get("SELFOS_DATA", "/data")
BUILD = os.path.join(ROOT, "build")
WEB = os.path.join(os.path.dirname(os.path.abspath(__file__)), "web")
OVMF_CODE = "/usr/share/OVMF/OVMF_CODE_4M.fd"
OVMF_VARS = "/usr/share/OVMF/OVMF_VARS_4M.fd"

sys.path.insert(0, os.path.join(ROOT, "tools"))
import lineage as L  # noqa: E402
from selfos_spec import C  # noqa: E402

CONSOLES = {1: "time", 2: "graph", 3: "graph-b"}
# Lines that a healthy kernel repeats for ever. They are kept apart, so that
# they never push the interesting ones out of the history.
CHATTER = re.compile(r"^(HB|STAT|WORK) ")
# The firmware clears the screen of a terminal that is not there.
ESCAPES = re.compile(r"\x1b\[[0-9;=?]*[A-Za-z]")


def task(mask, patch, probation=20, limit=1800):
    return f"{mask}:" + json.dumps({"patch": patch, "class": 1, "limit": limit, "probation": probation})


# The tasks are those of tests/m1b.py. `ends` is how many rounds end.
SCENARIOS = {
    "cycle": {
        "title": "Rebuild all three kernels",
        "tasks": [task(1, "time-rule"), task(2, "graph-rule"), task(4, "graph-rule")],
        "ends": 3,
    },
    "reject": {
        "title": "Reject a change that breaks a rule, then accept two others",
        "tasks": [task(2, "planted-sipi"), task(2, "graph-rule"), task(2, "graph-tune")],
        "ends": 3,
    },
    "crash": {
        "title": "Take back a kernel that crashes after 30 seconds",
        "tasks": [task(2, "crash-30s", probation=60)],
        "ends": 1,
    },
    "hang": {
        "title": "Take back a kernel that beats but no longer answers",
        "tasks": [task(2, "mask-spin", probation=60)],
        "ends": 1,
    },
}


class History:
    """What the machine printed, and who is waiting to read more of it."""

    def __init__(self, run):
        self.run, self.next = run, 0
        self.lines = collections.deque(maxlen=20000)
        self.chatter = collections.deque(maxlen=3000)
        self.changed = threading.Condition()

    def add(self, t, source, text):
        with self.changed:
            entry = (self.next, round(t, 2), source, text)
            (self.chatter if CHATTER.match(text) else self.lines).append(entry)
            self.next += 1
            self.changed.notify_all()

    def touch(self):
        with self.changed:
            self.changed.notify_all()

    def after(self, last):
        with self.changed:
            return sorted(e for q in (self.lines, self.chatter) for e in q if e[0] > last)


class Qmp:
    def __init__(self, path, tries=300):
        for i in range(tries):
            try:
                self.s = socket.socket(socket.AF_UNIX)
                self.s.connect(path)
                break
            except OSError:
                self.s.close()
                if i == tries - 1:
                    raise
                time.sleep(0.1)
        self.f = self.s.makefile("rw")
        json.loads(self.f.readline())
        self.cmd("qmp_capabilities")

    def cmd(self, name, **args):
        self.f.write(json.dumps({"execute": name, "arguments": args}) + "\n")
        self.f.flush()
        while True:
            r = json.loads(self.f.readline())
            if "return" in r:
                return r["return"]
            if "error" in r:
                raise RuntimeError(f"QMP {name}: {r['error']}")


class Machine:
    """One power-on, from a blank lineage disk to power-off."""

    def __init__(self, number, scenario):
        self.number, self.scenario = number, scenario
        self.spec = SCENARIOS[scenario]
        self.history = History(number)
        self.phase, self.why = "starting", ""
        self.power_on = self.ended = None
        self.since = time.time()
        self.kernels = {k: {"generation": None, "beat": None, "hears": []} for k in CONSOLES.values()}
        self.records, self.problem = [], None
        self.vm = self.svc = self.qmp = None
        self.serial, self.typing = {}, threading.Lock()
        self.off = threading.Event()
        self.dir = os.path.join(DATA, "run")
        self.disk = os.path.join(self.dir, "lineage.img")

    def elapsed(self):
        return time.monotonic() - self.power_on if self.power_on else 0.0

    # ---- power-on, as tests/m1a.py and tests/m1b.py do it
    def start(self):
        shutil.rmtree(self.dir, ignore_errors=True)
        os.makedirs(self.dir)
        tree = subprocess.check_output([sys.executable, os.path.join(ROOT, "tools", "tree-hash.py"), ROOT, "Makefile",
                                        "boot", "kernels", "shared", "tools"], text=True).strip()
        args = [sys.executable, os.path.join(ROOT, "tools", "mkdisk.py"), "lineage", self.disk,
                "--protocol", os.path.join(BUILD, "protocol.wasm"), "--source-hash", tree]
        for name, image in (("time", "time.elf"), ("graph", "graph-g1.elf"), ("graphb", "graphb-g1.elf")):
            args += ["--image", f"{name}={os.path.join(BUILD, image)}"]
        for t in self.spec["tasks"]:
            args += ["--task", t]
        subprocess.run(args, check=True)
        shutil.copyfile(os.path.join(BUILD, "m1a", "boot.img"), os.path.join(self.dir, "boot.img"))
        shutil.copyfile(OVMF_VARS, os.path.join(self.dir, "vars.fd"))

        ram, qmp = os.path.join(self.dir, "ram"), os.path.join(self.dir, "qmp.sock")
        self.svc = subprocess.Popen(
            [sys.executable, os.path.join(ROOT, "tools", "build-service.py"), "--ram", ram,
             "--store", os.path.join(self.dir, "store"), "--image", os.path.join(BUILD, "graph-g2.elf")],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
        threading.Thread(target=self.read_builder, daemon=True).start()
        # -S: the machine waits until every serial port has its reader, so that
        # not one line is lost.
        args = ["qemu-system-x86_64", "-S", "-machine", "q35,memory-backend=ram", "-object",
                f"memory-backend-file,id=ram,size=2G,mem-path={ram},share=on", "-m", "2G", "-smp", "7",
                "-accel", "tcg", "-display", "none", "-no-shutdown",
                "-drive", f"if=pflash,format=raw,unit=0,readonly=on,file={OVMF_CODE}",
                "-drive", f"if=pflash,format=raw,unit=1,file={self.dir}/vars.fd",
                "-fw_cfg", "name=opt/ovmf/X-PciMmio64Mb,string=0",
                "-drive", f"if=ide,format=raw,file={self.dir}/boot.img",
                "-drive", f"if=none,id=lin,format=raw,file={self.disk}",
                "-device", "virtio-blk-pci,drive=lin,disable-legacy=on",
                "-qmp", f"unix:{qmp},server=on,wait=off"]
        for n in CONSOLES:
            args += ["-chardev", f"socket,id=com{n},path={self.dir}/com{n}.sock,server=on,wait=off",
                     "-serial", f"chardev:com{n}"]
        self.vm = subprocess.Popen(args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
        threading.Thread(target=self.read_qemu, daemon=True).start()
        self.qmp = Qmp(qmp)
        for n in CONSOLES:
            s = socket.socket(socket.AF_UNIX)
            s.connect(f"{self.dir}/com{n}.sock")
            self.serial[n] = s
        self.power_on = time.monotonic()
        self.since = time.time()
        for n in CONSOLES:
            threading.Thread(target=self.read_serial, args=(n,), daemon=True).start()
        threading.Thread(target=self.read_lineage, daemon=True).start()
        self.phase = "running"
        self.say("power on")
        self.qmp.cmd("cont")

    def say(self, text):
        """A line of this program. It has a source of its own, "machine"."""
        self.history.add(self.elapsed(), "machine", text)
        print(f"[run {self.number} {self.elapsed():8.1f}] {text}", flush=True)

    # ---- the three sources
    def read_builder(self):
        for line in self.svc.stdout:
            self.history.add(self.elapsed(), "builder", line.rstrip())

    def read_qemu(self):
        for line in self.vm.stdout:
            self.say("qemu: " + line.rstrip())
        code = self.vm.wait()
        if not self.off.is_set():
            self.phase, self.why = "failed", f"QEMU ended with status {code}"
            self.say(self.why)
            self.power_off(None)

    def read_serial(self, n):
        name, part = CONSOLES[n], b""
        while True:
            try:
                data = self.serial[n].recv(65536)
            except OSError:
                return
            if not data:
                return
            *lines, part = (part + data).split(b"\n")
            for raw in lines:
                line = ESCAPES.sub("", raw.decode(errors="replace")).replace("\x1b", "").rstrip("\r")
                self.note(name, line)
                self.history.add(self.elapsed(), name, line)

    def note(self, name, line):
        k = self.kernels[name]
        # graph-b runs graph's sources, and its lines name it.
        if m := re.match(r"BOOT kernel=\S+ gen=(\d+) ", line):
            k["generation"] = int(m[1])
        elif line.startswith("HB kernel="):
            k["beat"] = round(self.elapsed(), 1)
            m = re.search(r"hears=(\S+)", line)
            k["hears"] = m[1].split(",") if m else []

    def read_lineage(self):
        """New records of the lineage, read from the disk as they are written."""
        base, idle = C["DISK_LINEAGE_LBA"] * C["SECTOR_SIZE"], None
        limit = float(os.environ.get("SELFOS_IDLE_MINUTES", "30")) * 60
        while not self.off.wait(1):
            try:
                with open(self.disk, "rb") as f:
                    f.seek(base + len(self.records) * C["LINEAGE_RECORD_SIZE"])
                    fresh = any(f.read(16))
                if fresh:
                    # A record that is being written may not verify yet; the
                    # next look decides, and only a lasting problem is shown.
                    chain, problem = L.read_chain(self.disk)
                    for r in chain[len(self.records):]:
                        self.records.append(self.describe(r))
                    self.problem = problem if problem and problem == getattr(self, "_seen", None) else None
                    self._seen = problem
                    self.history.touch()
            except Exception as e:  # the machine goes on without its reader
                self.say(f"cannot read the lineage: {e!r}")
            ended = sum(1 for r in self.records if r["ends"])
            if ended >= self.spec["ends"] and self.phase == "running":
                self.phase, idle = "finished", self.elapsed()
                self.say(f"rounds ended: {ended}")
            if idle is not None and limit > 0 and self.elapsed() - idle > limit:
                self.say(f"nothing to do for {limit / 60:g} minutes")
                self.power_off("off")
                return

    def describe(self, r):
        def text(field):
            return r[field][:r[field + "_length"]].decode(errors="replace")
        kind = L.KINDS[r["kind"]]
        verdict = {"DECISION": {C["DECIDE_ACCEPT"]: "accept", C["DECIDE_REJECT"]: "reject", C["DECIDE_ABORT"]: "abort"},
                   "CHECK": {C["CHECK_PASS"]: "pass", C["CHECK_REJECT"]: "reject"},
                   "BUILD": {C["ROLE_AUTHOR"]: "author", C["ROLE_WITNESS"]: "witness"},
                   "PROBATION": {C["PROBATION_PASSED"]: "passed", C["PROBATION_ROLLED_BACK"]: "rolled back"},
                   }.get(kind, {}).get(r["decision"], "")
        # What was on the disk before power-on has no time of its own.
        before = kind in ("GENESIS", "TASK")
        return {"index": r["index"], "t": 0 if before else round(self.elapsed(), 1), "kind": kind, "round": r["round"],
                "kernel": L.NAMES.get(r["kernel"], "protocol") if kind != "TASK"
                else ", ".join(L.NAMES[k] for k in range(3) if r["kernel"] >> k & 1),
                "generation": r["generation"], "author": L.NAMES.get(r["author"]), "witness": L.NAMES.get(r["witness"]),
                "writer": L.NAMES.get(r["writer"]), "verdict": verdict, "image": r["image_hash"].hex()[:16],
                "source": r["source_hash"].hex()[:16], "size": r["image_size"], "hash": r["hash"].hex()[:16],
                "reason": text("reason"), "trust": text("trust"),
                "generations": r["sum_generation"], "leader": L.NAMES[r["sum_leader"]],
                "standby": L.NAMES[r["sum_standby"]],
                "ends": kind == "PROBATION" or kind == "DECISION" and verdict != "accept"}

    # ---- what a visitor may do
    def type(self, n, text):
        with self.typing:
            self.history.add(self.elapsed(), "visitor", f"{CONSOLES[n]}> {text}")
            for ch in text + "\r":  # the serial port takes 16 bytes at a time
                self.serial[n].sendall(ch.encode("ascii"))
                time.sleep(0.02)

    def power_off(self, phase):
        """As a pulled plug would: QEMU ends at once."""
        if self.off.is_set():
            return
        self.off.set()
        self.ended = self.elapsed()
        if phase:
            self.phase = phase
            self.say("power off")
        for p in (self.vm, self.svc):
            if p and p.poll() is None:
                p.terminate()
                try:
                    p.wait(10)
                except subprocess.TimeoutExpired:
                    p.kill()
                    p.wait()
        for s in self.serial.values():
            s.close()
        # Two gigabytes of memory file; the records and the lines stay in here.
        shutil.rmtree(self.dir, ignore_errors=True)
        self.history.touch()

    def state(self):
        return {"run": self.number, "scenario": self.scenario, "title": self.spec["title"], "ends": self.spec["ends"],
                "phase": self.phase, "why": self.why, "since": self.since,
                "elapsed": round(self.ended if self.ended is not None else self.elapsed(), 1),
                "kernels": self.kernels, "records": self.records, "problem": self.problem,
                "scenarios": {k: v["title"] for k, v in SCENARIOS.items()}}


class Keeper:
    """The machine that runs now. Starting another one ends it."""

    def __init__(self):
        self.lock, self.machine, self.count = threading.Lock(), None, 0

    def run(self, scenario):
        with self.lock:
            if self.machine:
                self.machine.power_off("off")
            self.count += 1
            m = self.machine = Machine(self.count, scenario)
            try:
                m.start()
            except Exception as e:
                m.phase, m.why = "failed", f"the machine did not start: {e}"
                m.say(m.why)
                m.power_off(None)

    def stop(self):
        with self.lock:
            if self.machine:
                self.machine.power_off("off")


KEEPER = Keeper()
USER = os.environ.get("SELFOS_USER") or "visitor"
PASSWORD = os.environ.get("SELFOS_PASSWORD", "")
READERS = threading.BoundedSemaphore(64)
FILES = {"/": ("index.html", "text/html; charset=utf-8"), "/app.js": ("app.js", "text/javascript; charset=utf-8"),
         "/style.css": ("style.css", "text/css; charset=utf-8"), "/logo.svg": ("logo.svg", "image/svg+xml")}


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    server_version, sys_version = "self-modifying-os", ""
    timeout = 60

    def log_message(self, *args):
        pass

    def allowed(self):
        kind, _, given = self.headers.get("Authorization", "").partition(" ")
        try:
            given = base64.b64decode(given, validate=True)
        except ValueError:
            given = b""
        if kind.lower() == "basic" and hmac.compare_digest(given, f"{USER}:{PASSWORD}".encode()):
            return True
        self.answer(401, b"This page asks for a user and a password.\n", "text/plain; charset=utf-8",
                    {"WWW-Authenticate": 'Basic realm="self-modifying OS", charset="UTF-8"'})
        return False

    def answer(self, code, body, kind="application/json", headers=None):
        self.send_response(code)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("Content-Security-Policy", "default-src 'self'; frame-ancestors 'none'")
        for k, v in (headers or {}).items():
            self.send_header(k, v)
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(body)

    def refuse(self, code, why):
        self.answer(code, json.dumps({"error": why}).encode())

    def do_GET(self):
        path = self.path.partition("?")[0]
        if path == "/healthz":
            return self.answer(200, b"ok\n", "text/plain")
        if not self.allowed():
            return None
        m = KEEPER.machine
        if path in FILES:
            name, kind = FILES[path]
            with open(os.path.join(WEB, name), "rb") as f:
                return self.answer(200, f.read(), kind)
        if path == "/api/state":
            return self.answer(200, json.dumps(m.state()).encode())
        if path == "/api/log":
            text = "".join(f"{t:9.2f} {source:8s} {line}\n" for _, t, source, line in m.history.after(-1))
            return self.answer(200, text.encode(), "text/plain; charset=utf-8",
                               {"Content-Disposition": f'attachment; filename="run-{m.number}-{m.scenario}.log"'})
        if path == "/api/events":
            return self.events()
        return self.refuse(404, "no such page")

    do_HEAD = do_GET

    def events(self):
        """Lines and state as they come (Server-Sent Events)."""
        if not READERS.acquire(blocking=False):
            return self.refuse(503, "too many readers")
        try:
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Cache-Control", "no-store")
            self.send_header("X-Accel-Buffering", "no")
            self.send_header("Connection", "close")
            self.end_headers()
            self.close_connection = True
            run, _, last = self.headers.get("Last-Event-ID", "").partition("-")
            last = int(last) if last.isdigit() else -1
            told = None
            while True:
                m = KEEPER.machine
                if str(m.number) != run:
                    run, last = str(m.number), -1
                    self.wfile.write(f"event: run\ndata: {run}\n\n".encode())
                lines = m.history.after(last)
                for i in range(0, len(lines), 500):
                    part = lines[i:i + 500]
                    last = part[-1][0]
                    data = json.dumps([e[1:] for e in part])
                    self.wfile.write(f"id: {run}-{last}\nevent: lines\ndata: {data}\n\n".encode())
                # The clock is in every state, so an unchanged machine still says it lives.
                state = json.dumps(m.state())
                if state != told:
                    told = state
                    self.wfile.write(f"event: state\ndata: {state}\n\n".encode())
                else:
                    self.wfile.write(b": alive\n\n")
                self.wfile.flush()
                with m.history.changed:
                    if m.history.next - 1 <= last:
                        m.history.changed.wait(5)
                time.sleep(0.5)  # a burst of lines goes out as one message
        except OSError:
            pass  # the reader left
        finally:
            READERS.release()

    def do_POST(self):
        if not self.allowed():
            return None
        # A page of another site can't send this type without asking first.
        if self.headers.get("Content-Type", "").partition(";")[0].strip() != "application/json":
            return self.refuse(415, "send JSON")
        try:
            size = int(self.headers.get("Content-Length", "0"))
            if not 0 <= size <= 4096:
                raise ValueError("too long")
            body = json.loads(self.rfile.read(size))
            if not isinstance(body, dict):
                raise ValueError("send an object")
        except ValueError as e:
            self.close_connection = True
            return self.refuse(400, str(e))
        if self.path == "/api/run":
            if body.get("scenario") not in SCENARIOS:
                return self.refuse(400, "no such scenario")
            threading.Thread(target=KEEPER.run, args=(body["scenario"],), daemon=True).start()
            return self.answer(202, b"{}")
        if self.path == "/api/off":
            threading.Thread(target=KEEPER.stop, daemon=True).start()
            return self.answer(202, b"{}")
        if self.path == "/api/type":
            m, n, text = KEEPER.machine, body.get("console"), body.get("text")
            if n not in (1, 2, 3) or not isinstance(text, str) or not re.fullmatch(r"[ -~]{1,60}", text):
                return self.refuse(400, "a console from 1 to 3 and up to 60 printable characters")
            if m.phase not in ("running", "finished"):
                return self.refuse(409, "the machine is off")
            try:
                m.type(n, text)
            except OSError:
                return self.refuse(409, "the machine is off")
            return self.answer(202, b"{}")
        return self.refuse(404, "no such page")


class Server(http.server.ThreadingHTTPServer):
    daemon_threads = True

    def handle_error(self, request, client_address):
        if not isinstance(sys.exc_info()[1], OSError):
            super().handle_error(request, client_address)


def main():
    global PASSWORD
    scenario = os.environ.get("SELFOS_SCENARIO") or "cycle"
    if scenario not in SCENARIOS:
        sys.exit(f"SELFOS_SCENARIO: {scenario} is not one of {', '.join(SCENARIOS)}")
    port = int(os.environ.get("SELFOS_PORT", "8080"))
    if not PASSWORD:
        PASSWORD = secrets.token_urlsafe(12)
        print(f"user {USER}, password {PASSWORD} (set SELFOS_PASSWORD to choose one)", flush=True)

    def leave(*_):
        KEEPER.stop()
        os._exit(0)
    signal.signal(signal.SIGTERM, lambda *_: threading.Thread(target=leave).start())
    KEEPER.machine = Machine(0, scenario)  # until the first one is there
    server = Server(("", port), Handler)
    threading.Thread(target=KEEPER.run, args=(scenario,), daemon=True).start()
    print(f"listening on port {port}", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        leave()


if __name__ == "__main__":
    main()
