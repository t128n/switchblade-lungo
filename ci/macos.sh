#!/usr/bin/env bash
# Types into TextEdit and checks what arrives. The program that runs this needs the Accessibility permission.
# Usage: ci/macos.sh PROGRAM
set -euo pipefail
PROGRAM="$(cd "$(dirname "$1")" && pwd)/$(basename "$1")"
cd "$(dirname "$0")"
export XDG_CONFIG_HOME="$(mktemp -d)"
mkdir -p "$XDG_CONFIG_HOME/switchblade-lungo/match"
cp match.yml "$XDG_CONFIG_HOME/switchblade-lungo/match/base.yml"
trap '"$PROGRAM" off > /dev/null; pkill -x TextEdit || true' EXIT

expect() { # TYPED WANTED
  osascript - "$1" > /dev/null <<'S'
    on run argv
      tell application "TextEdit" to set text of front document to ""
      tell application "System Events"
        repeat with c in characters of item 1 of argv
          keystroke c
          delay 0.03
        end repeat
      end tell
    end run
S
  sleep 1.5
  got="$(osascript -e 'tell application "TextEdit" to get text of front document')"
  if [ "$got" != "$2" ]; then echo "FAIL: typed '$1', got '$got', wanted '$2'"; exit 1; fi
  echo "  ok: $1 -> $2"
}

"$PROGRAM" on
osascript -e 'tell application "TextEdit" to activate' -e 'tell application "TextEdit" to make new document' > /dev/null
sleep 2
printf 'keep me' | pbcopy
expect "k:aese" "käse"
expect "Teh cat, ateh teh." "The cat, ateh the."
expect "hi :face!" "hi 😀!"
expect ":bx" "<b>x</b>"
expect "a:linesb" $'aone\ntwob'
[ "$(pbpaste)" = "keep me" ] || { echo "FAIL: the clipboard did not come back"; exit 1; }
expect ":run" "[done]"
"$PROGRAM" off
expect ":ae" ":ae"
echo "ok: macOS"
