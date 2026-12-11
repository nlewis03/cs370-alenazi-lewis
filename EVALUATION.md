# Evaluation – Fridge Door and Temperature Monitor

Abdulrahman Alenazi and Nailah Lewis

## 1. What we tested and how

The system has five processes. `door_sensor` (reed switch, libgpiod 2.x, polled every 50 ms) and `temp_sensor` (DS18B20 over 1-Wire, read about every 2 s) send datagrams to `hub` over one Unix domain socket. The hub validates each message and appends it to the custom log (`src/store/`, Mechanism D). `supervisor` starts all three, restarts any that exit, and writes crash and restart records into the same log (Mechanism E). `interface` reads the log.

Most of our testing so far was **simulated**. Each reader has a `-sim` build that takes fake input from stdin and labels its output `[SIMULATED]`, so it can't be mistaken for real data. Results from the physical sensors on the Pi are marked as such where they exist. Measurements that still need the Pi are listed with their method and a blank to fill in.

Reproduce the simulated results with:

```
tests/door/run_sim_tests.sh       # 13 checks
tests/temp/run_sim_tests.sh       # 12 checks
tests/hub/run_e2e_sim_test.sh     # 15 checks
```

All 40 checks passed on the final build (Dec 10). All targets build with `-Wall -Wextra -Werror` and produce zero warnings.

## 2. Latency and timing

**Question:** how long from a physical door change to the event being in the log? Our target is under 1 second, measured with the CPU idle and with the CPU loaded.

**Expected from the design:** the door reader samples every 50 ms and requires 3 matching samples before reporting a change, so detection should take about 100–150 ms. That is followed by one datagram to the hub and one `storage_append`.

**Method (Pi):** run the full system under the supervisor. Move the magnet 20 times and record the time of each movement against the hub's stdout timestamp for that event. Repeat with the CPU loaded (`stress-ng --cpu 4 --timeout 300s`, or four `yes > /dev/null &` processes). Report the median, the 95th percentile, and the maximum for each condition.

| Condition | n | Median | p95 | Max |
|---|---|---|---|---|
| Idle CPU | | | | |
| Loaded CPU | | | | |

**Simulated result:** in the door/hub restart test, a newly restarted hub received the current door state (a CLOSED heartbeat) **0.908 s** after it started, before any new door movement. This is hub-recovery time, not door-to-log latency.

**Limitation:** hub output and log records use whole-second timestamps, so latencies below one second can only be bounded, not measured precisely, from the log alone.

## 3. CPU and memory (RSS) per process

**Method:** during the soak, log every process's CPU% and RSS every 10 minutes with timestamps:

```
while true; do date '+%F %T'; ps -o pid,pcpu,rss,etime,args -C supervisor,hub,door_sensor,temp_sensor; sleep 600; done >> soak_resources.log &
```

Record idle values in the first 10 minutes, then compare them with the end of the soak to look for growth. Steadily rising RSS would indicate a leak.

| Process | CPU % (start) | RSS KB (start) | CPU % (end of soak) | RSS KB (end of soak) |
|---|---|---|---|---|
| supervisor | | | | |
| hub | | | | |
| door_sensor | | | | |
| temp_sensor | | | | |

**What we expect:** `door_sensor` should use the most CPU, because it polls every 50 ms instead of sleeping until an edge. The others block on `waitpid`, `recvfrom`, or `sleep` almost all the time. None of the programs allocate memory while running, so RSS should stay flat.

## 4. Domain metric

**Door detection accuracy:** how many door changes are logged out of 20 physical magnet movements, with no missed and no extra events. Target: 20/20.

| Trial | Movements | Logged correctly | Missed | False |
|---|---|---|---|---|
| Idle | 20 | | | |
| Loaded CPU | 20 | | | |

**Secondary, temperature accuracy:** DS18B20 readings compared with a reference fridge thermometer at three points (room temperature, inside the fridge, after the door has been open for one minute). Target: within ±1 °C.

| Condition | DS18B20 (°C) | Reference (°C) | Error |
|---|---|---|---|
| Room | | | |
| Fridge, settled | | | |
| Door open 1 min | | | |

## 5. Fault injection

### Results so far

| Fault | How injected | Result | Where tested |
|---|---|---|---|
| Door switch bounce | Two OPEN samples between stable CLOSED samples | No false OPEN reported; the 3-sample debounce absorbed it | Simulated |
| GPIO read error | `ERROR` input to the door reader | Reported UNKNOWN (not the last state), then CLOSED after 3 good samples | Simulated |
| Hub killed and restarted | `kill -9` on the hub, new hub on the same socket | Door reader kept running; new hub got the current state after 0.908 s; sequence number jumped 2 → 4, showing one message was missed | Simulated |
| Hub stalled | Hub paused for 8 s | Reader printed all 25 changes; all 30 datagrams arrived after the hub resumed; queue never filled | Simulated |
| Temp CRC failure, then missing file | `crc_no` fixture, then a nonexistent path | One retry, then `unavailable (CRC check did not pass; retry failed: cannot open …)`. The previous 4.250 °C was **not** repeated. | Simulated |
| Temp bad/empty data | `bad_t`, `missing_t`, `empty` fixtures | Each treated as a failed read → retry → unavailable | Simulated |
| Temp process killed | `pkill -9 -f ./temp_sensor` under the supervisor | | **Pi – to do** |
| Door process killed | `pkill -9 -f ./door_sensor` under the supervisor | | **Pi – to do** |
| DS18B20 unplugged mid-run | Pull the data wire for 10 s, reconnect | | **Pi – to do** |
| Power cut mid-write | Pull the Pi's power during logging, reboot | | **Pi – to do** |

