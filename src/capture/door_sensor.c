#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>

/*
 * Two builds share this file:
 *   door_sensor      - real reed switch through libgpiod 2.x
 *   door_sensor_sim  - built with -DDOOR_SIM, reads samples from stdin
 * Only the input functions differ. Debouncing, printing and hub events
 * are the same code in both builds.
 */
#ifndef DOOR_SIM
#include <gpiod.h>
#endif

#ifdef DOOR_SIM
#define SOURCE_NAME "door-sim"
#define PRINT_TAG   " [SIMULATED]"
#else
#define SOURCE_NAME "door"
#define PRINT_TAG   ""
#endif

/* Debounced door states. UNKNOWN means we have no trustworthy reading
 * right now: not debounced yet, or the last read failed. */
#define DOOR_UNKNOWN -1
#define DOOR_OPEN     0
#define DOOR_CLOSED   1

/* Extra results from door_input_read() besides DOOR_OPEN/DOOR_CLOSED. */
#define READ_ERROR   -2
#define READ_END     -3   /* simulated input only: stdin reached EOF */

/* Re-send the current state this often. A hub that just (re)started
 * learns the state within this time, and a hub that stops hearing from
 * us can treat the door as stale (DESIGN.md Section 3). */
#define HEARTBEAT_SECONDS 2.0

static volatile sig_atomic_t running = 1;

void stop_program(int signal_number)
{
    (void)signal_number;
    running = 0;
}

static const char *state_name(int state)
{
    if (state == DOOR_CLOSED)
        return "CLOSED";
    if (state == DOOR_OPEN)
        return "OPEN";
    return "UNKNOWN";
}

void print_reading(int state)
{
    time_t now = time(NULL);
    struct tm *current = localtime(&now);

    if (current == NULL) {
        return;
    }

    char timestamp[32];

    strftime(timestamp, sizeof(timestamp),
             "%Y-%m-%d %H:%M:%S", current);

    printf("%s Door%s: %s\n", timestamp, PRINT_TAG, state_name(state));

    fflush(stdout);
}

/* ------------------------------------------------------------------ */
/* Input: simulated                                                    */
/* ------------------------------------------------------------------ */
#ifdef DOOR_SIM

/* One sample per line on stdin: CLOSED, OPEN, or ERROR. Any other line
 * also counts as a failed read. EOF ends the run cleanly. */
static int door_input_read(void)
{
    char line[32];

    if (fgets(line, sizeof(line), stdin) == NULL)
        return READ_END;

    line[strcspn(line, "\r\n")] = '\0';

    if (strcmp(line, "CLOSED") == 0)
        return DOOR_CLOSED;
    if (strcmp(line, "OPEN") == 0)
        return DOOR_OPEN;
    return READ_ERROR;
}

static void door_input_close(void)
{
}

/* ------------------------------------------------------------------ */
/* Input: real GPIO (libgpiod 2.x)                                     */
/* ------------------------------------------------------------------ */
#else

static struct gpiod_chip *chip;
static struct gpiod_line_settings *settings;
static struct gpiod_line_config *config;
static struct gpiod_request_config *request_config;
static struct gpiod_line_request *request;
static unsigned int pin;

static void door_input_close(void)
{
    if (request != NULL)
        gpiod_line_request_release(request);

    if (request_config != NULL)
        gpiod_request_config_free(request_config);

    if (config != NULL)
        gpiod_line_config_free(config);

    if (settings != NULL)
        gpiod_line_settings_free(settings);

    if (chip != NULL)
        gpiod_chip_close(chip);
}

static int door_input_open(const char *chip_path, unsigned int line)
{
    pin = line;

    chip = gpiod_chip_open(chip_path);

    if (chip == NULL) {
        perror("Cannot open GPIO chip");
        return -1;
    }

    settings = gpiod_line_settings_new();
    config = gpiod_line_config_new();
    request_config = gpiod_request_config_new();

    if (settings == NULL || config == NULL ||
        request_config == NULL) {
        fprintf(stderr, "GPIO setup failed\n");
        return -1;
    }

    gpiod_line_settings_set_direction(
        settings, GPIOD_LINE_DIRECTION_INPUT);

    gpiod_line_settings_set_bias(
        settings, GPIOD_LINE_BIAS_PULL_UP);

    gpiod_line_settings_set_active_low(settings, true);

    if (gpiod_line_config_add_line_settings(
            config, &pin, 1, settings) < 0) {
        fprintf(stderr, "Line configuration failed\n");
        return -1;
    }

    gpiod_request_config_set_consumer(
        request_config, "fridge-door");

    request = gpiod_chip_request_lines(
        chip, request_config, config);

    if (request == NULL) {
        perror("Cannot request GPIO line");
        return -1;
    }

    return 0;
}

static int door_input_read(void)
{
    enum gpiod_line_value value =
        gpiod_line_request_get_value(request, pin);

    if (value == GPIOD_LINE_VALUE_ERROR)
        return READ_ERROR;

    /* active-low is set, so ACTIVE means the magnet is near: closed */
    if (value == GPIOD_LINE_VALUE_ACTIVE)
        return DOOR_CLOSED;
    return DOOR_OPEN;
}

