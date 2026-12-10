#!/usr/bin/env bash
# Simulated tests for the DS18B20 temperature reader. Runs on macOS or
# Linux with no 1-Wire hardware. All input comes from hand-written fixtures
# in tests/temp/fixtures (see the README there), so every result must be
# labeled temp-sim.
#
# Usage: tests/temp/run_sim_tests.sh     (from anywhere)
#
# Sim input contract (temp_sensor_sim, built with -DTEMP_SIM):
#   - Each read attempt takes the next w1_slave file path from stdin and
#     parses it with the same code the Pi uses. Stdin EOF ends the run.
# Output contract:
#   - stdout: exactly one timestamped result per completed cycle:
#       YYYY-MM-DD HH:MM:SS temp-sim: <C with 3 decimals> C
#       YYYY-MM-DD HH:MM:SS temp-sim: unavailable (<reason>)
#   - stderr: one notice containing "retrying" per retry, plus the
#     "Temp sensor stopped" shutdown message.
#   - A cycle is: one attempt, then exactly one retry if it fails, then
#     unavailable. A previous value is never repeated.
#
# Not tested here (needs the Pi): real ./temp_sensor finding 28-* in
# /sys/bus/w1/devices, a plausible reading against a thermometer, and
# unplugging the sensor mid-run. The provisional -30..+50 C range is also
# untested until Nailah confirms it.

set -u
cd "$(dirname "$0")/../.." || exit 1

FIX=tests/temp/fixtures
GOOD=$FIX/good_4250.w1_slave
NEG=$FIX/good_neg1250.w1_slave
CRCNO=$FIX/crc_no.w1_slave
MISST=$FIX/missing_t.w1_slave
BADT=$FIX/bad_t.w1_slave
EMPTY=$FIX/empty.w1_slave
NOFILE=$FIX/nonexistent.w1_slave      # never created
BIN=./temp_sensor_sim
WORK=$(mktemp -d "${TMPDIR:-/tmp}/tempsim.XXXXXX")
TS='[0-9]{4}-[0-9]{2}-[0-9]{2} [0-9]{2}:[0-9]{2}:[0-9]{2}'
pass=0
fail=0
notrun=0
SIM_PID=

