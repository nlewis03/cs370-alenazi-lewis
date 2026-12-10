#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <errno.h>
#include <signal.h>
#include <dirent.h>
#include <ctype.h>
#include <sys/socket.h>
#include <sys/un.h>

// temp.c - DS18B20 temperature sensor capture (1-Wire via sysfs)
//
// Two builds share this file:
//   temp_sensor      - real DS18B20 read through the kernel's w1_slave file
//   temp_sensor_sim  - built with -DTEMP_SIM; each read attempt takes the
//                      next w1_slave fixture path from stdin
// Only where the path for each attempt comes from differs. Parsing, the
// retry-once rule and printing are the same code in both builds.
//
// Output contract (tests/temp/run_sim_tests.sh checks it):
//   stdout - exactly one timestamped result per completed cycle:
//              "<YYYY-MM-DD HH:MM:SS> temp: 4.250 C"
//              "<YYYY-MM-DD HH:MM:SS> temp: unavailable (<reason>)"
//            ("temp-sim:" instead of "temp:" in the simulated build)
//   stderr - retry notices, startup info and "Temp sensor stopped".
//   hub    - only with --hub PATH: the same result as one protocol v1
//            datagram (section 7b). Without --hub nothing else changes.

// ---------------------------------------------------------------------------
// 1. Includes (started above - add to this list as needed)
// ---------------------------------------------------------------------------
// - signal.h for graceful shutdown on SIGINT/SIGTERM, same as door_sensor.c.
// - No gpiod.h here - this sensor is not a gpiod line.
// - ctype.h for checking the t= value character by character.

#ifdef TEMP_SIM
#define SOURCE_NAME "temp-sim"
#else
#define SOURCE_NAME "temp"
#endif

// Results of one read attempt.
#define TEMP_OK    0
#define TEMP_FAIL -1
#define TEMP_END  -2   // simulated input only: stdin reached EOF (or we were
                       // signalled while waiting on it)

// ---------------------------------------------------------------------------
// 2. Global shutdown flag
// ---------------------------------------------------------------------------
// - volatile sig_atomic_t running flag + signal handler, same pattern as
//   door_sensor.c's stop_program(). Keep the loop interruptible.
// - Installed with sigaction() and no SA_RESTART (see main()), so a blocked
//   stdin read in the simulator or the sleep between cycles returns early
//   instead of silently restarting.

static volatile sig_atomic_t running = 1;

void stop_program(int signal_number)
{
    (void)signal_number ; // to prevent unused parameter warnings
    running = 0;
}

// ---------------------------------------------------------------------------
// 3. Locate the DS18B20 device directory
// ---------------------------------------------------------------------------
// - The kernel exposes each 1-Wire device under /sys/bus/w1/devices/<id>,
//   where <id> starts with "28-" for DS18B20. The id is not known ahead of
//   time (depends on the chip's factory-burned address), so:
//     - Either accept the device id/path as a command-line argument
//       (consistent with door_sensor.c taking chip+line as argv), or
//     - Scan /sys/bus/w1/devices/ for an entry starting with "28-" and use
//       the first match.
// - Build the full path to that device's `w1_slave` file.
// - Decision: both. `./temp_sensor` scans with find_sensor_path();
//   `./temp_sensor <w1_slave path>` uses that file directly. Without an
//   explicit path, discovery runs again on every attempt, so a sensor that
//   is missing at startup or reconnected later is picked up without a
//   restart (the attempt is reported as unavailable meanwhile).

#define W1_BASE_PATH "/sys/bus/w1/devices"

int find_sensor_path(char *out_path, size_t out_path_size)
{
    DIR *dir = opendir(W1_BASE_PATH);
    if (dir == NULL) {
        return -1; // base folder doesn't exist or can't be read
    }

    struct dirent *entry;
    int found = 0;

    while ((entry = readdir (dir)) != NULL) {
        if (strncmp(entry->d_name, "28-", 3) ==0) {
            snprintf(out_path, out_path_size, "%s/%s/w1_slave", W1_BASE_PATH, entry->d_name);
            found = 1;
            break; // identified first match, stopping
        }
    }

    closedir(dir);

    if (!found) {
        return -1; // no sensor detected
    }

    return 0;
}

// ---------------------------------------------------------------------------
// 4. Read one raw sample from w1_slave
// ---------------------------------------------------------------------------
// - Open the w1_slave file fresh each read (triggers a new conversion read
//   from the kernel driver - don't cache the fd across reads).
// - The file contains two lines, e.g.:
//      4d 01 4b 46 7f ff 0c 10 74 : crc=74 YES
//     4d 01 4b 46 7f ff 0c 10 74 t=19812
// - Parse the second line's `t=<value>` - value is millidegrees C
//   (divide by 1000.0 for Celsius).
// - Check the first line's trailing "YES"/"NO" - this is the CRC check the
//   driver already did. Treat "NO" as a failed/garbage read, same severity
//   as a missing t= value.
// - A failed read is any of: file won't open, fewer than two complete
//   (newline-terminated) lines, CRC status not YES, no t=, or t= not a
//   complete integer. Requiring the newline on both lines rejects a
//   half-written file such as "t=42" cut off from "t=4250". The kernel read
//   itself blocks for the ~750ms conversion, so there is no separate
//   timeout here.

