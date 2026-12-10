# SIMULATED DS18B20 fixtures

Every `*.w1_slave` file here was written by hand. None of them came from a
sensor. They copy the two-line layout of the kernel's
`/sys/bus/w1/devices/28-*/w1_slave` file so `temp_sensor_sim` can test its
parser on a machine with no 1-Wire bus. The reader marks results from these
files as `temp-sim`. Never present them as live readings.

The hex bytes are for illustration only. The kernel driver has
already checked the CRC, and the reader only looks at the trailing `YES`/`NO`
and at `t=`. Because the CRC values here were not calculated, don't use them
to test CRC math.

| File | What it simulates | Reader should... |
|---|---|---|
| `good_4250.w1_slave` | CRC `YES`, `t=4250` | report `4.250 C` |
| `good_neg1250.w1_slave` | CRC `YES`, `t=-1250` | report `-1.250 C` |
| `crc_no.w1_slave` | CRC `NO`; `t=4250` is still present | treat as a failed read and ignore `t=` |
| `missing_t.w1_slave` | CRC `YES`, but line 2 has no `t=` | treat as a failed read |
| `bad_t.w1_slave` | CRC `YES`, `t=abc` | treat as a failed read, not as 0 |
| `empty.w1_slave` | empty file, as from a half-finished read | treat as a failed read |

The tests also use a path that does not exist (`nonexistent.w1_slave`, which
is never created). It stands in for an unplugged sensor whose sysfs entry has
disappeared.

The −30 to +50 °C plausibility range is provisional and nothing tests it
yet. Add an out-of-range fixture once Nailah confirms the range.
