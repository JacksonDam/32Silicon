#include "call.h"
#include "cpu.h"
#include "load.h"
#include "../log.h"

#include <dlfcn.h>
#include <errno.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ucontext.h>
#include <unistd.h>

enum { SIGNALS = 32, X_ONSTACK = 1, X_RESTART = 2, X_RESETHAND = 4, X_NODEFER = 16 };

/* What the kernel shows an Intel handler. */
struct intel_state {
    uint16_t trap, cpu;
    uint32_t error;
    uint64_t address;
    uint64_t rax, rbx, rcx, rdx, rdi, rsi, rbp, rsp, r8, r9, r10, r11, r12, r13, r14, r15, rip, rflags, cs, fs, gs;
    uint32_t reserved[2];
    uint16_t control, status;
    uint8_t tag, none;
    uint16_t opcode;
    uint32_t ip;
    uint16_t ip_segment, none2;
    uint32_t data;
    uint16_t data_segment, none3;
    uint32_t mxcsr, mxcsr_mask;
    uint8_t st[8][16];
    x64_xmm x[16];
    uint8_t rest[96 + 4];
};

struct intel_context {
    int32_t on_stack;
    uint32_t mask;
    stack_t stack;
    struct intel_context *link;
    uint64_t size;
    struct intel_state *state;
};

static struct sigaction handlers[SIGNALS];
static struct sigaction before[SIGNALS]; /* what macOS has for faults */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static int handled(int number)
{
    return number > 0 && number < SIGNALS && handlers[number].sa_handler != SIG_DFL && handlers[number].sa_handler != SIG_IGN;
}

static void show_place(uint64_t at)
{
    uint64_t start = 0;
    struct x64_image *image;
    Dl_info info = {0};
    const char *name = x64_symbol_at(at, &start, &image);
    if (!name && !image && dladdr((void *)at, &info) && info.dli_fname) {
        name = info.dli_sname;
        start = (uint64_t)info.dli_saddr;
    }
    const char *path = image ? image->path : info.dli_fname;
    fprintf(stderr, "    0x%-16llx %s", at, name ? name : path ? "?" : "not the program's code");
    if (name) fprintf(stderr, " + %llu", at - start);
    if (path) fprintf(stderr, "  %s", strrchr(path, '/') + 1);
    fputc('\n', stderr);
}

static int peek(uint64_t from, uint64_t *to, unsigned count)
{
    mach_vm_size_t got = 0;
    return mach_vm_read_overwrite(mach_task_self(), from, count * 8, (mach_vm_address_t)to, &got) == KERN_SUCCESS;
}

static void show_frames(uint64_t frame, unsigned most)
{
    uint64_t next[2];
    while (most-- && peek(frame, next, 2) && next[1]) {
        show_place(next[1] & (1ull << 47) - 1);
        if (next[0] <= frame) break;
        frame = next[0];
    }
}

static void show(struct x64_cpu *c, int number, uint64_t address)
{
    static const char *const names[] = {"rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi", "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15"};
    uint64_t back;
    fprintf(stderr, "x64silicon: %s at 0x%llx (address 0x%llx)\n", strsignal(number), c->rip, address);
    for (unsigned k = 0; k < 16; ++k) fprintf(stderr, "%s%-3s %016llx%s", k % 4 ? "  " : "    ", names[k], c->r[k], k % 4 == 3 ? "\n" : "");
    show_place(c->rip);
    if (!x64_is_code(c->rip) && peek(c->r[X_RSP], &back, 1)) show_place(back);
    show_frames(c->r[X_RBP], 40);
}

static void die(struct x64_cpu *c, int number, uint64_t address)
{
    if (handlers[number].sa_handler == SIG_DFL || number == SIGSEGV || number == SIGBUS || number == SIGILL) show(c, number, address);
    signal(number, SIG_DFL);
    sigset_t only;
    sigemptyset(&only);
    sigaddset(&only, number);
    raise(number);
    pthread_sigmask(SIG_UNBLOCK, &only, NULL);
    _exit(128 + number);
}

