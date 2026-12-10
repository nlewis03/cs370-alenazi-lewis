## Episode 1 – Reviewing the hub restart test

I asked for a fresh review to check whether the restart test would catch a missing heartbeat. The reviewer changed the heartbeat interval to 100 seconds in a scratch copy. The restarted hub received `OPEN change` first, and the test failed as expected. That showed me the test actually checks whether the hub learns the door state before it moves again.
