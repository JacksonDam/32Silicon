/* Objective-C only for its exceptions: a level also ends when a host exception unwinds through it. */
#if defined(__x86_64__)

#include "backend.h"
#include "fault_report.h"
#include "../gmem.h"
#include "../log.h"

#include <architecture/i386/table.h>
#include <errno.h>
#include <i386/user_ldt.h>
#include <mach/mach.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <sys/ucontext.h>
#include <unistd.h>

/* A run of guest code. While it lasts, r14 holds host_sp: the host stack that its calls of host functions run on. */
struct c32_level {
    uint64_t host_sp;
    uint32_t exit_sp;
    uint32_t slot;
    struct c32_level *outer;
    struct gthread *thread;
    uint32_t saved_sp;
    int saved_depth;
    int saved_held;
    uint32_t esp; /* of the code that the level interrupted */
};

struct host_fault;

struct c32_thread {
    struct c32_level *level;
    uint32_t stub;
    uint32_t called; /* where the last system call by an instruction ended */
    int unhandled;
    const struct cpu_state *resume;
    const struct host_fault *back;
    void *signal_stack;
};

extern uint64_t s32_run_compat32(uint32_t eip, uint32_t esp, uint16_t cs32, struct c32_level *level);
extern void s32_c32_gateway(void);
__attribute__((noreturn)) extern void s32_c32_leave(uint64_t host_sp, uint64_t result);
__attribute__((noreturn)) extern void s32_c32_switch(void);

uint16_t s32_c32_cs32;
uint8_t s32_load_data_segments;
uint32_t s32_c32_landing;

static _Thread_local struct gthread *active;
static _Thread_local uint32_t pending_pop;
static _Thread_local int pending_fp;
static _Thread_local double pending_fpv;
static _Thread_local uint8_t pending_fpx[10];
static int mode_guards_disabled;
int s32_translated;

enum {
    kExitFar = RUNTIME_CODE + 0x0010,
    kGatewayFar = RUNTIME_CODE + 0x0040,
    kReturn64 = RUNTIME_CODE + 0x1000,
    kReturn64Alt = RUNTIME_CODE + 0x1040,
    kGateway64 = RUNTIME_CODE + 0x1080,
    kGateway64Alt = RUNTIME_CODE + 0x10c0,
    kLanding32 = RUNTIME_CODE + 0x2000,
    kLanding32Alt = RUNTIME_CODE + 0x2040,
    kWrongModeTo64 = RUNTIME_DATA + 0,
    kWrongModeTo32 = RUNTIME_DATA + 4,
    kModeGuardFailed = RUNTIME_DATA + 8,
};

struct __attribute__((packed)) far_ptr32 {
    uint32_t offset;
    uint16_t selector;
};

static int translated(void)
{
    int value = 0;
    size_t size = sizeof(value);
    return sysctlbyname("sysctl.proc_translated", &value, &size, NULL, 0) == 0 && value == 1;
}

static int allocate_cs32(void)
{
    ldt_entry_t entry;
    memset(&entry, 0, sizeof(entry));
    entry.code.limit00 = 0xffff;
    entry.code.type = DESC_CODE_READ;
    entry.code.dpl = 3;
    entry.code.present = 1;
    entry.code.limit16 = 0x0f;
    entry.code.opsz = DESC_CODE_32B;
    entry.code.granular = DESC_GRAN_PAGE;
    const int index = 32;
    if (i386_set_ldt(index, &entry, 1) < 0) {
        if (errno == EPERM && !s32_translated) {
            s32_error("this macOS release does not let 64-bit apps run 32-bit code; "
                      "update to macOS 10.15.4 or later, or use the interpreter");
        }
        s32_log_errno("i386_set_ldt");
        return -1;
    }
    s32_c32_cs32 = s32_guest_cs = (uint16_t)((index << 3) | 7);
    __asm__ volatile("movw %%ss, %0" : "=m"(s32_guest_ds));
    return 0;
}

static uint8_t *emit(uint8_t *p, const void *bytes, size_t size)
{
    memcpy(p, bytes, size);
    return p + size;
}

static uint8_t *emit32(uint8_t *p, uint32_t v)
{
    memcpy(p, &v, 4);
    return p + 4;
}

static uint8_t *emit_recovery32(uint8_t *p, uint32_t counter, uint32_t retry, uint16_t cs64)
{
    static const uint8_t lock_inc[] = {0xf0, 0xff, 0x05};
    p = emit(p, lock_inc, sizeof(lock_inc));
    p = emit32(p, counter);
    if (!retry) {
        *p++ = 0xcc;
        return p;
    }
    *p++ = 0xea;
    p = emit32(p, retry);
    memcpy(p, &cs64, 2);
    return p + 2;
}

