// sdk: 10.6
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ucontext.h>
#include <unistd.h>

/* A Windows layer keeps a thread's data beside the thread's signal stack and finds it by the stack pointer. */
enum { BLOCK = 0x20000 };

struct data {
    pthread_t self;
    int number, hits, right;
    uint32_t eip, esp, ebx, fs, gs;
    char *stack;
};

static struct data *mine(void)
{
    char here;
    return (struct data *)((uintptr_t)&here & ~(uintptr_t)(BLOCK - 1));
}

static void on_signal(int sig, siginfo_t *info, void *context)
{
    ucontext_t *uc = context;
    struct data *d = mine();
    d->right = d->number == 77 && pthread_equal(pthread_self(), d->self) && info->si_signo == sig;
    d->eip = uc->uc_mcontext->__ss.__eip;
    d->esp = uc->uc_mcontext->__ss.__esp;
    d->ebx = uc->uc_mcontext->__ss.__ebx;
    d->fs = uc->uc_mcontext->__ss.__fs;
    d->gs = uc->uc_mcontext->__ss.__gs;
    ++d->hits;
}

static struct data *prepare(void)
{
    char *p = malloc(2 * BLOCK);
    p = (char *)(((uintptr_t)p + BLOCK - 1) & ~(uintptr_t)(BLOCK - 1));
    struct data *d = (struct data *)p;
    memset(d, 0, sizeof(*d));
    d->self = pthread_self();
    d->number = 77;
    d->stack = (char *)&p;
    stack_t s = {p + 4096, BLOCK - 4096, 0};
    if (sigaltstack(&s, NULL)) perror("sigaltstack");
    return d;
}

static struct data *volatile shared;
static int fds[2];
static volatile int stop;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;

static void *reads(void *unused)
{
    char byte = 0;
    shared = prepare();
    ssize_t n = read(fds[0], &byte, 1);
    return (void *)(long)(n == 1 ? byte : -errno);
}

static void *waits(void *unused)
{
    pthread_mutex_lock(&lock);
    shared = prepare();
    while (!stop) pthread_cond_wait(&cond, &lock);
    pthread_mutex_unlock(&lock);
    return (void *)5;
}

static void *works(void *unused)
{
    char text[64];
    long n = 0;
    shared = prepare();
    while (!stop) n += snprintf(text, sizeof(text), "%ld", n) > 0;
    return (void *)(long)(n > 0);
}

static volatile unsigned turns;

static void *spins(void *unused)
{
    shared = prepare();
    while (!stop) ++turns;
    return (void *)3;
}

static struct data *begin(pthread_t *t, void *(*body)(void *))
{
    shared = NULL;
    stop = 0;
    pthread_create(t, NULL, body, NULL);
    while (!shared) usleep(1000);
    usleep(20000);
    return shared;
}

static void send_five(const char *what, pthread_t t, struct data *d)
{
    int arrived = 0, right = 0, stack = 0;
    for (int k = 0; k < 5; ++k) {
        int before = d->hits;
        pthread_kill(t, SIGUSR1);
        for (int n = 0; n < 2000 && d->hits == before; ++n) usleep(1000);
        arrived += d->hits == before + 1;
        right += d->right;
        stack += d->eip && (uintptr_t)d->stack + 0x8000 - d->esp < 0x10000;
    }
    printf("%s: %d arrived, %d with its data, %d with its stack pointer", what, arrived, right, stack);
}

static void on_change(int sig, siginfo_t *info, void *context)
{
    ucontext_t *uc = context;
    uc->uc_mcontext->__ss.__ebx = 0x1234;
    uc->uc_mcontext->__ss.__esi = 0x5678;
    if (uc->uc_mcontext->__ss.__eax == 0) uc->uc_mcontext->__ss.__eax = 99;
}

static void landed(void) { pthread_exit((void *)17); }

static void on_move(int sig, siginfo_t *info, void *context)
{
    ucontext_t *uc = context;
    uc->uc_mcontext->__ss.__esp = (uc->uc_mcontext->__ss.__esp - 512 & ~15u) - 4;
    uc->uc_mcontext->__ss.__eip = (uint32_t)(uintptr_t)landed;
}

int main(void)
{
    struct sigaction act;
    memset(&act, 0, sizeof(act));
    act.sa_sigaction = on_signal;
    act.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART;
    sigfillset(&act.sa_mask);
    sigaction(SIGUSR1, &act, NULL);
    pthread_t t;
    void *value;
    pipe(fds);
    struct data *d = begin(&t, reads);
    send_five("in read", t, d);
    write(fds[1], "A", 1);
    pthread_join(t, &value);
    printf(", then read %ld\n", (long)value);

    d = begin(&t, waits);
    send_five("in pthread_cond_wait", t, d);
    pthread_mutex_lock(&lock);
    stop = 1;
    pthread_cond_broadcast(&cond);
    pthread_mutex_unlock(&lock);
    pthread_join(t, &value);
    printf(", then %ld\n", (long)value);

    d = begin(&t, works);
    send_five("at work", t, d);
    stop = 1;
    pthread_join(t, &value);
    printf(", then %ld\n", (long)value);

    d = begin(&t, spins);
    send_five("in a loop", t, d);
    stop = 1;
    pthread_join(t, &value);
    printf(", then %ld\n", (long)value);

    d = prepare();
    uint32_t ebx = 0x22334455, fs = 0, gs = 0;
    pid_t pid = getpid();
    __asm__ volatile("pushl %%ebx; pushl %4; pushl %3; movl %5, %%ebx; call _kill; addl $8, %%esp; popl %%ebx; movw %%fs, %w0; movw %%gs, %w1"
                     : "=S"(fs), "=D"(gs), "+c"(ebx) : "d"(pid), "a"(SIGUSR1), "i"(0x22334455) : "memory", "cc");
    printf("raised: %d, ebx %x, %%gs as it is %d\n", d->hits, d->ebx, (d->gs & 0xffff) == (gs & 0xffff));

    act.sa_sigaction = on_change;
    sigaction(SIGUSR1, &act, NULL);
    uint32_t esi, eax;
    __asm__ volatile("pushl %%ebx; pushl %4; pushl %3; call _kill; addl $8, %%esp; movl %%ebx, %1; popl %%ebx"
                     : "=S"(esi), "=D"(ebx), "=a"(eax) : "d"(pid), "2"(SIGUSR1) : "ecx", "memory", "cc");
    printf("changed: ebx %x, esi %x, eax %u\n", ebx, esi, eax);

    act.sa_sigaction = on_move;
    sigaction(SIGUSR1, &act, NULL);
    begin(&t, reads);
    pthread_kill(t, SIGUSR1);
    pthread_join(t, &value);
    printf("moved out of read: %ld\n", (long)value);
    begin(&t, works);
    pthread_kill(t, SIGUSR1);
    pthread_join(t, &value);
    printf("moved from its work: %ld\n", (long)value);
    begin(&t, spins);
    pthread_kill(t, SIGUSR1);
    pthread_join(t, &value);
    printf("moved from a loop: %ld\n", (long)value);
    return 0;
}
