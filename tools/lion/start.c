#define _DARWIN_C_SOURCE
#include <dlfcn.h>
#include <execinfo.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/ucontext.h>
#include <mach/mach.h>

int NXArgc = 0;
char **NXArgv = 0;
char **environ = 0;
char *__progname = 0;
extern const char _mh_execute_header[];
__attribute__((used, section("__DATA,__dyld"))) const void *s32_vars[] = {
    0, 0, _mh_execute_header, &NXArgc, &NXArgv, &environ, &__progname};

struct call { const char *name; uint32_t *slot; uint32_t ret, ebx, esi, edi, ebp, pad; };
__attribute__((visibility("hidden"))) struct call s32_calls[8192];
__attribute__((visibility("hidden"))) volatile uint32_t s32_ncalls;

__asm__(".text\n.globl _s32_record\n.private_extern _s32_record\n_s32_record:\n"
        "pushl %eax\npushl %ecx\npushl %edx\n"
        "movl $1, %eax\nlock\nxaddl %eax, _s32_ncalls\nandl $8191, %eax\nshll $5, %eax\naddl $_s32_calls, %eax\n"
        "movl 16(%esp), %ecx\nmovl %ecx, (%eax)\n"
        "leal 20(%esp), %ecx\nmovl %ecx, 4(%eax)\nmovl (%ecx), %edx\nmovl %edx, 8(%eax)\n"
        "movl %ebx, 12(%eax)\nmovl %esi, 16(%eax)\nmovl %edi, 20(%eax)\nmovl %ebp, 24(%eax)\n"
        "popl %edx\npopl %ecx\npopl %eax\nret\n");

static pthread_t main_thread;
static volatile sig_atomic_t skips;
static struct call *volatile target;
static char alt[65536] __attribute__((aligned(16)));

int s32_missing(const char *name) {
    printf("[not in Lion: %s]\n", name);
    return -6666;
}

static struct call *pending(uint32_t esp) {
    uint32_t n = s32_ncalls;
    for (uint32_t i = 0; i < 8192 && i < n; i++) {
        struct call *c = &s32_calls[(n - 1 - i) & 8191];
        if ((uint32_t)c->slot >= esp && (uint32_t)c->slot - esp < 0x800000 && *c->slot == c->ret)
            return c;
    }
    return 0;
}

static void skip(int sig, siginfo_t *info, void *context) {
    _STRUCT_X86_THREAD_STATE32 *s = &((ucontext_t *)context)->uc_mcontext->__ss;
    struct call *c = sig == SIGUSR2 && target ? target : pending(s->__esp);
    target = 0;
    const char *what = sig == SIGUSR2 ? "waits in" : sig == SIGABRT || sig == SIGTRAP ? "gives up in" : "crashes in";
    if (!c || ++skips > 200) {
        if (sig == SIGUSR2)
            return;
        printf("[stops: signal %d outside a call]\n", sig);
        fflush(stdout);
        _exit(100 + sig);
    }
    printf("[%s %s]\n", what, c->name);
    const uint8_t *next = (const uint8_t *)c->ret;
    s->__esp = (uint32_t)c->slot + 4;
    if (next[0] == 0x83 && next[1] == 0xec && next[2] == 4)
        s->__esp += 4;
    s->__eip = c->ret;
    s->__ebx = c->ebx, s->__esi = c->esi, s->__edi = c->edi, s->__ebp = c->ebp;
    s->__eax = -6666, s->__edx = -1;
    s->__eflags &= ~0x400u;
}

/* The outermost recorded call that is still running: one whose frame is on the main thread's chain of frames. */
static struct call *outermost(void) {
    i386_thread_state_t s;
    mach_msg_type_number_t count = i386_THREAD_STATE_COUNT;
    if (thread_get_state(pthread_mach_thread_np(main_thread), i386_THREAD_STATE, (thread_state_t)&s, &count))
        return 0;
    uint32_t top = (uint32_t)pthread_get_stackaddr_np(main_thread), n = s32_ncalls;
    struct call *best = 0;
    for (uint32_t f = s.__ebp; f >= s.__esp && f < top - 8; f = *(uint32_t *)f) {
        for (uint32_t i = 0; i < 8192 && i < n; i++) {
            struct call *c = &s32_calls[(n - 1 - i) & 8191];
            if ((uint32_t)c->slot == f + 4 && *c->slot == c->ret) {
                best = c;
                break;
            }
        }
        if (*(uint32_t *)f <= f)
            break;
    }
    return best;
}

static void *watch(void *unused) {
    uint32_t last = 0, ret = 0, *slot = 0;
    struct call *old = 0;
    int quiet = 0, held = 0, limit = atoi(getenv("S32_SKIP_WAITS"));
    for (;;) {
        usleep(250000);
        struct call *c = outermost();
        quiet = s32_ncalls == last ? quiet + 1 : 0;
        held = c && c == old && c->slot == slot && c->ret == ret ? held + 1 : 0;
        last = s32_ncalls;
        if (c)
            old = c, slot = c->slot, ret = c->ret;
        if (quiet >= limit * 4 || held >= limit * 8) {
            target = held >= limit * 8 ? c : 0;
            pthread_kill(main_thread, SIGUSR2);
            quiet = held = 0;
        }
    }
    return 0;
}

__attribute__((constructor)) static void start(void) {
    setvbuf(stdout, 0, _IOLBF, 0);
    if (getenv("S32_FRONT")) {
        struct { uint32_t hi, lo; } self = {0, 2};
        int (*transform)(void *, uint32_t) = dlsym(RTLD_DEFAULT, "TransformProcessType");
        int (*front)(void *) = dlsym(RTLD_DEFAULT, "SetFrontProcess");
        if (transform && front)
            transform(&self, 1), front(&self);
    }
    if (!getenv("S32_SKIP_WAITS"))
        return;
    stack_t st = {.ss_sp = alt, .ss_size = sizeof alt};
    sigaltstack(&st, 0);
    struct sigaction sa = {.sa_sigaction = skip, .sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER};
    int sigs[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP, SIGABRT, SIGUSR2};
    for (unsigned i = 0; i < sizeof sigs / sizeof *sigs; i++)
        sigaction(sigs[i], &sa, 0);
    main_thread = pthread_self();
    pthread_t t;
    pthread_create(&t, 0, watch, 0);
}
