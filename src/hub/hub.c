#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>
#include <ctype.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>

#include "../store/storage.h"

/*
 * hub.c - first shared hub for the fridge monitor (sensor integration).
 *
 * Binds one Unix datagram socket and receives protocol v1 messages from
 * both sensor readers (DESIGN.md Section 2):
 *
 *     v1 <source> <seq> <unix_time> <value> <kind>
 *     v1 door-sim 2 1796870114 OPEN change
 *     v1 temp-sim 1 1796870120 4250 reading        (millidegrees C)
 *     v1 temp-sim 2 1796870122 UNAVAILABLE reading
 *
 * Every accepted message becomes one timestamped stdout line. Simulated
 * sources (door-sim, temp-sim) are also tagged [SIMULATED]. Malformed
 * messages go to stderr as "rejected" and the hub keeps running.
 *
 * Not here yet: storage, staleness timeouts, seq-gap reports. The hub
 * keeps no "current" state, so it cannot show an old reading as current.
 */

static volatile sig_atomic_t running = 1;
static int have_storage = 0;

static void stop_program(int signal_number)
{
    (void)signal_number;
    running = 0;
}

/* Largest valid message is well under 100 bytes. Anything that fills the
 * buffer is treated as too long rather than parsed truncated. */
#define MSG_BUF_SIZE 256
#define MAX_FIELDS   6

/* ------------------------------------------------------------------ */
/* Socket path handling                                                 */
/* ------------------------------------------------------------------ */

/* Decide whether we may bind at path. Never removes anything except a
 * stale socket file (one that no process is bound to any more):
 *   - nothing there            -> ok
 *   - not a socket (file, dir, symlink...) -> refuse, leave it alone
 *   - a socket a hub is bound to          -> refuse, leave it alone
 *   - a socket nobody is bound to         -> stale: remove, ok
 * Returns 0 if bind may go ahead, -1 if not (reason already printed). */
