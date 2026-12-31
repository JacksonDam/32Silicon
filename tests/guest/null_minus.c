// sdk: 10.6
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

struct item {
    int a, b, c, d;
};
static sigjmp_buf back;
static volatile uint32_t address;

static void on_fault(int sig, siginfo_t *info, void *context)
{
    address = (uint32_t)(uintptr_t)info->si_addr;
    siglongjmp(back, sig);
}

static __attribute__((noinline)) int before(const struct item *p) { return p[-1].a; }

static void pop_flags_at(uint32_t esp)
{
    __asm__ volatile("movl %%esp, %%esi; movl %0, %%esp; popfl; movl %%esi, %%esp" : : "r"(esp) : "esi", "cc", "memory");
}

int main(void)
{
    struct sigaction act;
    memset(&act, 0, sizeof(act));
    act.sa_sigaction = on_fault;
    act.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &act, NULL);
    sigaction(SIGBUS, &act, NULL);
    const uint32_t ends[] = {0xfffffff0u, 0, 0xfffffff4u};
    for (int k = 0; k < 3; ++k) {
        int sig = sigsetjmp(back, 1);
        if (!sig) printf("read %d\n", before((const struct item *)(uintptr_t)ends[k]));
        else printf("in front of %x: signal %d at %x\n", ends[k], sig, address);
    }
    static char stack[65536];
    stack_t s = {stack, sizeof(stack), 0};
    sigaltstack(&s, NULL);
    act.sa_flags |= SA_ONSTACK;
    sigaction(SIGSEGV, &act, NULL);
    sigaction(SIGBUS, &act, NULL);
    int sig = sigsetjmp(back, 1);
    if (!sig) pop_flags_at(0xfffffff0u);
    else printf("flags from there: signal %d at %x\n", sig, address);
    return 0;
}
