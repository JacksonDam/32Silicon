// sdk: 10.6
#include <mach/mach.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/ucontext.h>
#include <unistd.h>

/* A program that goes on from a context by itself, as Wine does, loads the selectors it finds there. */
struct selectors { uint16_t cs, ds, es, ss, fs, gs; };

static struct selectors now(void)
{
    struct selectors s;
    __asm__ volatile("movw %%cs, %0; movw %%ds, %1; movw %%es, %2; movw %%ss, %3; movw %%fs, %4; movw %%gs, %5"
                     : "=m"(s.cs), "=m"(s.ds), "=m"(s.es), "=m"(s.ss), "=m"(s.fs), "=m"(s.gs));
    return s;
}

static void compare(const char *what, uint32_t cs, uint32_t ds, uint32_t es, uint32_t ss, uint32_t fs)
{
    struct selectors s = now();
    printf("%s: cs %d ds %d es %d ss %d fs %d\n", what, cs == s.cs, ds == s.ds, es == s.es, ss == s.ss, (fs & 0xffff) == s.fs);
}

struct place { uint32_t ds, es, ss, esp, ebp, eip, cs, eflags; };
void go_on(const struct place *p);
__asm__(".text\n.globl _go_on\n_go_on: movl 4(%esp), %eax\n movw 0(%eax), %ds\n movw 4(%eax), %es\n movl 16(%eax), %ebp\n"
        " movw 8(%eax), %ss\n movl 12(%eax), %esp\n pushl 28(%eax)\n pushl 24(%eax)\n pushl 20(%eax)\n iret\n");
extern char after_fault[];

static void on_signal(int sig, siginfo_t *info, void *opaque)
{
    ucontext_t *uc = opaque;
    const _STRUCT_X86_THREAD_STATE32 *ss = &uc->uc_mcontext->__ss;
    compare(sig == SIGUSR1 ? "signal" : "fault", ss->__cs, ss->__ds, ss->__es, ss->__ss, ss->__fs);
    if (sig == SIGUSR1) return;
    struct place p = {ss->__ds, ss->__es, ss->__ss, ss->__esp, ss->__ebp, (uint32_t)after_fault, ss->__cs, ss->__eflags};
    go_on(&p);
}

void *nowhere;

static __attribute__((noinline)) int fault(void)
{
    volatile int value = 7;
    __asm__ volatile("movl _nowhere, %%eax\n movl $1, (%%eax)\n.globl _after_fault\n_after_fault:" : : : "eax", "ebx", "ecx", "edx", "esi", "edi", "memory", "cc");
    return value + 1;
}

static volatile int stop;
static void *work(void *unused)
{
    while (!stop) usleep(1000);
    return NULL;
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_sigaction = on_signal;
    action.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigaction(SIGUSR1, &action, NULL);
    sigaction(SIGBUS, &action, NULL);
    sigaction(SIGSEGV, &action, NULL);
    raise(SIGUSR1);
    nowhere = mmap(NULL, 0x10000, PROT_NONE, MAP_ANON | MAP_PRIVATE, -1, 0);
    int sum = 0;
    for (int k = 0; k < 3; ++k) sum += fault();
    printf("went on: %d\n", sum);
    pthread_t thread;
    pthread_create(&thread, NULL, work, NULL);
    usleep(20000);
    x86_thread_state32_t state;
    mach_msg_type_number_t count = x86_THREAD_STATE32_COUNT;
    thread_suspend(pthread_mach_thread_np(thread));
    kern_return_t r = thread_get_state(pthread_mach_thread_np(thread), x86_THREAD_STATE32, (thread_state_t)&state, &count);
    thread_resume(pthread_mach_thread_np(thread));
    if (r) printf("thread_get_state: %d\n", r);
    compare("thread", state.__cs, state.__ds, state.__es, state.__ss, state.__fs);
    stop = 1;
    pthread_join(thread, NULL);
    return 0;
}
