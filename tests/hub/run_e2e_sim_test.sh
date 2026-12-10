#!/usr/bin/env bash
# End-to-end simulated test: the real C hub (src/hub/hub.c) receives
# datagrams from both simulated readers over one Unix datagram socket.
# Runs on macOS or Linux with no hardware. Every sensor event here is
# SIMULATED: door samples come from stdin (door-sim) and temperatures come
# from hand-written w1_slave fixtures (temp-sim).
#
# Usage: tests/hub/run_e2e_sim_test.sh     (from anywhere)
#
# Proves, in order, waiting for each hub line with a bounded timeout:
#   door-sim OPEN change -> temp-sim 4.250 C -> temp-sim UNAVAILABLE
#   (after one failed retry) -> door-sim CLOSED change,
# with the door reader alive the whole time. It also checks the hub's
# socket-path guards: it refuses an ordinary file or a live hub's socket
# and leaves them intact, replaces a stale socket, and removes only its
# own socket on shutdown.
#
# Not covered here: storage, supervisor restarts, the real sensors on
# the Pi, and the 48-hour soak.

set -u
cd "$(dirname "$0")/../.." || exit 1

TIMEOUT=5            # seconds to wait for any one expected line
FIX=tests/temp/fixtures
WORK=$(mktemp -d "${TMPDIR:-/tmp}/hube2e.XXXXXX")   # private (mode 0700)
SOCK=$WORK/hub.sock
HUB_PID=
DOOR_PID=
TEMP_PID=
pass=0
fail=0
notrun=0

cleanup() {
    exec 4>&- 2>/dev/null
    for p in $TEMP_PID $DOOR_PID $HUB_PID; do kill -9 "$p" 2>/dev/null; done
    rm -rf "$WORK"
}
trap cleanup EXIT

result() {   # result NAME STATUS(0=pass)
    if [ "$2" -eq 0 ]; then
        echo "PASS     $1"; pass=$((pass + 1))
    else
        echo "FAIL     $1"; fail=$((fail + 1))
    fi
}

# wait_line FILE AFTER PATTERN -> prints the number of the first line
# after line AFTER that matches PATTERN (grep -E); fails after TIMEOUT s.
wait_line() {
    local file=$1 after=$2 pattern=$3 n i
    for ((i = 0; i < TIMEOUT * 20; i++)); do
        n=$(awk -v a="$after" -v p="$pattern" 'NR > a && $0 ~ p { print NR; exit }' "$file" 2>/dev/null)
        [ -n "$n" ] && { echo "$n"; return 0; }
        sleep 0.05
    done
    return 1
}

# wait_exit PID -> waits up to TIMEOUT s; sets RC to the exit status or
# "hung". Must not run in $(...): a subshell cannot wait for our children.
wait_exit() {
    local i
    for ((i = 0; i < TIMEOUT * 20; i++)); do
        if ! kill -0 "$1" 2>/dev/null; then wait "$1"; RC=$?; return; fi
        sleep 0.05
    done
    RC=hung
}

alive() { kill -0 "$1" 2>/dev/null; }

# Door driver: emits whatever state is in $WORK/door_state every ~50 ms
# until it says EOF (same idea as tests/door/run_sim_tests.sh).
drive_door() {
    local s
    while :; do
        read -r s < "$WORK/door_state" || s=CLOSED
        [ "$s" = EOF ] && break
        echo "$s"
        sleep 0.05
    done
}

echo "Work dir: $WORK (private, mode $(stat -f %Lp "$WORK" 2>/dev/null || stat -c %a "$WORK"))"
echo

# --- B. build -------------------------------------------------------------
if make -s -B hub door_sensor_sim temp_sensor_sim > "$WORK/build.log" 2>&1; then
    result "B  build hub, door_sensor_sim, temp_sensor_sim (-Wall -Wextra -Werror)" 0
else
    result "B  build hub, door_sensor_sim, temp_sensor_sim (-Wall -Wextra -Werror)" 1
    sed 's/^/         /' "$WORK/build.log"
    for t in "G1 ordinary file at socket path" "S  hub starts" \
             "G2 live hub's socket" "E1 door OPEN" "E2 temp 4.250 C" \
             "E3 temp UNAVAILABLE" "E4 door CLOSED" "E5 door alive" \
             "E6 labels" "E7 4.250 once" "E8 no rejected" \
             "E9 temp stdout/stderr" "X  clean shutdown" "G3 stale socket"; do
        echo "NOT RUN  $t"; notrun=$((notrun + 1))
    done
    echo; echo "Summary: $pass passed, $fail failed, $notrun not run (build failed)"
    exit 1
