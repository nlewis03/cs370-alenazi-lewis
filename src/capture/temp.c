#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <errno.h>
#include <signal.h>
#include <dirent.h>
#include <sys/socket.h>
#include <sys/un.h>

// temp.c - DS18B20 temperature sensor capture (1-Wire via sysfs)
//
// Reads the DS18B20 every POLL_INTERVAL_SECONDS from its w1_slave file
// (auto-discovered 28-* device, or a path given on the command line),
// checks CRC and plausibility, retries once, then reports the reading or
// "unavailable" with a reason. Optionally sends each result to the hub
// (--hub PATH). Built with -DTEMP_SIM, it reads fixture paths from stdin
// instead and tags output "temp-sim". Same overall shape as door_sensor.c
// (signal handling, timestamped printing, main loop); sensor I/O is sysfs
// file reads, not gpiod. Not yet run on the Pi against the real sensor.

// ---------------------------------------------------------------------------
// 1. Includes (started above - add to this list as needed)
// ---------------------------------------------------------------------------
// - signal.h for graceful shutdown on SIGINT/SIGTERM, same as door_sensor.c.
// - No gpiod.h here - this sensor is not a gpiod line.

#ifdef TEMP_SIM
#define SOURCE_NAME "temp-sim"
#else
#define SOURCE_NAME "temp"
#endif

#define TEMP_OK 0
#define TEMP_FAIL -1
#define TEMP_END -2 // simulated input

// ---------------------------------------------------------------------------
// 2. Global shutdown flag
// ---------------------------------------------------------------------------
// - volatile sig_atomic_t running flag + signal handler, same pattern as
//   door_sensor.c's stop_program(). Keep the loop interruptible.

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
// - Decide what argv should look like for this program (document it in a
//   usage message, same style as door_sensor.c's "Usage: %s ..." message).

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
// - Think about what counts as "read returns error/timeout" per the
//   failure-mode table (file open fails, CRC says NO, t= missing/unparsable,
//   or the read taking unexpectedly long) - that's the condition the retry
//   logic in step 6 responds to.

#define LINE_SIZE 128

