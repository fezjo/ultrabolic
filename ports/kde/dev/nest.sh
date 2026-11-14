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
#   dev/nest.sh reap          stop every nest on this machine
#
# The nest is headless by default (kwin_wayland --virtual) and does not need a
# live graphical session. NEST_WINDOWED=1 tries to run it inside the current
# Wayland session; that path is experimental.
#
# A nest stops itself when no command and no client has used it for
# NEST_IDLE_TIMEOUT seconds (default 1800) or when it is older than
# NEST_MAX_LIFETIME seconds (default 7200). Set either to 0 to disable that
# limit. `up` reaps nests that are already past a limit, so an abandoned nest
# cannot keep a compositor, its bus and its D-Bus services alive for hours.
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
IDLE_TIMEOUT=${NEST_IDLE_TIMEOUT:-1800}
MAX_LIFETIME=${NEST_MAX_LIFETIME:-7200}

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

touch_used() { : >"$STATE/last-used" 2>/dev/null || true; }

pgid_of() { awk '{print $5}' "/proc/$1/stat" 2>/dev/null || true; }

argv_has() {
    local pid=$1 want=$2 arg
    [ -r "/proc/$pid/cmdline" ] || return 1
    while IFS= read -r -d '' arg; do
        [ "$arg" = "$want" ] && return 0
    done 2>/dev/null <"/proc/$pid/cmdline"
    return 1
}

env_has() {
    local pid=$1 want=$2 kv
    [ -r "/proc/$pid/environ" ] || return 1
    while IFS= read -r -d '' kv; do
        [ "$kv" = "$want" ] && return 0
    done 2>/dev/null <"/proc/$pid/environ"
    return 1
}

client_in_nest() {
    env_has "$1" "XDG_RUNTIME_DIR=$2/runtime"
}

kill_clients() {
    local state=$1 pid
    [ -f "$state/clients" ] || return 0
    while read -r pid; do
        if [ -n "$pid" ] && client_in_nest "$pid" "$state"; then
            kill -TERM "$pid" 2>/dev/null || true
        fi
    done <"$state/clients"
    sleep 0.2
    while read -r pid; do
        if [ -n "$pid" ] && client_in_nest "$pid" "$state"; then
            kill -KILL "$pid" 2>/dev/null || true
        fi
    done <"$state/clients"
    rm -f "$state/clients"
}

clear_state() {
    local state=$1
    rm -f "$state/bus" "$state/pid" "$state/last-used" "$state/started" "$state/instance" \
        "$state/runtime/$SOCKET" "$state/runtime/$SOCKET.lock"
}

nest_pids() {
    local p
    for p in /proc/[0-9]*; do
        [ "$(cat "$p/comm" 2>/dev/null)" = kwin_wayland ] || continue
        argv_has "${p#/proc/}" "$SOCKET" || continue
        printf '%s\n' "${p#/proc/}"
    done
}

nest_busy() {
    local state=$1 pid
    [ -f "$state/clients" ] || return 1
    while read -r pid; do
        if [ -n "$pid" ] && client_in_nest "$pid" "$state"; then return 0; fi
    done <"$state/clients"
    return 1
}

nest_state_dir() {
    local pgid
    pgid=$(pgid_of "$1")
    [ -n "$pgid" ] || return 1
    readlink "/proc/$pgid/cwd" 2>/dev/null
}

nest_stale() {
    local state=$1 now started used
    now=$(date +%s)
    started=$(stat -c %Y "$state/started" 2>/dev/null || echo 0)
    used=$(stat -c %Y "$state/last-used" 2>/dev/null || echo 0)
    if [ "$MAX_LIFETIME" -gt 0 ] && [ "$started" -gt 0 ] &&
        [ $((now - started)) -ge "$MAX_LIFETIME" ]; then
        return 0
    fi
    if nest_busy "$state"; then return 1; fi
    if [ "$IDLE_TIMEOUT" -gt 0 ]; then
        # A nest from before last-used existed has been abandoned.
        [ "$used" -eq 0 ] && return 0
        [ $((now - used)) -ge "$IDLE_TIMEOUT" ] && return 0
    fi
    return 1
}

