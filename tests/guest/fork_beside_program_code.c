// A fork does not wait for another thread's code in pthread_once or at the program's end.
#include <mach/mach_time.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

static volatile int inside, leave, ran;
static pthread_once_t slow = PTHREAD_ONCE_INIT, quick = PTHREAD_ONCE_INIT;

static double now(void)
{
    static mach_timebase_info_data_t base;
    if (!base.denom) mach_timebase_info(&base);
    return (double)mach_absolute_time() * base.numer / base.denom / 1e6;
}

static void stay_here(void)
{
    inside = 1;
    while (!leave) usleep(1000);
}

static void note(void) { ++ran; }

/* the fastest of a few, for a busy Mac */
static void forks(const char *where)
{
    double least = 1e9;
    int right = 0;
    while (!inside) usleep(1000);
    for (int k = 0; k < 8; ++k) {
        int status = 0, done = 0;
        double from = now();
        pid_t child = fork();
        if (!child) {
            pthread_once(&quick, note);
            _exit(!atexit(note) && ran == 1 ? 7 : 1);
        }
        double took = now() - from;
        if (took < least) least = took;
        for (int n = 0; n < 2000 && !(done = waitpid(child, &status, WNOHANG)); ++n) usleep(5000);
        if (!done) {
            kill(child, SIGKILL);
            waitpid(child, &status, 0);
        }
        right += done && WIFEXITED(status) && WEXITSTATUS(status) == 7;
    }
    printf("%s: %s, children right %d\n", where, least < 200 ? "at once" : "late", right);
}

static void *in_once(void *unused)
{
    pthread_once(&slow, stay_here);
    return NULL;
}

static void *at_end(void *unused)
{
    forks("at the end");
    leave = 1;
    return NULL;
}

static void last(void)
{
    pthread_t thread;
    inside = leave = 0;
    pthread_create(&thread, NULL, at_end, NULL);
    stay_here();
    pthread_join(thread, NULL);
}

int main(void)
{
    pthread_t thread;
    setvbuf(stdout, NULL, _IONBF, 0);
    pthread_create(&thread, NULL, in_once, NULL);
    forks("in pthread_once");
    leave = 1;
    pthread_join(thread, NULL);
    atexit(last);
    return 0;
}
