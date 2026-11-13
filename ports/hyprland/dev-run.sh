#!/usr/bin/env bash
# Build and load the plugin, working around a Hyprland plugin loader quirk:
# dlclose() does not unmap a C++ plugin that has static TLS, so dlopen() of the
# same path returns the already-loaded image and the plugin keeps running the
# code it was first loaded with. Loading from a fresh path each time forces a
# real load.
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
STATE=/tmp/ultrabolic-loaded-path
STATE_ALL=/tmp/ultrabolic-loaded-paths

cmake -S "$HERE" -B "$HERE/build" -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build "$HERE/build" -j"$(nproc)" >/dev/null

# Remember whether the field was on before replacing the plugin; a fresh load
# starts disabled.
WAS_ENABLED=0
if hyprctl ultrabolic 2>/dev/null | grep -q 'enabled=true'; then
    WAS_ENABLED=1
fi

# Unload every copy we can identify *before* deleting any file. A deleted .so
# cannot be unloaded by path, and its hooks then stay installed next to the new
# build. Extra copies come from earlier loads whose path was not recorded.
shopt -s nullglob
declare -A SEEN=()
paths=()
[[ -f "$STATE" ]] && paths+=("$(cat "$STATE")")
[[ -f "$STATE_ALL" ]] && mapfile -t -O "${#paths[@]}" paths < "$STATE_ALL"
paths+=(/tmp/ultrabolic-*.so)
for path in "${paths[@]}"; do
    [[ -z "$path" || -n "${SEEN[$path]:-}" ]] && continue
    SEEN[$path]=1
    hyprctl plugin unload "$path" >/dev/null 2>&1 || true
done
rm -f /tmp/ultrabolic-*.so

OUT="/tmp/ultrabolic-$(date +%s).so"
cp "$HERE/build/ultrabolic.so" "$OUT"

hyprctl plugin load "$OUT" >/dev/null
: > "$STATE_ALL"
printf '%s\n' "$OUT" | tee "$STATE_ALL" > "$STATE"

if (( WAS_ENABLED )); then
    hyprctl ultrabolic on >/dev/null
fi

COUNT="$(hyprctl plugin list | grep -c 'Plugin ultrabolic' || true)"
if [[ "$COUNT" != "1" ]]; then
    echo "dev-run: warning: $COUNT ultrabolic plugins are loaded" >&2
fi

hyprctl plugin list | sed -n '/ultrabolic/,+4p'
echo
hyprctl ultrabolic