static void emit_gateway64(uint8_t *p, uint32_t retry, uint16_t cs64)
{
    if (!mode_guards_disabled) {
        static const uint8_t probe[] = {0x31, 0xc0, 0x40, 0x90, 0x85, 0xc0, 0x75, 0x0c};
        p = emit(p, probe, sizeof(probe));
    }
    p[0] = 0x48;
    p[1] = 0xb8;
    uint64_t target = (uint64_t)(uintptr_t)s32_c32_gateway;
    memcpy(p + 2, &target, 8);
    p[10] = 0xff;
    p[11] = 0xe0;
    p += 12;
    if (!mode_guards_disabled) {
        emit_recovery32(p, retry ? kWrongModeTo64 : kModeGuardFailed, retry, cs64);
    }
}

static void emit_return64(uint8_t *p, uint32_t retry, uint16_t cs64)
{
    static const uint8_t return64[] = {
        0x48, 0xc1, 0xe2, 0x20,
        0x89, 0xc0,
        0x48, 0x09, 0xd0,
        0x4c, 0x87, 0xf4,
        0x48, 0x8b, 0x4c, 0x24, 0x10,
        0x44, 0x89, 0x71, 0x08,
        0x48, 0x83, 0xc4, 0x18,
        0x41, 0x5f,
        0x41, 0x5e,
        0x41, 0x5d,
        0x41, 0x5c,
        0x5b,
        0x5d,
        0xc3,
    };
    if (!mode_guards_disabled) {
        static const uint8_t probe[] = {0x31, 0xc9, 0x41, 0xff, 0xc1, 0x85, 0xc9, 0x75,
                                        (uint8_t)sizeof(return64)};
        p = emit(p, probe, sizeof(probe));
    }
    p = emit(p, return64, sizeof(return64));
    if (!mode_guards_disabled) {
        emit_recovery32(p, retry ? kWrongModeTo64 : kModeGuardFailed, retry, cs64);
    }
}

static void emit_landing32(uint32_t at, uint32_t retry)
{
    uint8_t *p = g2h(at);
    static const uint8_t probe[] = {0x31, 0xc9, 0x41, 0xff, 0xc1, 0x85, 0xc9, 0x74, 0x01, 0xc3};
    p = emit(p, probe, sizeof(probe));
    static const uint8_t lock_inc_rip[] = {0xf0, 0xff, 0x05};
    p = emit(p, lock_inc_rip, sizeof(lock_inc_rip));
    uint32_t counter = retry ? kWrongModeTo32 : kModeGuardFailed;
    p = emit32(p, counter - (h2g(p) + 4));
    if (!retry) {
        *p = 0xcc;
        return;
    }
    static const uint8_t store_r14[] = {0x41, 0xc7, 0x06};
    p = emit(p, store_r14, sizeof(store_r14));
    p = emit32(p, retry);
    static const uint8_t ljmp_r14[] = {0x41, 0xff, 0x2e};
    emit(p, ljmp_r14, sizeof(ljmp_r14));
}

static void write_stub_code(uint32_t address, uint32_t id)
{
    uint8_t *stub = g2h(address);
    memset(stub, 0xcc, STUB_SIZE);
    stub[0] = 0x68;
    emit32(stub + 1, id);
    stub[5] = 0xff;
    stub[6] = 0x2d;
    emit32(stub + 7, kGatewayFar);
}

enum { LEFT_LEVELS = 16, FRAME_GAP = 128, SIGNAL_STACK = 0x20000, RED_ZONE = 128 };
enum { PF_PRESENT = 1, PF_WRITE = 2, PF_USER = 4, PF_FETCH = 16 };
enum { FLAGS_USER = 0x200cd5, FLAG_DF = 0x400, FLAG_TF = 0x100 };

static struct c32_thread *thread_of(struct gthread *g) { return g ? g->backend : NULL; }

/* The kernel adds the segment registers to the context of a thread with an LDT, which moves the floating-point state. */
static uint8_t *context_fx(const ucontext_t *uc)
{
    size_t size = uc->uc_mcsize;
    int full = size == sizeof(_STRUCT_MCONTEXT64_FULL) || size == sizeof(_STRUCT_MCONTEXT_AVX64_FULL) ||
               size == sizeof(_STRUCT_MCONTEXT_AVX512_64_FULL);
    return full ? (uint8_t *)&((_STRUCT_MCONTEXT64_FULL *)(void *)uc->uc_mcontext)->__fs.__fpu_fcw
                : (uint8_t *)&uc->uc_mcontext->__fs.__fpu_fcw;
}