#endif

/* ------------------------------------------------------------------ */
/* Hub events (optional, proposed protocol v1 - see DESIGN.md)         */
/* ------------------------------------------------------------------ */

static int hub_fd = -1;
static struct sockaddr_un hub_addr;
static unsigned long hub_seq = 0;
static int hub_failing = 0;
static int hub_last_errno = 0;

static int hub_open(const char *path)
{
    size_t len = strlen(path);

    if (len >= sizeof(hub_addr.sun_path)) {
        fprintf(stderr, "Hub socket path too long: %s\n", path);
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

/* Send one datagram to the hub, if a hub path was given. Never blocks
 * and never exits: a missing or restarting hub, or a full hub queue,
 * only loses this message (the hub sees the gap in seq). A stopped hub
 * loses nothing until its queue fills; queued messages arrive late. Logs only when the hub's status
 * changes, so a missing hub doesn't flood stderr. */
static void hub_send(int state, const char *kind)
{
    if (hub_fd < 0)
        return;

    char msg[96];
    int len = snprintf(msg, sizeof(msg), "v1 %s %lu %lld %s %s\n",
                       SOURCE_NAME, ++hub_seq, (long long)time(NULL),
                       state_name(state), kind);

    if (sendto(hub_fd, msg, (size_t)len, MSG_DONTWAIT,
               (struct sockaddr *)&hub_addr, sizeof(hub_addr)) < 0) {
        int err = errno;

        if (!hub_failing || err != hub_last_errno)
            fprintf(stderr, "Hub unavailable (%s), continuing without it\n",
                    strerror(err));

        hub_failing = 1;
        hub_last_errno = err;
    } else if (hub_failing) {
        fprintf(stderr, "Hub reachable again\n");
        hub_failing = 0;
    }
}

/* Heartbeat scheduling uses the monotonic clock so a wall-clock jump
 * (NTP sync on the Pi after boot) can't skip or bunch heartbeats. */
static double monotonic_seconds(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static void report_change(int state)
{
    print_reading(state);
    hub_send(state, "change");
}

int main(int argc, char *argv[])
{
    const char *hub_path = NULL;

#ifdef DOOR_SIM
    if (argc > 2) {
        fprintf(stderr,
                "Usage: %s [hub_socket_path]\n"
                "Reads one sample per line from stdin: CLOSED, OPEN, ERROR\n",
                argv[0]);
        return 1;
    }

    if (argc == 2)
        hub_path = argv[1];
#else
    if (argc != 3 && argc != 4) {
        fprintf(stderr,
                "Usage: %s /dev/gpiochip0 17 [hub_socket_path]\n",
                argv[0]);
        return 1;
    }

    if (argc == 4)
        hub_path = argv[3];
#endif

    signal(SIGINT, stop_program);
    signal(SIGTERM, stop_program);

#ifndef DOOR_SIM
    if (door_input_open(argv[1], (unsigned int)atoi(argv[2])) < 0) {
        door_input_close();
        return 1;
    }
#endif

    if (hub_path != NULL && hub_open(hub_path) < 0) {
        door_input_close();
        return 1;
    }

    int previous = DOOR_UNKNOWN;
    int stable = DOOR_UNKNOWN;
    int count = 0;
    int read_failing = 0;
    double next_heartbeat = monotonic_seconds() + HEARTBEAT_SECONDS;

#ifdef DOOR_SIM
    printf("Door sensor started (SIMULATED input from stdin)\n");
#else
    printf("Door sensor started\n");
#endif
    fflush(stdout);

    while (running) {
        int sample = door_input_read();

        if (sample == READ_END)
            break;

        if (sample == READ_ERROR) {
            if (!read_failing)
                fprintf(stderr, "Sensor read failed\n");
            read_failing = 1;

            /* Never let an old state pass as current: forget the
             * debounce history and report UNKNOWN (heartbeats carry
             * it too) until three good samples agree again. */
            previous = DOOR_UNKNOWN;
            count = 0;

            if (stable != DOOR_UNKNOWN) {
                stable = DOOR_UNKNOWN;
                report_change(stable);
            }
        } else {
            read_failing = 0;

            if (sample == previous) {
                count++;
            } else {
                previous = sample;
                count = 1;
            }

            /* Three matching samples (~150 ms at 50 ms polling) before
             * reporting a change: filters reed-switch bounce. */
            if (count >= 3 && stable != sample) {
                stable = sample;
                report_change(stable);
            }
        }

        double now = monotonic_seconds();

        if (now >= next_heartbeat) {
            hub_send(stable, "heartbeat");
            next_heartbeat = now + HEARTBEAT_SECONDS;
        }

        usleep(50000);
    }

    door_input_close();

    if (hub_fd >= 0)
        close(hub_fd);

    printf("Door sensor stopped\n");
    return 0;
}