#define LINE_SIZE 128

// Removes a trailing "\n". Returns 1 if the line had one (was complete).
static int chop_newline(char *line)
{
    size_t len = strlen(line);

    if (len == 0 || line[len - 1] != '\n') {
        return 0;
    }
    line[len - 1] = '\0';
    return 1;
}

static int ends_with(const char *text, const char *suffix)
{
    size_t text_len = strlen(text);
    size_t suffix_len = strlen(suffix);

    return text_len >= suffix_len &&
           strcmp(text + text_len - suffix_len, suffix) == 0;
}

// Reads and checks one w1_slave file. On TEMP_OK stores millidegrees C in
// *millideg; on TEMP_FAIL writes a short reason into why.
static int read_sample(const char *path, long *millideg,
                       char *why, size_t why_size)
{
    FILE *file = fopen(path, "r");
    if (file == NULL) {
        snprintf(why, why_size, "cannot open %s: %s", path, strerror(errno));
        return TEMP_FAIL;
    }

    char crc_line[LINE_SIZE];
    char data_line[LINE_SIZE];
    int got_lines = fgets(crc_line, sizeof(crc_line), file) != NULL &&
                    fgets(data_line, sizeof(data_line), file) != NULL;
    int read_error = ferror(file);
    fclose(file);   // closed every attempt: the next read is a new conversion

    if (read_error) {
        snprintf(why, why_size, "read error on %s", path);
        return TEMP_FAIL;
    }
    if (!got_lines || !chop_newline(crc_line) || !chop_newline(data_line)) {
        snprintf(why, why_size, "incomplete w1_slave data (expected 2 full lines)");
        return TEMP_FAIL;
    }

    if (ends_with(crc_line, " NO")) {
        snprintf(why, why_size, "CRC check failed (NO)");
        return TEMP_FAIL;
    }
    if (!ends_with(crc_line, " YES")) {
        snprintf(why, why_size, "no CRC status on line 1");
        return TEMP_FAIL;
    }

    char *t = strstr(data_line, " t=");
    if (t == NULL) {
        snprintf(why, why_size, "no t= value on line 2");
        return TEMP_FAIL;
    }
    t += 3;

    // Whole value must be an optional '-' then digits, nothing else.
    // strtol alone would accept leading spaces, '+', or stop early at junk.
    const char *digits = (*t == '-') ? t + 1 : t;
    int all_digits = *digits != '\0';
    for (const char *c = digits; *c != '\0'; c++) {
        if (!isdigit((unsigned char)*c)) {
            all_digits = 0;
            break;
        }
    }

    errno = 0;
    char *end = NULL;
    long value = all_digits ? strtol(t, &end, 10) : 0;
    if (!all_digits || errno == ERANGE || end == NULL || *end != '\0') {
        snprintf(why, why_size, "t= value is not a whole number");
        return TEMP_FAIL;
    }

    *millideg = value;
    return TEMP_OK;
}

// ---------------------------------------------------------------------------
// 5. Plausibility check
// ---------------------------------------------------------------------------
// - DS18B20 range is roughly -55C to +125C; a fridge interior should be in
//   a much narrower band. Decide on a sane bounds check here so a garbage
//   parse doesn't get reported as a real reading.
// - This is a separate check from the CRC check in step 4 - CRC says the
//   bytes weren't corrupted in transit, plausibility says the *value*
//   makes sense for this application.
// - PENDING: the fridge-specific band (proposed -30C..+50C, which would also
//   reject the 85.000C power-on value) is not applied until Nailah confirms
//   it. Nothing is range-checked yet; add the check here and a matching
//   fixture in tests/temp/fixtures once it is decided.

// ---------------------------------------------------------------------------
// 6. Retry-once-then-unavailable logic
// ---------------------------------------------------------------------------
// - Per DESIGN.md's failure-mode table: on a failed/implausible read, retry
//   once, then mark the reading unavailable rather than reporting a stale
//   or bogus value.
// - "Unavailable" is an explicit stdout line with the reason. No previous
//   value is stored anywhere, so one can never be repeated as current.
// - The retry runs immediately: on the Pi the w1_slave read itself blocks
//   for the conversion (~750ms), so this cannot poll faster than the sensor.