/* Rosetta's signal contexts hold the x87 registers in their physical order, the processor's from the top of the stack on. */
static void copy_fx(uint8_t *to, const uint8_t *from, int to_context)
{
    memcpy(to, from, sizeof(((struct cpu_state *)0)->fx));
    unsigned top = (from[3] >> 3) & 7;
    if (!s32_translated || !top) return;
    for (unsigned k = 0; k < 8; ++k)
        memcpy(to + 32 + 16 * (to_context ? (k + top) & 7 : k), from + 32 + 16 * (to_context ? k : (k + top) & 7), 16);
}

static void state_from_context(const ucontext_t *uc, struct cpu_state *s)
{
    const _STRUCT_X86_THREAD_STATE64 *ss = &uc->uc_mcontext->__ss;
    const uint64_t regs[8] = {ss->__rax, ss->__rcx, ss->__rdx, ss->__rbx, ss->__rsp, ss->__rbp, ss->__rsi, ss->__rdi};
    for (int k = 0; k < 8; ++k) s->regs[k] = (uint32_t)regs[k];
    s->eip = (uint32_t)ss->__rip;
    s->eflags = (uint32_t)ss->__rflags;
    copy_fx(s->fx, context_fx(uc), 0);
    s->fs = (uint16_t)ss->__fs;
    s->gs = (uint16_t)ss->__gs;
}

/* The thread goes on with s in the run of guest code l. */
static void state_to_context(ucontext_t *uc, const struct cpu_state *s, struct gthread *g, struct c32_level *l)
{
    _STRUCT_X86_THREAD_STATE64 *ss = &uc->uc_mcontext->__ss;
    ss->__rax = s->regs[0];
    ss->__rcx = s->regs[1];
    ss->__rdx = s->regs[2];
    ss->__rbx = s->regs[3];
    ss->__rsp = s->regs[4];
    ss->__rbp = s->regs[5];
    ss->__rsi = s->regs[6];
    ss->__rdi = s->regs[7];
    ss->__rip = s->eip;
    const uint32_t flags = FLAGS_USER | FLAG_DF | FLAG_TF;
    ss->__rflags = (ss->__rflags & ~(uint64_t)flags) | (s->eflags & flags);
    ss->__r14 = l->host_sp;
    ss->__cs = s32_c32_cs32;
    ss->__fs = s->fs;
    copy_fx(context_fx(uc), s->fx, 1);
    thread_of(g)->level = l;
    g->sp = l->saved_sp;
    g->depth = l->saved_depth + 1;
    g->sig_held = 0;
}

/* What the guest had when it called the host function that is running. */
static void state_at_call(struct gthread *g, struct cpu_state *s)
{
    const struct c32_thread *t = thread_of(g);
    const uint64_t *kept = (const uint64_t *)(uintptr_t)t->level->host_sp;
    memset(s, 0, sizeof(*s));
    s->regs[3] = (uint32_t)kept[-1];
    s->regs[5] = (uint32_t)kept[-2];
    s->regs[6] = (uint32_t)kept[-3];
    s->regs[7] = (uint32_t)kept[-4];
    s->regs[4] = g->sp;
    s->eip = t->stub;
    s->eflags = 0x202;
    __asm__ volatile("movw %%fs, %0; movw %%gs, %1" : "=m"(s->fs), "=m"(s->gs));
}

static void fx_now(struct cpu_state *s)
{
    uint8_t now[512] __attribute__((aligned(16)));
    __asm__ volatile("fxsave %0" : "=m"(now));
    memcpy(s->fx, now, sizeof(s->fx));
}

static int returned_to(uint32_t esp, uint32_t slot) { return esp - slot - 4 < FRAME_GAP - 4; }

/* A guest longjmp out of a callback leaves the callback's level, and the host functions below it, on the host stack.
   This is the level that runs the code at esp, once many have been left; otherwise the innermost. */
static struct c32_level *level_running(const struct gthread *g, uint32_t esp)
{
    struct c32_level *innermost = thread_of((struct gthread *)g)->level, *l = innermost;
    unsigned n = 0;
    while (l->outer && l->saved_depth && l->esp >= g->stack_low && l->esp <= esp && esp <= g->stack_high) {
        l = l->outer;
        ++n;
    }
    return n < LEFT_LEVELS ? innermost : l;
}

