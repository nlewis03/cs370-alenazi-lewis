Episode 1: 
Summary of objectives: Setup/Overall Structuring
- Set up the Repo Structure
- Edited DESIGN.md, used Claude to edit failure-mode table
- Utilized Claude to write skeleton for CLAUDE.md file and made edits where needed
- ^ My partner created a Makefile that only worked for door_sensor.c. A note that Claude left by the build command on CLAUDE.md prompted me to ask Claude about how much of his program can be used in the top-level one that I initially created. It then consolidated some of that code into the top-level Makefile.

Episode 2:
Summary of objectives: Temp.c DS18B20 - Helping the program shut down cleanly, Locating the DS18B20 Directory, 
- Began implementing temp.c, Asked Claude to help me formulate a skeleton to outline tasks
- Asked for clarity on why the skeleton suggested I use volatile sig_atomic_t rather than int for the flag, I didn't want to unneccessarily overcomplicate the program.
- Consulted Claude on whether or not it made more sense to take the path as a command line arg or scan for an entry starting with 28-, in an effort to leave less room for error. Claude suggested that I can for the 28- entry by default.
- Asked for assistance with formatting time 

Episode 3:
Summary of objectives: Storage

Episode 4:
Summary of objectives: Supervisor

Episode 5: 
Summary of objectives: Initial Testing
- 

Episode 6:
-