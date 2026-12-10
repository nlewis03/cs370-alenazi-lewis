#!/usr/bin/env bash
# Simulated tests for the door reader -> hub path. Runs on macOS or Linux,
# no GPIO needed. Every event here is SIMULATED (source tag door-sim) and
# comes from tests/door/fake_hub.py, a test stub, not the real hub.
#
# Usage: tests/door/run_sim_tests.sh     (from anywhere)
# Not covered here (needs the Pi): real `make door_sensor` against
# libgpiod 2.x and the magnet/reed-switch hardware tests.

set -u
cd "$(dirname "$0")/../.." || exit 1

make -s -B door_sensor_sim || { echo "FAIL  build door_sensor_sim"; exit 1; }

BIN=./door_sensor_sim
WORK=$(mktemp -d "${TMPDIR:-/tmp}/doorsim.XXXXXX")
SOCK=$WORK/hub.sock
HUB_PID=
READER_PID=
pass=0
fail=0

cleanup() {
    [ -n "$HUB_PID" ] && kill -CONT "$HUB_PID" 2>/dev/null
    [ -n "$HUB_PID" ] && kill "$HUB_PID" 2>/dev/null
    [ -n "$READER_PID" ] && kill "$READER_PID" 2>/dev/null
    rm -rf "$WORK"
}
trap cleanup EXIT

result() {   # result NAME STATUS(0=pass)
    if [ "$2" -eq 0 ]; then
        echo "PASS  $1"; pass=$((pass + 1))
    else
        echo "FAIL  $1"; fail=$((fail + 1))
    fi
}

emit() {     # emit STATE COUNT  -> COUNT sample lines at once
    local i
    for ((i = 0; i < $2; i++)); do echo "$1"; done
}

# Timed driver: every ~50 ms emit whatever state is in $WORK/state,
# until that file says EOF. Lets a test hold or change the door while it
# kills/restarts the hub.
drive() {
    local s
    while :; do
        read -r s < "$WORK/state" || s=CLOSED
        [ "$s" = EOF ] && break
        echo "$s"
        sleep 0.05
    done
}

start_hub() {  # start_hub LOGFILE
    python3 tests/door/fake_hub.py "$SOCK" > "$1" 2>&1 &
    HUB_PID=$!
    local i
    for ((i = 0; i < 50; i++)); do
        grep -q 'listening' "$1" 2>/dev/null && return 0
        sleep 0.1
    done
    echo "fake hub did not start"; return 1
}

stop_hub() {
    kill "$HUB_PID" 2>/dev/null; wait "$HUB_PID" 2>/dev/null; HUB_PID=
}

# hub log -> "STATE kind" per received event
events() { awk '$2 == "v1" { print $6, $7 }' "$1"; }
# stdout -> space-separated states the reader printed
printed() { sed -n 's/.*Door \[SIMULATED\]: //p' "$1" | tr '\n' ' '; }

echo "Work dir: $WORK"
echo

# --- 1. build -------------------------------------------------------------
result "1 build door_sensor_sim with -Wall -Wextra -Werror" 0

# --- 2. standalone, no hub ------------------------------------------------
{ emit CLOSED 5; emit OPEN 5; emit CLOSED 5; } | $BIN > "$WORK/t2.out" 2> "$WORK/t2.err"
rc=$?
[ "$(printed "$WORK/t2.out")" = "CLOSED OPEN CLOSED " ] && [ $rc -eq 0 ] && [ ! -s "$WORK/t2.err" ]
result "2 standalone: CLOSED->OPEN->CLOSED on stdout, exit 0, empty stderr" $?

# --- 3. debounce ----------------------------------------------------------
{ emit CLOSED 5; emit OPEN 2; emit CLOSED 5; } | $BIN > "$WORK/t3.out" 2>&1
[ "$(printed "$WORK/t3.out")" = "CLOSED " ]
result "3 debounce: 2-sample OPEN blip is not reported" $?

# --- 4. sequence through the hub -----------------------------------------
start_hub "$WORK/t4.hub"
{ emit CLOSED 5; emit OPEN 5; emit CLOSED 5; } | $BIN "$SOCK" > "$WORK/t4.out" 2> "$WORK/t4.err"
sleep 0.2; stop_hub
ev=$(awk '$2 == "v1" && $7 == "change" { printf "%s ", $6 }' "$WORK/t4.hub")
seqs=$(awk '$2 == "v1" { printf "%s ", $4 }' "$WORK/t4.hub")
srcs=$(awk '$2 == "v1" { print $3 }' "$WORK/t4.hub" | sort -u)
[ "$ev" = "CLOSED OPEN CLOSED " ] && [ "$seqs" = "1 2 3 " ] && [ "$srcs" = "door-sim" ] && [ ! -s "$WORK/t4.err" ]
result "4 hub receives CLOSED, OPEN, CLOSED changes, seq 1 2 3, source door-sim" $?