static void describe_fault(int sig, const siginfo_t *info, const ucontext_t *uc, uint32_t eip, struct cpu_fault *f)
{
    const _STRUCT_X86_EXCEPTION_STATE64 *es = &uc->uc_mcontext->__es;
    int page = (sig == SIGSEGV || sig == SIGBUS) && es->__trapno == 14;
    memset(f, 0, sizeof(*f));
    if (page) {
        uint32_t a = (uint32_t)(uintptr_t)info->si_addr;
        int prot = gmem_page_prot(a), known = a < GMEM_PAGE || prot >= 0;
        uint32_t err = PF_USER | (es->__err & PF_WRITE) | (a == eip || (es->__err & PF_FETCH) ? PF_FETCH : 0);
        if ((err & PF_WRITE) && prot > 0) err |= PF_PRESENT;
        *f = (struct cpu_fault){known ? SIGBUS : SIGSEGV, known ? 2 : 1, a, 14, err, a};
        return;
    }
    switch (es->__trapno) {
    case 0: *f = (struct cpu_fault){SIGFPE, FPE_INTDIV, eip, 0, 0, 0}; break;
    case 1: case 3: *f = (struct cpu_fault){SIGTRAP, TRAP_BRKPT, eip, es->__trapno, 0, 0}; break;
    case 6: *f = (struct cpu_fault){SIGILL, ILL_ILLOPC, eip, 6, 0, 0}; break;
    case 13: *f = (struct cpu_fault){SIGSEGV, 0, 0, 13, es->__err, 0}; break;
    default: *f = (struct cpu_fault){sig, info->si_code, (uint32_t)(uintptr_t)info->si_addr, es->__trapno, es->__err, 0}; break;
    }
}

struct host_fault {
    struct cpu_fault fault;
    struct cpu_state state;
    size_t size;
    uint8_t context[];
};

/* Runs the guest's handler for a fault inside a host function, on the stack of that function, which goes on where it
   was if the handler leaves the registers alone. */
__attribute__((noreturn)) static void run_host_fault(struct host_fault *h)
{
    struct gthread *g = gthread_current();
    struct c32_thread *t = thread_of(g);
    uint32_t stub = t->stub;
    int r = s32_signal_fault_nested(g, &h->fault, &h->state);
    if (r == 2) cpu_resume(&h->state);
    t->stub = stub;
    t->unhandled = !r;
    t->back = h;
    s32_c32_switch();
}

static int fault_in_host_function(struct gthread *g, int sig, const siginfo_t *info, ucontext_t *uc)
{
    struct c32_thread *t = thread_of(g);
    _STRUCT_X86_THREAD_STATE64 *ss = &uc->uc_mcontext->__ss;
    if (!t->level || !g->depth || t->unhandled || (uintptr_t)info->si_addr >> 32) return 0;
    if (sig != SIGSEGV && sig != SIGBUS) return 0;
    struct cpu_fault f;
    struct cpu_state s;
    describe_fault(sig, info, uc, 0xffffffffu, &f);
    state_at_call(g, &s);
    struct c32_level *l = level_running(g, s.regs[4]);
    if (l != t->level) {
        copy_fx(s.fx, context_fx(uc), 0);
        if (!s32_signal_fault(g, &f, &s)) return 0;
        state_to_context(uc, &s, g, l);
        return 1;
    }
    uint64_t sp = (ss->__rsp - RED_ZONE - sizeof(struct host_fault) - uc->uc_mcsize) & ~63ull;
    struct host_fault *h = (struct host_fault *)(uintptr_t)sp;
    h->fault = f;
    h->state = s;
    h->size = uc->uc_mcsize;
    copy_fx(h->state.fx, context_fx(uc), 0);
    memcpy(h->context, uc->uc_mcontext, h->size);
    ss->__rdi = sp;
    ss->__rsp = sp - 8;
    ss->__rip = (uintptr_t)run_host_fault;
    ss->__rflags &= ~(uint64_t)FLAG_DF;
    return 1;
}

static void set_context_mask(ucontext_t *uc)
{
    sigset_t now;
    pthread_sigmask(SIG_BLOCK, NULL, &now);
    uc->uc_sigmask = now;
}

/* int $0x80, int $0x81 and sysenter, which the kernel refuses to a 64-bit process. Rosetta reports the first two as
   illegal instructions with the address of the end, just as an ud2 behind one. */