static int prepare_path(const struct sockaddr_un *addr)
{
    const char *path = addr->sun_path;
    struct stat st;

    if (lstat(path, &st) != 0) {
        if (errno == ENOENT)
            return 0;
        fprintf(stderr, "hub: cannot check %s: %s\n", path, strerror(errno));
        return -1;
    }

    if (!S_ISSOCK(st.st_mode)) {
        fprintf(stderr, "hub: %s exists and is not a socket; leaving it alone\n",
                path);
        return -1;
    }

    /* A datagram connect() succeeds only if some process is bound to
     * the path; a leftover file from a killed hub gives ECONNREFUSED. */
    int probe = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (probe < 0) {
        perror("hub: cannot create probe socket");
        return -1;
    }

    int connected = connect(probe, (const struct sockaddr *)addr,
                            sizeof(*addr));
    int err = errno;
    close(probe);

    if (connected == 0) {
        fprintf(stderr, "hub: another hub is already listening on %s; "
                        "leaving it alone\n", path);
        return -1;
    }
    if (err != ECONNREFUSED) {
        fprintf(stderr, "hub: cannot tell whether %s is in use (%s); "
                        "leaving it alone\n", path, strerror(err));
        return -1;
    }

    if (unlink(path) != 0) {
        fprintf(stderr, "hub: cannot remove stale socket %s: %s\n",
                path, strerror(errno));
        return -1;
    }
    fprintf(stderr, "hub: removed stale socket %s\n", path);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Message parsing                                                      */
/* ------------------------------------------------------------------ */

static int is_unsigned(const char *s)
{
    if (*s == '\0')
        return 0;
    for (; *s != '\0'; s++)
        if (!isdigit((unsigned char)*s))
            return 0;
    return 1;
}

static int is_signed(const char *s)
{
    return is_unsigned(*s == '-' ? s + 1 : s);
}

static int one_of(const char *s, const char *a, const char *b, const char *c)
{
    return strcmp(s, a) == 0 || strcmp(s, b) == 0 ||
           (c != NULL && strcmp(s, c) == 0);
}

/* Splits msg in place on single spaces. Returns the field count, or -1
 * if there are more than MAX_FIELDS or an empty field. */
static int split_fields(char *msg, char *field[MAX_FIELDS])
{
    int count = 0;
    char *start = msg;

    for (char *p = msg; ; p++) {
        if (*p == ' ' || *p == '\0') {
            int end = (*p == '\0');

            if (p == start || count == MAX_FIELDS)
                return -1;
            *p = '\0';
            field[count++] = start;
            start = p + 1;
            if (end)
                break;
        }
    }
    return count;
}

static void print_event(const char *source, const char *seq,
                        const char *text)
{
    time_t now = time(NULL);
    struct tm *current = localtime(&now);
    char timestamp[32] = "(time unavailable)";
    size_t len = strlen(source);
    int simulated = len > 4 && strcmp(source + len - 4, "-sim") == 0;

    if (current != NULL)
        strftime(timestamp, sizeof(timestamp), "%Y-%m-%d %H:%M:%S", current);

    printf("%s hub: %s%s #%s %s\n", timestamp,
           simulated ? "[SIMULATED] " : "", source, seq, text);
    fflush(stdout);
}

/* Checks one message and prints it. Returns NULL if accepted, otherwise a
 * short reason for the rejection. msg must be NUL-terminated. */
static const char *handle_message(char *msg)
{
    size_t len = strlen(msg);

    if (len > 0 && msg[len - 1] == '\n')
        msg[--len] = '\0';
    for (size_t i = 0; i < len; i++)
        if (!isprint((unsigned char)msg[i]))
            return "non-printable byte";

    char *field[MAX_FIELDS];
    if (split_fields(msg, field) != MAX_FIELDS)
        return "expected 6 space-separated fields";

    const char *version = field[0], *source = field[1], *seq = field[2],
               *sent = field[3], *value = field[4], *kind = field[5];

    if (strcmp(version, "v1") != 0)
        return "unknown protocol version";
    if (!is_unsigned(seq) || !is_unsigned(sent))
        return "seq and unix_time must be whole numbers";

    char text[64];
    enum sensor_type stype;

    if (one_of(source, "door", "door-sim", NULL)) {
        if (!one_of(value, "CLOSED", "OPEN", "UNKNOWN"))
            return "bad door state";
        if (!one_of(kind, "change", "heartbeat", NULL))
            return "bad door kind";
        snprintf(text, sizeof(text), "%s %s", value, kind);
        stype = SENSOR_DOOR;
    } else if (one_of(source, "temp", "temp-sim", NULL)) {
        if (strcmp(kind, "reading") != 0)
            return "bad temp kind";
        if (strcmp(value, "UNAVAILABLE") == 0) {
            snprintf(text, sizeof(text), "UNAVAILABLE");
        } else {
            if (!is_signed(value))
                return "bad temp value";
            errno = 0;
            long millideg = strtol(value, NULL, 10);
            if (errno == ERANGE)
                return "temp value out of range";
            snprintf(text, sizeof(text), "%.3f C", millideg / 1000.0);
        }
        stype = SENSOR_TEMP;
    } else {
        return "unknown source";
    }

    if (have_storage) {
        uint64_t event_time = (uint64_t)strtoull(sent, NULL, 10);
        if (storage_append(stype, event_time, text) != 0)
            fprintf(stderr, "hub: storage_append failed (%s); continuing\n",
                    strerror(errno));
        else if (storage_flush() != 0)
            fprintf(stderr, "hub: storage_flush failed (%s); continuing\n",
                    strerror(errno));
    }

    print_event(source, seq, text);
    return NULL;
}

/* ------------------------------------------------------------------ */
/* main                                                                 */
/* ------------------------------------------------------------------ */

int main(int argc, char *argv[])
{
    if (argc != 2 && argc != 3) {
        fprintf(stderr, "Usage: %s /path/to/hub.sock [/path/to/storage.log]\n",
                argv[0]);
        return 1;
    }

    if (argc == 3) {
        if (storage_open(argv[2]) == 0) {
            have_storage = 1;
        } else {
            fprintf(stderr,
                    "hub: could not open storage log %s: %s "
                    "(continuing without storage)\n",
                    argv[2], strerror(errno));
        }
    }

    const char *path = argv[1];
    struct sockaddr_un addr;

    if (strlen(path) >= sizeof(addr.sun_path)) {
        fprintf(stderr, "hub: socket path too long: %s\n", path);
        return 1;
    }
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, path, strlen(path) + 1);

    if (prepare_path(&addr) < 0)
        return 1;

    int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (fd < 0) {
        perror("hub: cannot create socket");
        return 1;
    }
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        fprintf(stderr, "hub: cannot bind %s: %s\n", path, strerror(errno));
        close(fd);
        return 1;
    }

    /* Remember which file we created, so shutdown removes only ours and
     * never a socket another hub put there after us. */
    struct stat ours;
    int have_ours = lstat(path, &ours) == 0;

    /* No SA_RESTART: a signal must interrupt the blocking recv(). */
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_handler = stop_program;
    sigemptyset(&action.sa_mask);
    sigaction(SIGINT, &action, NULL);
    sigaction(SIGTERM, &action, NULL);

    fprintf(stderr, "hub: listening on %s\n", path);

    while (running) {
        char msg[MSG_BUF_SIZE];
        ssize_t n = recv(fd, msg, sizeof(msg) - 1, 0);

        if (n < 0) {
            if (errno == EINTR)
                continue;           /* loop re-checks running */
            perror("hub: recv failed");
            break;
        }
        msg[n] = '\0';

        char raw[MSG_BUF_SIZE];
        memcpy(raw, msg, (size_t)n + 1);
        raw[strcspn(raw, "\n")] = '\0';

        const char *why = ((size_t)n >= sizeof(msg) - 1)
                              ? "message too long"
                              : handle_message(msg);
        if (why != NULL) {
            for (char *c = raw; *c != '\0'; c++)
                if (!isprint((unsigned char)*c))
                    *c = '?';
            fprintf(stderr, "hub: rejected (%s): %s\n", why, raw);
        }
    }

    close(fd);
    storage_close();

    struct stat now;
    if (have_ours && lstat(path, &now) == 0 &&
        now.st_dev == ours.st_dev && now.st_ino == ours.st_ino)
        unlink(path);

    fprintf(stderr, "Hub stopped\n");
    return 0;
}