stop_nest() {
    local pid=$1 state=${2:-} pgid mine
    pgid=$(pgid_of "$pid")
    [ -n "$pgid" ] || return 1
    mine=$(pgid_of $$)
    # Never signal this script's own process group.
    [ "$pgid" = "$mine" ] && return 1
    if [ -n "$state" ]; then kill_clients "$state"; fi
    kill -TERM -- "-$pgid" 2>/dev/null || kill -TERM "$pid" 2>/dev/null || true
    sleep 0.3
    kill -KILL -- "-$pgid" 2>/dev/null || true
}

reap() {
    local all=${1:-0} p state n=0
    while read -r p; do
        [ -n "$p" ] || continue
        state=$(nest_state_dir "$p" || true)
        if [ "$all" != 1 ] && [ -n "$state" ]; then
            [ "$state" = "$STATE" ] && continue
            nest_stale "$state" || continue
        fi
        if stop_nest "$p" "$state"; then
            if [ -n "$state" ]; then clear_state "$state"; fi
            n=$((n + 1))
        fi
    done < <(nest_pids)
    if [ "$n" -gt 0 ]; then echo "reaped $n nest(s)"; fi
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
    reap 0
    if alive; then
        if nest_stale "$STATE"; then
            down >/dev/null
        else
            echo "already up (pid $(cat "$STATE/pid"))"
            return
        fi
    fi
    seed
    build
    rm -f "$STATE/bus" "$STATE/pid" "$STATE/clients" "$LOG"
    touch_used
    date +%s >"$STATE/started"
    date +%s%N >"$STATE/instance"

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
            NEST_STATE_PATH="$STATE" NEST_IDLE="$IDLE_TIMEOUT" NEST_MAX="$MAX_LIFETIME" \
            ULTRABOLIC_NEST_INSTANCE="$(cat "$STATE/instance")" \
            NEST_HOST_WAYLAND="$HOST_WAYLAND" NEST_HOST_DISPLAY="$HOST_DISPLAY" \
            KWIN_WAYLAND_NO_PERMISSION_CHECKS=1 QT_LOGGING_TO_CONSOLE=1 \
            dbus-run-session -- bash -c '
                state=$NEST_STATE_PATH
                echo "$DBUS_SESSION_BUS_ADDRESS" > "$state/bus"
                # The bus and daemons stay on the nest socket. Only KWin itself
                # connects to the host compositor in windowed mode.
                if [ -n "$NEST_HOST_WAYLAND" ]; then export WAYLAND_DISPLAY="$NEST_HOST_WAYLAND"; fi
                if [ -n "$NEST_HOST_DISPLAY" ]; then export DISPLAY="$NEST_HOST_DISPLAY"; fi
                "$@" &
                kwin=$!
                echo "$kwin" > "$state/pid"
                (
                    while kill -0 "$kwin" 2>/dev/null; do
                        sleep 20
                        now=$(date +%s)
                        why=
                        started=$(cat "$state/started" 2>/dev/null || echo 0)
                        if [ "$NEST_MAX" -gt 0 ] && [ "$started" -gt 0 ] &&
                            [ $((now - started)) -ge "$NEST_MAX" ]; then
                            why="max lifetime"
                        fi
                        if [ -z "$why" ] && [ "$NEST_IDLE" -gt 0 ]; then
                            used=$(stat -c %Y "$state/last-used" 2>/dev/null || echo 0)
                            if [ "$used" -gt 0 ] && [ $((now - used)) -ge "$NEST_IDLE" ]; then
                                busy=
                                if [ -s "$state/clients" ]; then
                                    while read -r client; do
                                        if [ -n "$client" ] && kill -0 "$client" 2>/dev/null; then
                                            busy=1
                                            break
                                        fi
                                    done < "$state/clients"
                                fi
                                [ -z "$busy" ] && why="idle"
                            fi
                        fi
                        if [ -n "$why" ]; then
                            echo "nest: $why reached, stopping" >&2
                            kill -TERM "$kwin" 2>/dev/null
                            sleep 3
                            kill -KILL "$kwin" 2>/dev/null
                            break
                        fi
                    done
                ) &
                wait "$kwin"
                # The bus daemon and D-Bus activated services are children of
                # this session, not of KWin. Stop the ones that are still here,
                # but only this launch: a restart uses the same runtime path.
                sweep() {
                    local sig=$1 d pid kv hit seen_runtime seen_instance
                    for d in /proc/[0-9]*; do
                        pid=${d#/proc/}
                        [ "$pid" = "$$" ] && continue
                        [ -r "$d/environ" ] || continue
                        hit= seen_runtime= seen_instance=
                        while IFS= read -r -d "" kv; do
                            case "$kv" in
                            "XDG_RUNTIME_DIR=$XDG_RUNTIME_DIR") seen_runtime=1 ;;
                            "ULTRABOLIC_NEST_INSTANCE=$ULTRABOLIC_NEST_INSTANCE") seen_instance=1 ;;
                            esac
                            if [ -n "$seen_runtime" ] && [ -n "$seen_instance" ]; then
                                hit=1
                                break
                            fi
                        done 2>/dev/null <"$d/environ"
                        if [ -n "$hit" ]; then kill "-$sig" "$pid" 2>/dev/null; fi
                    done
                }
                sweep TERM
                sleep 1
                sweep KILL
            ' _ "${KWIN_CMD[@]}" "${kwin_args[@]}" >"$LOG" 2>&1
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
        stop_nest "$pid" "$STATE"
    fi
    kill_clients "$STATE"
    clear_state "$STATE"
    echo "nest down"
}