_Static_assert(offsetof(struct intel_state, mxcsr) - offsetof(struct intel_state, control) == 24 && offsetof(struct intel_state, x) - offsetof(struct intel_state, control) == 160, "FXSAVE");

enum { AFTER_WANTED = offsetof(struct x64_cpu, wanted) + sizeof(uint32_t) };

/* Runs the program's handler; what it changes in the context goes into c. */
static void deliver(struct x64_cpu *c, const siginfo_t *info, const sigset_t *mask)
{
    int number = info->si_signo;
    stack_t *other = &X64_THREAD(c)->other_stack;
    struct sigaction how = handlers[number];
    struct intel_state s = {.address = (uint64_t)info->si_addr, .error = number == SIGSEGV || number == SIGBUS ? X64_THREAD(c)->trap_error : 0, .trap = number == SIGSEGV || number == SIGBUS ? 14 : number == SIGFPE ? 0 : 6,
                            .rflags = c->flags, .cs = 0x2b, .control = 0x37f, .mxcsr = c->mxcsr, .mxcsr_mask = 0xffff};
    static const uint8_t order[] = {X_RAX, X_RBX, X_RCX, X_RDX, X_RDI, X_RSI, X_RBP, X_RSP, X_R8, X_R9, X_R10, X_R11, X_R12, X_R13, X_R14, X_R15};
    struct x64_cpu saved = *c;
    int had_engine = c->engine != NULL;
    siginfo_t copy = *info;
    int use_other = how.sa_flags & X_ONSTACK && !(other->ss_flags & (SS_DISABLE | SS_ONSTACK));
    struct intel_context context = {use_other, *mask, *other, NULL, sizeof(s), &s};
    for (unsigned k = 0; k < 16; ++k) (&s.rax)[k] = c->r[order[k]];
    s.rip = c->rip;
    if (had_engine) x64_fxsave(c, (uint8_t *)&s.control, 1);
    else memcpy(s.x, c->x, sizeof(s.x));
    uint64_t rsp = c->r[X_RSP] - 128;
    if (use_other) {
        rsp = (uint64_t)other->ss_sp + other->ss_size;
        other->ss_flags |= SS_ONSTACK;
    }
    if (how.sa_flags & X_RESETHAND) handlers[number].sa_handler = SIG_DFL;
    c->r[X_RDI] = (uint64_t)number;
    c->r[X_RSI] = (uint64_t)&copy;
    c->r[X_RDX] = (uint64_t)&context;
    x64_enter(c, (uint64_t)how.sa_handler, rsp & ~(uint64_t)15);
    if (use_other) other->ss_flags &= ~SS_ONSTACK;
    saved.engine = c->engine;
    memcpy(c, &saved, AFTER_WANTED - sizeof(c->wanted)); /* somebody may be setting it now */
    memcpy((uint8_t *)c + AFTER_WANTED, (uint8_t *)&saved + AFTER_WANTED, sizeof(saved) - AFTER_WANTED);
    for (unsigned k = 0; k < 16; ++k) c->r[order[k]] = (&s.rax)[k];
    c->rip = s.rip;
    x64_set_flags(c, s.rflags);
    s.mxcsr &= 0xffff;
    if (had_engine) {
        x64_fxrstor(c, (const uint8_t *)&s.control, 1);
    } else {
        c->mxcsr = s.mxcsr;
        memcpy(c->x, s.x, sizeof(s.x));
    }
}

void x64_signal(struct x64_cpu *c, int number, int code, uint64_t address)
{
    siginfo_t info = {.si_signo = number, .si_code = code, .si_addr = (void *)address};
    X64_THREAD(c)->trap_error = 4;
    if (x64_exception(c, number, code, address)) return;
    if (!handled(number)) die(c, number, address);
    sigset_t mask, more = handlers[number].sa_mask;
    if (!(handlers[number].sa_flags & X_NODEFER)) sigaddset(&more, number);
    pthread_sigmask(SIG_BLOCK, &more, &mask);
    deliver(c, &info, &mask);
    pthread_sigmask(SIG_SETMASK, &mask, NULL);
}