cleanup() {
    [ -n "$SIM_PID" ] && kill -9 "$SIM_PID" 2>/dev/null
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
not_run() { echo "NOT RUN  $1"; notrun=$((notrun + 1)); }

# run NAME PATH...  -> feeds the paths on stdin, saves NAME.out/.err/.rc
run() {
    local name=$1; shift
    printf '%s\n' "$@" | "$BIN" > "$WORK/$name.out" 2> "$WORK/$name.err"
    echo $? > "$WORK/$name.rc"
}
lines()   { wc -l < "$1" | tr -d ' '; }
line()    { sed -n "${2}p" "$1"; }                  # line FILE N
count()   { grep -c -- "$2" "$1"; }                 # count FILE PATTERN
retries() { count "$1" 'retrying'; }
rc()      { cat "$WORK/$1.rc"; }
is_reading()     { printf '%s\n' "$1" | grep -Eq "^$TS temp-sim: $2 C\$"; }
is_unavailable() { printf '%s\n' "$1" | grep -Eq "^$TS temp-sim: unavailable \(.+\)\$"; }
show() {     # show NAME -> print the captured output, indented
    echo "         stdout:"; sed 's/^/           /' "$WORK/$1.out"
    echo "         stderr:"; sed 's/^/           /' "$WORK/$1.err"
}

echo "Work dir: $WORK"
echo

# --- B1. real target (milestone 1: `make temp_sensor` must build) ---------
make -B temp_sensor > "$WORK/b1.log" 2>&1
b1=$?
result "B1 make -B temp_sensor builds with -Wall -Wextra -Werror" $b1
[ $b1 -ne 0 ] && sed 's/^/         /' "$WORK/b1.log"

# --- B2. simulated target -------------------------------------------------
make -B temp_sensor_sim > "$WORK/b2.log" 2>&1
b2=$?
result "B2 make -B temp_sensor_sim builds with -Wall -Wextra -Werror" $b2
[ $b2 -ne 0 ] && sed 's/^/         /' "$WORK/b2.log"

TESTS=(
  "T1 good reading: one '4.250 C' line, exit 0, no retry notice"
  "T2 negative reading: '-1.250 C'"
  "T3 REGRESSION good, crc_no, nonexistent: 4.250 C then unavailable, 4.250 once, 1 retry"
  "T4 recovery crc_no, good: retry succeeds, one '4.250 C' line, 1 retry"
  "T5 parser missing_t, missing_t: unavailable, no reading"
  "T6 parser bad_t, bad_t: unavailable, not parsed as 0"
  "T7 empty, empty: unavailable, no crash"
  "T8 shutdown message on stderr only, not stdout"
  "T9 SIGTERM while waiting on stdin: exits 0 within 2 s, stderr says stopped"
  "T10 labeling: every stdout line is temp-sim, none is live 'temp:'"
)

if [ $b2 -ne 0 ] || [ ! -x "$BIN" ]; then
    echo
    echo "temp_sensor_sim did not build, so the behavior tests could not run:"
    for t in "${TESTS[@]}"; do not_run "$t"; done
    echo
    echo "Summary: $pass passed, $fail failed, $notrun not run (build failed)"
    exit 1
fi

# --- T1. one good reading -------------------------------------------------
run t1 "$GOOD"
[ "$(lines "$WORK/t1.out")" -eq 1 ] && is_reading "$(line "$WORK/t1.out" 1)" '4\.250' \
    && [ "$(rc t1)" -eq 0 ] && [ "$(retries "$WORK/t1.err")" -eq 0 ]
result "${TESTS[0]}" $?

# --- T2. negative reading -------------------------------------------------
run t2 "$NEG"
[ "$(lines "$WORK/t2.out")" -eq 1 ] && is_reading "$(line "$WORK/t2.out" 1)" '-1\.250'
result "${TESTS[1]}" $?

# --- T3. main regression: good, then two failed reads ---------------------
# Cycle 1 reads good_4250. Cycle 2 tries crc_no, then retries once on the
# missing path, then must say unavailable and never repeat 4.250.
run t3 "$GOOD" "$CRCNO" "$NOFILE"
n_out=$(lines "$WORK/t3.out")
n_4250=$(cat "$WORK/t3.out" "$WORK/t3.err" | grep -c '4\.250')
n_retry=$(retries "$WORK/t3.err")
[ "$n_out" -eq 2 ] \
    && is_reading     "$(line "$WORK/t3.out" 1)" '4\.250' \
    && is_unavailable "$(line "$WORK/t3.out" 2)" \
    && [ "$n_4250" -eq 1 ] && [ "$n_retry" -eq 1 ] && [ "$(rc t3)" -eq 0 ]
result "${TESTS[2]} (got $n_out lines, '4.250' x$n_4250, retries $n_retry)" $?
show t3

# --- T4. retry recovers ---------------------------------------------------
run t4 "$CRCNO" "$GOOD"
[ "$(lines "$WORK/t4.out")" -eq 1 ] && is_reading "$(line "$WORK/t4.out" 1)" '4\.250' \
    && [ "$(retries "$WORK/t4.err")" -eq 1 ] && [ "$(count "$WORK/t4.out" unavailable)" -eq 0 ]
result "${TESTS[3]}" $?

# --- T5 / T6. each parser failure on its own ------------------------------
# Each test feeds one fixture twice (attempt plus retry), so the cycle's
# result depends only on that parser case.
run t5 "$MISST" "$MISST"
[ "$(lines "$WORK/t5.out")" -eq 1 ] && is_unavailable "$(line "$WORK/t5.out" 1)" \
    && [ "$(retries "$WORK/t5.err")" -eq 1 ] && [ "$(rc t5)" -eq 0 ]
result "${TESTS[4]}" $?

run t6 "$BADT" "$BADT"
[ "$(lines "$WORK/t6.out")" -eq 1 ] && is_unavailable "$(line "$WORK/t6.out" 1)" \
    && [ "$(retries "$WORK/t6.err")" -eq 1 ] && [ "$(count "$WORK/t6.out" '0\.000')" -eq 0 ] \
    && [ "$(rc t6)" -eq 0 ]
result "${TESTS[5]}" $?

# --- T7. empty file -------------------------------------------------------
run t7 "$EMPTY" "$EMPTY"
[ "$(lines "$WORK/t7.out")" -eq 1 ] && is_unavailable "$(line "$WORK/t7.out" 1)" \
    && [ "$(rc t7)" -eq 0 ]
result "${TESTS[6]}" $?

# --- T8. shutdown message goes to stderr ----------------------------------
[ "$(count "$WORK/t1.err" 'Temp sensor stopped')" -eq 1 ] \
    && [ "$(count "$WORK/t1.out" 'stopped')" -eq 0 ]
result "${TESTS[7]}" $?

# --- T9. SIGTERM while blocked on stdin -----------------------------------
# SIGTERM is what a supervisor sends. (SIGINT is not used here: background
# jobs of a non-interactive script start with SIGINT ignored.) With BSD
# restart semantics (macOS signal()), a blocked read restarts and the
# process never exits, so the reader must install its handler with
# sigaction() and no SA_RESTART.
mkfifo "$WORK/in"
"$BIN" < "$WORK/in" > "$WORK/t9.out" 2> "$WORK/t9.err" &
SIM_PID=$!
exec 3> "$WORK/in"
echo "$GOOD" >&3
sleep 0.5
kill -TERM "$SIM_PID"
stopped=1
for _ in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do
    kill -0 "$SIM_PID" 2>/dev/null || { stopped=0; break; }
    sleep 0.1
done
if [ $stopped -eq 0 ]; then
    wait "$SIM_PID"; t9rc=$?
else
    kill -9 "$SIM_PID" 2>/dev/null; wait "$SIM_PID" 2>/dev/null; t9rc=hung
fi
SIM_PID=
exec 3>&-
[ $stopped -eq 0 ] && [ "$t9rc" -eq 0 ] && [ "$(count "$WORK/t9.err" 'Temp sensor stopped')" -eq 1 ]
result "${TESTS[8]} (exit: $t9rc)" $?

# --- T10. labeling across every run ---------------------------------------
all_out=$(cat "$WORK"/t*.out)
total=$(printf '%s\n' "$all_out" | grep -c .)
labeled=$(printf '%s\n' "$all_out" | grep -c ' temp-sim: ')
live=$(printf '%s\n' "$all_out" | grep -c ' temp: ')
[ "$total" -gt 0 ] && [ "$labeled" -eq "$total" ] && [ "$live" -eq 0 ]
result "${TESTS[9]} ($labeled/$total labeled)" $?

echo
echo "Summary: $pass passed, $fail failed, $notrun not run"
[ $fail -eq 0 ] && [ $notrun -eq 0 ]
