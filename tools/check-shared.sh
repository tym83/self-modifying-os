#!/bin/sh
# Regenerates the C and Lisp bindings of shared/spec.md into a
# temporary directory and fails if the committed files in shared/gen differ.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
python3 "$root/tools/gen-shared.py" "$tmp"
status=0
for f in selfos.h selfos.lisp; do
    if ! cmp -s "$tmp/$f" "$root/shared/gen/$f"; then
        echo "check-shared: shared/gen/$f is out of sync with shared/spec.md" >&2
        diff -u "$root/shared/gen/$f" "$tmp/$f" >&2 || true
        status=1
    fi
done
[ $status -eq 0 ] && echo "check-shared: shared/gen matches shared/spec.md"
exit $status