fi

# --- G1. ordinary file at the requested path is refused and kept ----------
echo "not a socket - keep me" > "$WORK/plainfile"
./hub "$WORK/plainfile" > "$WORK/g1.out" 2> "$WORK/g1.err" &
wait_exit $!; g1rc=$RC
[ "$g1rc" = 1 ] \
    && [ "$(cat "$WORK/plainfile")" = "not a socket - keep me" ] \
    && grep -q 'not a socket' "$WORK/g1.err"
result "G1 ordinary file at socket path: hub exits $g1rc, file left intact" $?
sed 's/^/           hub stderr: /' "$WORK/g1.err"

# --- S. start the hub -----------------------------------------------------
./hub "$SOCK" > "$WORK/hub.out" 2> "$WORK/hub.err" &
HUB_PID=$!
wait_line "$WORK/hub.err" 0 'listening on' > /dev/null && [ -S "$SOCK" ]
result "S  hub listening on $SOCK" $?

# --- G2. a second hub on the live socket is refused; first keeps it -------
ls -li "$SOCK" | awk '{ print $1 }' > "$WORK/inode.before"
./hub "$SOCK" > "$WORK/g2.out" 2> "$WORK/g2.err" &
wait_exit $!; g2rc=$RC
ls -li "$SOCK" 2>/dev/null | awk '{ print $1 }' > "$WORK/inode.after"
[ "$g2rc" = 1 ] && alive "$HUB_PID" \
    && cmp -s "$WORK/inode.before" "$WORK/inode.after" \
    && grep -q 'already' "$WORK/g2.err"
result "G2 live hub's socket: second hub exits $g2rc, first hub and its socket untouched" $?
sed 's/^/           hub stderr: /' "$WORK/g2.err"

# --- start both simulated readers -----------------------------------------
echo CLOSED > "$WORK/door_state"
drive_door | ./door_sensor_sim "$SOCK" > "$WORK/door.out" 2> "$WORK/door.err" &
DOOR_PID=$!
mkfifo "$WORK/temp_in"
./temp_sensor_sim --hub "$SOCK" < "$WORK/temp_in" > "$WORK/temp.out" 2> "$WORK/temp.err" &
TEMP_PID=$!
exec 4> "$WORK/temp_in"          # keep temp's stdin open between attempts

H=$WORK/hub.out
L0=$(wait_line "$H" 0 'door-sim #[0-9]+ CLOSED change') || L0=
door_alive_all=0
[ -n "$L0" ] || door_alive_all=1

# --- E1. door OPEN ----------------------------------------------------------
L1=
if [ -n "$L0" ]; then
    echo OPEN > "$WORK/door_state"
    L1=$(wait_line "$H" "$L0" 'door-sim #[0-9]+ OPEN change') || L1=
fi
alive "$DOOR_PID" || door_alive_all=1
[ -n "$L1" ]
result "E1 door-sim OPEN change reached the hub (line ${L1:-none})" $?

# --- E2. valid temperature after the OPEN -------------------------------------
L2=
if [ -n "$L1" ]; then
    echo "$FIX/good_4250.w1_slave" >&4
    L2=$(wait_line "$H" "$L1" 'temp-sim #1 4\.250 C$') || L2=
fi
alive "$DOOR_PID" || door_alive_all=1
[ -n "$L2" ]
result "E2 temp-sim #1 4.250 C after the OPEN (line ${L2:-none})" $?

# --- E3. failed read, one retry, then UNAVAILABLE ---------------------------
L3=
if [ -n "$L2" ]; then
    echo "$FIX/crc_no.w1_slave" >&4
    echo "$FIX/nonexistent.w1_slave" >&4
    L3=$(wait_line "$H" "$L2" 'temp-sim #2 UNAVAILABLE$') || L3=
fi
alive "$DOOR_PID" || door_alive_all=1
[ -n "$L3" ]
result "E3 temp-sim #2 UNAVAILABLE after the 4.250 C (line ${L3:-none})" $?

# --- E4. door events continue: CLOSED after UNAVAILABLE ---------------------
L4=
if [ -n "$L3" ]; then
    echo CLOSED > "$WORK/door_state"
    L4=$(wait_line "$H" "$L3" 'door-sim #[0-9]+ CLOSED change') || L4=
