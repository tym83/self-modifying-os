#!/bin/sh
set -eu
if [ "$#" -ne 1 ]; then
    echo 'Usage: run.sh <wasm3|iwasm|amae>' >&2
    exit 2
fi
exec python3 "$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)/runner.py" "$1"
