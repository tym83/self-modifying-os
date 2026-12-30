// Runs the protocol away from the page: Python for the project's test host,
// WebAssembly of the browser for the protocol itself.
import { loadPyodide } from "./pyodide/pyodide.mjs";

const FILES = {
  "/selfos/build/protocol.wasm": "engine/protocol.wasm",
  "/selfos/tests/protocol/sim.py": "engine/sim.py",
  "/selfos/tools/lineage.py": "engine/lineage.py",
  "/selfos/tools/selfos_spec.py": "engine/selfos_spec.py",
  "/selfos/tools/gen-shared.py": "engine/gen-shared.py",
  "/selfos/shared/spec.md": "engine/spec.md",
  "/lab/wasmtime.py": "engine/wasmtime.py",
  "/lab/lab.py": "engine/lab.py",
};

const ready = (async () => {
  const [python, ...files] = await Promise.all([
    loadPyodide(),
    ...Object.entries(FILES).map(async ([to, from]) => {
      const answer = await fetch(from);
      if (!answer.ok) throw new Error(`${from}: ${answer.status}`);
      return [to, new Uint8Array(await answer.arrayBuffer())];
    }),
  ]);
  for (const [to, bytes] of files) {
    python.FS.mkdirTree(to.slice(0, to.lastIndexOf("/")));
    python.FS.writeFile(to, bytes);
  }
  python.runPython("import sys, json; sys.path.insert(0, '/lab'); import lab");
  return python;
})();

self.onmessage = async ({ data: { id, call, args } }) => {
  try {
    const python = await ready;
    python.globals.set("args", JSON.stringify(args));
    self.postMessage({ id, result: python.runPython(`lab.${call}(*json.loads(args))`) });
  } catch (e) {
    // The last line of a Python traceback names the mistake.
    const lines = String(e.message ?? e).trim().split("\n");
    self.postMessage({ id, error: lines.at(-1).replace(/^\w*(Error|Exception): /, "") });
  }
};
