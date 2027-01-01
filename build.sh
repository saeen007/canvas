#!/usr/bin/env bash
# Builds CANVAS with fm1-base and JieLi's toolchain, set up as for the Acoustic Guitar firmware.
#   ./build.sh           the firmware, into builds/
# Settings (environment): BASE=~/fm1-base  JIELI_TOOLCHAIN=~/.jieli/toolchain  AC79_SDK=~/fw-AC79_AIoT_SDK
set -euo pipefail
B="${BASE:-$HOME/fm1-base}"; H="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"; N=canvas
[ -f "$B/tools/build.py" ] || { echo "No fm1-base in $B. Run: BASE=/path/to/fm1-base ./build.sh"; exit 1; }
grep -q 0xB36014 "$B/device/fm1_flash_ok.h" || { echo "This fm1-base is too old for newer FM-1s: git -C $B pull && git -C $B submodule update --init --recursive"; exit 1; }
[ -n "${JIELI_TOOLCHAIN:-}" ] || { [ -d "$HOME/.jieli/toolchain" ] && export JIELI_TOOLCHAIN="$HOME/.jieli/toolchain"; } || true
[ -n "${AC79_SDK:-}" ] || { [ -d "$HOME/fw-AC79_AIoT_SDK" ] && export AC79_SDK="$HOME/fw-AC79_AIoT_SDK"; } || true
rm -rf "$B/$N"; cp -r "$H/app" "$B/$N"
(cd "$B" && python3 tools/build.py "$N" "$@")
mkdir -p "$H/builds"; cp "$B/$N"/build/*.fwsc "$H/builds/"
echo; ls -l "$H/builds"
