# Fridge Door & Temperature Monitor - Team Rules

## Commands

- Build: `make` (builds `door_sensor`, `temp_sensor` and `hub` from the top-level Makefile; `make door_sensor`, `make temp_sensor` or `make hub` builds one). On a Mac without libgpiod, `make hub temp_sensor temp_sensor_sim door_sensor_sim` builds everything that can build there
- Clean: `make clean`
- Run: `./door_sensor /dev/gpiochip0 17` (chip/line are placeholders — match actual Pi wiring)
- Run (temp): `./temp_sensor` auto-discovers the first `28-*` device under `/sys/bus/w1/devices`; `./temp_sensor /path/to/w1_slave` reads one specific device. One timestamped result per ~2 s cycle on stdout (`temp: 4.250 C` or `temp: unavailable (<reason>)`); retry notices and shutdown message on stderr. Put `--hub /path/hub.sock` first to also send each result to the hub: `./temp_sensor --hub /path/hub.sock [/path/to/w1_slave]`
- Run (hub): `./hub /path/hub.sock` — one Unix datagram socket for door and temp messages (protocol v1, DESIGN.md Section 2); one stdout line per accepted message, malformed ones rejected on stderr. Refuses to start if the path is an ordinary file or a live hub's socket (leaves it intact), replaces a stale socket, removes only its own socket on SIGINT/SIGTERM. Start the hub before the readers
- Door → hub: optional 3rd arg is the hub's Unix datagram socket path (`./door_sensor /dev/gpiochip0 17 /path/hub.sock`; simulated: `./door_sensor_sim /path/hub.sock`); wire format in DESIGN.md Section 2
- Simulated door (no GPIO, e.g. on a Mac): `make door_sensor_sim`, feeds `CLOSED`/`OPEN`/`ERROR` lines on stdin; events tagged `door-sim`
- Simulated temp (no 1-Wire, e.g. on a Mac): `make temp_sensor_sim`, feeds one `w1_slave` fixture path per stdin line (one line = one read attempt); results tagged `temp-sim`; `./temp_sensor_sim --hub /path/hub.sock` also sends them to the hub. Fixtures in `tests/temp/fixtures/` are hand-written, not sensor output
- Dependencies (door sensor): `sudo apt install -y gcc make pkg-config libgpiod-dev gpiod`, then confirm `pkg-config --modversion libgpiod` reports 2.x
- Dependencies (temp sensor, DS18B20/1-Wire): enable the `w1-gpio` overlay (`/boot/config.txt` or `/boot/firmware/config.txt`) and load `w1-gpio`/`w1-therm` kernel modules; no extra library needed — reads come from `/sys/bus/w1/devices/<id>/w1_slave`
- Test (door, simulated): `tests/door/run_sim_tests.sh` — Mac/Linux, no hardware; Pi/hardware tests still manual.
- Test (temp, simulated): `tests/temp/run_sim_tests.sh` — Mac/Linux, no hardware; builds `temp_sensor` and `temp_sensor_sim`, then checks parsing, retry-once and unavailable output.
- Test (hub end-to-end, simulated): `tests/hub/run_e2e_sim_test.sh` — Mac/Linux, no hardware; real `hub` plus both simulated readers in a private temp dir; checks door OPEN → 4.250 C → UNAVAILABLE → door CLOSED order and the socket-path guards.
- Test: TODO — no automated test harness for the rest yet; see Evaluation Plan in DESIGN.md Section 6 for the manual fault-injection/timing tests to run before considering something done. For temp.c specifically, confirm on the Pi that it returns a plausible reading and handles a disconnected sensor without crashing — the simulated suite does not cover these.
- `Makefile.door` is retired (commented out, kept for reference) — don't build from it anymore

## Hard Constraints

