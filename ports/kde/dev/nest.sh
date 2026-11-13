#!/usr/bin/env bash
# Nested KWin harness for the ultrabolic KDE port.
#
#   dev/nest.sh up            build, install into the nest, start nested KWin
#   dev/nest.sh down          stop the nest
#   dev/nest.sh run CMD...    start a Wayland client in the nest
#   dev/nest.sh shot FILE     screenshot the nested output
#   dev/nest.sh state         print the effect's D-Bus state
#   dev/nest.sh reload        reload ultrabolic.toml in the running effect
#   dev/nest.sh on|off        runtime enable/disable
#   dev/nest.sh script FILE   load a KWin script into the nest
#   dev/nest.sh fakein        feed fake-input commands on stdin
#   dev/nest.sh log           tail the nested KWin log
#
# The nest is headless by default (kwin_wayland --virtual) and does not need a
# live graphical session. NEST_WINDOWED=1 tries to run it inside the current
# Wayland session; that path is experimental.
#
# The machine may need a newer libcrypto than the one installed, while KWin
# was built against it. If plain kwin_wayland cannot start, point
# ULTRABOLIC_OPENSSL4 at a directory containing libcrypto.so.4 (or unpack the
# openssl package into one). The script then runs kwin_wayland through the
# dynamic loader, because file capabilities make the binary ignore
# LD_LIBRARY_PATH.
set -euo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
STATE=${ULTRABOLIC_NEST_STATE:-${XDG_RUNTIME_DIR:-/tmp}/ultrabolic-nest}
BUILD=${ULTRABOLIC_BUILD:-$ROOT/build-kde}
REAL_RUNTIME=${XDG_RUNTIME_DIR:-/run/user/$(id -u)}
HOST_WAYLAND=
if [ -n "${WAYLAND_DISPLAY:-}" ]; then
    case "$WAYLAND_DISPLAY" in
    /*) HOST_WAYLAND=$WAYLAND_DISPLAY ;;
    *) HOST_WAYLAND=$REAL_RUNTIME/$WAYLAND_DISPLAY ;;
    esac
fi
HOST_DISPLAY=${DISPLAY:-}
SOCKET=wayland-ultrabolic
WIDTH=${NEST_WIDTH:-1280}
HEIGHT=${NEST_HEIGHT:-720}
CONF=$STATE/config
PLUGINS=$STATE/plugins
LOG=$STATE/kwin.log

bus() { cat "$STATE/bus" 2>/dev/null || true; }
nq() { DBUS_SESSION_BUS_ADDRESS="$(bus)" qdbus6 "$@"; }
nq_opt() { DBUS_SESSION_BUS_ADDRESS="$(bus)" qdbus6 "$@" 2>/dev/null; }

pid_is_kwin() {
    local pid=${1:-}
    [ -n "$pid" ] || return 1
    kill -0 "$pid" 2>/dev/null || return 1
    local comm
    comm=$(cat "/proc/$pid/comm" 2>/dev/null || true)
    case "$comm" in
        kwin*) return 0 ;;
        *) return 1 ;;
    esac
}

alive() {
    [ -f "$STATE/pid" ] || return 1
    pid_is_kwin "$(cat "$STATE/pid")"
}

NEST_ENV=(
    "WAYLAND_DISPLAY=$SOCKET"
    "XDG_RUNTIME_DIR=$STATE/runtime"
    "XDG_CONFIG_HOME=$CONF"
    "XDG_CACHE_HOME=$STATE/cache"
)

seed() {
    mkdir -p "$CONF" "$STATE/runtime" "$STATE/cache" "$PLUGINS/kwin/effects/plugins"
    chmod 700 "$STATE/runtime"
    cat > "$CONF/kwinrc" <<'EOF'
[Plugins]
ultrabolicEnabled=true
blurEnabled=false
contrastEnabled=false
[Compositing]
Backend=OpenGL
EOF
    if [ ! -f "$CONF/ultrabolic/config.toml" ]; then
        mkdir -p "$CONF/ultrabolic"
        cat > "$CONF/ultrabolic/config.toml" <<'EOF'
[field]
band_left   = 0.0
band_center = 0.6666667
band_right  = 0.3333333
edge_scale  = 0.1111111

[grid]
mode = "highlight"
EOF
    fi
}

build() {
    ULTRABOLIC_BUILD="$BUILD" "$HERE/dev/build.sh" >/dev/null
    cp "$BUILD/bin/ultrabolic.so" "$PLUGINS/kwin/effects/plugins/"
}

kwin_command() {
    if kwin_wayland --version >/dev/null 2>&1; then
        KWIN_CMD=(kwin_wayland)
        return 0
    fi
    local lib=${ULTRABOLIC_OPENSSL4:-/tmp/opencode/openssl4/usr/lib}
    if [ ! -e "$lib/libcrypto.so.4" ]; then
        echo "kwin_wayland cannot start and $lib/libcrypto.so.4 is missing" >&2
        echo "set ULTRABOLIC_OPENSSL4 to a directory containing libcrypto.so.4" >&2
        return 1
    fi
    KWIN_CMD=(env "LD_LIBRARY_PATH=$lib" /lib64/ld-linux-x86-64.so.2 "$(command -v kwin_wayland)")
}

up() {
    if alive; then
        echo "already up (pid $(cat "$STATE/pid"))"
        return
    fi
    seed
    build
    rm -f "$STATE/bus" "$STATE/pid" "$STATE/clients" "$LOG"

    kwin_command || return 1
    local -a kwin_args=(--width "$WIDTH" --height "$HEIGHT" --socket "$SOCKET" --no-lockscreen)
    if [ "${NEST_WINDOWED:-0}" = 1 ]; then
        if [ -z "$HOST_WAYLAND" ]; then
            echo "NEST_WINDOWED=1 needs a live Wayland session (WAYLAND_DISPLAY)" >&2
            return 1
        fi
    else
        kwin_args=(--virtual "${kwin_args[@]}")
    fi

    (
        cd "$STATE"
        setsid -f env "${NEST_ENV[@]}" QT_PLUGIN_PATH="$PLUGINS" \
            NEST_HOST_WAYLAND="$HOST_WAYLAND" NEST_HOST_DISPLAY="$HOST_DISPLAY" \
            KWIN_WAYLAND_NO_PERMISSION_CHECKS=1 QT_LOGGING_TO_CONSOLE=1 \
            dbus-run-session -- bash -c '
                echo "$DBUS_SESSION_BUS_ADDRESS" > "$1/bus"
                echo $$ > "$1/pid"
                shift
                # The bus and daemons stay on the nest socket. Only KWin itself
                # connects to the host compositor in windowed mode.
                if [ -n "$NEST_HOST_WAYLAND" ]; then export WAYLAND_DISPLAY="$NEST_HOST_WAYLAND"; fi
                if [ -n "$NEST_HOST_DISPLAY" ]; then export DISPLAY="$NEST_HOST_DISPLAY"; fi
                exec "$@"
            ' _ "$STATE" "${KWIN_CMD[@]}" "${kwin_args[@]}" > "$LOG" 2>&1
    )

    for _ in $(seq 1 80); do
        [ -s "$STATE/bus" ] && nq_opt org.kde.KWin /KWin org.kde.KWin.supportInformation >/dev/null && break
        sleep 0.2
    done
    for _ in $(seq 1 40); do
        nq_opt org.kde.KWin /Effects org.kde.kwin.Effects.isEffectLoaded ultrabolic | grep -q true && break
        sleep 0.2
    done
    if nq_opt org.kde.KWin /Effects org.kde.kwin.Effects.isEffectLoaded ultrabolic | grep -q true; then
        echo "nested KWin up on $SOCKET, effect loaded"
    else
        echo "nested KWin up but the effect did not load; see $LOG"
        return 1
    fi
}

down() {
    local pid
    pid=$(cat "$STATE/pid" 2>/dev/null || true)
    if pid_is_kwin "$pid"; then
        pkill -TERM -P "$pid" 2>/dev/null || true
        kill -TERM "$pid" 2>/dev/null || true
        sleep 0.5
        pkill -KILL -P "$pid" 2>/dev/null || true
        kill -KILL "$pid" 2>/dev/null || true
    fi
    if [ -f "$STATE/clients" ]; then
        while read -r client; do
            kill -TERM "$client" 2>/dev/null || true
        done < "$STATE/clients"
        rm -f "$STATE/clients"
    fi
    rm -f "$STATE/bus" "$STATE/pid" "$STATE/runtime/$SOCKET" "$STATE/runtime/$SOCKET.lock"
    echo "nest down"
}

cmd_state() { nq org.kde.KWin /Ultrabolic org.kde.kwin.ultrabolic.state; }
cmd_reload() { nq org.kde.KWin /Ultrabolic org.kde.kwin.ultrabolic.reload; }
cmd_on() { nq org.kde.KWin /Ultrabolic org.kde.kwin.ultrabolic.setEnabled true; }
cmd_off() { nq org.kde.KWin /Ultrabolic org.kde.kwin.ultrabolic.setEnabled false; }

cmd_run() {
    env "${NEST_ENV[@]}" "$@" &
    local client=$!
    echo "$client" >> "$STATE/clients"
    wait "$client"
}

cmd_shot() {
    local out=${1:-$STATE/shot.png}
    DBUS_SESSION_BUS_ADDRESS="$(bus)" python3 "$HERE/dev/shot.py" "$out"
    echo "$out"
}

cmd_script() {
    local file=$1
    local name=${2:-ultrabolic-script-$(date +%s%N)}
    nq org.kde.KWin /Scripting org.kde.kwin.Scripting.loadScript "$(realpath "$file")" "$name"
    nq org.kde.KWin /Scripting org.kde.kwin.Scripting.start
}

cmd_fakein() {
    local bin=${NEST_FAKEINPUT:-}
    [ -n "$bin" ] || bin=$(command -v fakeinput || true)
    [ -n "$bin" ] || { echo "set NEST_FAKEINPUT to a built kwin-canvas tools/fakeinput" >&2; return 1; }
    env "${NEST_ENV[@]}" "$bin" --display "$SOCKET"
}

case "${1:-}" in
up) up ;;
down) down ;;
run) shift; cmd_run "$@" ;;
shot) shift; cmd_shot "${1:-$STATE/shot.png}" ;;
state) cmd_state ;;
reload) cmd_reload ;;
on) cmd_on ;;
off) cmd_off ;;
script) shift; cmd_script "$@" ;;
fakein) cmd_fakein ;;
log) tail -n "${2:-80}" "$LOG" ;;
*)
    sed -n '2,25p' "$0"
    exit 1
    ;;
esac
