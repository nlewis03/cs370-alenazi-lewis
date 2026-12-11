# Fridge Door and Temperature Monitor
 
CS370 term project by Abdulrahman Alenazi and Nailah Lewis.
 
A Raspberry Pi watches a fridge with two sensors: a magnetic reed switch on the door and a DS18B20 temperature probe inside. Each sensor runs as its own process and sends readings to a hub over a Unix domain socket. The hub writes every accepted reading to a custom append-only log. A supervisor starts all three processes, restarts any that crash, and records each crash and restart in the same log. A text menu reads the log so you can check the latest door state, the latest temperature, and recent events.
 
- **Mechanism D:** custom append-only storage layer (`src/store/`)
- **Mechanism E:** multi-process architecture with a supervisor (`src/supervisor/`, `src/hub/`, `src/capture/`)
 
The product makes no network or AI calls. Everything runs locally on the Pi.
 
---
 
## 1. Hardware
 
| Part | Notes |
|---|---|
| Raspberry Pi (with 5V/3A USB-C power supply) | Any model with a 40-pin header and Raspberry Pi OS |
| microSD card, 16–32 GB | Plus a reader for your computer, for flashing |
| Magnetic reed switch + magnet | Door sensor |
| DS18B20 temperature sensor | Waterproof probe version works best inside a fridge |
| 4.7 kΩ resistor | Pull-up between the DS18B20 data line and 3.3V |
| Breadboard and jumper wires | |
 
## 2. Wiring
 
**Wire everything with the Pi powered off.**
 
| Sensor wire | Pi pin |
|---|---|
| Reed switch, leg 1 | GPIO17 (physical pin 11) |
| Reed switch, leg 2 | GND (physical pin 9) |
| DS18B20 VDD (red) | 3.3V (physical pin 1) |
| DS18B20 GND (black) | GND (physical pin 6) |
| DS18B20 DATA (yellow) | GPIO4 (physical pin 7) |
| 4.7 kΩ resistor | Between DS18B20 DATA and 3.3V |
 
The door reader turns on the Pi's internal pull-up for GPIO17, so the reed switch needs no external resistor. GPIO4 is the default 1-Wire pin. If you wire the DS18B20 to a different pin, add `gpiopin=<N>` to the overlay line in step 3.
 
Mount the reed switch on the fridge frame and the magnet on the door, so they line up when the door is closed. Run the DS18B20 probe inside the fridge, away from the cooling vent.
 
## 3. Raspberry Pi setup from scratch
 
1. **Flash the OS.** On your computer, install Raspberry Pi Imager and flash **Raspberry Pi OS Lite (64-bit)**. In Imager's settings, set a hostname, a username and password, your Wi-Fi network, and **enable SSH**. With these settings you don't need a monitor or keyboard for the Pi.
2. **Boot and connect.** Put the card in the Pi, power it on, wait about 90 seconds, then from your computer:
   ```bash
   ssh <username>@<hostname>.local
   ```
3. **Install packages:**
   ```bash
   sudo apt update
   sudo apt install -y git gcc make pkg-config libgpiod-dev gpiod
   pkg-config --modversion libgpiod     # must print 2.x
   ```
   The door reader uses the libgpiod **2.x** API. If this prints 1.x, the OS image is too old, so reflash with a current Raspberry Pi OS.
4. **Enable 1-Wire for the DS18B20:**
   ```bash
   echo 'dtoverlay=w1-gpio' | sudo tee -a /boot/firmware/config.txt
   sudo reboot
   ```
   (On older images the file is `/boot/config.txt`.)
5. **Check both sensors before building anything:**
   ```bash
   lsmod | grep w1                            # w1_gpio and w1_therm should be listed
   ls /sys/bus/w1/devices/                    # should show a 28-xxxxxxxxxxxx folder
   cat /sys/bus/w1/devices/28-*/w1_slave      # line 1 ends in YES, line 2 ends in t=<millidegrees C>
   gpioget gpiochip0 17                       # changes when you move the magnet near/away
   ```
   If no `28-` folder appears, the cause is almost always wiring: the data pin, the pull-up resistor, or power.
 
## 4. Get and build the code
 
```bash
git clone https://github.com/nlewis03/cs370-alenazi-lewis
cd cs370-alenazi-lewis
make all interface
```
 
This builds `door_sensor`, `temp_sensor`, `hub`, `supervisor` and `interface` with `-std=c17 -Wall -Wextra -Werror`, so any warning fails the build. `interface` isn't part of `all`, so name it explicitly. `make clean` removes the binaries.
 
## 5. Run the system
 
Run everything from the repo folder, because the supervisor starts the other programs by their `./` paths.
 
```bash
./supervisor storage.log hub.sock
```
 
The supervisor:
1. opens `storage.log` (creating it if needed) and checks it on startup: complete records are kept and a damaged or incomplete last record is removed
2. starts the hub on `hub.sock`, writing to the same `storage.log`
3. starts `./door_sensor /dev/gpiochip0 17 hub.sock` and `./temp_sensor --hub hub.sock`
4. restarts any process that exits and logs a crash record and a restart record. If a process crashes 5 times in a row, each within 10 seconds of starting, the supervisor stops restarting it and logs that it gave up.
 
