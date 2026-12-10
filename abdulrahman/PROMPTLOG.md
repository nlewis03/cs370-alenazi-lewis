## Episode 1 – Reviewing the hub restart test

I asked for a fresh review to check whether the restart test would catch a missing heartbeat. The reviewer changed the heartbeat interval to 100 seconds in a scratch copy. The restarted hub received `OPEN change` first, and the test failed as expected. That showed me the test actually checks whether the hub learns the door state before it moves again.

## Episode 2 – Revising the stalled-hub test plan

Claude proposed a test that paused the hub and expected a queue-full error. Before implementation, I asked it to report that error only if the queue actually filled. During the Mac test, the reader printed all 25 door changes while the hub was paused. After the hub resumed, it received all 30 datagrams. Based on that output, I recorded that the reader kept running and left the full-queue case pending.

## Episode 3 – Correcting the disconnected-wire test

During review, I asked Claude to check whether the test instructions treated a disconnected reed-switch wire as a GPIO read error. The original instructions expected UNKNOWN. With our pull-up configuration, a disconnected wire can still give a valid OPEN reading. I asked Claude to correct the README and test instructions. The simulation verified UNKNOWN after an injected read error. Checking what happens when the physical wire is disconnected is still a Pi test.

## Episode 4 – Checking for a stale temperature after a failed retry

I wanted to know what someone monitoring the fridge would see if the sensor worked once and then stopped giving valid readings. Before implementing the reader, I asked for a test with three simulated inputs: a good 4.250 C reading, a failed CRC check, and a missing file on the retry. I wanted exactly two results on stdout so I could tell what the user would see, with the retry message on stderr.

Claude Code checked the test using a temporary stub that repeated 4.250 in the unavailable result. The test caught the repeated value and failed. With the implemented reader, 4.250 appeared once, the reader retried once, and the second result said unavailable. This verified the stale-reading case on my Mac. A physical disconnect still needs to be tested on the Pi.

Evidence: temperature-reader commit aef9e94, test T3 in tests/temp/run_sim_tests.sh.
