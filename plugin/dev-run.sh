#!/usr/bin/env bash
# Build and load the plugin, working around a Hyprland plugin loader quirk:
# dlclose() does not unmap a C++ plugin that has static TLS, so dlopen() of the
# same path returns the already-loaded image and the plugin keeps running the
# code it was first loaded with. Loading from a fresh path each time forces a
# real load.
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
STATE=/tmp/ultrabolic-loaded-path

cmake -S "$HERE" -B "$HERE/build" -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build "$HERE/build" -j"$(nproc)" >/dev/null

if [[ -f "$STATE" ]]; then
    OLD="$(cat "$STATE")"
    hyprctl plugin unload "$OLD" >/dev/null 2>&1 || true
fi
rm -f /tmp/ultrabolic-*.so

OUT="/tmp/ultrabolic-$(date +%s).so"
cp "$HERE/build/ultrabolic.so" "$OUT"

hyprctl plugin load "$OUT" >/dev/null
echo "$OUT" > "$STATE"

hyprctl plugin list | sed -n '/ultrabolic/,+4p'
echo
hyprctl ultrabolic
