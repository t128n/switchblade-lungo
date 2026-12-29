#!/usr/bin/env bash
# Tests on Wayland, in a compositor without a screen. Needs root for the keyboard devices.
# Usage: ci/linux-wayland.sh PROGRAM
set -euo pipefail
export PROGRAM="${PROGRAM:-$(realpath "$1")}"
cd "$(dirname "$0")"

if [ -z "${IN_SWAY:-}" ]; then
  export XDG_RUNTIME_DIR="$(mktemp -d)" IN_SWAY=1 RESULT="$(mktemp)" LIBSEAT_BACKEND=builtin
  export WLR_BACKENDS=headless,libinput WLR_RENDERER=pixman WLR_LIBINPUT_NO_DEVICES=1
  chmod 700 "$XDG_RUNTIME_DIR"
  printf 'xwayland disable\ninput * xkb_layout us\nexec bash "%s" > "%s" 2>&1\n' "$PWD/$(basename "$0")" "$RESULT" > "$XDG_RUNTIME_DIR/config"
  timeout 90 env -u DISPLAY sway --unsupported-gpu -c "$XDG_RUNTIME_DIR/config" > "$XDG_RUNTIME_DIR/log" 2>&1 || true
  cat "$RESULT"
  grep -q "^ok: Wayland" "$RESULT" || { tail -20 "$XDG_RUNTIME_DIR/log"; exit 1; }
  exit
fi

trap 'swaymsg exit > /dev/null' EXIT
PIPE="$(mktemp -u)"
mkfifo "$PIPE"
/usr/bin/python3 keyboard.py < "$PIPE" &
exec 3> "$PIPE"
sleep 1
type_text() { python3 -c 'import json, sys; print(json.dumps(sys.argv[1]))' "$1" >&3; sleep "$(( ${#1} / 20 + 1 ))"; }
source ./linux-app.sh
foot -- "${EDITOR_COMMAND[@]}" &
sleep 2
trap '"$PROGRAM" off > /dev/null; swaymsg exit > /dev/null' EXIT
run_tests
echo "ok: Wayland"
