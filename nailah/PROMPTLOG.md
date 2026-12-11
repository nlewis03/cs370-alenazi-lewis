Episode 1: 
Summary of objectives: Setup/Overall Structuring

- Set up the repo structure.
- Edited DESIGN.md and gave Claude my own wording for each row of the failure-mode table (detection and recovery for the door sensor, temp sensor, crashes, hub, and storage). Claude only applied my edits.
Used Claude to write a skeleton for the CLAUDE.md file and made edits where needed.
- My partner created a Makefile that only worked for door_sensor.c. A note Claude left by the build command in CLAUDE.md prompted me to ask how much of his Makefile could be used in the top-level one I had already created. Claude explained the DS18B20 uses 1-Wire and doesn't need -lgpiod, so it consolidated the shared parts into one top-level Makefile with separate libraries per target.
- Instead of deleting Makefile.door, I had Claude comment it out so my partner's original work stayed visible.

Episode 2: 
Summary of objectives: Temp.c DS18B20 - Helping the program shut down cleanly, Locating the DS18B20 Directory

- Began implementing temp.c and asked Claude to help me formulate a comment skeleton outlining the steps, explicitly telling it not to write all of the code for me.
- Asked for clarity on why the skeleton used volatile sig_atomic_t rather than int for the flag, since I didn't want to unnecessarily overcomplicate the program. Claude explained that without volatile the compiler can cache the flag and never see the signal handler change it, and sig_atomic_t can't be half-written when a signal arrives. I kept it.
- Consulted Claude on whether it made more sense to take the path as a command line arg or scan for an entry starting with 28-, in an effort to leave less room for error. Claude suggested scanning for the 28- entry by default with an optional override, and not exiting when no sensor is found so the supervisor doesn't get stuck restarting it.
- Asked for assistance with formatting time as year-month-day hour-minute-second.
- My partner pushed his own version of temp.c while I was still writing mine. When merging, I kept my parsing and retry logic, kept his hub sending and simulation build since his hub and tests depend on them, and confirmed the -30 to +50 C plausibility range.

Episode 3: 
Summary of objectives: Clerical reviews and Claude working from outdated files

- Regularly asked Claude to review my files for typos and clerical errors.
- Claude flagged errors I had already fixed, and once its edit got overwritten because I hadn't saved. I asked how to avoid this going forward.
- Claude saved a rule to re-read files and re-run the compiler before reporting on them, and I started saving before every request. After that, the reviews stopped reporting errors that weren't there.

Episode 4: 
Summary of objectives: Storage (rejected/modified diff)

- Asked Claude for a very barebones outline of my storage header file.
Claude's header used a const void * payload plus a length, which can store virtually any bytes. Since all of our payloads are text, I had it changed to a null-terminated const char * and let storage_append compute the length.
When I asked for an outline of storage.c, Claude wrote full drafts instead. I clarified that an outline means function signatures with empty bodies in the file I name, plus a short comment per function, and then wrote the bodies myself.
A clerical review afterward caught two typos of mine and that I had opened the log without O_APPEND, which could have overwritten existing records. I added O_APPEND.

Episode 5: Summary of objectives: Supervisor (revised plan)

- My original plan only had door and temp records in the log, with supervisor crashes printed to stderr.
- I asked Claude to add a third record type for supervisor events so crashes and restarts are written to the same log, which gives me fault-injection evidence. Claude pointed out that separate crash and restart records let me measure recovery time from their timestamps.
- Had Claude outline supervisor.c (start child, log event, handle exit, stop children, main) and implemented it myself.
- Clerical reviews caught missing includes and that my log_event body was accidentally a copy of start_child. I replaced it with code that writes the event to storage.

Episode 6: Summary of objectives: Read-back function and Interface

- Asked Claude to help add a read-back function to storage.c that matched my style and used the existing helpers, but not to add anything until I approved it.
- I asked whether the callback call should be wrapped in if (fn != NULL). Claude suggested checking at the top of the function and returning an error instead, since my version would silently read the whole log and report success. I agreed and approved that version.
- Had Claude review interface.c. It noted the menu said "Current" even though the interface reads the log and not live sensors, so I renamed the options to "Latest logged door state" and "Latest logged temperature."

Episode 7: 
Summary of objectives: Reviewing my partner's hub and adapting it for storage (partner review)

- Once the interface was working, I realized the hub my partner wrote never wrote readings to storage, so only supervisor events reached the log and the interface would have no door or temp data to show.
- Decided the hub was the right place to log readings, since it already validates every message and rejects bad ones.
- Added storage to his hub without changing his parsing or rejection logic. I made the storage log an optional argument so his existing tests still ran, logged each reading with the time the sensor sent it, and made a failed write print a warning instead of shutting down the hub.
- My first push didn't compile because I hadn't saved first (a stray argv[0] line and the sensor type never being set), so I fixed and re-pushed it.

Episode 8: Summary of objectives: Final rebuild and testing

- Asked Claude to run a full clean rebuild and confirm zero warnings across every target.
- The door sensor didn't build on my Mac (expected, it needs the Pi). The hub failed to link because its Makefile rule only compiled hub.c and not storage.c, so I had Claude change $< to $^.
- Had Claude run all three test scripts. Door and temp passed, but my partner's hub end-to-end test failed. The cause was an extra space in my temp message format, which made the hub reject every temperature message. After removing it, all tests passed.
- Asked Claude to briefly explain the changes it made to interface.c so I knew exactly what I was committing.