# --- 5. heartbeat while held CLOSED (~3.5 s of samples) --------------------
start_hub "$WORK/t5.hub"
emit CLOSED 70 | $BIN "$SOCK" > "$WORK/t5.out" 2> "$WORK/t5.err"
sleep 0.2; stop_hub
gap=$(awk '$2 == "v1" && $7 == "change" && !c { c = $1 }
           $2 == "v1" && $7 == "heartbeat" && !h { h = $1 }
           END { if (c && h) printf "%.3f", h - c; else print "none" }' "$WORK/t5.hub")
hb=$(awk '$2 == "v1" && $6 == "CLOSED" && $7 == "heartbeat"' "$WORK/t5.hub" | wc -l | tr -d ' ')
awk -v g="$gap" 'BEGIN { exit !(g != "none" && g >= 1.7 && g <= 2.3) }' && [ "$hb" -ge 1 ]
result "5 heartbeat: $hb CLOSED heartbeat(s), first ${gap}s after the change (want ~2s)" $?

# --- 6. missing hub -------------------------------------------------------
rm -f "$SOCK"
{ emit CLOSED 5; emit OPEN 5; emit CLOSED 50; } | $BIN "$SOCK" > "$WORK/t6.out" 2> "$WORK/t6.err"
rc=$?
n_err=$(grep -c 'Hub unavailable' "$WORK/t6.err")
[ "$(printed "$WORK/t6.out")" = "CLOSED OPEN CLOSED " ] && [ $rc -eq 0 ] && [ "$n_err" -eq 1 ]
result "6 missing hub: reader runs to EOF, exit $rc, all 3 changes printed, $n_err stderr line" $?

# --- 7. hub restart while door stays CLOSED -------------------------------
echo CLOSED > "$WORK/state"
start_hub "$WORK/t7a.hub"
drive | $BIN "$SOCK" > "$WORK/t7.out" 2> "$WORK/t7.err" &
READER_PID=$!
sleep 2.6                                   # hub A: change + 1 heartbeat
kill -9 "$HUB_PID"; wait "$HUB_PID" 2>/dev/null; HUB_PID=
sleep 2.5                                   # >= 1 heartbeat fails
alive_mid=0; kill -0 "$READER_PID" 2>/dev/null || alive_mid=1
start_hub "$WORK/t7b.hub"                   # door still CLOSED
sleep 2.5                                   # > 2 s, so a heartbeat must arrive
echo OPEN > "$WORK/state"; sleep 1
echo CLOSED > "$WORK/state"; sleep 1
echo EOF > "$WORK/state"
wait "$READER_PID"; rc=$?; READER_PID=
sleep 0.2; stop_hub

restart_t=$(awk '/listening/ { print $1; exit }' "$WORK/t7b.hub")
first_b=$(awk '$2 == "v1" { print $6, $7; exit }' "$WORK/t7b.hub")
first_b_t=$(awk '$2 == "v1" { print $1; exit }' "$WORK/t7b.hub")
lag=$(awk -v a="$restart_t" -v b="$first_b_t" 'BEGIN { printf "%.3f", b - a }')
b_changes=$(awk '$2 == "v1" && $7 == "change" { printf "%s ", $6 }' "$WORK/t7b.hub")
last_a=$(awk '$2 == "v1" { s = $4 } END { print s }' "$WORK/t7a.hub")
first_b_seq=$(awk '$2 == "v1" { print $4; exit }' "$WORK/t7b.hub")
stderr_seq=$(tr '\n' '|' < "$WORK/t7.err")

[ "$alive_mid" -eq 0 ] && [ $rc -eq 0 ]
result "7a reader survives hub kill -9 (still running, exit $rc at EOF)" $?
[ "$first_b" = "CLOSED heartbeat" ] && awk -v l="$lag" 'BEGIN { exit !(l <= 2.3) }'
result "7b restarted hub gets current state first: '$first_b' ${lag}s after restart, before any change" $?
[ "$b_changes" = "OPEN CLOSED " ]
result "7c restarted hub then gets OPEN, CLOSED changes" $?
[ "$first_b_seq" -gt $((last_a + 1)) ]
result "7d seq gap visible: hub A last seq $last_a, hub B first seq $first_b_seq" $?
[ "$stderr_seq" = "Hub unavailable (Connection refused), continuing without it|Hub reachable again|" ]
result "7e stderr: one 'unavailable' then one 'reachable again'" $?

echo "      --- 7 actual output (SIMULATED) ---"
echo "      reader stdout:";  sed 's/^/        /' "$WORK/t7.out"
echo "      reader stderr:";  sed 's/^/        /' "$WORK/t7.err"
echo "      hub A (killed with -9):"; sed 's/^/        /' "$WORK/t7a.hub"
echo "      hub B (restarted):";      sed 's/^/        /' "$WORK/t7b.hub"
echo "      ---"

# --- 8. GPIO read error -> UNKNOWN, never the old state -------------------
start_hub "$WORK/t8.hub"
{ emit CLOSED 5; emit ERROR 60; emit CLOSED 5; } | $BIN "$SOCK" > "$WORK/t8.out" 2> "$WORK/t8.err"
sleep 0.2; stop_hub
during=$(awk '$2 == "v1" { print $6, $7 }' "$WORK/t8.hub" |
         awk '/UNKNOWN change/ { on = 1; next } on && /change/ { on = 0 } on { print }' | sort -u | tr '\n' '|')
changes=$(awk '$2 == "v1" && $7 == "change" { printf "%s ", $6 }' "$WORK/t8.hub")
[ "$(printed "$WORK/t8.out")" = "CLOSED UNKNOWN CLOSED " ] && [ "$changes" = "CLOSED UNKNOWN CLOSED " ] \
    && [ "$during" = "UNKNOWN heartbeat|" ] && [ "$(grep -c 'Sensor read failed' "$WORK/t8.err")" -eq 1 ]
result "8 read error: UNKNOWN reported, heartbeats during error say '${during%|}', recovers to CLOSED" $?

# --- 9. stalled hub (SIGSTOP) --------------------------------------------
echo CLOSED > "$WORK/state"
start_hub "$WORK/t9.hub"
drive | $BIN "$SOCK" > "$WORK/t9.out" 2> "$WORK/t9.err" &
READER_PID=$!
sleep 0.5
kill -STOP "$HUB_PID"
toggles=0; s=CLOSED
end=$((SECONDS + 8))
while [ $SECONDS -lt $end ]; do         # flip the door every 0.3 s for 8 s
    if [ $s = CLOSED ]; then s=OPEN; else s=CLOSED; fi
    echo $s > "$WORK/state"; toggles=$((toggles + 1)); sleep 0.3
done
printed_during=$(($(grep -c 'SIMULATED\]: ' "$WORK/t9.out") - 1))
kill -CONT "$HUB_PID"
sleep 0.5
echo EOF > "$WORK/state"
t0=$(date +%s)
wait "$READER_PID"; rc=$?; READER_PID=
exit_lag=$(($(date +%s) - t0))
sleep 0.3; stop_hub
received=$(awk '$2 == "v1"' "$WORK/t9.hub" | wc -l | tr -d ' ')
sent=$(awk '$2 == "v1" { s = $4 } END { print s + 0 }' "$WORK/t9.hub")
[ $printed_during -ge $((toggles - 2)) ] && [ $rc -eq 0 ] && [ $exit_lag -le 1 ]
result "9 stalled hub: reader kept up ($printed_during of $toggles toggles printed while hub stopped), exited ${exit_lag}s after EOF" $?
if grep -qE 'No buffer space|Resource temporarily unavailable|would block' "$WORK/t9.err"; then
    echo "      queue full OBSERVED: $(grep -E 'No buffer space|Resource temporarily' "$WORK/t9.err" | head -1)"
    echo "      hub received $received datagrams after SIGCONT; highest seq it saw: $sent"
else
    echo "      queue full NOT observed: no EAGAIN/ENOBUFS in stderr."
    echo "      hub received $received datagrams after SIGCONT (highest seq $sent); stderr:"
    sed 's/^/        /' "$WORK/t9.err"
fi

echo
echo "Summary: $pass passed, $fail failed (all inputs SIMULATED)"
echo "PENDING (needs Pi): real 'make door_sensor' with libgpiod 2.x; 2-arg and"
echo "  3-arg runs on hardware; magnet near/far x20; unplugged reed-switch wire"
echo "  (expected OPEN, not UNKNOWN); hub socket queue saturation (EAGAIN/ENOBUFS)."
[ $fail -eq 0 ]
