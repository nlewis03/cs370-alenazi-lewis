CC = gcc
CFLAGS = -std=c17 -Wall -Wextra -Werror -D_DEFAULT_SOURCE

# Door sensor needs libgpiod; temp sensor (DS18B20, 1-Wire via sysfs) does not.
DOOR_LDLIBS = -lgpiod
TEMP_LDLIBS =

.PHONY: all clean

all: door_sensor temp_sensor hub supervisor

door_sensor: src/capture/door_sensor.c
	$(CC) $(CFLAGS) -o $@ $< $(DOOR_LDLIBS)

# Simulated door input from stdin (no GPIO, no libgpiod) for testing on
# any machine. Events are tagged door-sim. Not part of `all`.
door_sensor_sim: src/capture/door_sensor.c
	$(CC) $(CFLAGS) -DDOOR_SIM -o $@ $<

temp_sensor: src/capture/temp.c
	$(CC) $(CFLAGS) -o $@ $< $(TEMP_LDLIBS)

# Simulated temp input: each stdin line is a w1_slave fixture path (no
# 1-Wire bus needed). Results are tagged temp-sim. Not part of `all`.
temp_sensor_sim: src/capture/temp.c
	$(CC) $(CFLAGS) -DTEMP_SIM -o $@ $<

# Shared hub: receives door and temp protocol v1 datagrams on one Unix
# datagram socket (sensor integration). No extra libraries.
hub: src/hub/hub.c src/store/storage.c
	$(CC) $(CFLAGS) -o $@ $<

supervisor: src/supervisor/supervisor.c src/store/storage.c
	$(CC) $(CFLAGS) -o $@ $^

interface: src/interface/interface.c src/store/storage.c
	$(CC) $(CFLAGS) -o $@ $^

clean:
	rm -f door_sensor door_sensor_sim temp_sensor temp_sensor_sim hub supervisor interface
