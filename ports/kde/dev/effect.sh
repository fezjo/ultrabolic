#!/usr/bin/env bash
# Call the ultrabolic D-Bus control object in the running Plasma session, or in
# the nested session when one is up.
#
#   ports/kde/dev/effect.sh state
#   ports/kde/dev/effect.sh reload
#   ports/kde/dev/effect.sh setEnabled true
set -euo pipefail

STATE=${ULTRABOLIC_NEST_STATE:-${XDG_RUNTIME_DIR:-/tmp}/ultrabolic-nest}
COMMAND=${1:-state}
shift || true

if [ -s "$STATE/bus" ]; then
    # A nest bus file exists, so this command is meant for the nest. Never fall
    # back to the live session when the nest call fails for another reason
    # (a stopped compositor, a missing effect): the live session must not be
    # touched by mistake.
    if DBUS_SESSION_BUS_ADDRESS="$(cat "$STATE/bus")" \
        qdbus6 org.kde.KWin /Ultrabolic "org.kde.kwin.ultrabolic.$COMMAND" "$@"; then
        exit 0
    fi
    echo "nest D-Bus call failed; see $STATE/kwin.log" >&2
    exit 1
fi

if qdbus6 org.kde.KWin /Ultrabolic "org.kde.kwin.ultrabolic.$COMMAND" "$@" 2>/dev/null; then
    exit 0
fi

echo "no running KWin with the ultrabolic effect" >&2
exit 1
