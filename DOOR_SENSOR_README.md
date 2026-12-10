# Door Sensor - CS370 Term Project

## My Part

For our fridge monitor project, I am working on the magnetic door sensor. My program is written in C and uses the Raspberry Pi GPIO pins to check if the fridge door is open or closed.

Nailah is working on the temperature sensor and will test both sensors on the Raspberry Pi.

## How It Works

I use a magnetic reed switch to detect the door position. My program checks the sensor every 50 milliseconds.

I also check for three matching readings before reporting a change. This helps avoid reporting a door change because of a short signal bounce.

The program prints the date, time, and door status.

## Requirements

- Raspberry Pi
- Magnetic reed switch
- GCC compiler
- libgpiod version 2.x

## Compile

First install the required packages:

sudo apt update
sudo apt install -y gcc make pkg-config libgpiod-dev gpiod

Check the library version:

pkg-config --modversion libgpiod

The code requires libgpiod 2.x.

Compile the program (from the top-level directory):

make door_sensor

(`Makefile.door` is retired; the top-level Makefile builds both sensors.)

## Run

After confirming the correct GPIO chip and line, run:

./door_sensor /dev/gpiochip0 17

The chip and line above are only examples. They must match the actual Raspberry Pi wiring.

To also send events to the hub, add the hub's socket path as a third argument:

./door_sensor /dev/gpiochip0 17 /path/to/hub.sock

Without the third argument the program works exactly as before (stdout only). With it, the reader keeps running if the hub is missing, killed, restarted, or stalled. If the hub is missing or its socket queue is full, the message is dropped and the reader prints one line to stderr, then one line when the hub is reachable again. A stopped hub causes no error and no stderr line: messages wait in the socket queue and arrive late when the hub resumes. The message format is the proposed door → hub protocol in DESIGN.md Section 2.

If a GPIO read fails, the program reports the door as UNKNOWN (stdout and hub) instead of repeating the last state, logs "Sensor read failed" once per failure, and keeps running. It stays UNKNOWN until three good samples agree, then reports the real state again.

A disconnected reed-switch wire is not a read error. With the pull-up, it is expected to read as a valid OPEN, so it is reported as OPEN, not UNKNOWN (pending verification on the Pi). Detecting a door that stays OPEN for an implausibly long time is not implemented yet.

## Testing

We will test the sensor by moving the magnet close to and away from the switch.

The expected results are:

- Magnet close: CLOSED
- Magnet away: OPEN

We will save the real terminal output after testing.

### Simulated testing (no GPIO, works on a Mac)

`make door_sensor_sim` builds the same program with simulated input: it reads one sample per line from stdin (`CLOSED`, `OPEN`, or `ERROR`) instead of GPIO. The debounce and hub code are the same code as the real build. Simulated output is labeled `[SIMULATED]` on stdout and `door-sim` in hub messages, so it can't be mistaken for live sensor data.

printf 'CLOSED\nCLOSED\nCLOSED\nOPEN\nOPEN\nOPEN\nCLOSED\nCLOSED\nCLOSED\n' | ./door_sensor_sim

`tests/door/run_sim_tests.sh` runs the simulated test suite: standalone, debounce, hub sequence, heartbeat, missing hub, hub kill -9/restart, read error, and stalled hub. It uses `tests/door/fake_hub.py`, a test stub that prints every message it receives.

In the stalled-hub test on the Mac, the fake hub was stopped for 8 s; the reader kept running, and all 30 datagrams arrived after the hub resumed. The socket queue never filled, so the queue-full drop path was not exercised.

Pending on the Pi: build with real libgpiod 2.x, run with 2 and 3 arguments, magnet near/far test, unplugged reed-switch wire (expected: OPEN, not UNKNOWN), and hub socket queue saturation (expected: one `EAGAIN` stderr line, messages dropped, reader keeps running).

## Next Step

We will connect the door sensor and temperature sensor to the same monitoring pipeline and save their readings to storage.
