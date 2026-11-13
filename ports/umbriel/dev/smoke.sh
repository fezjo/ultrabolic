#!/usr/bin/env bash
# Quick visual smoke test for the ultrabolic Umbriel port.
#
# Starts the nested session when needed and opens a clean foot terminal. When
# the session already exists, it uses the focused window instead. Floats the
# window, moves its centre to the middle of the right stash, and screenshots the
# result. The session is left running so the window can be dragged around by
# hand.
#
#   smoke.sh [screenshot.png]

set -euo pipefail

here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
UMBRIEL_STATE_DIR=${UMBRIEL_STATE_DIR:-/tmp/opencode/umbriel-nested}
out=${1:-$UMBRIEL_STATE_DIR/smoke.png}
nest=$here/nest.sh

started=false
if ! "$nest" status | grep -q '^running '; then
  "$nest" start
  started=true
fi

if [ "$started" = true ]; then
  "$nest" spawn foot --config /dev/null
  sleep 1.5
fi

"$nest" msg window-toggle-floating
sleep 0.2
# A full-width terminal cannot reach the stash; shrink it first.
"$nest" msg window-modify-width-right -0.65
"$nest" msg window-modify-height-down -0.5
sleep 0.3

# Centre the focused window in the right stash: 2/3 focus + half of 1/3.
win_json=$(mktemp)
out_json=$(mktemp)
trap 'rm -f "$win_json" "$out_json"' EXIT
"$nest" cli windows --json >"$win_json"
"$nest" cli outputs --json >"$out_json"
read -r move_x move_y < <(
  python3 - "$win_json" "$out_json" <<'PY'
import json, sys

windows = json.load(open(sys.argv[1]))
outputs = json.load(open(sys.argv[2]))
window = next((w for w in windows if w.get("focused")), None)
output = next((o for o in outputs if o.get("focused")), None)
if window is None or output is None:
    raise SystemExit("no focused window or output")
width = output["logical_size"]["width"]
target = width * (2.0 / 3.0 + 1.0 / 6.0)
dx = round(target - (window["x"] + window["w"] / 2.0))
print(dx, 0)
PY
)
"$nest" msg window-move-by "$move_x" "$move_y"
sleep 0.8
"$nest" shot "$out"
printf 'session: %s\n' "$("$nest" status)"
