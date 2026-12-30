// Shows what machine.py sends: lines of the consoles and the build service, and
// the state, which includes the lineage. Nothing here is made up or repeated:
// without a machine the page is empty.
const $ = (id) => document.getElementById(id);
const KERNELS = [
  { name: "time", console: 1, about: "Written in C. Processors 0 and 1. Keeps a journal of every input and can replay it.", commands: ["halt", "stat"] },
  { name: "graph", console: 2, about: "Written in a Lisp with its own compiler. Processors 2 and 3. Computes by rewriting a net.", commands: ["halt"] },
  { name: "graph-b", console: 3, about: "A second copy of graph in the third partition. Processors 4 and 5.", commands: ["halt"] },
];
const KEEP = 3000; // lines on the page for each console; the download has more
const REPEATS = /^(HB|STAT|WORK) /;

let state = null;
let received = 0; // when the state came, for the clock between two states

const el = (tag, props = {}, ...children) => {
  const node = Object.assign(document.createElement(tag), props);
  node.append(...children);
  return node;
};
const clock = (s) => {
  const t = Math.max(0, Math.floor(s));
  const two = (n) => String(n).padStart(2, "0");
  return t >= 3600 ? `${Math.floor(t / 3600)}:${two(Math.floor(t / 60) % 60)}:${two(t % 60)}` : `${two(Math.floor(t / 60))}:${two(t % 60)}`;
};
const alive = () => state && (state.phase === "running" || state.phase === "finished");
const now = () => (alive() ? state.elapsed + (performance.now() - received) / 1000 : state?.elapsed ?? 0);

async function post(path, body) {
  const answer = await fetch(path, { method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify(body) });
  if (!answer.ok) $("status").textContent = (await answer.json().catch(() => ({}))).error ?? `The server answered ${answer.status}`;
}

for (const k of KERNELS) {
  k.log = el("pre", { className: "log", tabIndex: 0 });
  k.log.setAttribute("aria-label", `Console of ${k.name}`);
  k.facts = el("p", { className: "facts" });
  const input = el("input", { type: "text", maxLength: 60, autocomplete: "off", spellcheck: false });
  input.setAttribute("aria-label", `Command for ${k.name}`);
  const form = el("form", { className: "row" }, input, el("button", { type: "submit", textContent: "Send" }));
  form.addEventListener("submit", (e) => {
    e.preventDefault();
    if (input.value.trim()) post("/api/type", { console: k.console, text: input.value.trim() });
    input.value = "";
  });
  const quick = k.commands.map((c) => {
    const b = el("button", { type: "button", textContent: c });
    b.addEventListener("click", () => post("/api/type", { console: k.console, text: c }));
    return b;
  });
  form.append(...quick);
  $("consoles").append(el("article", { id: `kernel-${k.name}` }, el("h3", { textContent: k.name }), el("p", { textContent: k.about }), k.facts, k.log, form));
}

function append(log, items) {
  const follow = log.scrollHeight - log.scrollTop - log.clientHeight < 40;
  log.append(...items);
  while (log.childElementCount > KEEP) log.firstElementChild.remove();
  if (follow) log.scrollTop = log.scrollHeight;
}

function line([t, source, text]) {
  const node = el("span", { className: REPEATS.test(text) ? "beat" : source === "visitor" ? "typed" : "" });
  node.append(el("time", { textContent: clock(t) }), ` ${text}\n`);
  return node;
}

function show(lines) {
  const by = new Map();
  for (const l of lines) {
    let [, source, text] = l;
    let where = source;
    if (source === "machine") where = "builder";
    if (source === "visitor") {
      where = text.split(">")[0];
      l[2] = text.slice(where.length);
    }
    if (!by.has(where)) by.set(where, []);
    by.get(where).push(line(l));
  }
  for (const [where, items] of by) append(where === "builder" ? $("builder") : KERNELS.find((k) => k.name === where).log, items);
}

function step(name, record, detail) {
  return el("li", { className: record ? "done" : "next" }, el("b", { textContent: name }), " ", record ? el("time", { textContent: clock(record.t) }) : "", el("span", { textContent: detail ?? "" }));
}

