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

## Measurements still needed

- Physical door-to-storage latency under idle and loaded CPU conditions.
- Detected door changes out of 20 physical magnet movements.
- Temperature error compared with a reference thermometer.
- Per-process CPU and memory usage over the 48-hour run.
- Storage batching, synchronization, and recovery after an interrupted write.
- Hardware fault detection and recovery, with excerpts from the raw logs.