// Three threads send signals to a fourth as fast as they can: its handler runs, and it still gets on with its work.
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>

enum { SENDERS = 3, ENOUGH = 20000 };
static pthread_t target;
static volatile int ready, stop;
static volatile unsigned calls, work, elsewhere;

static void handler(int sig)
{
    if (!pthread_equal(pthread_self(), target)) ++elsewhere;
    ++calls;
}

static void *sender(void *unused)
{
    while (!ready) usleep(100);
    while (!stop) pthread_kill(target, SIGUSR1);
    return NULL;
}

static double now(void)
{
    struct timeval t;
    gettimeofday(&t, NULL);
    return t.tv_sec + t.tv_usec / 1e6;
}

static void *flooded(void *unused)
{
    stack_t stack = {malloc(0x10000), 0x10000, 0};
    volatile int sum = 0;
    target = pthread_self();
    sigaltstack(&stack, NULL);
    double begun = now();
    ready = 1;
    while ((work < ENOUGH || calls < 100) && now() - begun < 8) {
        for (int n = 0; n < 100; ++n, ++work)
            for (int k = 0; k < 1000; ++k) ++sum;
    }
    stop = 1;
    return NULL;
}

int main(void)
{
    struct sigaction action;
    pthread_t thread, senders[SENDERS];
    memset(&action, 0, sizeof(action));
    action.sa_handler = handler;
    action.sa_flags = SA_ONSTACK | SA_RESTART;
    sigaction(SIGUSR1, &action, NULL);
    pthread_create(&thread, NULL, flooded, NULL);
    for (int k = 0; k < SENDERS; ++k) pthread_create(&senders[k], NULL, sender, NULL);
    pthread_join(thread, NULL);
    for (int k = 0; k < SENDERS; ++k) pthread_join(senders[k], NULL);
    printf("work done %d, handler ran %d, on another thread %u\n", work >= ENOUGH, calls >= 100, elsewhere);
    calls = 0;
    ready = 0;
    target = pthread_self();
    sigaltstack(&(stack_t){malloc(0x10000), 0x10000, 0}, NULL);
    raise(SIGUSR1);
    printf("and one afterwards %u\n", calls);
    return 0;
}