static int read_temp(const char *path, long *millideg, char *why, size_t why_size)
{
    FILE *fp =fopen(path, "r");
    if (fp == NULL) {
        snprintf(why, why_size, "cannot open %s: %s", path, strerror(errno));
        return TEMP_FAIL; // file couldn't be opened, implies sensor disconnected or path is wrong
    }

    char line1[LINE_SIZE];
    char line2[LINE_SIZE];
    int got_lines = fgets(line1, sizeof(line1), fp) != NULL &&
                    fgets(line2, sizeof(line2), fp) != NULL;
    
    fclose(fp); // closed every attempt, the next read is a new conversion

    if (!got_lines) {
        snprintf(why, why_size, "w1_slave did not have two lines");
        return TEMP_FAIL;
    }

    if (strstr(line1, "YES") == NULL) {
        snprintf(why, why_size, "CRC check did not pass");
        return TEMP_FAIL;
    }

    char *t_pos = strstr(line2, "t=");
    if (t_pos == NULL) {
        snprintf(why, why_size, "no t= value on line 2");
        return TEMP_FAIL;
    }

    char *end = NULL;
    errno = 0;
    long millidegrees = strtol(t_pos + 2, &end, 10);

    if (end == t_pos + 2 || errno == ERANGE) {
        snprintf(why, why_size, "t= value is not a whole number");
        return TEMP_FAIL;
    }
    while (*end == ' ' || *end == '\n' || *end == '\r') {
        end++;
    }
    if (*end != '\0') {
        snprintf(why, why_size, "t= value is not a whole number");
        return TEMP_FAIL;
    }

    *millideg= millidegrees;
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

#define TEMP_MIN_MILLIDEG (-30000) // -30 C
#define TEMP_MAX_MILLIDEG (50000) // +50 C

static int plausible(long millideg, char *why, size_t why_size)
{
    if (millideg < TEMP_MIN_MILLIDEG || millideg > TEMP_MAX_MILLIDEG) {
        snprintf(why, why_size, 
                "implausible reading %.3f C (outside of %.0f..%.0f C)",
                millideg / 1000.0,
                TEMP_MIN_MILLIDEG / 1000.0, TEMP_MAX_MILLIDEG / 1000.0);
        return 0;
    }
    return 1;
}
// ---------------------------------------------------------------------------
// 6. Retry-once-then-unavailable logic
// ---------------------------------------------------------------------------
// - Per DESIGN.md's failure-mode table: on a failed/implausible read, retry
//   once, then mark the reading unavailable rather than reporting a stale
//   or bogus value.
// - Decide how "unavailable" gets communicated downstream (a sentinel
//   value? a separate status field? whatever the storage layer/interface
//   expects to receive from this process).

static int take_attempt(const char *explicit_path, long *millideg, 
                        char *why, size_t why_size) {
    char path[512];

#ifdef TEMP_SIM
    (void)explicit_path;
    if (fgets(path, sizeof(path), stdin) == NULL) {
        return TEMP_END;
    }
    path[strcspn(path, "\n")] = '\0';
#else
    if (explicit_path != NULL) {
        snprintf(path, sizeof(path), "%s", explicit_path);
    }
    else if (find_sensor_path(path, sizeof(path)) != 0) {
        snprintf(why, why_size, "no DS18B20 (28-*) found under %s", W1_BASE_PATH);
        return TEMP_FAIL;
    }
#endif

    int result = read_temp(path, millideg, why, why_size);
    if (result == TEMP_OK && !plausible(*millideg, why, why_size)) {
        return TEMP_FAIL;
    }
    return result;
}

// ---------------------------------------------------------------------------
// 7. print_reading() - timestamped output
// ---------------------------------------------------------------------------
// - Same shape as door_sensor.c's print_reading(): get current time,
//   strftime it, print "<timestamp> Temp: <value>C" (or "<timestamp> Temp:
//   unavailable" per step 6). Flush stdout like door_sensor.c does.

void print_reading(int available, long millideg, const char *reason)
{
    time_t now = time(NULL);
    struct tm *current = localtime(&now);
    char timestamp[32] = "(time unavailable)";

    if (current != NULL) {
        strftime(timestamp, sizeof(timestamp), "%Y-%m-%d %H:%M:%S", current);
    }

    if (available) {
        printf("%s %s: %.3f C\n", timestamp, SOURCE_NAME, millideg/ 1000.0);
    } else {
        printf("%s %s: unavailable (%s)\n", timestamp, SOURCE_NAME, reason);
    }

    fflush(stdout);
}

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

static void hub_send(int available, long millideg)
{
    if (hub_fd < 0) {
        return; // no hub given
    }

    char value[24];
    if (available) {
        snprintf(value, sizeof(value), "%ld", millideg);
    } else {
        snprintf(value, sizeof(value), "UNAVAILABLE");
    }

    char msg[96];
    int len = snprintf(msg, sizeof(msg), "v1 %s %lu %lld %s reading \n", 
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
                
    }
    else if (hub_failing) {
        fprintf(stderr, "%s: hub reachable again\n", SOURCE_NAME);
        hub_failing = 0; 
    }
}

// ---------------------------------------------------------------------------
// 8. main()
// ---------------------------------------------------------------------------
// - Parse argv (see step 3's decision on what args this program takes).
// - Install signal handlers (step 2).
// - Resolve the w1_slave path once at startup (step 3) - or re-resolve on
//   each read if you want to tolerate the sensor being reconnected; decide
//   and note which.
// - Loop while running:
//     - Read + validate a sample (steps 4-6).
//     - print_reading() the result.
//     - Sleep before the next read.
//       IMPORTANT: DS18B20 needs ~750ms per conversion at default 12-bit
//       resolution (see CLAUDE.md Style section) - don't poll faster than
//       that or you'll read stale/incomplete conversions. DESIGN.md's
//       ~2-second interval already respects this, just don't shrink it
//       without re-checking the conversion-time math.
// - On shutdown (running == 0), print a "Temp sensor stopped" message,
//   same style as door_sensor.c, and return 0.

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
                // Simulated input ran out before the retry. Still report cycle as unavailable.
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

