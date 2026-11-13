#!/usr/bin/env bash
# Nested Umbriel session for the ultrabolic port.
#
# Runs the Umbriel build from UMBRIEL_DIR (default: sibling checkout) inside the
# current Wayland session, with WLR_BACKENDS=wayland. All state lives under
# UMBRIEL_STATE_DIR; stop only ever kills the pid recorded there, so it cannot
# touch the user's daily compositor.
#
#   nest.sh start [-- <extra umbriel args>]   start, wait for the IPC socket
#   nest.sh stop                              stop the recorded session
#   nest.sh status                            print pid/socket/display
#   nest.sh log                               follow this session's log
#   nest.sh shot [path]                       screenshot the nested output
#   nest.sh msg <action...>                   send an umbriel action
#   nest.sh spawn <command...>                spawn a command in the session
#   nest.sh cli <command...>                  run any umbriel CLI command
#
# Environment:
#   UMBRIEL_DIR          Umbriel checkout           (default ../umbriel)
#   UMBRIEL_BUILD_DIR    build directory            (default $UMBRIEL_DIR/build)
#   UMBRIEL_HOST_DISPLAY outer Wayland display      (default $WAYLAND_DISPLAY)
#   UMBRIEL_RUNTIME_DIR  private XDG_RUNTIME_DIR    (default $UMBRIEL_STATE_DIR/runtime)
#   UMBRIEL_TEST_CONFIG  config for the session     (default dev/nested-config.toml)
#   UMBRIEL_STATE_DIR    pid/socket/log directory   (default /tmp/opencode/umbriel-nested)
#
# The nested session gets its own XDG_RUNTIME_DIR, so its wayland-0 socket and
# IPC socket never appear in the host runtime directory next to the daily
# compositor. UMBRIEL_HOST_DISPLAY may be a socket name (resolved against the
# caller's runtime) or an absolute socket path.

set -euo pipefail

here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
root=$(cd -- "$here/../../.." && pwd)

UMBRIEL_DIR=${UMBRIEL_DIR:-$root/../umbriel}
UMBRIEL_BUILD_DIR=${UMBRIEL_BUILD_DIR:-$UMBRIEL_DIR/build}
REAL_RUNTIME=${XDG_RUNTIME_DIR:-/run/user/$(id -u)}
UMBRIEL_HOST_DISPLAY=${UMBRIEL_HOST_DISPLAY:-${WAYLAND_DISPLAY:-}}
UMBRIEL_BACKEND=${UMBRIEL_BACKEND:-wayland}
UMBRIEL_TEST_CONFIG=${UMBRIEL_TEST_CONFIG:-$here/nested-config.toml}
UMBRIEL_STATE_DIR=${UMBRIEL_STATE_DIR:-/tmp/opencode/umbriel-nested}
UMBRIEL_RUNTIME_DIR=${UMBRIEL_RUNTIME_DIR:-$UMBRIEL_STATE_DIR/runtime}
# Isolate the field config: with no files here, built-in defaults apply. Point
# this at $HOME/.config to read the real shared config.
UMBRIEL_XDG_CONFIG_HOME=${UMBRIEL_XDG_CONFIG_HOME:-$UMBRIEL_STATE_DIR/xdg}

