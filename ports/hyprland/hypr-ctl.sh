#!/usr/bin/env bash
# Small wrapper around the live Hyprland plugin commands.
#
#   hypr-ctl.sh load     build and load if the plugin is not already loaded
#   hypr-ctl.sh dev      force a fresh build + load (dev-run.sh)
#   hypr-ctl.sh on|off   ensure loaded, then toggle the field
#   hypr-ctl.sh reload   ensure loaded, then re-read the config
#   hypr-ctl.sh config   ensure loaded, then print the active config
#   hypr-ctl.sh damage   damage all monitors (forces a redraw)
#
# HYPRLAND_INSTANCE_SIGNATURE is discovered from the running instances, so the
# mise tasks work from a fresh shell too.
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"

discover_signature() {
    if [[ -n "${HYPRLAND_INSTANCE_SIGNATURE:-}" ]]; then
        return
    fi

    local want="${WAYLAND_DISPLAY:-}"
    local instance
    instance="$(hyprctl instances -j 2>/dev/null | python3 -c '
import json, os, sys
try:
    instances = json.load(sys.stdin)
except Exception:
    sys.exit(0)
want = os.environ.get("WAYLAND_DISPLAY", "")
wanted = os.path.basename(want) if want else ""
for item in instances:
    if wanted and item.get("wl_socket") == wanted:
        print(item["instance"])
        break
else:
    if instances:
        print(max(instances, key=lambda item: item.get("time", 0))["instance"])
' 2>/dev/null || true)"

    if [[ -z "$instance" ]]; then
        for d in /run/user/"${UID}"/hypr/*/; do
            if hyprctl --instance "$(basename "$d")" version >/dev/null 2>&1; then
                instance="$(basename "$d")"
                break
            fi
        done
    fi

    if [[ -z "$instance" ]]; then
        echo "hypr-ctl: no running Hyprland instance found" >&2
        exit 1
    fi
    export HYPRLAND_INSTANCE_SIGNATURE="$instance"
}

loaded() {
    hyprctl plugin list 2>/dev/null | grep -q 'Plugin ultrabolic'
}

ensure_loaded() {
    discover_signature
    if loaded; then
        return
    fi
    "$HERE/dev-run.sh"
}

command="${1:-}"
shift || true

case "$command" in
    load)
        ensure_loaded
        hyprctl plugin list | sed -n '/ultrabolic/,+4p'
        ;;
    dev)
        discover_signature
        "$HERE/dev-run.sh"
        ;;
    on|off|reload|damage)
        ensure_loaded
        hyprctl ultrabolic "$command"
        ;;
    config)
        ensure_loaded
        hyprctl ultrabolic config
        ;;
    *)
        echo "usage: $0 load|dev|on|off|reload|config|damage" >&2
        exit 2
        ;;
esac
