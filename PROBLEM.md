# Problem Memo – Fridge Door and Temperature Monitor

Abdulrahman Alenazi and Nailah Lewis

## The user

We designed this monitor for someone in our household who sometimes leaves the fridge door partly open when they are in a hurry. They want to know when an opening lasts long enough to affect the temperature inside.

## The problem

A quick opening to grab something is normal. The problem is when someone walks away thinking the door is closed and the fridge keeps warming up. By the time someone notices, it is hard to tell how long the door was open or how well the fridge cooled afterward.

## Why a device

The monitor needs to stay at the fridge while people are away or asleep. A phone by itself cannot sense the fridge door position or measure the temperature inside. A Raspberry Pi can collect both readings throughout the day and keep a local history.

## The sensors

A magnetic reed switch tracks when the door opens and closes. A DS18B20 sensor measures the temperature inside the fridge. We plan to use the door timestamps to measure how long each opening lasts, then use the temperature readings to check whether the fridge warmed during that opening and cooled after the door closed.

## The operating-system mechanisms

We chose mechanism D, a custom append-only storage layer, so we can recover earlier readings if a write is interrupted. We also chose mechanism E, a multi-process architecture, so one sensor can keep collecting data if the other sensor process fails. A hub receives events through Unix domain sockets, and a supervisor monitors the processes.

## The main risk

The reed switch tells us whether the magnet is close to the switch, but it cannot tell us how wide the door is open. A partly open door may still register as closed if the magnet is too close. We need to test the mounting position against the actual door before relying on the results.
