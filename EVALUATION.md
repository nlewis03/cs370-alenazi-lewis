# Evaluation – Fridge Door and Temperature Monitor

## Door reader and hub recovery

I tested the door reader on my Mac using simulated door readings and a test hub. I wanted to see whether the hub could recover the current door state after a restart, even if nobody opened or closed the door again.

I held the simulated door closed, stopped the first hub, and started a second hub at the same socket path. The door reader kept running. In the final test run, the second hub received a CLOSED heartbeat 0.908 seconds after it started. It received that heartbeat before the next OPEN event. The sequence number jumped from 2 to 4, showing that the hub missed one message while it was down.

## Other simulated results

| Test | Result |
|---|---|
| Door-switch bounce | Two consecutive OPEN samples between stable CLOSED readings produced no false opening. |
| Sensor read error | The reader reported UNKNOWN during the error and returned to CLOSED after three matching good samples. |
| Stalled hub | The reader printed all 25 door changes while the hub was paused. The hub received all 30 queued datagrams after it resumed. The queue did not fill, so its full-queue behavior is still unverified. |

All 13 simulated checks passed in the final run. The 0.908-second measurement is the time from hub restart to receipt of the current state. Physical door-to-storage latency still needs to be measured on the Raspberry Pi.

## Simulated temperature reader

I tested the temperature reader on my Mac with hand-written `w1_slave` files instead of the sensor. These results are simulated, not live readings. To reproduce:

```
tests/temp/run_sim_tests.sh
```

In the main test, the reader received a good reading, a failed CRC check, and then a missing file:

| Input | Result |
|---|---|
| `good_4250` | Printed `temp-sim: 4.250 C` |
| `crc_no` | Treated as a failed read; one retry notice on stderr |
| missing file (the retry) | Printed `temp-sim: unavailable (CRC check failed (NO); retry failed: cannot open …: No such file or directory)` |

The reader printed exactly two result lines on stdout. The retry and shutdown messages appeared separately on stderr. The value 4.250 appeared only once, so the old reading was not repeated after the failure. All 12 temperature checks passed on the Mac (on 2026-12-09). They covered both builds, a negative reading, recovery when the retry succeeds, a missing `t=`, a non-numeric `t=`, an empty file, SIGTERM shutdown, and `temp-sim` labeling.

Still pending on the Raspberry Pi: building `temp_sensor` with gcc, comparing readings with a reference thermometer, and unplugging the sensor while it runs.

## Measurements still needed

- Physical door-to-storage latency under idle and loaded CPU conditions.
- Detected door changes out of 20 physical magnet movements.
- `temp_sensor` build with gcc on the Raspberry Pi.
- Temperature error compared with a reference thermometer.
- Temperature reader behavior when the sensor is physically disconnected mid-run.
- Per-process CPU and memory usage over the 48-hour run.
- Storage batching, synchronization, and recovery after an interrupted write.
- Hardware fault detection and recovery, with excerpts from the raw logs.
## Shared hub integration test

I ran `tests/hub/run_e2e_sim_test.sh` on my Mac using the C hub and both simulated readers. The hub received a door OPEN event, a temperature of 4.250 C, an UNAVAILABLE temperature after the retry failed, and then a door CLOSED event. The test waited for each event in order and checked that the door reader stayed running. The final CLOSED event showed that the hub could still receive door updates after the temperature read failed.

All 15 hub checks passed. The temperature suite also passed 12/12, and the door suite passed 13/13. This run used simulated inputs. Testing both physical sensors together on the Pi is still pending.
