// interface.c - minimal read-only text menu over the storage log
// (DESIGN.md: "check the current readings, recent events, and saved
// information"). This only reads the log file directly - it has no
// live connection to the running sensors/hub/supervisor, so "current"
// here means "most recently logged", not "as of right now."

#include "../store/storage.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#define MAX_HISTORY 500

typedef struct {
    uint64_t timestamp;
    enum sensor_type sensor;
    char payload[256];
} record_t;

static record_t history[MAX_HISTORY];
static int history_count = 0;
static int history_total = 0;

static void collect(uint64_t timestamp, enum sensor_type sensor,
                     const char *payload, void *user_data)
{
    (void)user_data;
    history_total++;

    if (history_count == MAX_HISTORY) {
        memmove(&history[0], &history[1], sizeof(record_t) * (MAX_HISTORY - 1));
        history_count--;
    }
    history[history_count].timestamp = timestamp;
    history[history_count].sensor = sensor;
    snprintf(history[history_count].payload, sizeof(history[history_count].payload),
             "%s", payload);
    history_count++;
}

static const char *sensor_name(enum sensor_type sensor)
{
    switch (sensor) {
    case SENSOR_DOOR:       return "door";
    case SENSOR_TEMP:       return "temp";
    case SENSOR_SUPERVISOR: return "event";
    }
    return "?";
}

static void print_record(const record_t *r)
{
    char timebuf[32];
    time_t t = (time_t)r->timestamp;
    struct tm *local = localtime(&t);
    if (local != NULL) {
        strftime(timebuf, sizeof(timebuf), "%Y-%m-%d %H:%M:%S", local);
    } else {
        snprintf(timebuf, sizeof(timebuf), "(unknown time)");
    }
    printf("%s  %-6s  %s\n", timebuf, sensor_name(r->sensor), r->payload);
}

static void show_latest(enum sensor_type sensor)
{
    for (int i = history_count - 1; i >= 0; i--) {
        if (history[i].sensor == sensor) {
            print_record(&history[i]);
            return;
        }
    }
    printf("(no %s records in the log yet)\n", sensor_name(sensor));
}

static void show_recent_events(int count)
{
    int shown = 0;
    for (int i = history_count - 1; i >= 0 && shown < count; i--) {
        if (history[i].sensor == SENSOR_SUPERVISOR) {
            print_record(&history[i]);
            shown++;
        }
    }
    if (shown == 0) {
        printf("(no supervisor events in the log yet)\n");
    }
}

static void show_all_recent(int count)
{
    int start = history_count - count;
    if (start < 0) {
        start = 0;
    }
    for (int i = start; i < history_count; i++) {
        print_record(&history[i]);
    }
}

int main(int argc, char *argv[])
{
    if (argc != 2) {
        fprintf(stderr, "Usage: %s /path/to/storage.log\n", argv[0]);
        return 1;
    }

    if (storage_for_each(argv[1], collect, NULL) != 0) {
        fprintf(stderr, "interface: could not read %s\n", argv[1]);
        return 1;
    }

    printf("Loaded %d record(s) from %s", history_total, argv[1]);
    if (history_total > history_count) {
        printf(" (showing the most recent %d)", history_count);
    }
    printf("\n");

    for (;;) {
        printf("\n"
               "1) Latest logged door state\n"
               "2) Latest logged temperature\n"
               "3) Recent events (crashes/restarts)\n"
               "4) All recent activity\n"
               "5) Quit\n"
               "> ");

        int choice;
        if (scanf("%d", &choice) != 1) {
            break;   // EOF or bad input - exit cleanly
        }

        switch (choice) {
        case 1: show_latest(SENSOR_DOOR); break;
        case 2: show_latest(SENSOR_TEMP); break;
        case 3: show_recent_events(10); break;
        case 4: show_all_recent(20); break;
        case 5: return 0;
        default: printf("Not a valid option.\n"); break;
        }
    }

    return 0;
}