static int system_call_at(ucontext_t *uc, struct gthread *g)
{
    _STRUCT_X86_THREAD_STATE64 *ss = &uc->uc_mcontext->__ss;
    uint32_t eip = (uint32_t)ss->__rip, a = (uint32_t)ss->__rax, next = eip + 2;
    if (eip < 2 || !gmem_is_mapped(eip - 2, 4)) return 0;
    const uint8_t *p = g2h(eip);
    int enter = p[0] == 0x0f && p[1] == 0x34;
    if (!enter && !(p[0] == 0xcd && (p[1] | 1) == 0x81)) {
        struct c32_thread *t = thread_of(g);
        int same = t->called == eip && p[0] == 0x0f && p[1] == 0x0b;
        p -= 2;
        next = eip;
        t->called = 0;
        if (uc->uc_mcontext->__es.__trapno != 6 || same || p[0] != 0xcd || (p[1] | 1) != 0x81) return 0;
        t->called = eip;
    }
    int trap = enter ? (int)(a >> 31) : p[1] == 0x81;
    struct cpu_state s;
    state_from_context(uc, &s);
    if (enter) {
        s.regs[4] = s.regs[1];
        next = s.regs[2];
    }
    s32_system_call(g, trap ? SYSTEM_CALL_MACH | ((a >> 31 ? 0 - a : a) & 0xffff) : a & 0xffff, next, &s.regs[4], &s.eip);
    state_to_context(uc, &s, g, level_running(g, s.regs[4]));
    return 1;
}

static void compat32_fault(int signal_number, siginfo_t *info, void *opaque)
{
    if (s32_fault_came_back(info)) return;
    ucontext_t *context = opaque;
    _STRUCT_X86_THREAD_STATE64 *ss = &context->uc_mcontext->__ss;
    if (s32_signal_entry && ss->__rip == s32_signal_entry && signal_number != SIGTRAP) return;
    struct gthread *g = gthread_signal_current();
    struct c32_thread *t = thread_of(g);
    if (t && ss->__rip == (uintptr_t)s32_c32_switch) {
        if (t->resume) {
            state_to_context(context, t->resume, g, level_running(g, t->resume->regs[4]));
            t->resume = NULL;
            return;
        }
        if (t->back) {
            memcpy(context->uc_mcontext, t->back->context, t->back->size);
            t->back = NULL;
            return;
        }
    }
    int guest = (ss->__cs & 0xffff) == s32_c32_cs32;
    if (signal_number == SIGTRAP && context->uc_mcontext->__es.__trapno == 1 && (!guest || (uint32_t)ss->__rip >= STUB_BASE)) {
        ss->__rflags &= ~(uint64_t)FLAG_TF;
        return;
    }
    if (guest && t && t->level && system_call_at(context, g)) return;
    if (guest && t && t->level && s32_fault_handlers) {
        struct cpu_fault f;
        struct cpu_state s;
        state_from_context(context, &s);
        describe_fault(signal_number, info, context, s.eip, &f);
        if (s32_signal_fault(g, &f, &s)) {
            state_to_context(context, &s, g, level_running(g, s.regs[4]));
            set_context_mask(context);
            return;
        }
    }
    if (guest) {
        struct cpu_state s;
        state_from_context(context, &s);
        char what[64];
        snprintf(what, sizeof(what), "signal %d in 32-bit code", signal_number);
        s32_leave_to_exit(what);
        cpu_report_crash(what, s.eip, s.regs, s.eflags, (uint32_t)(uintptr_t)info->si_addr);
        _exit(128 + signal_number);
    }
    if (s32_fault_offered(signal_number, info, context)) return;
    if (t && s32_fault_handlers && fault_in_host_function(g, signal_number, info, context)) {
        if ((ss->__cs & 0xffff) == s32_c32_cs32) set_context_mask(context);
        return;
    }
    fault_report(signal_number, info->si_addr, context);
}

