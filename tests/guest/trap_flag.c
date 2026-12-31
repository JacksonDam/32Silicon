// sdk: 10.6
#define _XOPEN_SOURCE 600
#define _DARWIN_C_SOURCE 1
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ucontext.h>

static volatile int hits, keep, code, trap, flag_seen, now;
static volatile uintptr_t at[8];
static int popped;

static void on_trap(int sig, siginfo_t *info, void *opaque)
{
    ucontext_t *uc = opaque;
    if (hits < 8) at[hits] = (uintptr_t)uc->uc_mcontext->__ss.__eip;
    ++hits;
    code = info->si_code;
    trap = uc->uc_mcontext->__es.__trapno;
    flag_seen = (uc->uc_mcontext->__ss.__eflags & 0x100) != 0;
    uintptr_t f;
    __asm__ volatile("pushfl; popl %0" : "=r"(f));
    now = (f & 0x100) != 0;
    if (hits >= keep) uc->uc_mcontext->__ss.__eflags &= ~0x100;
}

extern char after_one[], after_two[], after_three[];

static uintptr_t steps[16];
static int flags[16];

static void on_step(int sig, siginfo_t *info, void *opaque)
{
    ucontext_t *uc = opaque;
    if (hits < 16) {
        steps[hits] = (uintptr_t)uc->uc_mcontext->__ss.__eip;
        flags[hits] = (uc->uc_mcontext->__ss.__eflags & 0x100) != 0;
    }
    ++hits;
}

int main(void)
{
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_sigaction = on_trap;
    action.sa_flags = SA_SIGINFO;
    sigaction(SIGTRAP, &action, NULL);
    keep = 1;
    int value = 0;
    __asm__ volatile("pushfl; orl $0x100, (%%esp); popfl\n nop\n.globl _after_one\n_after_one: addl $5, %0" : "+r"(value) :: "cc", "memory");
    printf("one step: %d, after the nop %d, code %d, trap %d, flag %d, in the handler %d, goes on %d\n", hits,
           at[0] == (uintptr_t)after_one, code, trap, flag_seen, now, value);
    hits = 0;
    keep = 3;
    value = 0;
    __asm__ volatile("pushfl; orl $0x100, (%%esp); popfl\n addl $1, %0\n.globl _after_two, _after_three\n_after_two: addl $2, %0\n addl $4, %0\n_after_three: addl $8, %0"
                     : "+r"(value) :: "cc", "memory");
    printf("three steps: %d, first %d, last %d, value %d\n", hits, at[0] == (uintptr_t)after_two, at[2] == (uintptr_t)after_three, value);
    for (int k = 0; k < 1000; ++k) {
        hits = 0;
        keep = 1;
        __asm__ volatile("pushfl; orl $0x100, (%%esp); popfl\n addl $1, %0" : "+r"(value) :: "cc", "memory");
        popped += hits;
    }
    printf("1000 times: %d, value %d\n", popped, value);

    /* the program takes the flag away itself */
    uintptr_t base = 0, saved = 0;
    hits = 0;
    action.sa_sigaction = on_step;
    sigaction(SIGTRAP, &action, NULL);
    __asm__ volatile("call 1f\n1: popl %1\n pushfl\n orl $0x100, (%%esp)\n popfl\n nop\n pushfl\n movl (%%esp), %0\n andl $~0x100, (%%esp)\n popfl\n nop\n nop\n nop"
                     : "=r"(saved), "=r"(base) :: "cc", "memory");
    printf("pushed with the flag %d, steps %d:", (saved & 0x100) != 0, hits);
    for (int k = 0; k < hits && k < 16; ++k) printf(" %d%s", (int)(steps[k] - base), flags[k] ? "" : " without the flag");
    printf("\n");
    return 0;
}
