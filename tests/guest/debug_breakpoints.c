// sdk: 10.6
// Breakpoints in the debug registers, on code: they stop their thread before the instruction.
#define _XOPEN_SOURCE 600
#define _DARWIN_C_SOURCE 1
#include <mach/mach.h>
#include <mach/thread_status.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ucontext.h>

extern char first[], second[], third[], fourth[];
int count(int from);
__asm__(".text\n.globl _count\n_count: movl 4(%esp), %eax\n"
        ".globl _first\n_first: nop\n addl $1, %eax\n"
        ".globl _second\n_second: nop\n addl $2, %eax\n"
        ".globl _third\n_third: nop\n addl $4, %eax\n"
        ".globl _fourth\n_fourth: nop\n ret\n");

static volatile int hits, strange;
static volatile unsigned status[16];
static volatile uintptr_t at[16];
static int once;

static int set(unsigned a, unsigned b, unsigned c, unsigned d, unsigned control)
{
    x86_debug_state32_t s = {a, b, c, d, 0, 0, 0, control};
    thread_t me = mach_thread_self();
    kern_return_t r = thread_set_state(me, x86_DEBUG_STATE32, (thread_state_t)&s, x86_DEBUG_STATE32_COUNT);
    mach_port_deallocate(mach_task_self(), me);
    return r;
}

static void on_trap(int sig, siginfo_t *info, void *opaque)
{
    ucontext_t *uc = opaque;
    x86_debug_state32_t s;
    mach_msg_type_number_t size = x86_DEBUG_STATE32_COUNT;
    thread_t me = mach_thread_self();
    thread_get_state(me, x86_DEBUG_STATE32, (thread_state_t)&s, &size);
    mach_port_deallocate(mach_task_self(), me);
    if (hits < 16) {
        at[hits] = uc->uc_mcontext->__ss.__eip;
        status[hits] = s.__dr6;
    }
    ++hits;
    strange += uc->uc_mcontext->__es.__trapno != 1 || *(unsigned char *)uc->uc_mcontext->__ss.__eip != 0x90;
    if (once) set(0, 0, 0, 0, 0);
    else uc->uc_mcontext->__ss.__eip += 1;
}

static void show(const char *what, int result)
{
    printf("%s: %d, %d times%s", what, result, hits, strange ? ", strange" : "");
    for (int k = 0; k < hits && k < 16; ++k)
        printf(" %s %08x", at[k] == (uintptr_t)first ? "first" : at[k] == (uintptr_t)second ? "second" : at[k] == (uintptr_t)third ? "third"
               : at[k] == (uintptr_t)fourth ? "fourth" : "elsewhere", status[k]);
    printf("\n");
    hits = 0;
}

static void *elsewhere(void *unused) { return (void *)(intptr_t)count(200); }

static int deep(int n) { return n ? deep(n - 1) : count(300); }

int main(void)
{
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_sigaction = on_trap;
    action.sa_flags = SA_SIGINFO;
    sigaction(SIGTRAP, &action, NULL);
    unsigned a = (uintptr_t)first, b = (uintptr_t)second, c = (uintptr_t)third, d = (uintptr_t)fourth;

    show("none", count(100));
    int r = set(a, 0, 0, 0, 1);
    show("one", count(100));
    printf("set %d\n", r);
    set(a, b, c, d, 0x55);
    show("four", count(100));
    set(a, b, c, d, 0x10);
    show("the third", count(100));
    set(a, b, c, d, 0x155);
    show("from deeper", deep(50));
    void *other = NULL;
    pthread_t thread;
    pthread_create(&thread, NULL, elsewhere, NULL);
    pthread_join(thread, &other);
    show("another thread", (int)(intptr_t)other);
    set(b, 0, 0, 0, 1);
    int sum = 0;
    for (int k = 0; k < 2000; ++k) sum += count(k);
    printf("2000 calls: %d, %d times\n", sum, hits);
    hits = 0;
    once = 1;
    set(a, b, c, d, 0x55);
    show("once", count(100));
    show("after it", count(100));
    set(a, b, c, d, 0);
    show("off", count(100));
    return 0;
}