static int compat32_init(void)
{
    if (!gmem_identity()) {
        s32_error("the compat32 backend needs the identity-mapped guest window");
        return -1;
    }
    s32_translated = translated();
    const char *segments = getenv("S32_LOAD_DATA_SEGMENTS");
    s32_load_data_segments = segments && segments[0] ? strcmp(segments, "0") != 0 : !s32_translated;
    mode_guards_disabled = getenv("S32_NO_MODE_GUARDS") != NULL;
    s32_debug("compat32: host is %s x86_64, data segments %s",
              s32_translated ? "Rosetta" : "native", s32_load_data_segments ? "loaded" : "left as is");
    if (allocate_cs32() != 0) return -1;

    uint16_t cs64 = 0;
    __asm__ volatile("movw %%cs, %0" : "=r"(cs64));
    uint8_t *code = g2h(RUNTIME_CODE);
    memset(code, 0xcc, RUNTIME_CODE_SIZE);
    code[0] = 0xff;
    code[1] = 0x2d;
    emit32(code + 2, kExitFar);
    struct far_ptr32 exit_far = {.offset = kReturn64, .selector = cs64};
    memcpy(g2h(kExitFar), &exit_far, sizeof(exit_far));
    struct far_ptr32 gateway_far = {.offset = kGateway64, .selector = cs64};
    memcpy(g2h(kGatewayFar), &gateway_far, sizeof(gateway_far));
    emit_return64(g2h(kReturn64), kReturn64Alt, cs64);
    emit_return64(g2h(kReturn64Alt), 0, cs64);
    emit_gateway64(g2h(kGateway64), kGateway64Alt, cs64);
    emit_gateway64(g2h(kGateway64Alt), 0, cs64);
    emit_landing32(kLanding32, kLanding32Alt);
    emit_landing32(kLanding32Alt, 0);
    s32_c32_landing = kLanding32;
    for (uint32_t id = 0; id < STUB_CAPACITY; ++id) {
        write_stub_code(STUB_BASE + id * STUB_SIZE, id);
    }

    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_sigaction = compat32_fault;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&action.sa_mask);
    s32_find_signal_entry();
    sigaction(SIGSEGV, &action, NULL);
    sigaction(SIGBUS, &action, NULL);
    sigaction(SIGILL, &action, NULL);
    sigaction(SIGFPE, &action, NULL);
    sigaction(SIGTRAP, &action, NULL);
    return 0;
}

static void compat32_write_stub(uint32_t address, uint32_t id)
{
    (void)address;
    (void)id;
}

