// Signals to threads that block them and end: each handler runs on the thread that got the signal, before the block, or not at all.
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

enum { ROUNDS = 600, STACK = 0x10000 };
static pthread_key_t key;
static volatile int others, late, stop;

struct one {
    volatile int ready, blocked, over, calls;
    void *stack;
};

static void handler(int sig)
{
    struct one *me = pthread_getspecific(key);
    if (!me) __sync_fetch_and_add(&others, 1);
    else if (me->blocked) __sync_fetch_and_add(&late, 1);
    else ++me->calls;
}

static void set_stack(void *memory)
{
    stack_t s = {memory, STACK, 0};
    sigaltstack(&s, NULL);
}

static void *short_life(void *context)
{
    struct one *me = context;
    sigset_t set;
    pthread_setspecific(key, me);
    set_stack(me->stack);
    me->ready = 1;
    while (!me->calls) sched_yield();
    for (int k = 0; k < 10; ++k) munmap(mmap(NULL, 0x4000, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0), 0x4000);
    sigemptyset(&set);
    sigaddset(&set, SIGUSR1);
    pthread_sigmask(SIG_BLOCK, &set, NULL);
    me->blocked = 1;
    for (int k = 0; k < 4; ++k) munmap(mmap(NULL, 0x4000, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0), 0x4000);
    me->over = 1;
    return NULL;
}

/* nobody sends it a signal */
static void *bystander(void *stack)
{
    sigset_t set;
    set_stack(stack);
    sigemptyset(&set);
    sigaddset(&set, SIGUSR2);
    for (int k = 0; !stop; ++k) {
        pthread_sigmask(k & 1 ? SIG_BLOCK : SIG_UNBLOCK, &set, NULL);
        usleep(50);
    }
    return NULL;
}

int main(void)
{
    struct sigaction action;
    pthread_t beside;
    int reached = 0;
    pthread_key_create(&key, NULL);
    memset(&action, 0, sizeof(action));
    action.sa_handler = handler;
    action.sa_flags = SA_ONSTACK | SA_RESTART;
    sigaction(SIGUSR1, &action, NULL);
    pthread_create(&beside, NULL, bystander, malloc(STACK));
    void *stack = malloc(STACK);
    for (int round = 0; round < ROUNDS; ++round) {
        struct one one;
        pthread_t thread;
        memset(&one, 0, sizeof(one));
        one.stack = stack;
        pthread_create(&thread, NULL, short_life, &one);
        while (!one.ready) sched_yield();
        for (int k = 1; !one.over; ++k) {
            pthread_kill(thread, SIGUSR1);
            if (k % 16 == 0) usleep(round % 100);
        }
        pthread_join(thread, NULL);
        reached += one.calls > 0;
    }
    stop = 1;
    pthread_join(beside, NULL);
    printf("on another thread %d, after the block %d, reached %d of %d\n", others, late, reached, ROUNDS);
    return 0;
}
