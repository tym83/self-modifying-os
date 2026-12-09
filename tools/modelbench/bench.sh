#!/usr/bin/env bash
# The model measurement of docs/models.md, on the stand host (natively).
#   tools/modelbench/bench.sh LLAMA_BUILD_BIN MODELS_DIR SRC_TREE OUT_DIR [ID...]
# For every candidate of candidates.json (or the IDs given): llama-bench at
# 2 and 4 threads (prompt 256 tokens, generation 64 tokens, 3 repetitions),
# the 20 tasks through llama-server at 4 threads (peak memory, timings), and
# the score. Everything runs one model at a time, so speeds don't interfere.
set -euo pipefail
BIN=$1 MODELS=$2 SRC=$3 OUT=$4
shift 4
HERE=$(cd "$(dirname "$0")" && pwd)
ids=("$@")
[[ ${#ids[@]} -gt 0 ]] || mapfile -t ids < <(python3 -c "import json;[print(c['id']) for c in json.load(open('$HERE/candidates.json'))]")
for id in "${ids[@]}"; do
	file=$(python3 -c "import json;print([c['file'] for c in json.load(open('$HERE/candidates.json')) if c['id']=='$id'][0])")
	d=$OUT/$id
	mkdir -p "$d"
	echo "== $id $(date -u +%H:%M:%S)"
	[[ -s $d/bench.json ]] || "$BIN/llama-bench" -m "$MODELS/$file" -t 2,4 -p 256 -n 64 -r 3 -o json > "$d/bench.json" 2> "$d/bench.err"
	[[ -s $d/run.json ]] || python3 "$HERE/run.py" --server "$BIN/llama-server" --model "$MODELS/$file" --src "$SRC" --out "$d" --threads 4 > "$d/run.log" 2>&1
	python3 "$HERE/score.py" --src "$SRC" --answers "$d" --work "/dev/shm/modelbench-$id" > "$d/score.log" 2>&1
	tail -1 "$d/score.log"
done
echo "== done $(date -u +%H:%M:%S)"
