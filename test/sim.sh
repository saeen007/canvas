#!/bin/sh
# builds the app in the simulator and runs a script: sim.sh SCRIPT OUTDIR (BASE: a clone of fm1-base)
set -e
B=${BASE:-$HOME/fm1-base}; H=$(cd "$(dirname "$0")/.." && pwd); S=$(realpath "$1"); mkdir -p "$2"; O=$(realpath "$2")
rm -rf "$B/canvas"; cp -r "$H/app" "$B/canvas"; cd "$B"
python3 tools/build.py canvas --host > "$O/build.log" 2>&1 || { tail -30 "$O/build.log"; exit 1; }
grep -E "canvas/app.*(warning|error)" "$O/build.log" || true
canvas/build/host/*_host "$S" "$O"
