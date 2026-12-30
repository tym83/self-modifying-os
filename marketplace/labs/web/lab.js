const $ = (id) => document.getElementById(id);
const KERNELS = ["time", "graph", "graph-b"];
const PATCHES = {
  "time-rule": "a new line in every report of time",
  "graph-rule": "a new rewriting rule that greets",
  "graph-tune": "a small independent change of graph",
  "planted-sipi": "writes to a register only the handoff code may use",
  "crash-30s": "crashes 30 seconds after its start",
  "mask-spin": "goes on beating, but stops answering",
};
const FITS = (kernel) => Object.keys(PATCHES).filter((p) => (p === "time-rule") === (kernel === "time"));
const EXERCISES = [
  {
    id: "cycle", title: "Replace all three kernels",
    goal: "Every kernel has to run its second generation and pass its probation, the kernel that leads included. One change is missing from the list. While the rounds go on, watch what the leader does before its own turn.",
    tasks: [["time", "time-rule"], ["graph", "graph-rule"]],
  },
  {
    id: "trust", title: "Win back trust",
    goal: "The first change breaks a rule of the system, and the kernel that wrote it loses trust. Let the rounds go on until that kernel is forgiven. The author is chosen anew for every round, and this list ends before its turn comes again.",
    tasks: [["graph", "planted-sipi"], ["graph", "graph-rule"]],
  },
  {
    id: "silent", title: "The witness stops answering",
    goal: "No kernel may replace another alone. Freeze the witness of a round before the round is decided, and find out how the round ends. A round here has 300 seconds.",
    tasks: [["graph", "graph-rule"]],
  },
  {
    id: "leader", title: "The leader halts in the middle",
    goal: "Halt the kernel that leads while a round is open. Another kernel takes over. The round has to be decided all the same, and only once.",
    tasks: [["graph-b", "graph-rule"]],
  },
  {
    id: "probation", title: "A heartbeat is not enough",
    goal: "Have a new generation taken back that never lost its heartbeat. The change in the list makes a kernel fall silent altogether, which is too easy to notice.",
    tasks: [["graph", "crash-30s"]],
  },
];

const el = (tag, props = {}, ...children) => {
  const node = Object.assign(document.createElement(tag), props);
  node.append(...children);
  return node;
};
const clock = (t) => `${String(Math.floor(t / 60)).padStart(2, "0")}:${String(Math.floor(t % 60)).padStart(2, "0")}`;
const store = {
  get: () => { try { return JSON.parse(localStorage.getItem("selfos-lab") ?? "[]"); } catch { return []; } },
  add: (id) => { try { localStorage.setItem("selfos-lab", JSON.stringify([...new Set([...store.get(), id])])); } catch { /* the page works without it */ } },
};

let worker, waiting, count = 0;
function launch() {
  worker?.terminate();
  waiting = new Map();
  worker = new Worker("worker.js", { type: "module" });
  worker.onmessage = ({ data: { id, result, error } }) => {
    const { resolve, reject } = waiting.get(id);
    waiting.delete(id);
    if (error === undefined) resolve(result);
    else reject(new Error(error));
  };
  worker.onerror = (e) => {
    for (const { reject } of waiting.values()) reject(new Error(e.message || "The browser cannot run the lab."));
    waiting.clear();
  };
}
const call = (name, ...args) => new Promise((resolve, reject) => {
  waiting.set(++count, { resolve, reject });
  worker.postMessage({ id: count, call: name, args });
});

let exercise, chosen, tasks, state = null, busy = false;

async function act(what) {
  if (busy) return;
  busy = true;
  document.body.setAttribute("aria-busy", "true");
  buttons();
  try {
    await what();
  } catch (e) {
    $("verdict").textContent = e.message;
  }
  busy = false;
  document.body.removeAttribute("aria-busy");
  buttons();
  // A link to another exercise may have been followed meanwhile.
  if (location.hash.slice(1) !== chosen) choose(location.hash.slice(1));
}

function buttons() {
  for (const id of ["next", "ten", "minute", "check"]) $(id).disabled = busy || !state;
  for (const id of ["add", "start"]) $(id).disabled = busy || !!state;
  $("again").disabled = busy;
  for (const x of $("tasks").querySelectorAll("select, button")) x.disabled = busy || !!state;
  for (const b of $("kernels").querySelectorAll("button")) b.disabled = busy || b.dataset.state !== "running";
}

