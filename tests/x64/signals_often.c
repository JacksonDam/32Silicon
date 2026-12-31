/* Signals at any moment: in loops, in short functions of the system, and just before one that waits. */
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/time.h>
#include <time.h>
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

static int raw_select(int n, fd_set *r, fd_set *w, fd_set *e, struct timeval *t)
{
    register struct timeval *fifth __asm__("r8") = t;
    register fd_set *fourth __asm__("r10") = e;
    long result = 0x2000000 | 93;
    unsigned char failed;
    __asm__ volatile("syscall\n setc %1" : "+a"(result), "=q"(failed), "+d"(w) : "D"(n), "S"(r), "r"(fourth), "r"(fifth) : "rcx", "r11", "cc", "memory");
    return failed ? -1 : (int)result;
}

/* the handler runs before the function waits, or while it does, and never after it */
static void waits(const char *name, int (*wait)(int, fd_set *, fd_set *, fd_set *, struct timeval *))
{
    pthread_t thread;
    sigset_t block, before;
    unsigned nothing = 0;
    taken = users = 0;
    sigemptyset(&block);
    sigaddset(&block, SIGUSR1);
    pthread_sigmask(SIG_BLOCK, &block, &before);
    pthread_create(&thread, NULL, sends, pthread_self());
    pthread_sigmask(SIG_SETMASK, &before, NULL);
    while (taken < ROUNDS) {
        struct timeval long_time = {1, 0};
        fd_set set;
        char c;
        FD_ZERO(&set);
        FD_SET(ends[0], &set);
        int n = wait(ends[0] + 1, &set, NULL, NULL, &long_time);
        if (n == 0 && ++nothing == 5) {
            printf("%s: waited for nothing\n", name);
            exit(1);
        }
        if (n > 0 && read(ends[0], &c, 1) == 1) ++taken;
    }
    pthread_join(thread, NULL);
    printf("%s: %d signals, waited for nothing: %u\n", name, (int)users, nothing);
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
    time_t end = time(NULL) + 4;
    for (int k = 0; k < 3000 && time(NULL) < end; ++k) bad += walk(text, SIZE);
    enough = 1;
    pthread_join(thread, NULL);
    printf("wrong: %u, alarms: %s\n", bad, alarms > 100 ? "many" : "few");

    pipe(ends);
    waits("select", select);
    waits("raw select", raw_select);
    return 0;
}
