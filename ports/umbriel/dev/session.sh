#!/usr/bin/env bash
# Run Umbriel as a full session on the DRM/VT backend (not nested).
#
# Start this from a text VT, not from a terminal inside a running compositor:
# the DRM device is already in use there and the launch would fail or disrupt
# the session. The task does not set WLR_BACKENDS, so Umbriel uses its normal
# autodetection (DRM, libinput, and any configured outputs).
#
# The session runs in its own runtime directory and private D-Bus bus (see
# scripts/run-session), so it can coexist with Hyprland, Plasma or another
# Umbriel session without sharing wayland-* sockets.
#
# Arguments are passed through to umbriel, e.g.:
#   session.sh -c /path/to/config.toml
#
# Set UMBRIEL_ALLOW_NESTED_SESSION=1 to start a nested Wayland session inside
# the current compositor instead of a DRM session.

set -euo pipefail

here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
root=$(cd -- "$here/../../.." && pwd)

UMBRIEL_DIR=${UMBRIEL_DIR:-$root/../umbriel}
UMBRIEL_BUILD_DIR=${UMBRIEL_BUILD_DIR:-$UMBRIEL_DIR/build}
export UMBRIEL_DIR UMBRIEL_BUILD_DIR

nested=()
if [ -n "${WAYLAND_DISPLAY:-}" ]; then
  if [ "${UMBRIEL_ALLOW_NESTED_SESSION:-0}" = 1 ]; then
    nested=(--nested)
  else
    cat >&2 <<'EOF'
umbriel:session starts Umbriel as a full session (DRM/VT), not nested.

Damaging the running session is not worth the convenience:
  - switch to a text VT first (for example Ctrl+Alt+F2 and log in), then run
    the task again;
  - or use `mise run umbriel:run` for the nested Wayland session.

Set UMBRIEL_ALLOW_NESTED_SESSION=1 to start a nested Wayland session anyway.
EOF
    exit 1
  fi
fi

exec "$root/scripts/run-session" umbriel "${nested[@]}" -- "$@"
