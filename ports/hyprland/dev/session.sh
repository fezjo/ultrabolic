#!/usr/bin/env bash
# Run Hyprland as a full DRM/VT session in its own runtime dir and private
# D-Bus bus, so it does not share sockets or bus names with other compositors.
#
#   session.sh                    start on the current text VT
#   session.sh --nested           run inside the current Wayland session
#   session.sh -- --config FILE   extra arguments are passed to Hyprland
#
# The compositor's display environment is published to the systemd user manager
# and D-Bus by ~/.config/hypr/session-env.sh, called from the hyprland.start
# hook. Install it with: mise run hypr:install-session-env

set -euo pipefail

here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
root=$(cd -- "$here/../../.." && pwd)

if [ -n "${WAYLAND_DISPLAY:-}" ]; then
  case " $* " in
  *" --nested "* | *" --nested"*) ;;
  *)
    cat >&2 <<'EOF'
session.sh starts Hyprland as a full DRM/VT session.

Running that from inside a compositor would fight for the DRM device:
  - switch to a text VT first (for example Ctrl+Alt+F5), log in, and run this
    again; or
  - pass --nested to run Hyprland inside the current Wayland session.
EOF
    exit 1
    ;;
  esac
fi

exec "$root/scripts/run-session" hypr "$@"
