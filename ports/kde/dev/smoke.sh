#!/usr/bin/env bash
# Render smoke test: start the nest, run a terminal, park it in the stash,
# screenshot the result and print the effect state.
#
#   ports/kde/dev/smoke.sh
#
# Set NEST_KEEP=1 to leave the nest and client running.
set -euo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
STATE=${ULTRABOLIC_NEST_STATE:-${XDG_RUNTIME_DIR:-/tmp}/ultrabolic-nest}
SHOT=${ULTRABOLIC_SMOKE_SHOT:-$STATE/smoke.png}

cleanup() {
    [ "${NEST_KEEP:-0}" = 1 ] && return 0
    "$HERE/nest.sh" down >/dev/null 2>&1 || true
}
trap cleanup EXIT

"$HERE/nest.sh" up
"$HERE/nest.sh" run foot -a ultrabolic-test >/dev/null 2>&1 &
sleep 2

cat > "$STATE/place.js" <<'EOF'
const list = workspace.windowList();
for (let i = 0; i < list.length; ++i) {
    list[i].frameGeometry = { x: 700 + i * 10, y: 150 + i * 10, width: 693, height: 530 };
}
console.info("ultrabolic smoke: placed", list.length, "windows");
EOF

"$HERE/nest.sh" script "$STATE/place.js" >/dev/null
sleep 0.5
"$HERE/nest.sh" shot "$SHOT"
STATE_OUT=$("$HERE/nest.sh" state)
echo "$STATE_OUT"

if [ ! -s "$SHOT" ]; then
    echo "smoke: screenshot was not written ($SHOT)" >&2
    exit 1
fi
if ! grep -q 'enabled=true' <<<"$STATE_OUT"; then
    echo "smoke: effect is not enabled" >&2
    exit 1
fi
REDIRECTS=$(sed -n 's/.*redirects=\([0-9][0-9]*\).*/\1/p' <<<"$STATE_OUT")
if [ -z "$REDIRECTS" ] || [ "$REDIRECTS" -lt 1 ]; then
    echo "smoke: no window was placed in the stash (redirects=${REDIRECTS:-?})" >&2
    exit 1
fi

echo "screenshot: $SHOT"
