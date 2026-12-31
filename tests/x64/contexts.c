// getcontext, makecontext, swapcontext
#define _XOPEN_SOURCE 600
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <ucontext.h>

static ucontext_t home, worker[3], again;
static int turn;

static void work(long id, long b, long c, long d, long e, long f, long g, long h)
{
    printf("start %ld %ld\n", id, b + 10 * c + 100 * d + 1000 * e + 10000 * f + 100000 * g + 1000000 * h);
    double x = id;
    for (int k = 0; k < 3; ++k) {
        x = x * 1.5 + 1;
        printf("%ld step %d %g\n", id, k, x);
        swapcontext(&worker[id], &home);
    }
    printf("%ld ends\n", id);
}

static void last(const char *words)
{
    puts(words);
    fflush(stdout);
}

int main(void)
{
    static char stack[3][65536];
    volatile int seen = 0;
    getcontext(&again);
    printf("seen %d\n", seen);
    if (seen++ < 2) setcontext(&again);

    for (int k = 0; k < 3; ++k) {
        getcontext(&worker[k]);
        worker[k].uc_stack.ss_sp = stack[k];
        worker[k].uc_stack.ss_size = sizeof(stack[k]);
        worker[k].uc_link = &home;
        makecontext(&worker[k], (void (*)(void))work, 8, (long)k, 1L, 2L, 3L, 4L, 5L, 6L, 7L);
    }
    for (int round = 0; round < 4; ++round)
        for (int k = 0; k < 3; ++k) printf("back %d\n", swapcontext(&home, &worker[k]));

    sigset_t set, now;
    sigemptyset(&set);
    sigaddset(&set, SIGUSR1);
    sigprocmask(SIG_BLOCK, &set, NULL);
    seen = 0;
    getcontext(&again);
    sigprocmask(SIG_BLOCK, NULL, &now);
    printf("blocked %d\n", sigismember(&now, SIGUSR1));
    if (!seen++) {
        sigprocmask(SIG_UNBLOCK, &set, NULL);
        setcontext(&again);
    }

    getcontext(&worker[0]);
    worker[0].uc_stack.ss_sp = stack[0];
    worker[0].uc_stack.ss_size = sizeof(stack[0]);
    worker[0].uc_link = NULL;
    makecontext(&worker[0], (void (*)(void))last, 1, "the last words");
    setcontext(&worker[0]);
    return 3;
}
