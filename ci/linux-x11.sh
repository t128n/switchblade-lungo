#!/usr/bin/env bash
# Tests on X11, in a virtual screen. Usage: ci/linux-x11.sh PROGRAM
set -euo pipefail
PROGRAM="$(realpath "$1")"
cd "$(dirname "$0")"
if [ -z "${IN_XVFB:-}" ]; then exec env -u WAYLAND_DISPLAY IN_XVFB=1 xvfb-run -a "./$(basename "$0")" "$PROGRAM"; fi

type_text() { xdotool type --delay 30 "$1"; }
source ./linux-app.sh
setxkbmap us
xterm -u8 -e "${EDITOR_COMMAND[@]}" &
trap '"$PROGRAM" off > /dev/null; kill %1' EXIT
xdotool search --sync --onlyvisible --class xterm windowfocus --sync
run_tests

echo "-- a layout that has the letter, and one that has it behind AltGr"
"$PROGRAM" on
setxkbmap de && expect ":ae!" "ä!"
setxkbmap -layout us -variant altgr-intl && expect ":ae!" "ä!"
setxkbmap us

echo "ok: X11"
