// sdk: 10.6
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static volatile int hits, inner;
static volatile int ready;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static void on_signal(int sig) { ++hits; }
static void on_inner(int sig) { ++inner; }

static void on_outer(int sig)
{
    raise(SIGFPE);
    raise(SIGABRT);
    hits = inner;
}

/* A blocked signal waits, also one that is sent by raise and belongs to a fault. */
static void blocked(void)
{
    const int all[] = {SIGUSR1, SIGFPE, SIGILL, SIGTRAP, SIGABRT, SIGSEGV, SIGBUS, SIGEMT, SIGSYS};
    for (unsigned k = 0; k < sizeof(all) / sizeof(all[0]); ++k) {
        int sig = all[k];
        sigset_t set, waiting;
        hits = 0;
        signal(sig, on_signal);
        sigemptyset(&set);
        sigaddset(&set, sig);
        sigprocmask(SIG_BLOCK, &set, NULL);
        int r = raise(sig), before = hits;
        sigpending(&waiting);
        sigprocmask(SIG_UNBLOCK, &set, NULL);
        int after = hits;
        signal(sig, SIG_IGN);
        r |= raise(sig);
        printf("signal %d: %d, %d while blocked, pending %d, then %d, ignored %d\n", sig, r, before, sigismember(&waiting, sig), after,
               hits - after);
        signal(sig, SIG_DFL);
    }
}

static void *waits(void *unused)
{
    stack_t s = {malloc(65536), 65536, 0};
    sigaltstack(&s, NULL);
    ready = 1;
    pthread_mutex_lock(&lock);
    pthread_mutex_unlock(&lock);
    return NULL;
}

/* A thread that waits for a lock runs its handler, whatever the program does with all other signals. */
static void others(const char *name, void (*all)(int))
{
    struct sigaction act;
    memset(&act, 0, sizeof(act));
    act.sa_handler = on_signal;
    act.sa_flags = SA_ONSTACK | SA_RESTART;
    sigaction(SIGUSR1, &act, NULL);
    for (int sig = 1; sig < NSIG; ++sig)
        if (sig != SIGUSR1 && sig != SIGKILL && sig != SIGSTOP) signal(sig, all);
    pthread_t t;
    hits = ready = 0;
    pthread_mutex_lock(&lock);
    pthread_create(&t, NULL, waits, NULL);
    while (!ready) usleep(1000);
    usleep(20000);
    for (int k = 0; k < 10; ++k) {
        int before = hits;
        pthread_kill(t, SIGUSR1);
        for (int n = 0; n < 5000 && hits == before; ++n) usleep(1000);
    }
    pthread_mutex_unlock(&lock);
    pthread_join(t, NULL);
    printf("all others %s: %d arrived\n", name, hits);
}

static void ends(int sig)
{
    int status = 0;
    pid_t pid = fork();
    if (!pid) {
        raise(sig);
        _exit(1);
    }
    waitpid(pid, &status, 0);
    printf("signal %d ends a program: %d\n", sig, WIFSIGNALED(status) && WTERMSIG(status) == sig);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    blocked();
    struct sigaction act;
    memset(&act, 0, sizeof(act));
    act.sa_handler = on_outer;
    sigaddset(&act.sa_mask, SIGFPE);
    sigaddset(&act.sa_mask, SIGABRT);
    sigaction(SIGUSR2, &act, NULL);
    signal(SIGFPE, on_inner);
    signal(SIGABRT, on_inner);
    raise(SIGUSR2);
    printf("in a handler that blocks them %d, after it %d\n", hits, inner);
    others("as at the start", SIG_DFL);
    ends(SIGEMT);
    others("ignored", SIG_IGN);
    return 0;
}
