#!/bin/sh
# Run a command while publishing its job state as JSON.
#
# Usage: job-wrapper.sh <id-or-name> <command...>
#
# State is written to $ULTRABOLIC_JOB_STATE when that variable is set.
# Otherwise it is written to
# ${XDG_RUNTIME_DIR:-/run/user/$(id -u)}/ultrabolic/jobs/<id>.json.
# Every write replaces the file atomically, so readers never see a partial
# document. The command inherits the terminal, stdin, stdout, stderr, and the
# wrapper's exit status.

set -u

usage() {
    printf 'usage: %s <id-or-name> <command...>\n' "${0##*/}" >&2
    exit 2
}

[ "$#" -ge 2 ] || usage

id=$1
shift

if [ "$#" -gt 0 ] && [ "$1" = "--" ]; then
    shift
fi
[ "$#" -ge 1 ] || usage

command=$*
safe_id=$(printf '%s' "$id" | sed 's|/|_|g')
[ -n "$safe_id" ] || safe_id=job

if [ -n "${ULTRABOLIC_JOB_STATE:-}" ]; then
    case "$ULTRABOLIC_JOB_STATE" in
        */) state_path="${ULTRABOLIC_JOB_STATE}${safe_id}.json" ;;
        *) state_path=$ULTRABOLIC_JOB_STATE ;;
    esac
else
    runtime=${XDG_RUNTIME_DIR:-}
    [ -n "$runtime" ] || runtime="/run/user/$(id -u)"
    state_path="$runtime/ultrabolic/jobs/$safe_id.json"
fi

state_dir=${state_path%/*}
if [ "$state_dir" = "$state_path" ]; then
    state_dir=.
elif [ -z "$state_dir" ]; then
    state_dir=/
fi
mkdir -p "$state_dir" 2>/dev/null || true

now() {
    stamp=$(date +%s.%N 2>/dev/null) || stamp=
    case "$stamp" in
        ''|*N*) stamp=$(date +%s 2>/dev/null) || stamp=0 ;;
    esac
    printf '%s' "$stamp"
}

duration_between() {
    LC_ALL=C awk -v start="$1" -v end="$2" '
        BEGIN {
            value = end - start
            if (value < 0) value = 0
            printf "%.3f", value
        }' 2>/dev/null || printf '0'
}

json_escape() {
    printf '%s' "$1" | awk '
        BEGIN {
            ORS = ""
            for (i = 1; i < 32; i++)
                control[sprintf("%c", i)] = sprintf("\\u%04x", i)
        }
        {
            line = $0
            out = ""
            for (i = 1; i <= length(line); i++) {
                c = substr(line, i, 1)
                if (c == "\\")
                    out = out "\\\\"
                else if (c == "\"")
                    out = out "\\\""
                else if (c in control)
                    out = out control[c]
                else
                    out = out c
            }
            if (NR > 1)
                out = "\\n" out
            printf "%s", out
        }'
}

child=
started=$(now)
cwd=$(pwd -P 2>/dev/null) || cwd=${PWD:-}

write_state() {
    state=$1
    code=$2
    finished=$3
    duration=$4

    [ -n "$code" ] || code=null
    [ -n "$finished" ] || finished=null
    [ -n "$duration" ] || duration=null

    temporary="$state_path.tmp.$$"
    if {
        printf '{"id":"%s","command":"%s","pid":%s,"state":"%s","started":%s,"finished":%s,"exit_code":%s,"duration":%s,"cwd":"%s"}\n' \
            "$(json_escape "$id")" \
            "$(json_escape "$command")" \
            "${child:-$$}" \
            "$state" \
            "$started" \
            "$finished" \
            "$code" \
            "$duration" \
            "$(json_escape "$cwd")"
    } > "$temporary" 2>/dev/null; then
        mv -f "$temporary" "$state_path" 2>/dev/null || rm -f "$temporary"
    else
        rm -f "$temporary"
    fi
}

handle_signal() {
    signal_number=$1
    signal_name=$2
    trap - TERM INT HUP QUIT
    if [ -n "$child" ]; then
        kill -s "$signal_name" "$child" 2>/dev/null || true
        wait "$child" 2>/dev/null || true
    fi
    finished=$(now)
    duration=$(duration_between "$started" "$finished")
    write_state exited $((128 + signal_number)) "$finished" "$duration"
    exit $((128 + signal_number))
}

trap 'handle_signal 15 TERM' TERM
trap 'handle_signal 2 INT' INT
trap 'handle_signal 1 HUP' HUP
trap 'handle_signal 3 QUIT' QUIT

# POSIX shells point an asynchronous command's stdin at /dev/null; duplicate
# the wrapper's stdin explicitly so an interactive command keeps its terminal.
"$@" <&0 &
child=$!
write_state running "" "" ""

wait "$child"
status=$?
finished=$(now)
duration=$(duration_between "$started" "$finished")
write_state exited "$status" "$finished" "$duration"
exit "$status"