- No dependency on Claude Code or any online AI service at runtime — the device must run fully locally on the Pi.
- Storage is an append-only binary log; every record carries a timestamp, sensor type, length, and checksum. Never overwrite or silently drop prior valid records.
- On startup, validate the log and truncate only a trailing incomplete record — never discard earlier valid data.
- A failure in one sensor process must not take down the others (door and temperature run as separate processes; see failure-mode table in DESIGN.md Section 3).
- Never show a stale reading as current — if a reading is unavailable, say so explicitly in the interface and the log.
- Don't pass off recorded/simulated data as live sensor output in testing or demos — label it clearly.
- Door sensor requires libgpiod **2.x** specifically (API differs from 1.x).
- Temp sensor is a DS18B20 over 1-Wire, not libgpiod/I2C — read it via the kernel 1-Wire driver (`/sys/bus/w1/devices/.../w1_slave`), don't add a GPIO-bit-banging or I2C implementation for it.
- Build with `-std=c17 -Wall -Wextra -Werror -D_DEFAULT_SOURCE` (per the top-level Makefile) — keep warnings-as-errors clean for any new C file.

## Ownership

- **Abdulrahman**: door sensor program (`src/capture/door_sensor.c`), its build/instructions, larger share of the design doc; sensor integration (shared hub `src/hub/hub.c`, temp reader's `--hub` sending).
- **Nailah**: hardware purchase/assembly, temperature sensor program (`src/capture/temp.c`), storage layer, supervisor, initial CLI/interface, M3 demo video.
- **Shared**: interface refinement, final integration/testing.

Keep this in sync with DESIGN.md Section 7 (Ownership Map) when responsibilities shift.

## Style

- C17, gcc, flags per the top-level Makefile (`-Wall -Wextra -Werror`) — treat warnings as build failures.
- Match existing code's comment density and naming rather than introducing a new convention per file.
- Debounce-style logic (e.g., door sensor's "three matching readings before reporting a change") should stay explicit and commented — these thresholds are load-bearing, not arbitrary.
- One component per directory under `src/` (capture / hub / store / supervisor / interface) — keep new files in the matching one.
- DS18B20 requires roughly 750ms per conversion cycle at default 12-bit resolution, don't poll faster than this or reads will return stale/incomplete data

## Workflow

- Record AI-assisted decisions in each person's own `PROMPTLOG.md` under their individual folder (`abdulrahman/`, `nailah/`) — required per DESIGN.md Section 8 (AI-Use Plan).
- Keep DESIGN.md updated as architecture/failure-mode/ownership decisions change; don't let it drift from the actual code.
- Verify recovery paths against the failure-mode table in DESIGN.md Section 3 by actually triggering the failure (e.g., `kill -9` a sensor process and confirm the supervisor restarts it), not just by reasoning about it.
- Branch before committing to `main` unless told otherwise; ask before folding unrelated working-tree changes (deletions, generated files) into a commit.
- Don't commit `.DS_Store` or other OS/editor cruft.

## Open Items

- Temp reader: fridge-specific plausibility range (proposed −30 to +50 °C) not applied yet — waiting on Nailah; no range check exists.
- Temp reader not yet built with real gcc on the Pi (Mac `gcc` is clang) or tested against the physical sensor.
- `TEMP_LDLIBS` in the Makefile is correctly empty — DS18B20 is read via sysfs (`/sys/bus/w1/devices`), not a library. Leave it empty unless that approach changes.
- Hub: no storage, no staleness timeout (door/temp marked unavailable after missed messages), no seq-gap report yet. `hub_open`/`hub_send` are duplicated in `door_sensor.c` and `temp.c` — factor into one client file later.
- Door and temperature readers each have a simulated test suite (`tests/door/run_sim_tests.sh`, `tests/temp/run_sim_tests.sh`), and `tests/hub/run_e2e_sim_test.sh` covers both through the hub. Storage, supervisor and hardware tests on the Pi are still pending — formalize DESIGN.md Section 6's manual tests into scripts as components are built.
