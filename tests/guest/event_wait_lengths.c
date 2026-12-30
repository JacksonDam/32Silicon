// sdk: 10.6
// framework: Carbon
#include <Carbon/Carbon.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

/* A wait for an event that doesn't come ends soon after its time. Games that ask with a timeout several times a frame depend on it. */

static mach_timebase_info_data_t base;

static double now(void) { return (double)mach_absolute_time() * base.numer / base.denom / 1000; }

static int by_value(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static void rest(int how, double us)
{
    EventRef event;
    EventRecord record;
    if (how == 0 && ReceiveNextEvent(0, NULL, us / 1e6, true, &event) == noErr) ReleaseEvent(event);
    if (how == 1) RunCurrentEventLoop(us / 1e6);
    if (how == 2) WaitNextEvent(everyEvent, &record, 1, NULL);
}

static void measure(const char *name, int how, double us)
{
    double took[31], end = now() + 10e6;
    int late = 1, early = 0, count = us > 4000 ? 15 : 31;
    while (late && now() < end) { /* other programs may hold it up for a while, a second thread above all, but not every time */
        for (int k = 0; k < count; ++k) {
            double start = now();
            rest(how, us);
            took[k] = now() - start;
        }
        qsort(took, count, sizeof(took[0]), by_value);
        early = took[count / 2] < us * 0.9;
        late = took[count / 3] > us * 1.25;
        if (late) usleep(20000);
    }
    printf("%s %.0f: %s\n", name, us, early ? "too early" : late ? "late" : "soon after");
}

static void *other(void *unused)
{
    (void)unused;
    measure("another thread, ReceiveNextEvent", 0, 1000);
    measure("another thread, ReceiveNextEvent", 0, 8000);
    return NULL;
}

int main(void)
{
    pthread_t thread;
    EventRef event;
    mach_timebase_info(&base);
    while (ReceiveNextEvent(0, NULL, 0.1, true, &event) == noErr) ReleaseEvent(event);
    measure("ReceiveNextEvent", 0, 1000);
    measure("ReceiveNextEvent", 0, 8000);
    measure("RunCurrentEventLoop", 1, 1000);
    measure("RunCurrentEventLoop", 1, 8000);
    measure("WaitNextEvent", 2, 16667);
    pthread_create(&thread, NULL, other, NULL);
    pthread_join(thread, NULL);
    return 0;
}