Example simulated output (temp reader, CRC failure followed by a missing file):

```
2026-12-10 21:08:35 temp-sim: 4.250 C
temp-sim: read failed (CRC check did not pass), retrying once
2026-12-10 21:08:35 temp-sim: unavailable (CRC check did not pass; retry failed: cannot open /nonexistent.w1_slave: No such file or directory)
```

### Log excerpts from the Pi

_Paste the supervisor's stderr and the `./interface storage.log` → "3) Recent events" output for each Pi fault above. For a process crash, expect a `<name> killed by signal 9` record followed by `<name> restarted`, with door or temp records continuing in between to show the other sensor wasn't affected._

```
(paste here)
```

### A bug found while integrating storage

When we first ran the hub and the supervisor together on one log, the supervisor reported `temp killed by signal 9` and `restarted temp` on stderr, but the interface showed **no** supervisor events in the log. Two processes each had the file open without `O_APPEND`, so each wrote at its own file offset. When the hub flushed its 4 KB buffer, it overwrote the records the supervisor had just written. We fixed this by opening the log with `O_APPEND`, so the kernel places every write at the current end of the file. We also made the hub flush after each reading, so readings reach the log immediately instead of waiting several minutes for the buffer to fill.

## 6. Comparisons our mechanisms require

**Mechanism D: batched writes vs. flushing every record.** The storage layer collects records in a 4 KB buffer and writes them in one `write()` + `fsync()`. Each record is about 30 bytes, so batching cuts disk syncs by roughly 100×. The cost is that a crash loses whatever is still in the buffer, and the interface can't see those records yet. Our final choice is mixed: the supervisor flushes after every crash or restart event (rare and important), and the hub flushes after each reading so the interface stays current. At our rate of about one record per second, one `fsync` per second is a small load for the SD card.

_To measure on the Pi: write 10,000 records with batching and 10,000 with a flush after each; compare total time and the hub's CPU%._

| Mode | 10,000 records: time | Records lost on `kill -9` |
|---|---|---|
| Batched (4 KB) | | up to ~150 |
| Flush per record | | 0 |

**Mechanism E: multi-process with supervisor vs. one process.** In a single-process design, a crash in the temperature code would also stop door monitoring. With separate processes, killing `temp_sensor` leaves `door_sensor` and the hub running, and the supervisor restarts it. The Pi `kill -9` runs in Section 5 measure this: the gap between the `killed` and `restarted` records is the recovery time, and door records logged inside that gap show the failure was isolated. The supervisor's restart-storm guard stops restarting a process after 5 crashes in a row, each within 10 seconds of starting, so a broken sensor can't spin the CPU.

**Polling vs. interrupts (door).** We poll every 50 ms instead of waiting for GPIO edge events. Polling makes debouncing simple and predictable: we require 3 matching samples. The cost is a guaranteed delay of up to about 150 ms and constant wakeups. For a fridge door, where the user cares about openings lasting seconds or minutes, that delay doesn't matter.

## 7. Proof of the 48-hour soak

The soak runs the final build in the background:

```
nohup ./supervisor storage.log hub.sock > soak_supervisor.out 2>&1 &
```

Evidence submitted with the project:
- `soak_resources.log`: a timestamped `ps` snapshot every 10 minutes covering the whole run (also the CPU/RSS data in Section 3)
- `soak_supervisor.out`: timestamped hub readings and supervisor start, crash and restart lines
- `storage.log`: every reading with its timestamp, readable with `./interface storage.log`

| | |
|---|---|
| Soak start | _[date and time]_ |
| Soak end | _[date and time]_ |
| Total duration | _[hours]_ |
| Records in log at end | _[from "Loaded N record(s)"]_ |
| Unplanned crashes/restarts | _[count from Recent events]_ |

## 8. Limitations of this evaluation

- **Most results are simulated.** The tests ran on a Mac or Linux machine with fake inputs. The physical tests (latency, 20-movement door accuracy, thermometer comparison, unplugging, power loss) depend on the Pi, which was set up late in the project.
- **One sample, one fridge.** Door accuracy and latency come from 20 movements on one installation. Mounting position matters: a slightly open door can still read CLOSED if the magnet is close enough.
- **A cut reed-switch wire looks like an open door.** Because of the pull-up, an open circuit reads OPEN, not as an error. Our fault-injection results can't distinguish the two.
- **Whole-second timestamps** limit how precisely we can measure latency from the log.
- **The interface rereads the whole log at startup.** Over 48 hours (about 170,000 records), it opens noticeably slower than at the start. We report this but did not optimize it.
- **The temperature sensor isn't marked stale.** The interface shows the last logged reading with its timestamp but doesn't flag that no new reading has arrived recently. The temp reader logs `UNAVAILABLE` when a read fails, but if the temp process itself is down, the last reading simply stays on screen.
- **The socket queue never filled.** The hub's full-queue behavior (dropped messages with one warning) was not exercised.