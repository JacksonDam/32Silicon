// A handler set with SA_ONSTACK runs on the alternate stack for a signal sent with kill or raise too, not only for a fault.
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>

static char room[SIGSTKSZ];
static volatile int calls, inside, flags;

static int on_it(const void *p) { return (const char *)p >= room && (const char *)p < room + sizeof(room); }

static void handler(int sig, siginfo_t *info, void *context)
{
    char here;
    stack_t now;
    sigaltstack(NULL, &now);
    flags = now.ss_flags;
    inside = on_it(&here);
    ++calls;
}

static void nested(int sig)
{
    char here;
    inside = on_it(&here);
    raise(SIGUSR1);
    ++calls;
}

int main(void)
{
    stack_t stack = {0}, before;
    stack.ss_sp = room;
    stack.ss_size = sizeof(room);
    printf("set %d\n", sigaltstack(&stack, NULL));
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_sigaction = handler;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGUSR1, &action, NULL);
    kill(getpid(), SIGUSR1);
    printf("kill: %d call, on it %d, flags %d\n", calls, inside, flags);
    inside = 0;
    raise(SIGUSR1);
    printf("raise: %d calls, on it %d\n", calls, inside);
    memset(&action, 0, sizeof(action));
    action.sa_handler = nested;
    action.sa_flags = SA_ONSTACK;
    sigaction(SIGUSR2, &action, NULL);
    raise(SIGUSR2);
    printf("one in another: %d calls, on it %d\n", calls, inside);
    action.sa_flags = 0;
    sigaction(SIGALRM, &action, NULL);
    struct itimerval soon = {{0, 0}, {0, 20000}};
    setitimer(ITIMER_REAL, &soon, NULL);
    inside = 0;
    while (calls < 6) usleep(1000);
    sigaltstack(NULL, &before);
    printf("a timer: %d calls, on it %d, now %d\n", calls, inside, before.ss_flags);
    return 0;
}