Stop the whole system with **Ctrl-C** (or `kill -TERM <supervisor pid>`). The supervisor stops its children, flushes the log, and exits.
 
**For the 48-hour soak**, run it in the background so it keeps going after you log out, and save the supervisor's output:
```bash
nohup ./supervisor storage.log hub.sock > soak_supervisor.out 2>&1 &
```
 
### Running one sensor at a time (for testing)
 
```bash
./door_sensor /dev/gpiochip0 17      # prints CLOSED / OPEN as the magnet moves
./temp_sensor                        # prints a reading about every 2 s, or "unavailable (<reason>)"
./hub hub.sock storage.log           # the hub alone; the storage log argument is optional
```
 
## 6. Use the interface
 
While the system is running (or after it stops), open the menu in a second SSH session:
 
```bash
./interface storage.log
```
 
```
1) Latest logged door state
2) Latest logged temperature
3) Recent events (crashes/restarts)
4) All recent activity
5) Quit
```
 
The interface only reads the log. It doesn't talk to the running processes, so "latest" means the most recent record in the log, and each result is printed with its timestamp. Opening or closing the interface doesn't affect the running system.
 
## 7. Logs
 
| File | What's in it |
|---|---|
| `storage.log` | Binary append-only log. Each record holds a timestamp, a sensor type (door, temp or supervisor), a length, a checksum, and a text payload such as `OPEN change`, `4.250 C`, `UNAVAILABLE`, or `temp killed by signal 9`. Read it with `./interface storage.log`. |
| `soak_supervisor.out` | The supervisor's and hub's terminal output during a background run: process start, crash and restart lines, plus one line per accepted reading. |
 
## 8. Tests and fault injection
 
**Simulated tests (no hardware, any Linux or Mac machine):**
```bash
tests/door/run_sim_tests.sh       # 13 checks: debounce, heartbeat, hub kill/restart, read error, stalled hub
tests/temp/run_sim_tests.sh       # 12 checks: CRC failure, retry-once, missing file, bad t=, SIGTERM
tests/hub/run_e2e_sim_test.sh     # 15 checks: door → temp → unavailable → door through the real hub
```
These build the `*_sim` versions of the readers, which read fake input from stdin. Their output is labeled `[SIMULATED]` / `-sim`, so it can't be mistaken for real sensor data.
 
**Fault injection on the Pi (while the supervisor is running):**
 
| Fault | How | What the log should show |
|---|---|---|
| Sensor process crash | `pkill -9 -f ./temp_sensor` (or `./door_sensor`) | `temp killed by signal 9`, then `temp restarted`. Door records keep arriving during the gap. |
| Hub crash | `pkill -9 -f ./hub` | `hub killed by signal 9`, then `hub restarted`. The readers warn once and reconnect. |
| Temp sensor unplugged | Pull the DS18B20 data wire, wait 10 s, then reconnect it | `UNAVAILABLE` temp records while unplugged (never a repeated old value), then real readings again with no restart needed |
| Power loss mid-write | Pull the Pi's power, then reboot and restart the supervisor | Startup check keeps every complete record and trims an incomplete final one |
 
**CPU and memory (RSS) per process** during the soak, logged with a timestamp every 10 minutes:
```bash
while true; do date '+%F %T'; ps -o pid,pcpu,rss,etime,args -C supervisor,hub,door_sensor,temp_sensor; sleep 600; done >> soak_resources.log &
```
The timestamps in this file also serve as proof of how long the soak ran.
 
## 9. Repo layout
 
```
src/capture/door_sensor.c   reed switch reader (libgpiod 2.x, 50 ms polling, 3-sample debounce)
src/capture/temp.c          DS18B20 reader (1-Wire sysfs, CRC + range check, retry once)
src/hub/hub.c               receives both sensors on one Unix datagram socket, writes to storage
src/store/storage.[ch]      append-only log: buffered writes, checksums, fsync, startup recovery
src/supervisor/supervisor.c starts, watches and restarts hub/door/temp; logs crash/restart events
src/interface/interface.c   read-only text menu over the log
tests/                      simulated test suites and fixtures for door, temp, and hub
PROBLEM.md DESIGN.md EVALUATION.md CLAUDE.md
abdulrahman/  nailah/       each partner's PROMPTLOG.md, REFLECTION.md and Claude Code transcripts
```
 
`DOOR_SENSOR_README.md` has more detail on the door reader, including its message format and simulated tests.
 
## 10. Known limitations
 
- A disconnected reed-switch wire reads the same as an open door. With the pull-up, an open circuit looks like OPEN, not like an error.
- The reed switch only knows whether the magnet is near the switch. A door that is slightly ajar can still read CLOSED.
- The interface reads the whole log each time it starts, so it gets slower to open as the log grows over a long run.
- The interface shows the latest logged record with its timestamp. It doesn't yet label a sensor as stale if no new records have arrived recently.