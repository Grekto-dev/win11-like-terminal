#!/bin/bash
# Command-line behaviour of the app itself, offscreen (no display needed):
#  - without -d the first terminal starts in the folder the app was started from
#    (-d and a profile's own startingDirectory win; a folder that is gone falls back to home);
#  - a program given with -e / -- keeps its terminal open after it ends (--no-hold, or the
#    profile's own closeOnExit, give the old behaviour); a plain shell still closes on `exit 0`;
#  - SIGTERM ends the app cleanly (no abort, no core), its programs hear SIGHUP.
#   cli_test.sh BINARY [REPEAT]
set -u
BIN=$(readlink -f "$1"); REPEAT=${2:-10}
T=$(mktemp -d "${TMPDIR:-/tmp}/w11cli.XXXXXX")
trap 'rm -rf "$T"' EXIT
export HOME=$T/home XDG_CONFIG_HOME=$T/cfg XDG_DATA_HOME=$T/data XDG_CACHE_HOME=$T/cache XDG_RUNTIME_DIR=$T/run
export QT_QPA_PLATFORM=offscreen SHELL=/bin/sh
export WIN11TERMINAL_SETTINGS=$T/cfg/settings.json
mkdir -p "$HOME" "$T/cfg" "$T/data" "$T/cache" "$T/run" "$T/start" "$T/other" "$T/prof"
chmod 700 "$T/run"
ulimit -c 0
FAILS=0
ok() { echo "PASS: $*"; }
ko() { echo "FAIL: $*"; FAILS=$((FAILS + 1)); }
settings() { printf '%s\n' "$1" > "$WIN11TERMINAL_SETTINGS"; }
# waits up to $2 s for the file $1; 0 when it is there
wait_file() { for _ in $(seq 1 $(($2 * 10))); do [ -s "$1" ] && return 0; sleep 0.1; done; return 1; }
# waits up to $2 s for the pid $1 (a child of this shell) to end; RC = its exit status, or "alive"
wait_end() {
    RC=alive
    for _ in $(seq 1 $(($2 * 10))); do
        if ! kill -0 "$1" 2>/dev/null; then wait "$1"; RC=$?; return; fi
        sleep 0.1
    done
}
stop() { kill -TERM "$1" 2>/dev/null; wait_end "$1" 10; [ "$RC" = alive ] && kill -KILL "$1"; }

# A run that writes the folder its program started in: $1 = start folder, then the arguments.
pwd_of() {
    local from=$1 out=$T/pwd.$RANDOM; shift
    (cd "$from" 2>/dev/null; exec "$BIN" "$@" -e sh -c "pwd > $out" >>"$T/app.log" 2>&1) &
    local pid=$!
    wait_file "$out" 10 && cat "$out" || echo "(nothing)"
    stop $pid
}

echo "== starting folder"
settings '{}'
got=$(pwd_of "$T/start"); [ "$got" = "$T/start" ] && ok "no -d: the folder of the app ($got)" || ko "no -d: want $T/start, got $got"
got=$(pwd_of "$T/start" -d "$T/other"); [ "$got" = "$T/other" ] && ok "-d wins ($got)" || ko "-d: want $T/other, got $got"
mkdir "$T/gone"
got=$(cd "$T/gone" && rmdir "$T/gone" && pwd_of . ); [ "$got" = "$HOME" ] && ok "a folder that is gone: home ($got)" || ko "gone folder: want $HOME, got $got"
settings "{\"profiles\": {\"defaults\": {\"startingDirectory\": \"$T/prof\"}}}"
got=$(pwd_of "$T/start"); [ "$got" = "$T/prof" ] && ok "the profile's startingDirectory wins over the app's folder ($got)" || ko "profile startingDirectory: want $T/prof, got $got"
got=$(pwd_of "$T/start" -d "$T/other"); [ "$got" = "$T/other" ] && ok "-d wins over the profile ($got)" || ko "-d over profile: want $T/other, got $got"
settings '{}'

echo "== the end of a program"
"$BIN" -e true >>"$T/app.log" 2>&1 &
pid=$!; sleep 3
if kill -0 $pid 2>/dev/null; then ok "-e true: the terminal stays open after the end"; else wait $pid; ko "-e true: the app ended by itself (rc $?)"; fi
stop $pid
"$BIN" -- sh -c 'exit 3' >>"$T/app.log" 2>&1 &
pid=$!; sleep 3
if kill -0 $pid 2>/dev/null; then ok "-- sh -c 'exit 3': stays open"; else ko "-- exit 3: ended by itself"; fi
stop $pid
"$BIN" --no-hold -e true >>"$T/app.log" 2>&1 &
wait_end $! 10; rc=$RC; [ "$rc" = 0 ] && ok "--no-hold -e true: closes by itself, rc 0" || ko "--no-hold -e true: rc $rc (want 0)"
settings '{"profiles": {"defaults": {"closeOnExit": "graceful"}}}'
"$BIN" -e true >>"$T/app.log" 2>&1 &
wait_end $! 10; rc=$RC; [ "$rc" = 0 ] && ok "the profile's own closeOnExit wins over -e: closes, rc 0" || ko "profile closeOnExit with -e: rc $rc (want 0)"
# No command: the profile's shell, here one that ends at once with 0 (like typing `exit`).
QUICK='{"profiles": {"list": [{"name": "Quick", "commandline": "sh -c \"sleep 1; exit 0\""}]}}'
settings "$QUICK"
"$BIN" -p Quick >>"$T/app.log" 2>&1 &
wait_end $! 10; rc=$RC; [ "$rc" = 0 ] && ok "a shell (no -e) ending with 0 closes the window, rc 0" || ko "shell exit 0: rc $rc (want 0)"
settings "$QUICK"
"$BIN" --hold -p Quick >>"$T/app.log" 2>&1 &
pid=$!; sleep 3
if kill -0 $pid 2>/dev/null; then ok "--hold keeps even a shell's terminal open"; else ko "--hold: ended by itself"; fi
stop $pid
settings '{}'

echo "== SIGTERM ($REPEAT times, with a command and with a shell)"
bad=0; codes=""
for i in $(seq 1 "$REPEAT"); do
    for mode in cmd shell; do
        : > "$T/sig.log"
        if [ $mode = cmd ]; then "$BIN" -e sleep 300 >"$T/sig.log" 2>&1 &
        else "$BIN" >"$T/sig.log" 2>&1 & fi
        pid=$!; sleep 1.5
        kids=$(pgrep -P $pid)
        kill -TERM $pid
        wait_end $pid 10; rc=$RC
        codes="$codes $rc"
        [ "$rc" = alive ] && kill -KILL $pid
        sleep 0.3
        left=0; for k in $kids; do kill -0 "$k" 2>/dev/null && { left=$((left + 1)); kill -KILL "$k"; }; done
        if [ "$rc" != 143 ] || [ $left -ne 0 ] || grep -q 'free()\|Aborted\|core dumped' "$T/sig.log"; then
            bad=$((bad + 1)); echo "  $mode #$i: rc $rc, programs left $left: $(head -c 300 "$T/sig.log")"
        fi
    done
done
[ $bad -eq 0 ] && ok "SIGTERM: $((REPEAT * 2)) clean ends (rc 143 = killed by SIGTERM, no abort, programs gone)" || ko "SIGTERM: $bad bad ends; codes:$codes"

if grep -q 'free()' "$T/app.log"; then ko "an abort in the log: $(grep -m1 'free()' "$T/app.log")"; fi
echo "failures: $FAILS"
exit $FAILS