cmd_state() { nq org.kde.KWin /Ultrabolic org.kde.kwin.ultrabolic.state; }
cmd_reload() { nq org.kde.KWin /Ultrabolic org.kde.kwin.ultrabolic.reload; }
cmd_on() { nq org.kde.KWin /Ultrabolic org.kde.kwin.ultrabolic.setEnabled true; }
cmd_off() { nq org.kde.KWin /Ultrabolic org.kde.kwin.ultrabolic.setEnabled false; }

cmd_run() {
    touch_used
    env "${NEST_ENV[@]}" "ULTRABOLIC_NEST_INSTANCE=$(cat "$STATE/instance" 2>/dev/null || true)" "$@" &
    local client=$! rc=0
    echo "$client" >>"$STATE/clients"
    wait "$client" || rc=$?
    if [ -f "$STATE/clients" ]; then
        awk -v p="$client" '$1 != p' "$STATE/clients" >"$STATE/clients.tmp" || true
        mv "$STATE/clients.tmp" "$STATE/clients"
    fi
    touch_used
    return "$rc"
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
    env "${NEST_ENV[@]}" "ULTRABOLIC_NEST_INSTANCE=$(cat "$STATE/instance" 2>/dev/null || true)" \
        "$bin" --display "$SOCKET"
}

case "${1:-}" in
up) up ;;
down) down ;;
reap) reap 1 ;;
run) shift; cmd_run "$@" ;;
shot) shift; touch_used; cmd_shot "${1:-$STATE/shot.png}" ;;
state) touch_used; cmd_state ;;
reload) touch_used; cmd_reload ;;
on) touch_used; cmd_on ;;
off) touch_used; cmd_off ;;
script) shift; touch_used; cmd_script "$@" ;;
fakein) touch_used; cmd_fakein ;;
log) tail -n "${2:-80}" "$LOG" ;;
*)
    sed -n '2,/^set -euo pipefail$/p' "$0" | sed '$d'
    exit 1
    ;;
esac