fi
[ -n "$L4" ]
result "E4 door-sim CLOSED change after the UNAVAILABLE (line ${L4:-none})" $?

# --- E5. door reader alive throughout ------------------------------------
alive "$DOOR_PID" || door_alive_all=1
[ "$door_alive_all" -eq 0 ]
result "E5 door reader stayed alive through every step" $?

# --- stop the readers, then the hub ---------------------------------------
exec 4>&-                         # temp: stdin EOF
wait_exit "$TEMP_PID"; temp_rc=$RC; TEMP_PID=
echo EOF > "$WORK/door_state"
wait_exit "$DOOR_PID"; door_rc=$RC; DOOR_PID=
sleep 0.2                         # let the last datagrams arrive
kill -TERM "$HUB_PID"
wait_exit "$HUB_PID"; hub_rc=$RC; HUB_PID=

# --- E6. labels: every hub line is a simulated source ---------------------
total=$(grep -c . "$H")
labeled=$(grep -Ec '^[0-9-]+ [0-9:]+ hub: \[SIMULATED\] (door-sim|temp-sim) #' "$H")
live=$(grep -Ec ' (door|temp) #' "$H")
[ "$total" -gt 0 ] && [ "$labeled" -eq "$total" ] && [ "$live" -eq 0 ]
result "E6 every hub line is [SIMULATED] door-sim/temp-sim ($labeled/$total), none live" $?

# --- E7. the old temperature is never repeated ----------------------------
n4250=$(grep -c '4\.250' "$H")
ntemp=$(grep -c 'temp-sim #' "$H")
[ "$n4250" -eq 1 ] && [ "$ntemp" -eq 2 ]
result "E7 hub saw 2 temp messages and '4.250' only once (got $ntemp, x$n4250)" $?

# --- E8. hub accepted every message ---------------------------------------
[ "$(grep -c 'rejected' "$WORK/hub.err")" -eq 0 ]
result "E8 hub rejected no messages" $?

# --- E9. the temp reader's standalone output is unchanged -----------------
[ "$(grep -c ' temp-sim: ' "$WORK/temp.out")" -eq 2 ] \
    && [ "$(grep -c . "$WORK/temp.out")" -eq 2 ] \
    && [ "$(grep -c 'retrying' "$WORK/temp.err")" -eq 1 ] \
    && [ "$(grep -ci 'hub unavailable' "$WORK/temp.err")" -eq 0 ]
result "E9 temp reader stdout: 2 result lines; stderr: 1 retry notice, no hub errors" $?

# --- X. clean shutdown ----------------------------------------------------
[ "$temp_rc" = 0 ] && [ "$door_rc" = 0 ] && [ "$hub_rc" = 0 ] && [ ! -e "$SOCK" ] \
    && grep -q 'Hub stopped' "$WORK/hub.err"
result "X  exits: temp $temp_rc, door $door_rc, hub $hub_rc; hub removed its socket" $?

# --- G3. a stale socket left by a killed hub is replaced ------------------
./hub "$WORK/stale.sock" > /dev/null 2> "$WORK/g3a.err" &
p=$!
wait_line "$WORK/g3a.err" 0 'listening on' > /dev/null
kill -9 "$p"; wait "$p" 2>/dev/null
stale_left=1; [ -S "$WORK/stale.sock" ] && stale_left=0
./hub "$WORK/stale.sock" > /dev/null 2> "$WORK/g3b.err" &
p=$!
wait_line "$WORK/g3b.err" 0 'listening on' > /dev/null; started=$?
kill -TERM "$p"; wait_exit "$p"; g3rc=$RC
[ $stale_left -eq 0 ] && [ $started -eq 0 ] && [ "$g3rc" = 0 ] && [ ! -e "$WORK/stale.sock" ]
result "G3 stale socket from a kill -9'd hub is replaced; new hub exits $g3rc and cleans up" $?
sed 's/^/           hub stderr: /' "$WORK/g3b.err"

echo
echo "      --- actual hub output (SIMULATED sources) ---"
echo "      hub stdout:"; sed 's/^/        /' "$H"
echo "      hub stderr:"; sed 's/^/        /' "$WORK/hub.err"
echo "      temp reader stdout:"; sed 's/^/        /' "$WORK/temp.out"
echo "      temp reader stderr:"; sed 's/^/        /' "$WORK/temp.err"
echo "      ---"
echo
echo "Summary: $pass passed, $fail failed, $notrun not run"
[ $fail -eq 0 ] && [ $notrun -eq 0 ]