static int compat32_thread_init(struct gthread *g)
{
    struct c32_thread *t = calloc(1, sizeof(*t));
    if (!t) return -1;
    void *stack = mmap(NULL, SIGNAL_STACK, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    if (stack == MAP_FAILED) {
        free(t);
        return -1;
    }
    t->signal_stack = stack;
    const stack_t use = {.ss_sp = stack, .ss_size = SIGNAL_STACK};
    sigaltstack(&use, NULL);
    g->backend = t;
    active = g;
    return 0;
}

static void compat32_thread_free(struct gthread *g)
{
    struct c32_thread *t = thread_of(g);
    if (active == g) active = NULL;
    if (!t) return;
    const stack_t none = {.ss_flags = SS_DISABLE, .ss_size = MINSIGSTKSZ};
    sigaltstack(&none, NULL);
    munmap(t->signal_stack, SIGNAL_STACK);
    g->backend = NULL;
    free(t);
}

/* the signals waiting when a host function returns */
static __attribute__((noinline)) void signals_after(struct gthread *g, struct gcall *call)
{
    struct cpu_state s;
    state_at_call(g, &s);
    fx_now(&s);
    s.regs[0] = call->eax;
    s.regs[2] = call->edx;
    s.regs[4] = call->sp + 4 + call->pop;
    s.eip = call->ret;
    if (s32_signal_deliver_nested(g, &s) == 2) cpu_resume(&s);
}

static int compat32_signal_here(struct gthread *g, void *context, int system_call)
{
    struct c32_thread *t = thread_of(g);
    ucontext_t *uc = context;
    if (!t || !t->level || !g->depth || t->unhandled) return 0;
    struct cpu_state s;
    if ((uc->uc_mcontext->__ss.__cs & 0xffff) == s32_c32_cs32) {
        if (uc->uc_mcontext->__ss.__rip >= STUB_BASE) return 0;
        state_from_context(uc, &s);
        if (s32_signal_inject(g, &s)) {
            state_to_context(uc, &s, g, level_running(g, s.regs[4]));
            set_context_mask(uc);
        }
        return 1;
    }
    if (!system_call || !g->sp) return 0;
    state_at_call(g, &s);
    copy_fx(s.fx, context_fx(uc), 0);
    uint32_t stub = t->stub;
    if (s32_signal_deliver_nested(g, &s) == 2) cpu_resume(&s);
    t->stub = stub;
    return 1;
}

uint64_t s32_c32_dispatch(uint32_t id, uint32_t *args, uint32_t ret)
{
    struct gthread *g = active ? active : gthread_attach();
    struct gcall call;
    memset(&call, 0, sizeof(call));
    call.args = args;
    call.sp = (uint32_t)(uintptr_t)args - 4;
    call.ret = ret;
    call.id = id;
    if (__builtin_expect(g->begun != NULL, 0)) cpu_begun(g);
    struct c32_thread *t = g->backend;
    uint32_t saved = g->sp, stub = t->stub;
    g->sp = call.sp;
    t->stub = STUB_BASE + id * STUB_SIZE;
    bridge_dispatch(id, &call);
    if (__builtin_expect(cpu_others_wrote(), 0)) s32_forget_written_code();
    if (__builtin_expect(__atomic_load_n(&g->sig_pending, __ATOMIC_RELAXED) != 0, 0)) signals_after(g, &call);
    g->sp = saved;
    t->stub = stub;
    pending_pop = call.pop;
    pending_fp = call.fp;
    pending_fpv = call.fpv;
    if (call.fp == 2) memcpy(pending_fpx, call.fpx, sizeof(pending_fpx));
    return ((uint64_t)call.edx << 32) | call.eax;
}

uint32_t s32_c32_finish(void)
{
    if (pending_fp == 2) {
        pending_fp = 0;
        __asm__ volatile("fldt %0" : : "m"(pending_fpx));
    } else if (pending_fp) {
        pending_fp = 0;
        __asm__ volatile("fldl %0" : : "m"(pending_fpv));
    }
    uint32_t pop = pending_pop;
    pending_pop = 0;
    return pop;
}

static void level_begin(struct gthread *g, struct c32_level *l, uint32_t slot)
{
    struct c32_thread *t = g->backend;
    active = g;
    *l = (struct c32_level){.slot = slot, .outer = t->level, .thread = g, .saved_sp = g->sp, .saved_depth = g->depth, .saved_held = g->sig_held, .esp = g->sig_sp ? g->sig_sp : g->sp};
    t->level = l;
    g->sig_sp = 0;
    g->sig_held = 0;
    ++g->depth;
}

static void level_end(struct c32_level *l)
{
    thread_of(l->thread)->level = l->outer;
    l->thread->sp = l->saved_sp;
    l->thread->depth = l->saved_depth;
    l->thread->sig_held = l->saved_held;
}

static uint64_t compat32_call(struct gthread *g, uint32_t function, const uint32_t *args,
                              unsigned count, double *fp)
{
    uint32_t sp = cpu_frame_top(g, count + 1);
    gw32(sp, EXIT_STUB);
    for (unsigned k = 0; k < count; ++k) gw32(sp + 4 + 4 * k, args[k]);
    gw32(sp - 4, function);
    __attribute__((cleanup(level_end))) struct c32_level level;
    level_begin(g, &level, sp);
    uint64_t result = s32_run_compat32(kLanding32, sp - 4, s32_c32_cs32, &level);
    if (__builtin_expect(!returned_to(level.exit_sp, sp), 0)) {
        for (struct c32_level *l = level.outer; l; l = l->outer) {
            if (!returned_to(level.exit_sp, l->slot)) continue;
            l->exit_sp = level.exit_sp;
            s32_c32_leave(l->host_sp, result);
        }
    }
    if (fp) {
        double value;
        __asm__ volatile("fstpl %0" : "=m"(value));
        *fp = value;
    }
    return result;
}

static int compat32_fpu(struct gthread *g, struct cpu_fpu *fpu, int set)
{
    (void)g;
    uint8_t env[28];
    __asm__ volatile("fnstenv %0" : "=m"(env));
    __asm__ volatile("fldenv %0" : : "m"(env));
    uint32_t mxcsr;
    __asm__ volatile("stmxcsr %0" : "=m"(mxcsr));
    if (!set) {
        memcpy(&fpu->cw, env, 2);
        memcpy(&fpu->sw, env + 4, 2);
        fpu->mxcsr = mxcsr;
        return 0;
    }
    uint16_t sw;
    memcpy(&sw, env + 4, 2);
    sw = (uint16_t)((sw & ~0xbfu) | (fpu->sw & 0x3fu));
    memcpy(env, &fpu->cw, 2);
    memcpy(env + 4, &sw, 2);
    __asm__ volatile("fldenv %0" : : "m"(env));
    mxcsr = fpu->mxcsr;
    __asm__ volatile("ldmxcsr %0" : : "m"(mxcsr));
    return 0;
}

__attribute__((noreturn)) static void compat32_start(struct gthread *g, uint32_t eip, uint32_t esp)
{
    uint32_t sp = esp - 4;
    gw32(sp, eip);
    struct c32_level level;
    level_begin(g, &level, 0);
    s32_run_compat32(kLanding32, sp, s32_c32_cs32, &level);
    s32_fatal("guest entry point returned");
}

__attribute__((noreturn)) static void compat32_resume(struct gthread *g, const struct cpu_state *s)
{
    struct c32_thread *t = thread_of(g);
    if (!t->level) s32_fatal("no guest code to resume");
    t->resume = s;
    s32_c32_switch();
}

static int compat32_many_left(struct gthread *g, uint32_t esp)
{
    struct c32_thread *t = thread_of(g);
    return t && t->level && level_running(g, esp) != t->level;
}

static int compat32_thread_state(struct gthread *g, uint32_t regs[16], uint8_t fx[288])
{
    struct c32_thread *t = thread_of(g);
    if (!t || !t->level) return -1;
    struct cpu_state s;
    state_at_call(g, &s);
    if (pthread_equal((pthread_t)g->host_thread, pthread_self())) {
        fx_now(&s);
    } else {
        mach_port_t port = pthread_mach_thread_np((pthread_t)g->host_thread);
        x86_thread_state64_t ts;
        x86_float_state64_t fs;
        mach_msg_type_number_t count = x86_THREAD_STATE64_COUNT;
        if (thread_get_state(port, x86_THREAD_STATE64, (thread_state_t)&ts, &count) != KERN_SUCCESS) return -1;
        count = x86_FLOAT_STATE64_COUNT;
        if (thread_get_state(port, x86_FLOAT_STATE64, (thread_state_t)&fs, &count) == KERN_SUCCESS)
            memcpy(s.fx, &fs.__fpu_fcw, sizeof(s.fx));
        if (ts.__rip >> 32 == 0 && !(ts.__rip >= RUNTIME_CODE && ts.__rip < RUNTIME_CODE + RUNTIME_CODE_SIZE)) {
            const uint64_t now[8] = {ts.__rax, ts.__rcx, ts.__rdx, ts.__rbx, ts.__rsp, ts.__rbp, ts.__rsi, ts.__rdi};
            for (int k = 0; k < 8; ++k) s.regs[k] = (uint32_t)now[k];
            s.eip = (uint32_t)ts.__rip;
            s.eflags = (uint32_t)ts.__rflags;
        }
        s.fs = (uint16_t)ts.__fs;
    }
    static const int order[8] = {0, 3, 1, 2, 7, 6, 5, 4};
    for (int k = 0; k < 8; ++k) regs[k] = s.regs[order[k]];
    regs[8] = s32_guest_ds;
    regs[9] = s.eflags;
    regs[10] = s.eip;
    regs[11] = s32_guest_cs;
    regs[12] = regs[13] = s32_guest_ds;
    regs[14] = s.fs;
    regs[15] = THREAD_GS;
    if (fx) memcpy(fx, s.fx, sizeof(s.fx));
    return 0;
}

static void compat32_flush(uint32_t address, uint32_t size)
{
    (void)address;
    (void)size;
}

static void compat32_report_current(const char *what)
{
    struct gthread *g = gthread_signal_current();
    struct c32_thread *t = g ? thread_of(g) : NULL;
    if (!t || !t->level || !g->sp) return;
    struct cpu_state s;
    state_at_call(g, &s);
    cpu_report_sample(what, s.eip, s.regs, s.eflags);
}

void compat32_mode_guard_report(void)
{
    uint32_t to64 = gr32(kWrongModeTo64), to32 = gr32(kWrongModeTo32), failed = gr32(kModeGuardFailed);
    if (to64 || to32 || failed) {
        s32_warn("compat32: recovered %u wrong-mode arrivals at 64-bit pads and %u at 32-bit landings (%u unrecovered)",
                 to64, to32, failed);
    }
}

const struct cpu_backend compat32_backend = {
    .name = "compat32",
    .init = compat32_init,
    .write_stub = compat32_write_stub,
    .thread_init = compat32_thread_init,
    .thread_free = compat32_thread_free,
    .call = compat32_call,
    .start = compat32_start,
    .flush = compat32_flush,
    .report_current = compat32_report_current,
    .fpu = compat32_fpu,
    .thread_state = compat32_thread_state,
    .signal_here = compat32_signal_here,
    .resume = compat32_resume,
    .many_left = compat32_many_left,
};

#endif