void x64_wanted(struct x64_cpu *c)
{
    struct x64_thread *t = X64_THREAD(c);
    c->wanted = 0;
    x64_park(t);
    uint32_t signals = __atomic_exchange_n(&t->signals, 0, __ATOMIC_ACQ_REL);
    for (int number = 1; number < SIGNALS; ++number) {
        if (!(signals >> number & 1) || !handled(number)) continue;
        siginfo_t info = t->waiting[number];
        sigset_t mask, more = handlers[number].sa_mask;
        if (!(handlers[number].sa_flags & X_NODEFER)) sigaddset(&more, number);
        pthread_sigmask(SIG_BLOCK, &more, &mask);
        deliver(c, &info, &mask);
        pthread_sigmask(SIG_SETMASK, &mask, NULL);
    }
}

/* In a function of the system. When the handler has changed rip the program goes on there, and nothing comes back to the function. */
static void deliver_in_system(struct x64_cpu *c, const siginfo_t *info, const sigset_t *mask)
{
    struct x64_thread *t = X64_THREAD(c);
    uint32_t in_system = t->in_system;
    uint64_t rip = c->rip;
    t->in_system = 0;
    deliver(c, info, mask);
    if (c->rip != rip && x64_inside(c)) {
        pthread_sigmask(SIG_SETMASK, mask, NULL);
        x64_resume(c);
    }
    t->in_system = in_system;
}

/* Those that came just before a function of the system, which may wait for them, or during another handler. */
void x64_signals_in_system(struct x64_cpu *c)
{
    struct x64_thread *t = X64_THREAD(c);
    uint32_t signals;
    while ((signals = __atomic_exchange_n(&t->signals, 0, __ATOMIC_ACQ_REL))) {
        for (int number = 1; number < SIGNALS; ++number) {
            if (!(signals >> number & 1) || !handled(number)) continue;
            siginfo_t info = t->waiting[number];
            sigset_t mask, more = handlers[number].sa_mask;
            if (!(handlers[number].sa_flags & X_NODEFER)) sigaddset(&more, number);
            pthread_sigmask(SIG_BLOCK, &more, &mask);
            deliver_in_system(c, &info, &mask);
            pthread_sigmask(SIG_SETMASK, &mask, NULL);
        }
    }
}

/* A signal from outside. In a function of the system the program's handler runs at once, as that function may be waiting for it. */
static void from_outside(int number, siginfo_t *info, void *context)
{
    struct x64_cpu *c = x64_this_thread();
    struct x64_thread *t = X64_THREAD(c);
    int error = errno;
    if (!handled(number)) return;
    if (t->in_system || !x64_inside(c)) {
        deliver_in_system(c, info, &((ucontext_t *)context)->uc_sigmask);
        x64_signals_in_system(c);
    } else {
        t->waiting[number] = *info;
        __atomic_or_fetch(&t->signals, 1u << number, __ATOMIC_ACQ_REL);
        c->wanted = 1;
    }
    errno = error;
}

