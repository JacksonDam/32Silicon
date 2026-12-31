// A program ends its waits with a signal whose handler, on the alternate stack, jumps out, very often in one thread.
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <unistd.h>

enum { JUMPS = 700 };
enum kind { READ, SELECT, SUSPEND };
static sigjmp_buf environment;
static int fds[2];
static pthread_t waiter;
static volatile int round_now, done, elsewhere, lost;

static void handler(int sig)
{
    if (pthread_equal(pthread_self(), waiter)) siglongjmp(environment, 3);
    ++elsewhere;
}

static void *sender(void *unused)
{
    for (int last = 0; !done && !lost;) {
        if (round_now == last) {
            usleep(50);
            continue;
        }
        last = round_now;
        usleep(200);
        pthread_kill(waiter, SIGUSR1);
        for (int n = 0; round_now == last && !done && n < 20000; ++n) usleep(200);
        lost = round_now == last && !done;
    }
    if (lost) {
        printf("no signal arrives after %d jumps\n", round_now - 1);
        fflush(stdout);
        _exit(1);
    }
    return NULL;
}

static void *work(void *context)
{
    enum kind kind = *(enum kind *)context;
    stack_t stack = {malloc(0x10000), 0x10000, 0};
    volatile int value = 5, wrong = 0;
    volatile double real = 0.5;
    sigset_t none, mask;
    pthread_t thread;
    char byte;
    waiter = pthread_self();
    sigaltstack(&stack, NULL);
    sigemptyset(&none);
    done = round_now = 0;
    pthread_create(&thread, NULL, sender, NULL);
    for (volatile int k = 0; k < JUMPS; ++k) {
        int r = sigsetjmp(environment, 1);
        if (r) {
            pthread_sigmask(SIG_BLOCK, NULL, &mask);
            wrong += r != 3 || value != 5 + k || real != 0.5 + k || sigismember(&mask, SIGUSR1);
            ++value;
            real += 1;
            continue;
        }
        round_now = k + 1;
        for (;;) {
            if (kind == READ) read(fds[0], &byte, 1);
            if (kind == SELECT) select(0, NULL, NULL, NULL, NULL);
            if (kind == SUSPEND) sigsuspend(&none);
        }
    }
    done = 1;
    pthread_join(thread, NULL);
    stack.ss_flags = SS_DISABLE;
    sigaltstack(&stack, NULL);
    printf("%d jumps, wrong %d, on another thread %d\n", value - 5, wrong, elsewhere);
    fflush(stdout);
    return NULL;
}

int main(void)
{
    static const char *names[] = {"read", "select", "sigsuspend"};
    struct sigaction action;
    pthread_t thread;
    pipe(fds);
    memset(&action, 0, sizeof(action));
    action.sa_handler = handler;
    for (enum kind kind = READ; kind <= SUSPEND; ++kind) {
        action.sa_flags = SA_ONSTACK | (kind == READ ? SA_RESTART : 0);
        sigaction(SIGUSR1, &action, NULL);
        printf("%s: ", names[kind]);
        fflush(stdout);
        pthread_create(&thread, NULL, work, &kind);
        pthread_join(thread, NULL);
    }
    return 0;
}
