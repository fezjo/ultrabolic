#!/usr/bin/env bash
# Set up and start a Plasma/Wayland session on the current text VT.
#
#   ports/kde/dev/plasma-tty.sh [--isolated] [--fake-input] [--no-launch]
#
# Run this from the VT you want to use (for example Ctrl+Alt+F5), not from a
# terminal inside an existing graphical session. KWin needs DRM master; a
# nested or live compositor keeps it until you switch away.
#
# The session is launched by scripts/run-session: it gets its own runtime
# directory and private D-Bus bus, so it does not share wayland-* sockets or
# D-Bus names with Hyprland, Umbriel or another Plasma session.

set -euo pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)
BUILD=${ULTRABOLIC_BUILD:-$ROOT/build-kde}
STATE=${ULTRABOLIC_TTY_STATE:-/tmp/ultrabolic-tty}
ISOLATED=0
FAKE_INPUT=0
NO_LAUNCH=0

while [ $# -gt 0 ]; do
    case "$1" in
    --isolated) ISOLATED=1 ;;
    --fake-input) FAKE_INPUT=1 ;;
    --no-launch) NO_LAUNCH=1 ;;
    --help | -h)
        sed -n '2,12p' "$0"
        exit 0
        ;;
    *)
        echo "unknown option: $1" >&2
        exit 2
        ;;
    esac
    shift
done

# Make the per-user plugin visible. This is also what `mise run kde:install`
# does, but keeping the script self-contained avoids a half-set-up session.
ULTRABOLIC_BUILD="$BUILD" "$ROOT/ports/kde/dev/install-user.sh" >/dev/null

export XDG_SESSION_TYPE=wayland
export XDG_CURRENT_DESKTOP=KDE
export XDG_SESSION_DESKTOP=KDE
[ "$FAKE_INPUT" = 1 ] && export KWIN_WAYLAND_NO_PERMISSION_CHECKS=1

if [ "$ISOLATED" = 1 ]; then
    export XDG_CONFIG_HOME=${ULTRABOLIC_TTY_CONFIG:-$STATE/config}
    mkdir -p "$XDG_CONFIG_HOME/ultrabolic"
    kwriteconfig6 --file kwinrc --group Plugins --key ultrabolicEnabled true
    if [ ! -f "$XDG_CONFIG_HOME/ultrabolic/config.toml" ]; then
        cat > "$XDG_CONFIG_HOME/ultrabolic/config.toml" <<'EOF'
[field]
band_left   = 0.0
band_center = 0.6666667
band_right  = 0.3333333
edge_scale  = 0.1111111

[grid]
mode = "highlight"
EOF
    fi
else
    kwriteconfig6 --file kwinrc --group Plugins --key ultrabolicEnabled true
fi

launch=("$ROOT/scripts/run-session" kde --state "$STATE")
[ "$ISOLATED" = 1 ] && launch+=(--config-home "$XDG_CONFIG_HOME")
[ "$FAKE_INPUT" = 1 ] && launch+=(--env KWIN_WAYLAND_NO_PERMISSION_CHECKS=1)

# An explicit --state makes the session a fixture that run-session expires.
# This one is an interactive VT session started by a person, so it keeps the
# lifetime off unless the caller asks for one.
: "${ULTRABOLIC_SESSION_MAX_LIFETIME:=0}"
: "${ULTRABOLIC_SESSION_IDLE_TIMEOUT:=0}"
export ULTRABOLIC_SESSION_MAX_LIFETIME ULTRABOLIC_SESSION_IDLE_TIMEOUT

if [ "$NO_LAUNCH" = 1 ]; then
    cat <<EOF
Plasma session configured.
  state=$STATE
  XDG_CONFIG_HOME=${XDG_CONFIG_HOME:-$HOME/.config}
  runtime=$STATE/runtime (symlink; the dry run prints the real path)
Dry run:
EOF
    "${launch[@]}" --dry-run
    exit 0
fi

case "$(tty 2>/dev/null || true)" in
/dev/tty[0-9]* | /dev/tty[0-9][0-9]*) ;;
*)
    cat >&2 <<'EOF'
This must run from a text virtual console, not from a terminal inside an
existing graphical session. Switch to a free VT first, for example Ctrl+Alt+F5,
then log in and run the mise task or this script again.
EOF
    exit 1
    ;;
esac

echo "starting Plasma/Wayland on $(tty) in $STATE (private runtime and D-Bus)"
exec "${launch[@]}" -- "$@"
