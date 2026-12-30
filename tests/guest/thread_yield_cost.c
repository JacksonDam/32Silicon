// sdk: 10.6
// framework: Carbon
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/sysctl.h>

/* A yield is for the other cooperative threads. When none is ready it returns at once and leaves the processor to nobody:
   programs yield several times a frame, and on a busy Mac they would lose a turn each time. */

static mach_timebase_info_data_t base;
static volatile int stop;

static double now(void) { return (double)mach_absolute_time() * base.numer / base.denom / 1e6; }

static void *work(void *unused)
{
    (void)unused;
    while (!stop) {}
    return NULL;
}

static int by_value(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

/* the third shortest of nine times, each for up to 4000 yields: the busy threads take a turn from some of them */
static const char *measure(void)
{
    double took[9];
    for (int k = 0; k < 9; ++k) {
        double from = now();
        took[k] = 0;
        for (int n = 0; n < 4000 && took[k] < 30; ++n) {
            YieldToAnyThread();
            took[k] = now() - from;
        }
    }
    qsort(took, 9, sizeof(double), by_value);
    return took[2] < 3.5 ? "at once" : "late";
}

static voidPtr cooperative(void *turns)
{
    for (int k = 0; k < 3; ++k) {
        ++*(int *)turns;
        YieldToAnyThread();
    }
    return NULL;
}

int main(void)
{
    mach_timebase_info(&base);
    int cores = 0, turns = 0;
    size_t size = sizeof(cores);
    sysctlbyname("hw.logicalcpu", &cores, &size, NULL, 0);
    if (cores < 1) cores = 8;
    if (cores > 64) cores = 64;
    pthread_t busy[128];
    for (int k = 0; k < cores * 2; ++k) pthread_create(&busy[k], NULL, work, NULL);
    const char *alone = measure();
    ThreadID id;
    NewThread(kCooperativeThread, cooperative, &turns, 0, 0, NULL, &id);
    for (int k = 0; k < 5; ++k) YieldToAnyThread();
    const char *after = measure();
    stop = 1;
    for (int k = 0; k < cores * 2; ++k) pthread_join(busy[k], NULL);
    printf("alone: %s\n", alone);
    printf("the thread ran %d times\n", turns);
    printf("after it: %s\n", after);
    return 0;
}
