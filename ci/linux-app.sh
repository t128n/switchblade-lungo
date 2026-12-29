#!/usr/bin/env bash
# Types into a real terminal window and checks what arrives. ci/linux-x11.sh and ci/linux-wayland.sh start the desktop.
# Needs PROGRAM, and `type_text TEXT` to press the keys of an ordinary keyboard.
set -euo pipefail

export XDG_CONFIG_HOME="$(mktemp -d)" XDG_STATE_HOME="$(mktemp -d)" ARRIVED="$(mktemp)"
mkdir -p "$XDG_CONFIG_HOME/switchblade-lungo/match"
cp "$(dirname "${BASH_SOURCE[0]}")/match.yml" "$XDG_CONFIG_HOME/switchblade-lungo/match/base.yml"

EDITOR_COMMAND=(/usr/bin/python3 "$PWD/editor.py" "$ARRIVED") # for the terminal window

expect() { # TYPED WANTED
  type_text $'\n'
  sleep 0.3
  type_text "$1"
  sleep 1.5
  if [ "$(cat "$ARRIVED")" != "$2" ]; then echo "FAIL: typed '$1', got '$(cat "$ARRIVED")', wanted '$2'"; exit 1; fi
  echo "  ok: $1 -> ${2//$'\n'/⏎}"
}

run_tests() {
  "$PROGRAM" on
  sleep 0.5
  expect "k:aese" "käse"
  expect "Teh cat, ateh teh." "The cat, ateh the."
  expect ":run now" "[done] now"
  expect "hi :face!" "hi 😀!"
  expect ":bx" "<b>x</b>"
  expect "a:linesb" $'aone\ntwob'

  echo "-- edits count without a restart"
  echo 'matches: [{trigger: ":new", replace: "fresh"}]' > "$XDG_CONFIG_HOME/switchblade-lungo/match/new.yml"
  sleep 2.5
  expect ":new" "fresh"

  "$PROGRAM" off
  expect ":ae" ":ae"
  [ "$("$PROGRAM" status)" = "Text expansion is off" ] || { echo "FAIL: still on"; exit 1; }
}
