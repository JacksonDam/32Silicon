// While a launch record is kept, signals end a program as they do without one: a signal that was ignored for a while
// ends it again, also in its children, and SIGABRT does whoever sends it. A program that handles its timer goes on, and
// the record names its real end.
#include <crt_externs.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

static volatile int ticks;
static pthread_t first;

static void tick(int sig)
{
    (void)sig;
    ++ticks;
}

static void show(const char *what, int status)
{
    if (WIFSIGNALED(status)) printf("%s: signal %d\n", what, WTERMSIG(status));
    else printf("%s: exit %d\n", what, WEXITSTATUS(status));
    fflush(stdout);
}

static void break_pipe(void)
{
    int ends[2];
    if (pipe(ends)) return;
    close(ends[0]);
    write(ends[1], "x", 1);
}

static void *kill_first(void *unused)
{
    usleep(100000);
    pthread_kill(first, SIGABRT);
    sleep(20);
    return unused;
}

static void in_children(void)
{
    int status = 0;
    pid_t pid = fork();
    if (!pid) {
        signal(SIGPIPE, SIG_DFL);
        break_pipe();
        _exit(7);
    }
    waitpid(pid, &status, 0);
    show("  its child", status);
    pid = fork();
    if (!pid) {
        signal(SIGPIPE, SIG_DFL);
        execl("/bin/sh", "sh", "-c", "kill -PIPE $$; exit 8", (char *)NULL);
        _exit(9);
    }
    waitpid(pid, &status, 0);
    show("  the shell it starts", status);
}

static int child(const char *how)
{
    if (!strcmp(how, "timer")) {
        signal(SIGALRM, tick);
        ualarm(20000, 20000);
        while (ticks < 3) usleep(1000);
        ualarm(0, 0);
        _exit(4);
    }
    if (!strcmp(how, "ignored pipe")) {
        signal(SIGPIPE, SIG_IGN);
        break_pipe();
        _exit(5);
    }
    if (!strcmp(how, "pipe")) {
        signal(SIGPIPE, SIG_IGN);
        break_pipe();
        in_children();
        signal(SIGPIPE, SIG_DFL);
        break_pipe();
    }
    if (!strcmp(how, "handled, then default")) {
        signal(SIGTERM, SIG_IGN);
        signal(SIGTERM, tick);
        signal(SIGTERM, SIG_DFL);
        if (!fork()) {
            usleep(200000);
            kill(getppid(), SIGTERM);
            _exit(0);
        }
        sleep(5);
    }
    if (!strcmp(how, "abort from a thread")) {
        pthread_t thread;
        first = pthread_self();
        pthread_create(&thread, NULL, kill_first, NULL);
        sleep(5);
    }
    if (!strcmp(how, "abort from a child")) {
        if (!fork()) {
            kill(getppid(), SIGABRT);
            _exit(0);
        }
        sleep(5);
    }
    _exit(6);
}

static void run(const char *program, const char *how, const char *record)
{
    char setting[1100], *environment[256];
    int count = 0;
    for (char **e = *_NSGetEnviron(); *e && count < 254; ++e)
        if (strncmp(*e, "S32_RECORD", 10)) environment[count++] = *e;
    snprintf(setting, sizeof(setting), "S32_RECORD=%s", record);
    environment[count++] = setting;
    environment[count] = NULL;
    char *arguments[] = {(char *)program, (char *)how, NULL};
    pid_t pid = 0;
    int status = 0;
    unlink(record);
    if (posix_spawn(&pid, program, NULL, NULL, arguments, environment) != 0) return;
    waitpid(pid, &status, 0);
    show(how, status);
    if (!strcmp(how, "abort from a child")) return; /* so early that there may be no record */
    char text[65536] = "";
    FILE *f = fopen(record, "r");
    if (f) {
        text[fread(text, 1, sizeof(text) - 1, f)] = 0;
        fclose(f);
    }
    const char *end = strstr(text, "\"exit\": ");
    printf("  %s", end ? end : "no record\n");
    fflush(stdout);
}

int main(int argc, char **argv)
{
    if (argc > 1) return child(argv[1]);
    char record[1024];
    snprintf(record, sizeof(record), "%s/record_signals.%d.json", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp", (int)getpid());
    run(argv[0], "timer", record);
    run(argv[0], "ignored pipe", record);
    run(argv[0], "pipe", record);
    run(argv[0], "handled, then default", record);
    run(argv[0], "abort from a thread", record);
    run(argv[0], "abort from a child", record);
    unlink(record);
    return 0;
}
