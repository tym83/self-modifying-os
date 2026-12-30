#!/usr/bin/env bash
# Builds the handbook and the lab into one directory of static files.
#
#   marketplace/labs/build.sh <protocol.wasm>
#
# protocol.wasm is the module that the kernels run; the image of the machine has
# it in /opt/selfos/build. OUT is where the site goes (default marketplace/_output/site).
# The lab runs tests/protocol/sim.py and the tools it imports as they are.
set -euo pipefail

root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
OUT=${OUT:-$root/marketplace/_output/site}
wasm=$(realpath "${1:?say where protocol.wasm is}")
python3 "$root/tools/check-protocol-wasm.py" "$wasm"

PYODIDE=314.0.8
PYODIDE_SHA256=ff3e5f9d9bc8e98ff30b99515535fc24d375994f47a978c61975d653e162ca37
PYODIDE_TAR=${PYODIDE_TAR:-$root/marketplace/_output/pyodide-core-$PYODIDE.tar.bz2}

[ ! -e "$OUT" ] || { echo "$OUT exists already" >&2; exit 1; }
mkdir -p "$OUT/lab/engine" "$OUT/lab/pyodide" "$(dirname "$PYODIDE_TAR")"
(cd "$root/marketplace/site" && go run . -root "$root" -out "$OUT")
cp "$root/marketplace/site/nginx.conf" "$OUT/nginx.conf"

cp -R "$root/marketplace/labs/web/." "$OUT/lab/"
cp "$root"/marketplace/labs/engine/*.py "$root/tests/protocol/sim.py" "$root/tools/lineage.py" \
  "$root/tools/selfos_spec.py" "$root/tools/gen-shared.py" "$root/shared/spec.md" "$OUT/lab/engine/"
cp "$wasm" "$OUT/lab/engine/protocol.wasm"

[ -f "$PYODIDE_TAR" ] || curl -fsSL --retry 5 -o "$PYODIDE_TAR" \
  "https://github.com/pyodide/pyodide/releases/download/$PYODIDE/pyodide-core-$PYODIDE.tar.bz2"
echo "$PYODIDE_SHA256  $PYODIDE_TAR" | sha256sum --check --quiet
tar -xjf "$PYODIDE_TAR" -C "$OUT/lab/pyodide" --strip-components=1 pyodide/pyodide.mjs pyodide/pyodide.asm.mjs \
  pyodide/pyodide.asm.wasm pyodide/python_stdlib.zip pyodide/pyodide-lock.json
chmod -R u=rwX,go=rX "$OUT"