host_wayland() {
  local host=${UMBRIEL_HOST_DISPLAY:-${WAYLAND_DISPLAY:-}}
  [ -n "$host" ] || die "nested session needs WAYLAND_DISPLAY (or UMBRIEL_HOST_DISPLAY)"
  case "$host" in
  /*) printf '%s\n' "$host" ;;
  *) printf '%s\n' "$REAL_RUNTIME/$host" ;;
  esac
}

pidfile=$UMBRIEL_STATE_DIR/pid
socketfile=$UMBRIEL_STATE_DIR/socket
displayfile=$UMBRIEL_STATE_DIR/display
logfile=$UMBRIEL_STATE_DIR/nested.log

die() {
  printf 'nest: %s\n' "$*" >&2
  exit 1
}

read_state() {
  [ -s "$pidfile" ] && pid=$(<"$pidfile") || pid=
  [ -s "$socketfile" ] && socket=$(<"$socketfile") || socket=
  [ -s "$displayfile" ] && display=$(<"$displayfile") || display=
}

running() {
  read_state || true
  [ -n "${pid:-}" ] || return 1
  [ -r "/proc/$pid/cmdline" ] || return 1
  local cmd
  cmd=$(tr '\0' ' ' <"/proc/$pid/cmdline" 2>/dev/null) || return 1
  [[ $cmd == *"$UMBRIEL_BUILD_DIR/umbriel"* ]]
}

require_umbriel() {
  [ -x "$UMBRIEL_BUILD_DIR/umbriel" ] || die "no binary at $UMBRIEL_BUILD_DIR/umbriel; run: mise run umbriel:build"
}

start() {
  running && die "already running (pid $pid, socket $socket); use 'nest.sh stop' first"
  require_umbriel
  [ -f "$UMBRIEL_TEST_CONFIG" ] || die "no config at $UMBRIEL_TEST_CONFIG"
  command -v grim >/dev/null || die "grim is required for screenshots"

  local host=
  if [ "$UMBRIEL_BACKEND" != headless ]; then
    host=$(host_wayland)
    [ -S "$host" ] || die "host Wayland socket not found: $host"
  fi
  case "$UMBRIEL_RUNTIME_DIR" in
  "$REAL_RUNTIME" | "$REAL_RUNTIME/"*)
    die "UMBRIEL_RUNTIME_DIR must be outside the host runtime ($REAL_RUNTIME)"
    ;;
  esac

  mkdir -p "$UMBRIEL_STATE_DIR" "$UMBRIEL_XDG_CONFIG_HOME"
  rm -rf "$UMBRIEL_RUNTIME_DIR"
  mkdir -p "$UMBRIEL_RUNTIME_DIR"
  chmod 700 "$UMBRIEL_RUNTIME_DIR"
  rm -f "$socketfile" "$displayfile" "$pidfile"

  (
    cd -- "$UMBRIEL_DIR"
    if [ "$UMBRIEL_BACKEND" = headless ]; then
      exec env -u WAYLAND_DISPLAY WLR_BACKENDS=headless WLR_HEADLESS_OUTPUTS=1 WLR_LIBINPUT_NO_DEVICES=1 \
        XDG_RUNTIME_DIR="$UMBRIEL_RUNTIME_DIR" \
        XDG_CONFIG_HOME="$UMBRIEL_XDG_CONFIG_HOME" \
        "$UMBRIEL_BUILD_DIR/umbriel" -c "$UMBRIEL_TEST_CONFIG" "$@"
    else
      exec env WAYLAND_DISPLAY="$host" WLR_BACKENDS=wayland \
        XDG_RUNTIME_DIR="$UMBRIEL_RUNTIME_DIR" \
        XDG_CONFIG_HOME="$UMBRIEL_XDG_CONFIG_HOME" \
        "$UMBRIEL_BUILD_DIR/umbriel" -c "$UMBRIEL_TEST_CONFIG" "$@"
    fi
  ) >"$logfile" 2>&1 &
  local child=$!
  printf '%s\n' "$child" >"$pidfile"

  local line sock
  for _ in $(seq 1 120); do
    line=$(grep -o 'IPC listening on [^ ]*' "$logfile" 2>/dev/null | tail -n 1 || true)
    if [ -n "$line" ]; then
      sock=${line#IPC listening on }
      printf '%s\n' "$sock" >"$socketfile"
      # umbriel-wayland-2.sock -> wayland-2
      local name=${sock##*/}
      name=${name#umbriel-}
      printf '%s\n' "${name%.sock}" >"$displayfile"
      printf 'nest: running pid=%s socket=%s display=%s runtime=%s\n' "$child" "$sock" "${name%.sock}" "$UMBRIEL_RUNTIME_DIR"
      return 0
    fi
    if ! kill -0 "$child" 2>/dev/null; then
      tail -n 30 "$logfile" >&2 || true
      die "compositor exited during startup"
    fi
    sleep 0.1
  done
  tail -n 30 "$logfile" >&2 || true
  die "timed out waiting for the IPC socket"
}

stop() {
  read_state || true
  if [ -z "${pid:-}" ] || [ ! -r "/proc/$pid/cmdline" ]; then
    rm -f "$pidfile" "$socketfile" "$displayfile"
    printf 'nest: not running\n'
    return 0
  fi
  local cmd
  cmd=$(tr '\0' ' ' <"/proc/$pid/cmdline" 2>/dev/null || true)
  if [[ $cmd != *"$UMBRIEL_BUILD_DIR/umbriel"* ]]; then
    die "refusing to kill pid $pid: it is not this build ($cmd)"
  fi
  kill "$pid" 2>/dev/null || true
  for _ in $(seq 1 50); do
    kill -0 "$pid" 2>/dev/null || break
    sleep 0.1
  done
  kill -0 "$pid" 2>/dev/null && kill -9 "$pid" 2>/dev/null || true
  rm -f "$pidfile" "$socketfile" "$displayfile"
  rm -f "$UMBRIEL_RUNTIME_DIR"/wayland-* "$UMBRIEL_RUNTIME_DIR"/umbriel-*.sock 2>/dev/null || true
  rmdir "$UMBRIEL_RUNTIME_DIR" 2>/dev/null || true
  printf 'nest: stopped\n'
}

status() {
  read_state || true
  if running; then
    printf 'running pid=%s socket=%s display=%s runtime=%s config=%s\n' \
      "$pid" "$socket" "$display" "$UMBRIEL_RUNTIME_DIR" "$UMBRIEL_TEST_CONFIG"
  else
    printf 'not running\n'
  fi
}

require_session() {
  running || die "no nested session; run: mise run umbriel:run"
}

cli() {
  require_session
  XDG_RUNTIME_DIR=$UMBRIEL_RUNTIME_DIR UMBRIEL_SOCKET=$socket \
    "$UMBRIEL_BUILD_DIR/umbriel" "$@"
}

msg() {
  require_session
  XDG_RUNTIME_DIR=$UMBRIEL_RUNTIME_DIR UMBRIEL_SOCKET=$socket \
    "$UMBRIEL_BUILD_DIR/umbriel" msg "$@"
}

shot() {
  require_session
  local out=${1:-$UMBRIEL_STATE_DIR/shot.png}
  XDG_RUNTIME_DIR=$UMBRIEL_RUNTIME_DIR WAYLAND_DISPLAY=$display grim "$out"
  printf '%s\n' "$out"
}

cmd=${1:-}
[ -n "$cmd" ] || die "usage: nest.sh start|stop|status|log|shot|msg|spawn|cli ..."
shift || true

case "$cmd" in
start)
  [ "${1:-}" = "--" ] && shift
  start "$@"
  ;;
stop) stop ;;
status) status ;;
log) require_session && exec tail -n 200 -f "$logfile" ;;
shot) shot "$@" ;;
msg) msg "$@" ;;
spawn) msg spawn "$*" ;;
cli) cli "$@" ;;
*) die "unknown command '$cmd'" ;;
esac