// One read attempt: get the path for this attempt, then read it.
static int take_attempt(const char *explicit_path, long *millideg,
                        char *why, size_t why_size)
{
    char path[512];

#ifdef TEMP_SIM
    (void)explicit_path;
    // One fixture path per stdin line. EOF, or a SIGTERM/SIGINT that
    // interrupts the blocked read, ends the run.
    if (fgets(path, sizeof(path), stdin) == NULL) {
        return TEMP_END;
    }
    path[strcspn(path, "\n")] = '\0';
#else
    if (explicit_path != NULL) {
        snprintf(path, sizeof(path), "%s", explicit_path);
    } else if (find_sensor_path(path, sizeof(path)) != 0) {
        snprintf(why, why_size, "no DS18B20 (28-*) found under %s", W1_BASE_PATH);
        return TEMP_FAIL;
    }
#endif

    return read_sample(path, millideg, why, why_size);
}

// ---------------------------------------------------------------------------
// 7. print_reading() - timestamped output
// ---------------------------------------------------------------------------
// - Same shape as door_sensor.c's print_reading(): get current time,
//   strftime it, print "<timestamp> temp: <value> C" (or "<timestamp> temp:
//   unavailable (<reason>)" per step 6). Flush stdout like door_sensor.c
//   does. available == 0 prints the unavailable form.

void print_reading(int available, long millideg, const char *reason)
{
    time_t now = time(NULL);
    struct tm *current = localtime(&now);
    char timestamp[32] = "(time unavailable)";

    if (current != NULL) {
        strftime(timestamp, sizeof(timestamp), "%Y-%m-%d %H:%M:%S", current);
    }

    if (available) {
        printf("%s %s: %.3f C\n", timestamp, SOURCE_NAME, millideg / 1000.0);
    } else {
        printf("%s %s: unavailable (%s)\n", timestamp, SOURCE_NAME, reason);
    }

    fflush(stdout);
}

// ---------------------------------------------------------------------------
// 7b. Hub messages (optional, --hub PATH; protocol v1, DESIGN.md Section 2)
// ---------------------------------------------------------------------------
// - Same transport and rules as door_sensor.c's hub_send(): Unix datagram,
//   sendto(..., MSG_DONTWAIT), never connect. A missing, restarting or full
//   hub only loses that message; it never blocks or stops this reader.
//   stderr gets one line when the hub's status changes, not one per send.
// - One message per completed cycle, sent after the stdout line:
//     v1 temp 17 1796870300 4250 reading         (millidegrees C)
//     v1 temp 18 1796870302 UNAVAILABLE reading  (attempt and retry failed)
//   The unavailable reason stays on stdout; the hub only needs the status.
// - Copied from door_sensor.c for now so the door reader stays untouched;
//   a shared hub client file can replace both copies later.

static int hub_fd = -1;
static struct sockaddr_un hub_addr;
static unsigned long hub_seq = 0;
static int hub_failing = 0;
static int hub_last_errno = 0;

static int hub_open(const char *path)
{
    size_t len = strlen(path);

    if (len >= sizeof(hub_addr.sun_path)) {
        fprintf(stderr, "%s: hub socket path too long: %s\n", SOURCE_NAME, path);
        return -1;
    }

    hub_fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (hub_fd < 0) {
        perror("Cannot create hub socket");
        return -1;
    }

    memset(&hub_addr, 0, sizeof(hub_addr));
    hub_addr.sun_family = AF_UNIX;
    memcpy(hub_addr.sun_path, path, len + 1);
    return 0;
}

// available == 0 sends UNAVAILABLE instead of a value.
static void hub_send(int available, long millideg)
{
    if (hub_fd < 0) {
        return;   // standalone: no --hub given
    }

    char value[24];
    if (available) {
        snprintf(value, sizeof(value), "%ld", millideg);
    } else {
        snprintf(value, sizeof(value), "UNAVAILABLE");
    }

    char msg[96];
    int len = snprintf(msg, sizeof(msg), "v1 %s %lu %lld %s reading\n",
                       SOURCE_NAME, ++hub_seq, (long long)time(NULL), value);

    if (sendto(hub_fd, msg, (size_t)len, MSG_DONTWAIT,
               (struct sockaddr *)&hub_addr, sizeof(hub_addr)) < 0) {
        int err = errno;

        if (!hub_failing || err != hub_last_errno) {
            fprintf(stderr, "%s: hub unavailable (%s), continuing without it\n",
                    SOURCE_NAME, strerror(err));
        }
        hub_failing = 1;
        hub_last_errno = err;
    } else if (hub_failing) {
        fprintf(stderr, "%s: hub reachable again\n", SOURCE_NAME);
        hub_failing = 0;
    }
}

