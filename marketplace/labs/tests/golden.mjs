// Runs the project's own golden tests of the protocol, tests/protocol/golden.py,
// on the engine of the lab: Pyodide, V8 and labs/engine/wasmtime.py in the place
// of the wasmtime package. If they pass, the lab shows what the project tests.
//
//   node golden.mjs <site directory>
import { readFileSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";

const lab = join(resolve(process.argv[2]), "lab");
const root = resolve(dirname(fileURLToPath(import.meta.url)), "../../..");
const { loadPyodide } = await import(pathToFileURL(join(lab, "pyodide/pyodide.mjs")));
const python = await loadPyodide();
const put = (to, from) => {
  python.FS.mkdirTree(dirname(to));
  python.FS.writeFile(to, readFileSync(from));
};
put("/selfos/build/protocol.wasm", join(lab, "engine/protocol.wasm"));
put("/selfos/shared/spec.md", join(lab, "engine/spec.md"));
for (const f of ["lineage.py", "selfos_spec.py", "gen-shared.py"]) put(`/selfos/tools/${f}`, join(lab, "engine", f));
put("/selfos/tests/protocol/sim.py", join(lab, "engine/sim.py"));
put("/selfos/tests/protocol/golden.py", join(root, "tests/protocol/golden.py"));
put("/lab/wasmtime.py", join(lab, "engine/wasmtime.py"));
python.setStdout({ batched: (line) => console.log(line) });
process.exitCode = python.runPython(`
import runpy, sys
sys.path.insert(0, "/lab")
sys.argv = ["golden.py", "/selfos/build/protocol.wasm"]
code = 1
try:
    runpy.run_path("/selfos/tests/protocol/golden.py", run_name="__main__")
except SystemExit as e:
    code = e.code
code
`);