static void fault(int number, siginfo_t *info, void *context)
{
    ucontext_t *u = context;
    uint64_t pc = u->uc_mcontext->__ss.__pc, address = u->uc_mcontext->__es.__far;
    if (pc == address && x64_is_code(pc)) { /* the system jumped into the program */
        s32_debug("a call from the system to 0x%llx without an entry", pc);
        u->uc_mcontext->__ss.__pc = (uint64_t)x64_entry(pc, NULL);
        return;
    }
    struct x64_cpu *c = x64_this_thread();
    struct x64_thread *t = X64_THREAD(c);
    if (x64_engine_fault(c, context)) return;
    t->trap_error = 4 | (u->uc_mcontext->__es.__esr >> 5 & 2);
    if (number == SIGBUS && address < (uint64_t)t->stack && address >= (uint64_t)t->stack - 0x4000 && pthread_main_np())
        number = info->si_signo = SIGSEGV; /* the end of its stack */
    info->si_code = number == SIGSEGV ? SEGV_MAPERR : BUS_ADRERR;
    if (!t->in_system && x64_at_fault(c, context)) {
        if (!x64_read_class(c) && !x64_exception(c, number, info->si_code, address)) {
            if (!handled(number)) die(c, number, address);
            deliver(c, info, &u->uc_sigmask);
        }
        pthread_sigmask(SIG_SETMASK, &u->uc_sigmask, NULL);
        x64_resume(c);
    }
    if (pc == address && c->rip == pc && t->in_system && handled(number)) { /* the program jumped there */
        t->in_system = 0;
        deliver(c, info, &u->uc_sigmask);
        pthread_sigmask(SIG_SETMASK, &u->uc_sigmask, NULL);
        x64_resume(c);
    }
    uint64_t rip = c->rip;
    if (t->in_system && x64_exception(c, number, info->si_code, address)) {
        if (c->rip == rip) return;
        pthread_sigmask(SIG_SETMASK, &u->uc_sigmask, NULL);
        x64_resume(c);
    }
    if (handled(number) && t->in_system) {
        deliver_in_system(c, info, &u->uc_sigmask);
        return;
    }
    fprintf(stderr, "x64silicon: %s in native code (address 0x%llx)\n", strsignal(number), address);
    show_place(pc);
    show_place(u->uc_mcontext->__ss.__lr & (1ull << 47) - 1);
    show_frames(u->uc_mcontext->__ss.__fp, 60);
    show(c, number, address);
    sigaction(number, &before[number], NULL);
}

static int install(int number, const struct sigaction *new, struct sigaction *old)
{
    if (number < 1 || number >= SIGNALS || (new && (number == SIGKILL || number == SIGSTOP))) {
        errno = EINVAL;
        return -1;
    }
    pthread_mutex_lock(&lock);
    if (old) *old = handlers[number];
    int result = 0;
    if (new) {
        handlers[number] = *new;
        if (number != SIGSEGV && number != SIGBUS) {
            struct sigaction host = {.sa_mask = new->sa_mask, .sa_flags = new->sa_flags & ~(X_ONSTACK | X_RESETHAND)};
            if (handled(number)) {
                host.sa_sigaction = from_outside;
                host.sa_flags |= SA_SIGINFO;
            } else {
                host.sa_handler = new->sa_handler;
            }
            result = sigaction(number, &host, NULL);
        }
    }
    pthread_mutex_unlock(&lock);
    return result;
}

static uint64_t argument(const struct x64_cpu *c, unsigned n)
{
    static const uint8_t order[] = {X_RDI, X_RSI, X_RDX, X_RCX, X_R8, X_R9};
    return c->r[order[n]];
}

int x64_sigaction(struct x64_cpu *c)
{
    c->r[X_RAX] = (uint64_t)install((int)argument(c, 0), (const void *)argument(c, 1), (void *)argument(c, 2));
    return 0;
}

int x64_set_signal(struct x64_cpu *c)
{
    struct sigaction new = {.sa_handler = (void (*)(int))argument(c, 1), .sa_flags = SA_RESTART}, old;
    c->r[X_RAX] = install((int)argument(c, 0), &new, &old) ? (uint64_t)SIG_ERR : (uint64_t)old.sa_handler;
    return 0;
}

int x64_sigaltstack(struct x64_cpu *c)
{
    const stack_t *new = (const void *)argument(c, 0);
    stack_t *old = (void *)argument(c, 1), *other = &X64_THREAD(c)->other_stack, was = *other;
    int result = 0;
    if (new && other->ss_flags & SS_ONSTACK) {
        errno = EPERM;
        result = -1;
    } else if (new && !(new->ss_flags & SS_DISABLE) && new->ss_size < MINSIGSTKSZ) {
        errno = ENOMEM;
        result = -1;
    } else if (new) {
        *other = *new;
    }
    if (old && !result) *old = was;
    c->r[X_RAX] = (uint64_t)result;
    return 0;
}

void x64_signals_start(void)
{
    struct sigaction host = {.sa_sigaction = fault, .sa_flags = SA_SIGINFO | SA_NODEFER};
    sigaction(SIGSEGV, &host, &before[SIGSEGV]);
    sigaction(SIGBUS, &host, &before[SIGBUS]);
}
