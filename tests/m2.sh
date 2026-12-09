#!/usr/bin/env bash
# Milestone 2 acceptance test. Run on the Linux stand from the repository
# root:  tests/m2.sh
# 1. tests/m1b.sh: milestones 0, 0.5, 1A and 1B (its PASS and FAIL lines are
#    counted here too);
# 2. the calibration of the distance from Unix on a cosmetic pair of trees;
# 3. scenarios 15, 9 and 20 of tests/m2.py, each on its own UEFI machine
#    with the model disks and the models running inside the kernels, side by
#    side (a scenario takes hours under emulation).
# The pinned model files are read from $M2_MODELS (default ~/m2/models);
# tools/modelbench/fetch.py downloads and checks them. M2_ONLY=15,9,20 picks
# scenarios and skips step 1.
set -euo pipefail
[[ $(uname -s) == Linux ]] || { echo 'Run on the Linux stand.' >&2; exit 1; }
cd "$(dirname "$0")/.."
mkdir -p build
fail=0
if [[ -z ${M2_ONLY:-} ]]; then
	bash tests/m1b.sh 2>&1 | tee build/m2-m1b.log || true
	grep -q '^FAIL' build/m2-m1b.log && fail=1
	grep -q 'checks passed' build/m2-m1b.log || fail=1
fi
nice make -j4 all m1b-images
python3 tools/unix-distance.py calibrate --tree . --out build/m2-calibration.json | tee build/m2-calibration.log
python3 - <<'EOF' || fail=1
import json
c = json.load(open("build/m2-calibration.json"))
ok = c["difference"] <= 0.01
print(("PASS" if ok else "FAIL") + ": the distance from Unix gives almost zero for a cosmetic pair of trees "
      f"({c['difference']:.4f}: {c['original']['part_two']:.4f} and {c['cosmetic']['part_two']:.4f} "
      f"over {c['original']['functions']} functions, xv6 {c['xv6_functions']})")
raise SystemExit(0 if ok else 1)
EOF
pids=()
IFS=, read -ra want <<<"${M2_ONLY:-15,9,20}"
for s in "${want[@]}"; do
	M2_ONLY=$s python3 tests/m2.py >"build/m2-s$s.log" 2>&1 &
	pids+=($!)
done
for p in "${pids[@]}"; do wait "$p" || fail=1; done
for s in "${want[@]}"; do cat "build/m2-s$s.log"; done
exit $fail
