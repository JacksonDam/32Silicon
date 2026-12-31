#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <sys/ucontext.h>
#include <unistd.h>

static jmp_buf place, outer;
static sigjmp_buf signal_place;
static volatile sig_atomic_t count;

static int jump_out(const void *a, const void *b)
{
    if (++count == 3) longjmp(place, 42);
    return *(const int *)a - *(const int *)b;
}

static int nested(const void *a, const void *b)
{
    jmp_buf inner;
    volatile int kept = 5;
    int numbers[] = {3, 2, 1, 5, 4};
    if (!setjmp(inner)) {
        memcpy(place, inner, sizeof(place));
        count = 0;
        qsort(numbers, 5, sizeof(int), jump_out);
    } else {
        printf("inner %d\n", kept);
        longjmp(outer, 7);
    }
    return 0;
}

static void on_signal(int number)
{
    ++count;
    printf("signal %d\n", number);
}

static void on_fault(int number, siginfo_t *info, void *context)
{
    printf("fault %d at %p\n", number, info->si_addr);
    siglongjmp(signal_place, 9);
}

static void step_over(int number, siginfo_t *info, void *context)
{
    ucontext_t *u = context;
    printf("fault %d, rax %llx\n", number, u->uc_mcontext->__ss.__rax);
    u->uc_mcontext->__ss.__rip += 2;
    u->uc_mcontext->__ss.__rax = 77;
}

static void on_alarm(int number) { ++count; }

int main(void)
{
    volatile int local = 1;
    int r = setjmp(place);
    if (!r) {
        local = 2;
        int numbers[] = {5, 4, 3, 2, 1};
        qsort(numbers, 5, sizeof(int), jump_out);
        puts("not reached");
    }
    printf("%d %d\n", r, local);
    if (!(r = setjmp(outer))) {
        int numbers[] = {2, 1};
        qsort(numbers, 2, sizeof(int), nested);
    }
    printf("outer %d\n", r);
    if (!_setjmp(place)) _longjmp(place, 0);
    else puts("one");

    signal(SIGUSR1, on_signal);
    count = 0;
    raise(SIGUSR1);
    kill(getpid(), SIGUSR1);
    printf("%d %d\n", count, signal(SIGUSR1, SIG_IGN) == on_signal);
    raise(SIGUSR1);
    printf("%d\n", count);

    struct sigaction act = {.sa_sigaction = on_fault, .sa_flags = SA_SIGINFO}, old;
    sigaction(SIGSEGV, &act, NULL);
    sigaction(SIGBUS, &act, NULL);
    sigaction(SIGSEGV, NULL, &old);
    printf("%d\n", old.sa_sigaction == on_fault);
    for (int k = 0; k < 2; ++k) {
        if (!(r = sigsetjmp(signal_place, 1))) *(volatile int *)16 = 1;
        printf("back with %d\n", r);
    }
    if (!sigsetjmp(signal_place, 1)) printf("%zu\n", strlen((char *)(uintptr_t)32));
    act.sa_sigaction = step_over;
    sigaction(SIGILL, &act, NULL);
    sigaction(SIGFPE, &act, NULL);
    long value;
    __asm__("mov $0x55, %%eax; ud2" : "=a"(value));
    printf("%ld\n", value);
    __asm__("mov $0x66, %%eax; xor %%edx, %%edx; xor %%ecx, %%ecx; div %%ecx" : "=a"(value) : : "rcx", "rdx");
    printf("%ld\n", value);

    static char other_stack[65536];
    stack_t stack = {.ss_sp = other_stack, .ss_size = sizeof(other_stack)};
    printf("%d\n", sigaltstack(&stack, NULL));
    count = 0;
    act = (struct sigaction){.sa_handler = on_alarm, .sa_flags = SA_ONSTACK};
    sigaction(SIGALRM, &act, NULL);
    struct itimerval soon = {{0, 2000}, {0, 2000}};
    setitimer(ITIMER_REAL, &soon, NULL);
    while (count < 5) {}
    while (count < 8) pause();
    memset(&soon, 0, sizeof(soon));
    setitimer(ITIMER_REAL, &soon, NULL);
    puts("alarms");
    fflush(stdout);
    signal(SIGABRT, on_signal);
    abort();
}
