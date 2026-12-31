// sdk: 10.6
// framework: Carbon
// References of event loop timers that are gone, timers removed inside a callback and by another thread, and many at once.
#include <Carbon/Carbon.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>

static EventLoopTimerRef timers[2000], self, other;
static int counts[2000];

static void count(EventLoopTimerRef timer, void *user) { ++*(int *)user; }

static void count_idle(EventLoopTimerRef timer, EventLoopIdleTimerMessage message, void *user) { ++*(int *)user; }

static void once(EventLoopTimerRef timer, void *user)
{
    ++*(int *)user;
    if (*(int *)user == 1) printf("inside the callback: itself %d, the other %d\n", (int)RemoveEventLoopTimer(timer), (int)RemoveEventLoopTimer(timer == self ? other : self));
}

static EventLoopTimerRef install(double delay, double interval, EventLoopTimerProcPtr proc, int *user)
{
    EventLoopTimerRef timer = NULL;
    InstallEventLoopTimer(GetMainEventLoop(), delay, interval, proc, user, &timer);
    return timer;
}

static volatile int busy = 1;

static void *remove_all(void *unused)
{
    int refused = 0;
    for (int k = 0; k < 2000; ++k) refused += RemoveEventLoopTimer(timers[k]) != noErr;
    busy = 0;
    return (void *)(intptr_t)refused;
}

int main(void)
{
    int first = 0, second = 0;
    EventLoopTimerRef old = install(10, 10, count, &first);
    printf("removed %d", (int)RemoveEventLoopTimer(old));
    printf(", again refused %d\n", RemoveEventLoopTimer(old) != noErr);
    EventLoopTimerRef fresh = install(0.01, 0.01, count, &second);
    printf("another timer has another reference %d, the old one is refused %d", fresh != old, RemoveEventLoopTimer(old) != noErr);
    printf(" %d\n", SetEventLoopTimerNextFireTime(old, 0) != noErr);
    RunCurrentEventLoop(0.2);
    printf("the other timer runs %d, the old one %d\n", second > 0, first);

    EventRef events[50];
    for (int k = 0; k < 50; ++k) CreateEvent(NULL, 'S32t', k, 0, kEventAttributeNone, &events[k]);
    int wrong = 0;
    printf("the old one is refused %d", RemoveEventLoopTimer(old) != noErr);
    for (int k = 0; k < 50; ++k) wrong += GetEventKind(events[k]) != (UInt32)k;
    for (int k = 0; k < 50; ++k) ReleaseEvent(events[k]);
    printf(", events damaged %d\n", wrong);
    printf("removed %d\n", (int)RemoveEventLoopTimer(fresh));

    int both = 0;
    self = install(0.05, 0.01, once, &both);
    other = install(0.05, 0.01, once, &both);
    RunCurrentEventLoop(0.2);
    printf("calls after that %d, both refused %d\n", both - 1, RemoveEventLoopTimer(self) != noErr && RemoveEventLoopTimer(other) != noErr);

    int idle = 0;
    EventLoopTimerRef waiting = NULL;
    InstallEventLoopIdleTimer(GetMainEventLoop(), 0.02, 0.02, count_idle, &idle, &waiting);
    RunCurrentEventLoop(0.2);
    printf("idle timer runs %d, removed %d", idle > 0, (int)RemoveEventLoopTimer(waiting));
    idle = 0;
    RunCurrentEventLoop(0.1);
    printf(", after that %d\n", idle);

    int fired = 0, refused = 0;
    for (int k = 0; k < 2000; ++k) timers[k] = install(0, 0.001, count, &counts[k]);
    pthread_t thread;
    void *result = NULL;
    RunCurrentEventLoop(0.05);
    pthread_create(&thread, NULL, remove_all, NULL);
    while (busy) RunCurrentEventLoop(0.001);
    pthread_join(thread, &result);
    for (int k = 0; k < 2000; ++k) fired += counts[k] > 0;
    memset(counts, 0, sizeof(counts));
    RunCurrentEventLoop(0.05);
    for (int k = 0; k < 2000; ++k) wrong += counts[k];
    for (int k = 0; k < 2000; ++k) refused += RemoveEventLoopTimer(timers[k]) != noErr;
    printf("2000 timers: ran %d, refused to the other thread %d, calls after that %d, refused now %d\n", fired, (int)(intptr_t)result, wrong, refused);

    second = 0;
    fresh = install(0.01, 0.01, count, &second);
    RunCurrentEventLoop(0.1);
    printf("a new timer runs %d, removed %d\n", second > 0, (int)RemoveEventLoopTimer(fresh));
    return 0;
}