function rounds() {
  const list = [];
  for (const r of state.records.filter((x) => x.kind === "ROUND")) {
    const of = (kind, verdict) => state.records.find((x) => x.round === r.round && x.kind === kind && (!verdict || x.verdict === verdict));
    const author = of("BUILD", "author"), witness = of("BUILD", "witness"), check = of("CHECK");
    const decision = of("DECISION"), probation = of("PROBATION");
    const built = (b, who) => (b ? `${who} built image ${b.image}` : `${who} has it built`);
    const steps = [step("Opened", r, `by ${r.writer}`), step("Author's build", author, built(author, r.author))];
    if (author) steps.push(step("Witness's build", witness, witness ? `${built(witness, r.witness)}, ${witness.image === author.image ? "the same" : "a different one"}` : built(witness, r.witness)));
    if (author || check) steps.push(step("Check", check, check ? `${check.verdict}: ${check.reason}` : `${r.witness} asks the checker`));
    steps.push(step("Decision", decision, decision ? `${decision.verdict}, written by ${decision.writer}: ${decision.reason}` : `needs both ${r.author} and ${r.witness}`));
    if (decision?.verdict === "accept") steps.push(step("Probation", probation, probation ? `${probation.verdict}: ${probation.reason}` : `the new ${r.kernel} is being watched`));
    const last = probation ?? (decision && decision.verdict !== "accept" ? decision : null);
    const took = last ? `${clock(last.t - r.t)}` : "under way";
    const outcome = !last ? "open" : probation?.verdict === "passed" ? "passed" : "refused";
    list.push(el("li", { className: `round ${outcome}` },
      el("h3", {}, `Round ${r.round}: `, el("b", { textContent: r.kernel })),
      el("p", { textContent: `Author ${r.author}, witness ${r.witness}. ${last ? `Took ${took}.` : "Under way."}` }), el("ol", { className: "steps" }, ...steps)));
  }
  if (!list.length) list.push(el("li", { textContent: alive() ? "The kernels are starting. The first round opens when they hear each other." : "No round was opened in this run." }));
  $("rounds").replaceChildren(...list);
}

function lineage() {
  $("lineage").replaceChildren(...state.records.map((r) => {
    const cells = [r.index, r.kind === "GENESIS" || r.kind === "TASK" ? "before" : clock(r.t), r.verdict ? `${r.kind} ${r.verdict}` : r.kind, r.round || "",
      r.kind === "LEAD" ? `${r.leader} leads` : r.kernel, r.generation || "", r.writer, r.size ? r.image : "", r.reason];
    return el("tr", {}, ...cells.map((c) => el("td", { textContent: c })));
  }));
  $("chain").textContent = state.problem ? `The chain is broken: ${state.problem}.` : state.records.length ? `The chain of ${state.records.length} records verifies.` : "";
}

let drawn = "";
function draw() {
  if (!state) return;
  const words = { starting: "Starting", running: `Running for ${clock(now())}`, finished: `All rounds of this run are over. The kernels still run, for ${clock(now())}`, off: `Powered off after ${clock(now())}. This is the record of that run`, failed: `Failed: ${state.why}` };
  $("status").textContent = `${state.title}. ${words[state.phase]}.`;
  document.body.dataset.phase = state.phase;
  $("off").disabled = !alive();
  const last = state.records.at(-1);
  const open = state.records.filter((r) => r.kind === "ROUND").at(-1);
  const ended = open && state.records.some((r) => r.round === open.round && r.ends);
  for (const k of KERNELS) {
    const s = state.kernels[k.name];
    const facts = [];
    if (s.generation) facts.push(`generation ${s.generation}`);
    if (last?.leader === k.name) facts.push("leads");
    if (open && !ended) facts.push(open.kernel === k.name ? "is being replaced" : open.author === k.name ? "author" : "witness");
    const silent = now() - s.beat;
    if (s.beat === null) facts.push("no heartbeat yet");
    else if (!alive()) facts.push("off");
    else facts.push(silent > 5 ? `silent for ${clock(silent)}` : `alive, hears ${s.hears.filter((x) => x !== k.name).join(" and ") || "nobody"}`);
    k.facts.textContent = facts.join(" · ");
    k.facts.classList.toggle("silent", alive() && s.beat !== null && silent > 5);
  }
  const key = JSON.stringify([state.run, state.records.length, state.phase, state.problem]);
  if (key !== drawn) {
    drawn = key;
    rounds();
    lineage();
  }
}

$("beats").addEventListener("change", (e) => document.body.classList.toggle("beats", e.target.checked));
$("off").addEventListener("click", () => post("/api/off", {}));
$("start").addEventListener("submit", (e) => {
  e.preventDefault();
  if (!alive() || state.phase === "finished" || confirm("This ends the run that is under way, for everybody who watches it.")) post("/api/run", { scenario: $("scenario").value });
});

const events = new EventSource("/api/events");
events.addEventListener("run", () => {
  for (const log of [$("builder"), ...KERNELS.map((k) => k.log)]) log.replaceChildren();
});
events.addEventListener("lines", (e) => show(JSON.parse(e.data)));
events.addEventListener("state", (e) => {
  state = JSON.parse(e.data);
  received = performance.now();
  if (!$("scenario").options.length) {
    for (const [value, title] of Object.entries(state.scenarios)) $("scenario").append(el("option", { value, textContent: title }));
    $("scenario").value = state.scenario;
  }
  draw();
});
events.addEventListener("error", () => { $("status").textContent = "The connection is lost. Trying again."; });
setInterval(draw, 1000);
