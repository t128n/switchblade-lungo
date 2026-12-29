#!/usr/bin/env bash
# Types into a real text view and checks what arrives. The program that runs this needs the Accessibility permission.
# Usage: ci/macos.sh PROGRAM
set -euo pipefail
program="$(cd "$(dirname "$1")" && pwd)/$(basename "$1")"
cd "$(dirname "$0")"
work="$(mktemp -d)"
export XDG_CONFIG_HOME="$work"
mkdir -p "$work/switchblade-lungo/match"
cp match.yml "$work/switchblade-lungo/match/base.yml"
clang -fobjc-arc -Wall -Werror -Wno-deprecated-declarations -framework Cocoa macos-app.m -o "$work/app"
trap '"$program" off > /dev/null' EXIT
"$work/app" "$program"
