// supervisor.c

#include <sys/types.h>

// Signal handler: stop the supervisor loop on SIGINT/SIGTERM.
static volatile sig_atomic_t running = 1;

void stop_program(int signal_number)
{
    (void)signal_number;
    running = 0;
}

#define MAX_CHILDREN 8

typedef struct {
    const char *name;        // short label for logging, e.g. "door"
    const char *path;        // executable to run
    char *const *argv;       // argv to exec it with
    pid_t pid;                // current pid, or -1 if not running
    int crash_count;          // consecutive crashes within the window below
    time_t last_start;        // when it was last (re)started
} child_t;

static child_t children[MAX_CHILDREN];
static int num_children = 0;

// fork + exec one sensor process; return its pid.
pid_t start_child(const char *path, char *const argv[])
{
}

// Record a crash/restart event in the log as a SENSOR_SUPERVISOR record.
void log_event(const char *name, const char *event)
{
}

// A child exited: log how it died, then restart it.
void handle_exit(pid_t pid, int status)
{
}

// On shutdown, signal every child and wait for them to exit.
void stop_children(void)
{
}

// Start the children, then wait for exits and restart until stopped.
int main(int argc, char *argv[])
{
}