// ---------------------------------------------------------------------------
// 8. main()
// ---------------------------------------------------------------------------
// - Real build:  ./temp_sensor [--hub PATH] [w1_slave path]
//                (no w1_slave path = auto-discover)
//   Simulated:   ./temp_sensor_sim [--hub PATH] < fixture-paths
//   --hub must come first. Without it both commands work exactly as before.
// - Loop while running: one cycle = attempt, retry once if it failed, then
//   print exactly one result.
// - IMPORTANT: DS18B20 needs ~750ms per conversion at default 12-bit
//   resolution (see CLAUDE.md Style section) - don't poll faster than
//   that or you'll read stale/incomplete conversions. DESIGN.md's
//   ~2-second interval already respects this, just don't shrink it
//   without re-checking the conversion-time math. The simulator does not
//   sleep: its input is files, not conversions.

#define POLL_INTERVAL_SECONDS 2

int main(int argc, char *argv[])
{
    const char *explicit_path = NULL;
    const char *hub_path = NULL;
    int arg = 1;

    if (argc >= 3 && strcmp(argv[1], "--hub") == 0) {
        hub_path = argv[2];
        arg = 3;
    }

#ifdef TEMP_SIM
    if (arg != argc) {
        fprintf(stderr, "Usage: %s [--hub PATH] < file-of-w1_slave-paths\n", argv[0]);
        fprintf(stderr, "Simulated: each stdin line is one read attempt.\n");
        return 1;
    }
    fprintf(stderr, "%s: SIMULATED input, fixture paths from stdin\n", SOURCE_NAME);
#else
    if (argc - arg > 1 || (arg < argc && argv[arg][0] == '-')) {
        fprintf(stderr, "Usage: %s [--hub PATH] [w1_slave path]\n", argv[0]);
        fprintf(stderr, "Example: %s %s/28-00000abcdef0/w1_slave\n",
                argv[0], W1_BASE_PATH);
        fprintf(stderr, "With no path, scans %s for a 28-* device.\n",
                W1_BASE_PATH);
        return 1;
    }
    if (arg < argc) {
        explicit_path = argv[arg];
        fprintf(stderr, "%s: reading %s\n", SOURCE_NAME, explicit_path);
    } else {
        fprintf(stderr, "%s: auto-discovering DS18B20 under %s\n",
                SOURCE_NAME, W1_BASE_PATH);
    }
#endif

    if (hub_path != NULL) {
        if (hub_open(hub_path) < 0) {
            return 1;
        }
        fprintf(stderr, "%s: sending results to hub %s\n", SOURCE_NAME, hub_path);
    }

    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_handler = stop_program;
    sigemptyset(&action.sa_mask);
    action.sa_flags = 0;   // no SA_RESTART: blocked reads/sleeps must return
    sigaction(SIGINT, &action, NULL);
    sigaction(SIGTERM, &action, NULL);

    while (running) {
        long millideg = 0;
        char why[600] = "";
        char retry_why[600] = "";

        int result = take_attempt(explicit_path, &millideg, why, sizeof(why));
        if (result == TEMP_END || !running) {
            break;   // no completed cycle, so nothing printed for it
        }

        if (result == TEMP_FAIL) {
            fprintf(stderr, "%s: read failed (%s), retrying once\n",
                    SOURCE_NAME, why);
            result = take_attempt(explicit_path, &millideg,
                                  retry_why, sizeof(retry_why));
            if (!running) {
                break;
            }
            if (result == TEMP_END) {
                // Simulated input ran out before the retry. Still report the
                // cycle as unavailable rather than dropping the failure.
                snprintf(retry_why, sizeof(retry_why),
                         "no retry: end of simulated input");
            }
        }

        if (result == TEMP_OK) {
            print_reading(1, millideg, NULL);
            hub_send(1, millideg);
        } else {
            char reason[1300];
            snprintf(reason, sizeof(reason), "%s; retry failed: %s",
                     why, retry_why);
            print_reading(0, 0, reason);
            hub_send(0, 0);
        }

#ifndef TEMP_SIM
        if (running) {
            sleep(POLL_INTERVAL_SECONDS);   // returns early on SIGINT/SIGTERM
        }
#endif
    }

    if (hub_fd >= 0) {
        close(hub_fd);
    }

    fprintf(stderr, "Temp sensor stopped\n");
    return 0;
}

// ---------------------------------------------------------------------------
// 9. Before considering this done
// ---------------------------------------------------------------------------
// - Confirm it returns a plausible reading on a working sensor.
// - Confirm it handles a disconnected/misread sensor without crashing
//   (this is the fault-injection test from DESIGN.md Section 6 and the
//   Test line in CLAUDE.md's Commands section - actually unplug it and
//   watch what happens, don't just reason about it).
// - Match door_sensor.c's build flags (-std=c17 -Wall -Wextra -Werror
//   -D_DEFAULT_SOURCE) - this file needs to compile clean under those too.
// - Simulated coverage: tests/temp/run_sim_tests.sh. The two checks above
//   still need the Pi.
