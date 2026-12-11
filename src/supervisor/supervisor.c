// supervisor.c

#include <sys/types.h>
#include <sys/wait.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <time.h>

#include "../store/storage.h"

static volatile sig_atomic_t running = 1;

// Signal handler: stop the supervisor loop on SIGINT/SIGTERM.
void stop_program(int signal_number)
{
    (void)signal_number;
    running = 0;
}

#define MAX_CHILDREN 8

typedef struct {
    const char *name;        // label for logging
    const char *path;        // executable to run
    char *const *argv;
    pid_t pid;                // current pid or -1 if not running
    int crash_count;          // consecutive crashes within the window below
    time_t last_start;        // when it was last started/restarted
} child_t;

static child_t children[MAX_CHILDREN];
static int num_children = 0;

// fork + exec one sensor process; return its pid.
pid_t start_child(const char *path, char *const argv[])
{
   pid_t pid = fork();
    if (pid < 0) {
        fprintf(stderr, "supervisor: fork failed for %s: %s\n", path, strerror(errno));
        return -1;
    }
    if (pid == 0) {
        execv(path, argv);
        // only reached if execv failed
        fprintf(stderr, "supervisor: exec failed for %s: %s\n", path, strerror(errno));
        _exit(127);
    }
    return pid;
}

// Record a crash/restart event in the log as a SENSOR_SUPERVISOR record.
void log_event(const char *name, const char *event)
{
    char payload[128];
    snprintf(payload, sizeof(payload), "%s %s", name, event);

    if (storage_append(SENSOR_SUPERVISOR, (uint64_t)time(NULL), payload) != 0) {
        fprintf(stderr, "supervisor: failed to log event for %s\n", name);
    }
    storage_flush();   // crash/restart events are exactly the "important,
}

// A child exited: log how it died, then restart it.
void handle_exit(pid_t pid, int status)
{
    child_t *child = NULL;
    for (int i = 0; i < num_children; i++) {
        if (children[i].pid == pid) {
            child = &children[i];
            break;
        }
    }
    if (child == NULL) {
        return;   // not one of ours
    }

    char reason[64];
    if (WIFEXITED(status)) {
        snprintf(reason, sizeof(reason), "exited with code %d", WEXITSTATUS(status));
    } else if (WIFSIGNALED(status)) {
        snprintf(reason, sizeof(reason), "killed by signal %d", WTERMSIG(status));
    } else {
        snprintf(reason, sizeof(reason), "exited (unknown reason)");
    }

    fprintf(stderr, "supervisor: %s %s\n", child->name, reason);
    log_event(child->name, reason);
    child->pid = -1;

    if (!running) {
        return;   // shutting down - don't restart
    }

    // Restart-storm guard: 5+ crashes inside 10 seconds means something
    // is fundamentally broken, not a one-off - stop instead of spinning.
    time_t now = time(NULL);
    if (now - child->last_start < 10) {
        child->crash_count++;
    } else {
        child->crash_count = 1;
    }
    if (child->crash_count >= 5) {
        fprintf(stderr, "supervisor: %s crashed %d times in 10s - giving up\n",
                child->name, child->crash_count);
        log_event(child->name, "gave up restarting (crash loop)");
        return;
    }

    pid_t new_pid = start_child(child->path, child->argv);
    if (new_pid > 0) {
        child->pid = new_pid;
        child->last_start = now;
        fprintf(stderr, "supervisor: restarted %s (pid %d)\n", child->name, (int)new_pid);
        log_event(child->name, "restarted");
    }
}

// On shutdown, signal every child and wait for them to exit.
void stop_children(void)
{
    for (int i = 0; i < num_children; i++) {
        if (children[i].pid > 0) {
            kill(children[i].pid, SIGTERM);
        }
    }
    for (int i = 0; i < num_children; i++) {
        if (children[i].pid > 0) {
            waitpid(children[i].pid, NULL, 0);
        }
    }
}

// Start the children, then wait for exits and restart until stopped.
int main(int argc, char *argv[])
{
    if (argc != 3) {
        fprintf(stderr, "Usage: %s /path/to/storage.log /path/to/hub.sock\n", argv[0]);
        return 1;
    }

    char *storage_path = argv[1];
    char *hub_sock = argv[2];

    if (storage_open(storage_path) != 0) {
        fprintf(stderr, "supervisor: could not open storage log %s\n", storage_path);
        return 1;
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = stop_program;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    // Same combined log for the hub (door/temp readings) and the
    // supervisor (crash/restart events): one file, one source of truth.
    char *hub_argv[] = { (char *)"./hub", hub_sock, storage_path, NULL };
    char *door_argv[] = { (char *)"./door_sensor", (char *)"/dev/gpiochip0", (char *)"17", hub_sock, NULL };
    char *temp_argv[] = { (char *)"./temp_sensor", (char *)"--hub", hub_sock, NULL };

    // Hub first, so its socket is bound before door/temp try to send to
    // it. Sends before that point aren't lost silently either way - both
    // readers log a warning and keep running without the hub.
    children[num_children++] = (child_t){ "hub", "./hub", hub_argv, -1, 0, 0 };
    children[num_children++] = (child_t){ "door", "./door_sensor", door_argv, -1, 0, 0 };
    children[num_children++] = (child_t){ "temp", "./temp_sensor", temp_argv, -1, 0, 0 };

    for (int i = 0; i < num_children; i++) {
        children[i].pid = start_child(children[i].path, children[i].argv);
        children[i].last_start = time(NULL);
        fprintf(stderr, "supervisor: started %s (pid %d)\n", children[i].name, (int)children[i].pid);
        if (i == 0)
            usleep(150000);   // give the hub a moment to bind its socket
    }

    while (running) {
        int status;
        pid_t pid = waitpid(-1, &status, 0);
        if (pid < 0) {
            if (errno == EINTR) continue;
            break;   // ECHILD (no children left) or a real error
        }
        handle_exit(pid, status);
    }

    fprintf(stderr, "supervisor: shutting down\n");
    stop_children();
    storage_close();
    return 0;
}