function drawTasks() {
  $("tasks").replaceChildren(...tasks.map((task, i) => {
    const kernel = el("select", {}, ...KERNELS.map((k) => el("option", { value: k, textContent: k, selected: k === task[0] })));
    kernel.setAttribute("aria-label", `Kernel of change ${i + 1}`);
    const patch = el("select", {}, ...FITS(task[0]).map((p) => el("option", { value: p, textContent: `${p}: ${PATCHES[p]}`, selected: p === task[1] })));
    patch.setAttribute("aria-label", `Change ${i + 1}`);
    kernel.addEventListener("change", () => {
      tasks[i] = [kernel.value, FITS(kernel.value).includes(task[1]) ? task[1] : FITS(kernel.value)[0]];
      drawTasks();
    });
    patch.addEventListener("change", () => { tasks[i][1] = patch.value; });
    const remove = el("button", { type: "button", textContent: "Remove" });
    remove.setAttribute("aria-label", `Remove change ${i + 1}`);
    remove.addEventListener("click", () => { tasks.splice(i, 1); drawTasks(); });
    return el("li", { className: "row" }, kernel, patch, remove);
  }));
  buttons();
}

const VERDICTS = { DECISION: ["", "accept", "reject", "abort"], CHECK: ["", "pass", "reject"], BUILD: ["", "author", "witness"], PROBATION: ["", "passed", "rolled back"] };

function show(json) {
  state = JSON.parse(json);
  $("clock").textContent = `Clock: ${clock(state.time)}. ${state.leader} leads.`;
  const open = state.open ? state.records.findLast((r) => r.kind === "ROUND") : null;
  $("kernels").replaceChildren(...KERNELS.map((k) => {
    const role = open && (open.kernel === k ? "is being replaced" : open.author === k ? "author" : "witness");
    const facts = [`generation ${state.generations[k]}`, state.leader === k ? "leads" : "", role ?? "", state.kernels[k] === "running" ? "" : state.kernels[k]].filter(Boolean);
    const act2 = (name, title) => {
      const b = el("button", { type: "button", textContent: name });
      b.setAttribute("aria-label", `${name} ${k}`);
      b.title = title;
      b.dataset.state = state.kernels[k];
      b.addEventListener("click", () => act(async () => show(await call("disturb", name.toLowerCase(), k))));
      return b;
    };
    return el("article", { className: state.kernels[k] }, el("h4", { textContent: k }), el("p", { textContent: facts.join(" · ") }),
      el("p", { className: "row" }, act2("Freeze", "Its protocol stops answering, its heartbeat goes on"), act2("Halt", "The whole kernel stops")));
  }));
  $("lineage").replaceChildren(...state.records.map((r) => el("tr", {},
    ...[r.index, `${r.kind} ${VERDICTS[r.kind]?.[r.decision] ?? ""}`.trim(), r.round || "", r.kind === "LEAD" ? `${r.author} leads` : r.kernel,
      r.generation || "", r.writer, r.reason].map((c) => el("td", { textContent: c })))));
  const box = $("lineage").closest(".scroll");
  box.scrollTop = box.scrollHeight;
  const words = ["", "says", "complains"];
  $("log").append(...state.said.map(([t, k, stream, text]) => `${clock(t)} ${k} ${words[stream]} ${text}\n`.replace("  ", " ")));
  $("log").scrollTop = $("log").scrollHeight;
}

function drawExercises() {
  const done = store.get();
  $("exercises").replaceChildren(...EXERCISES.map((x) => {
    const a = el("a", { href: `#${x.id}`, textContent: x.title });
    if (x === exercise) a.setAttribute("aria-current", "page");
    return el("li", {}, a, done.includes(x.id) ? " (done)" : "");
  }));
}

function choose(id) {
  chosen = id;
  exercise = EXERCISES.find((x) => x.id === id) ?? EXERCISES[0];
  tasks = exercise.tasks.map((t) => [...t]);
  state = null;
  $("title").textContent = exercise.title;
  $("goal").textContent = exercise.goal;
  for (const x of ["kernels", "lineage", "log", "clock", "verdict"]) $(x).replaceChildren();
  drawExercises();
  drawTasks();
}

$("add").addEventListener("click", () => { tasks.push(["graph", "graph-tune"]); drawTasks(); });
$("start").addEventListener("click", () => act(async () => {
  $("verdict").textContent = "Starting";
  show(await call("start", tasks));
  $("verdict").textContent = "";
}));
$("again").addEventListener("click", () => choose(chosen));
const forward = (seconds, record) => () => act(async () => { $("verdict").textContent = ""; show(await call("forward", seconds, record)); });
$("next").addEventListener("click", forward(600, true));
$("ten").addEventListener("click", forward(10, false));
$("minute").addEventListener("click", forward(60, false));
$("check").addEventListener("click", () => act(async () => {
  const missing = await call("check", exercise.id);
  if (!missing) {
    store.add(exercise.id);
    drawExercises();
  }
  $("verdict").textContent = missing || "Done.";
}));
addEventListener("hashchange", () => { if (!busy) choose(location.hash.slice(1)); });
launch();
choose(location.hash.slice(1));
document.body.dataset.ready = "true";
