/* Signals at any moment: in loops, in short functions of the system, and just before one that waits. */
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/time.h>
#include <unistd.h>

enum { SIZE = 400000, ROUNDS = 20000 };

static volatile sig_atomic_t alarms, users;
static volatile unsigned sum;

static void on_alarm(int number)
{
    ++alarms;
    for (unsigned k = 0; k < 5; ++k) sum += k * (unsigned)number;
}

/* long enough for one signal in the function of the system and the next one in the loop */
__attribute__((noinline)) static unsigned walk(const char *text, long expected)
{
    long length = (long)strlen(text), left = length, n = 0, carry = 0;
    __asm__ volatile("stc\n .align 4\n1: sbbq %2, %2\n leaq 1(%0), %0\n decq %1\n jne 1b" : "+r"(n), "+r"(left), "+r"(carry) : : "cc");
    return (length != expected) + (n != expected) + (carry != -1);
}

static volatile int enough;

static void *disturbs(void *thread)
{
    for (unsigned k = 0; !enough; ++k) {
        pthread_kill((pthread_t)thread, SIGALRM);
        for (volatile unsigned n = 0; n < 2000 + k % 64 * 200; ++n);
    }
    return NULL;
}

static int ends[2];

static void on_user(int number)
{
    char c = (char)number;
    write(ends[1], &c, 1);
    ++users;
}

static volatile int taken;

static void *sends(void *thread)
{
    for (int k = 1; k <= ROUNDS; ++k) {
        pthread_kill((pthread_t)thread, SIGUSR1);
        while (taken < k) if (k & 1) sched_yield();
    }
    return NULL;
}

int main(void)
{
    struct sigaction a = {.sa_handler = on_alarm};
    sigaction(SIGALRM, &a, NULL);
    a.sa_handler = on_user;
    sigaction(SIGUSR1, &a, NULL);

    pthread_t thread;
    char *text = malloc(SIZE + 1);
    memset(text, 'a', SIZE);
    text[SIZE] = 0;
    unsigned bad = 0;
    pthread_create(&thread, NULL, disturbs, pthread_self());
    for (int k = 0; k < 3000; ++k) bad += walk(text, SIZE);
    enough = 1;
    pthread_join(thread, NULL);
    printf("wrong: %u, alarms: %s\n", bad, alarms > 100 ? "many" : "few");

    /* the handler runs before the function waits, or while it does, and never after it */
    sigset_t block, before;
    unsigned nothing = 0;
    pipe(ends);
    sigemptyset(&block);
    sigaddset(&block, SIGUSR1);
    pthread_sigmask(SIG_BLOCK, &block, &before);
    pthread_create(&thread, NULL, sends, pthread_self());
    pthread_sigmask(SIG_SETMASK, &before, NULL);
    while (taken < ROUNDS && nothing < 5) {
        struct timeval long_time = {1, 0};
        fd_set set;
        char c;
        FD_ZERO(&set);
        FD_SET(ends[0], &set);
        int n = select(ends[0] + 1, &set, NULL, NULL, &long_time);
        nothing += n == 0;
        if (n > 0 && read(ends[0], &c, 1) == 1) ++taken;
    }
    printf("users: %d, waited for nothing: %u\n", (int)users, nothing);
    return 0;
}
