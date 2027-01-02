#include "bridge.h"
#include "gabi.h"
#include "../cpu/backend.h"
#include "../loader/loader.h"
#include "../ending.h"
#include "../record.h"
#include "../log.h"
#include "../fork_locks.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#define G_SIG_ERR 0xffffffffu

enum {
    G_SIG_DFL = 0,
    G_SIG_IGN = 1,
    G_SIG_HOLD = 5,
    G_SA_ONSTACK = 0x1,
    G_SA_RESTART = 0x2,
    G_SA_RESETHAND = 0x4,
    G_SA_NODEFER = 0x10,
    G_SA_SIGINFO = 0x40,
    G_SV_INTERRUPT = 0x2,
    G_SS_DISABLE = 4,
    G_MINSIGSTKSZ = 32768,
    NSIGNALS = 32,
    MAX_THREADS = 512,
    FALLBACK_NS = 50000000,
    HERE_NS = 2000000,
    HERE_NS_MOST = 32000000,
    CROWDED = 16,
    REST_NS = 1000000,
    HERE_SIGNAL = SIGEMT,
    FRAME_MAGIC = 0x53494747,
    INFO_SIZE = 64,
    UC_SIZE = 32,
    MC_SIZE = 600,
    AREA_SIZE = 32 + INFO_SIZE + UC_SIZE + MC_SIZE,
};

struct gsig {
    uint32_t handler;
    uint32_t mask;
    int32_t flags;
};

struct host_info {
    int32_t pid, uid, code, value, status;
    uint32_t addr;
};

struct catch_record {
    int sig;
    struct gthread *thread;
};

struct fallback {
    struct gthread *thread;
    int sig;
    long wait; /* from one try to the next on the thread that must run the handler, or 0 */
    struct timespec deadline;
};

int s32_fault_handlers;
static struct gsig table[NSIGNALS];
static int installed[NSIGNALS];
static int wait_refs[NSIGNALS];
static uint32_t interrupt_mask;
static pthread_mutex_t table_lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;

static struct host_info last_info[NSIGNALS];
static int pipe_fds[2] = {-1, -1};
static int delivery_running;
static int here_sent; /* threads with sig_again */
static pthread_mutex_t delivery_lock = PTHREAD_MUTEX_INITIALIZER;

static struct gthread *threads[MAX_THREADS];
static int thread_count;
static struct gthread *main_thread;
static pthread_mutex_t registry_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t process_pending;
static int reroutes[NSIGNALS];
static uint32_t sigreturn_stub;

static uint32_t bit(int sig) { return 1u << (sig - 1); }

static int valid(int sig) { return sig > 0 && sig < NSIGNALS; }

static int asynchronous(int sig)
{
    switch (sig) {
    case SIGSEGV: case SIGBUS: case SIGILL: case SIGFPE: case SIGTRAP: case SIGABRT: case SIGKILL: case SIGSTOP:
        return 0;
    }
    return valid(sig);
}

static int ignored_by_default(int sig)
{
    return sig == SIGCHLD || sig == SIGURG || sig == SIGWINCH || sig == SIGINFO || sig == SIGCONT || sig == SIGIO;
}

/* The host needs these signals itself: they are blocked in the thread's sig_mask only. The compat32 backend also gets
   the program's divide errors, illegal instructions and breakpoints as host signals. */
enum {
    MEMORY_FAULTS = 1u << (SIGSEGV - 1) | 1u << (SIGBUS - 1),
    FAULTS = MEMORY_FAULTS | 1u << (SIGFPE - 1) | 1u << (SIGILL - 1) | 1u << (SIGTRAP - 1),
};
#if defined(__x86_64__)
#define HOST_FAULTS (cpu_current_kind() == CPU_COMPAT32 ? FAULTS : MEMORY_FAULTS)
#else
#define HOST_FAULTS MEMORY_FAULTS
#endif

static uint32_t host_mask_now(void)
{
    sigset_t m;
    pthread_sigmask(SIG_BLOCK, NULL, &m);
    return (uint32_t)m;
}

/* A thread that blocks the signal of a fault repeats the instruction forever. */
static void block_all(sigset_t *before)
{
    sigset_t all = ~(sigset_t)FAULTS;
    pthread_sigmask(SIG_BLOCK, &all, before);
}

void s32_signals_thread_added(struct gthread *t)
{
    t->sig_mask = host_mask_now();
    s32_lock(&registry_lock);
    if (thread_count < MAX_THREADS) threads[thread_count++] = t;
    if (pthread_main_np()) main_thread = t;
    s32_unlock(&registry_lock);
}

/* A handler for the alternate stack of a thread is for that thread alone: Wine finds the thread's data by the stack. */
static int only_there(const struct gthread *t, int sig)
{
    return t->sig_alternate && (table[sig].flags & G_SA_ONSTACK) && !(t->sig_wait & bit(sig));
}

/* The runtime's HERE_SIGNAL to a thread that ends must not come after that is forgotten. */
static void take_here(struct gthread *t)
{
    if (!__atomic_load_n(&t->sig_again, __ATOMIC_SEQ_CST)) return;
    sigset_t here, old, waiting;
    int sig;
    sigemptyset(&here);
    sigaddset(&here, HERE_SIGNAL);
    pthread_sigmask(SIG_BLOCK, &here, &old);
    if (__atomic_exchange_n(&t->sig_again, 0, __ATOMIC_SEQ_CST)) {
        if (sigpending(&waiting) == 0 && sigismember(&waiting, HERE_SIGNAL)) sigwait(&here, &sig);
        __atomic_fetch_sub(&here_sent, 1, __ATOMIC_SEQ_CST);
    }
    pthread_sigmask(SIG_SETMASK, &old, NULL);
}

void s32_signals_thread_removed(struct gthread *t)
{
    s32_lock(&registry_lock);
    for (int k = 0; k < thread_count; ++k) {
        if (threads[k] == t) {
            threads[k] = threads[--thread_count];
            break;
        }
    }
    if (main_thread == t) main_thread = NULL;
    uint32_t left = __atomic_exchange_n(&t->sig_pending, 0, __ATOMIC_SEQ_CST);
    for (uint32_t rest = left; rest; rest &= rest - 1)
        if (only_there(t, __builtin_ctz(rest) + 1)) left &= ~(rest & -rest);
    s32_unlock(&registry_lock);
    take_here(t);
    s32_exceptions_forget(t);
    s32_fork_forget(t);
    if (left) __atomic_fetch_or(&process_pending, left, __ATOMIC_SEQ_CST);
}

/* The system calls in which a thread waits for something, by number, those of Mach below zero. */
static int waits(int number)
{
    switch (number) {
    case SYS_read: case SYS_read_nocancel: case SYS_readv: case SYS_readv_nocancel:
    case SYS_write: case SYS_write_nocancel: case SYS_writev: case SYS_writev_nocancel:
    case SYS_recvfrom: case SYS_recvfrom_nocancel: case SYS_recvmsg: case SYS_recvmsg_nocancel:
    case SYS_sendto: case SYS_sendto_nocancel: case SYS_sendmsg: case SYS_sendmsg_nocancel:
    case SYS_accept: case SYS_accept_nocancel: case SYS_connect: case SYS_connect_nocancel:
    case SYS_select: case SYS_select_nocancel: case SYS_pselect: case SYS_pselect_nocancel:
    case SYS_poll: case SYS_poll_nocancel: case SYS_kevent: case SYS_kevent64: case SYS_kevent_qos: case SYS_kevent_id:
    case SYS_wait4: case SYS_wait4_nocancel: case SYS_waitid: case SYS_waitid_nocancel:
    case SYS_fcntl: case SYS_fcntl_nocancel: case SYS_flock:
    case SYS_sigsuspend: case SYS_sigsuspend_nocancel: case SYS___sigwait: case SYS___sigwait_nocancel:
    case SYS___semwait_signal: case SYS___semwait_signal_nocancel:
    case SYS_sem_wait: case SYS_sem_wait_nocancel: case SYS_semop:
    case SYS_msgsnd: case SYS_msgsnd_nocancel: case SYS_msgrcv: case SYS_msgrcv_nocancel:
    case SYS_aio_suspend: case SYS_aio_suspend_nocancel:
    case SYS_psynch_mutexwait: case SYS_psynch_cvwait: case SYS_psynch_rw_longrdlock: case SYS_psynch_rw_rdlock: case SYS_psynch_rw_wrlock:
    case SYS_ulock_wait: case SYS_ulock_wait2:
    case -31: case -32: case -47: /* mach_msg */
    case -36: case -37: case -38: case -39: /* semaphore_wait */
    case -62: case -90: /* clock_sleep, mach_wait_until */
        return 1;
    }
    return 0;
}

/* Whether a signal stopped the thread while it waits in a system call: 1 when that starts again afterwards, 2 when it is
   over. In any other the runtime, or macOS, may be halfway through something that a handler needs. */
static int in_waiting_call(const void *context)
{
    const ucontext_t *uc = context;
#if defined(__aarch64__)
    const uint32_t *pc = (const uint32_t *)arm_thread_state64_get_pc(uc->uc_mcontext->__ss), svc = 0xd4001001;
    int where = pc[0] == svc ? 1 : pc[-1] == svc ? 2 : 0;
    return where && waits((int)uc->uc_mcontext->__ss.__x[16]) ? where : 0;
#else
    const uint8_t *pc = (const uint8_t *)uc->uc_mcontext->__ss.__rip;
    if ((uintptr_t)pc >> 32 == 0) return 0;
    int where = pc[0] == 0x0f && pc[1] == 0x05 ? 1 : pc[-2] == 0x0f && pc[-1] == 0x05 ? 2 : 0;
    if (!where) return 0;
    /* movl $number, %eax and movq %rcx, %r10 in either order, then syscall */
    const uint8_t *p = pc - (where == 2 ? 2 : 0);
    if (p[-3] == 0x49 && p[-2] == 0x89 && p[-1] == 0xca) p -= 3;
    if (p[-5] != 0xb8) return 0;
    uint32_t number;
    memcpy(&number, p - 4, sizeof(number));
    int n = (int)(number & 0xffffff);
    return waits(number >> 24 == 1 ? -n : number >> 24 == 2 ? n : 0) ? where : 0;
#endif
}

/* The program's HERE_SIGNAL, or the runtime's to a thread that has not run a handler yet: 1 when that was all. */
static int caught_again(void *context)
{
    struct gthread *t = gthread_signal_current();
    if (!t && __atomic_load_n(&here_sent, __ATOMIC_SEQ_CST)) return 1;
    if (t && __atomic_exchange_n(&t->sig_again, 0, __ATOMIC_SEQ_CST)) {
        __atomic_fetch_sub(&here_sent, 1, __ATOMIC_SEQ_CST);
        if (t->depth > 0 && !t->sig_held && (__atomic_load_n(&t->sig_pending, __ATOMIC_SEQ_CST) & ~t->sig_mask))
            cpu_signal_here(context, in_waiting_call(context));
        return 1;
    }
    if (installed[HERE_SIGNAL]) return 0;
    if (table[HERE_SIGNAL].handler == G_SIG_DFL) {
        signal(HERE_SIGNAL, SIG_DFL);
        raise(HERE_SIGNAL);
    }
    return 1;
}

static void host_catch(int sig, siginfo_t *info, void *context)
{
    int saved = errno;
    if (sig == HERE_SIGNAL && caught_again(context)) {
        errno = saved;
        return;
    }
    if (valid(sig)) {
        struct host_info *i = &last_info[sig];
        i->pid = info ? info->si_pid : 0;
        i->uid = info ? (int32_t)info->si_uid : 0;
        i->code = info ? info->si_code : 0;
        i->value = info ? info->si_value.sival_int : 0;
        i->status = info ? info->si_status : 0;
        i->addr = info ? (uint32_t)(uintptr_t)info->si_addr : 0;
        struct gthread *t = gthread_signal_current();
        struct catch_record r = {sig, t && (t->depth > 0 || only_there(t, sig)) ? t : NULL};
        if (r.thread) __atomic_fetch_or(&r.thread->sig_pending, bit(sig), __ATOMIC_SEQ_CST);
        if (r.thread && t->depth > 0 && only_there(t, sig) && !t->sig_held && cpu_signal_here(context, in_waiting_call(context) == 1) &&
            !(__atomic_load_n(&t->sig_pending, __ATOMIC_SEQ_CST) & bit(sig))) {
            errno = saved;
            return;
        }
        if (pipe_fds[1] >= 0) {
            gthread_hold_signals();
            ssize_t ignored = write(pipe_fds[1], &r, sizeof(r));
            (void)ignored;
            gthread_let_signals();
        }
    }
    errno = saved;
}

static void write_info(uint32_t address, int sig)
{
    memset(g2h(address), 0, INFO_SIZE);
    const struct host_info *i = &last_info[sig];
    gw32(address, (uint32_t)sig);
    gw32(address + 8, (uint32_t)i->code);
    gw32(address + 12, (uint32_t)i->pid);
    gw32(address + 16, (uint32_t)i->uid);
    gw32(address + 20, (uint32_t)i->status);
    gw32(address + 24, i->addr);
    gw32(address + 28, (uint32_t)i->value);
}

static const int context_order[8] = {0, 3, 1, 2, 7, 6, 5, 4};

static __thread uint32_t alt_sp, alt_size, alt_flags = G_SS_DISABLE;

static int on_alternate_stack(uint32_t esp)
{
    return !(alt_flags & G_SS_DISABLE) && esp > alt_sp && esp - alt_sp <= alt_size;
}

/* The place for what a handler gets, on the stack it runs on. */
static uint32_t handler_area(const struct gsig *h, uint32_t esp)
{
    int change = (h->flags & G_SA_ONSTACK) && !on_alternate_stack(esp) && !(alt_flags & G_SS_DISABLE);
    return ((change ? alt_sp + alt_size : esp - 64) - AREA_SIZE) & ~15u;
}

static void write_context(uint32_t uc, uint32_t mc, uint32_t mask, const struct cpu_state *s)
{
    memset(g2h(uc), 0, UC_SIZE);
    memset(g2h(mc), 0, MC_SIZE);
    gw32(uc + 4, mask);
    gw32(uc + 24, MC_SIZE);
    gw32(uc + 28, mc);
    if (!s) return;
    int on_alternate = on_alternate_stack(s->regs[4]);
    gw32(uc, (uint32_t)on_alternate);
    gw32(uc + 8, on_alternate ? alt_sp : s->regs[4]);
    gw32(uc + 12, alt_size);
    gw32(uc + 16, (uint32_t)on_alternate);
    for (int k = 0; k < 8; ++k) gw32(mc + 12 + 4 * k, s->regs[context_order[k]]);
    gw32(mc + 12 + 32, s32_guest_ds);
    gw32(mc + 12 + 36, s->eflags);
    gw32(mc + 12 + 40, s->eip);
    gw32(mc + 12 + 44, s32_guest_cs);
    gw32(mc + 12 + 48, s32_guest_ds);
    gw32(mc + 12 + 52, s32_guest_ds);
    gw32(mc + 12 + 56, s->fs);
    gw32(mc + 12 + 60, s->gs);
    memcpy(g2h(mc + 12 + 64 + 8), s->fx, sizeof(s->fx));
}

static _Thread_local struct signal_return last_return;

const struct signal_return *s32_signal_last_return(void) { return &last_return; }

static uint32_t read_context(uint32_t uc, struct cpu_state *s)
{
    uint32_t mc = gr32(uc + 28);
    for (int k = 0; k < 8; ++k) s->regs[context_order[k]] = gr32(mc + 12 + 4 * k);
    s->eflags = gr32(mc + 12 + 36);
    s->eip = gr32(mc + 12 + 40);
    s->fs = gr16(mc + 12 + 56);
    s->gs = gr16(mc + 12 + 60);
    memcpy(s->fx, g2h(mc + 12 + 64 + 8), sizeof(s->fx));
    last_return = (struct signal_return){s->eip, s->regs[4], last_return.count + 1, clock_gettime_nsec_np(CLOCK_UPTIME_RAW)};
    return gr32(uc + 4);
}

static int same_state(const struct cpu_state *a, const struct cpu_state *b)
{
    return !memcmp(a->regs, b->regs, sizeof(a->regs)) && a->eip == b->eip && a->fs == b->fs && a->gs == b->gs &&
           !memcmp(a->fx, b->fx, sizeof(a->fx));
}

static uint32_t handler_mask(const struct gthread *t, const struct gsig *h, int sig)
{
    return t->sig_mask | h->mask | ((h->flags & G_SA_NODEFER) ? 0 : bit(sig));
}

static void set_thread_mask(struct gthread *t, uint32_t mask)
{
    sigset_t m = mask & ~HOST_FAULTS;
    pthread_sigmask(SIG_SETMASK, &m, NULL);
    t->sig_mask = host_mask_now() | (mask & HOST_FAULTS);
}

static void claim_process_pending(struct gthread *t, uint32_t allowed)
{
    uint32_t pending = __atomic_load_n(&process_pending, __ATOMIC_SEQ_CST) & allowed;
    if (!pending) return;
    uint32_t taken = __atomic_fetch_and(&process_pending, ~pending, __ATOMIC_SEQ_CST) & pending;
    if (taken) __atomic_fetch_or(&t->sig_pending, taken, __ATOMIC_SEQ_CST);
}

static void update_host(int sig);

/* from: where the program sent it to itself, or 0 */
static int note_end(int sig, uint32_t from)
{
    const uint32_t crashes = bit(SIGILL) | bit(SIGTRAP) | bit(SIGABRT) | bit(SIGFPE) | bit(SIGBUS) | bit(SIGSEGV) | bit(SIGSYS);
    if (ignored_by_default(sig) || sig == SIGSTOP || sig == SIGTSTP || sig == SIGTTIN || sig == SIGTTOU) return 0;
    if (from && bit(sig) & crashes) {
        char where[512] = "", what[64];
        cpu_describe(where, sizeof(where), from - 1);
        snprintf(what, sizeof(what), "signal %d that the program sent itself", sig);
        cpu_report_end(what);
        s32_record_crash(what, where);
        s32_record_exit_from("signal from itself", sig, where);
    } else if (from) bridge_note_exit("signal from itself", sig, from);
    else s32_record_exit("signal", sig);
    s32_record_write();
    return 1;
}

static int take_handler(int sig, struct gsig *out)
{
    s32_lock(&table_lock);
    *out = table[sig];
    if ((out->flags & G_SA_RESETHAND) && out->handler > G_SIG_IGN) {
        table[sig].handler = G_SIG_DFL;
        table[sig].flags &= ~G_SA_SIGINFO;
        update_host(sig);
    }
    s32_unlock(&table_lock);
    if (out->handler == G_SIG_IGN) return 0;
    if (out->handler > G_SIG_IGN) s32_record_handled(sig);
    if (out->handler == G_SIG_DFL) {
        if (ignored_by_default(sig)) return 0;
        note_end(sig, 0);
        signal(sig, SIG_DFL);
        sigset_t m = bit(sig);
        pthread_sigmask(SIG_UNBLOCK, &m, NULL);
        raise(sig);
        return 0;
    }
    return 1;
}

static int state_now(struct gthread *t, struct cpu_state *s)
{
    uint32_t regs[16];
    memset(s, 0, sizeof(*s));
    if (t->depth <= 0 || cpu_thread_state(t, regs, s->fx) != 0) return 0;
    for (int k = 0; k < 8; ++k) s->regs[context_order[k]] = regs[k];
    s->eflags = regs[9];
    s->eip = regs[10];
    s->fs = (uint16_t)regs[14];
    s->gs = (uint16_t)regs[15];
    return 1;
}

/* Signals that come faster than their handlers run would leave the program no time: after some in a row it goes on for a moment. */
static void handler_over(struct gthread *t)
{
    if (!(__atomic_load_n(&t->sig_pending, __ATOMIC_SEQ_CST) & ~t->sig_mask)) t->sig_crowd = 0;
    else if (++t->sig_crowd >= CROWDED) t->sig_rest = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) + REST_NS;
}

/* Runs a handler as a call. s, if known, is what the thread goes on with: 2 when the handler changed it. */
static int run_handler(struct gthread *t, int sig, struct cpu_state *s)
{
    struct gsig h;
    struct cpu_state now;
    if (!take_handler(sig, &h)) return 0;
    __atomic_store_n(&reroutes[sig], 0, __ATOMIC_RELAXED);
    ++t->sig_held;
    const struct cpu_state *shown = s ? s : state_now(t, &now) ? &now : NULL;
    uint32_t old = t->sig_mask, sp = t->sp, block = shown ? 0 : gcalloc(1, AREA_SIZE);
    uint32_t area = shown ? handler_area(&h, t->sp && t->sp < shown->regs[4] ? t->sp : shown->regs[4]) : block;
    uint32_t info = area + 32, uc = info + INFO_SIZE;
    uint32_t args[3] = {(uint32_t)sig, info, uc};
    write_info(info, sig);
    write_context(uc, uc + UC_SIZE, old, shown);
    set_thread_mask(t, handler_mask(t, &h, sig));
    if (shown) {
        t->sp = area;
        t->sig_sp = shown->regs[4];
    }
    cpu_call(h.handler, args, 3);
    t->sp = sp;
    uint32_t mask = gr32(uc + 4);
    struct cpu_state after;
    memset(&after, 0, sizeof(after));
    if (s) read_context(uc, &after);
    gfree(block);
    set_thread_mask(t, mask);
    handler_over(t);
    claim_process_pending(t, ~t->sig_mask);
    --t->sig_held;
    if (!s || same_state(&after, s)) return 1;
    *s = after;
    return 2;
}

static int claim(struct gthread *t, uint32_t allowed)
{
    for (;;) {
        uint32_t pending = __atomic_load_n(&t->sig_pending, __ATOMIC_SEQ_CST) & allowed;
        if (!pending) return 0;
        int sig = __builtin_ctz(pending) + 1;
        if (__atomic_fetch_and(&t->sig_pending, ~bit(sig), __ATOMIC_SEQ_CST) & bit(sig)) return sig;
    }
}

static uint32_t deliverable(struct gthread *t)
{
    uint32_t forced = __atomic_load_n(&t->sig_force, __ATOMIC_RELAXED);
    if (forced) __atomic_and_fetch(&t->sig_force, ~(forced & ~__atomic_load_n(&t->sig_pending, __ATOMIC_SEQ_CST)), __ATOMIC_RELAXED);
    return ~t->sig_mask | forced;
}

static int claim_deliverable(struct gthread *t)
{
    if (__builtin_expect(t->sig_crowd >= CROWDED, 0) && clock_gettime_nsec_np(CLOCK_UPTIME_RAW) < t->sig_rest) return 0;
    int sig = claim(t, deliverable(t));
    if (sig) __atomic_and_fetch(&t->sig_force, ~bit(sig), __ATOMIC_RELAXED);
    return sig;
}

int s32_signal_deliver_nested(struct gthread *t, struct cpu_state *s)
{
    int result = 0;
    for (int sig; (sig = claim_deliverable(t));) {
        int r = run_handler(t, sig, s);
        if (r > result) result = r;
    }
    return result;
}

/* What waits for the thread runs, and nothing comes to it any more. */
void s32_signals_thread_ends(struct gthread *t)
{
    t->sig_crowd = 0;
    do {
        s32_signal_deliver_nested(t, NULL);
        block_all(NULL);
    } while (t->sig_crowd < CROWDED && (__atomic_load_n(&t->sig_pending, __ATOMIC_SEQ_CST) & ~t->sig_mask));
}

/* The thread goes on in the handler, whose return leads to b_sigreturn. */
static void enter_handler(struct gthread *t, const struct gsig *h, int sig, uint32_t area, struct cpu_state *s)
{
    uint32_t frame = area - 20;
    gw32(area + 24, FRAME_MAGIC);
    gw32(frame, sigreturn_stub);
    gw32(frame + 4, (uint32_t)sig);
    gw32(frame + 8, area + 32);
    gw32(frame + 12, area + 32 + INFO_SIZE);
    set_thread_mask(t, handler_mask(t, h, sig));
    s->regs[4] = frame;
    s->eip = h->handler;
    s->eflags &= ~0x500u; /* direction and trap flag */
}

/* one step: another signal comes before it or after it */
int s32_signal_inject(struct gthread *t, struct cpu_state *s)
{
    struct gsig h;
    int sig = claim_deliverable(t);
    if (!sig || !take_handler(sig, &h)) return 0;
    ++t->sig_held;
    __atomic_store_n(&reroutes[sig], 0, __ATOMIC_RELAXED);
    uint32_t area = handler_area(&h, s->regs[4]), uc = area + 32 + INFO_SIZE;
    memset(g2h(area), 0, 32);
    write_info(area + 32, sig);
    write_context(uc, uc + UC_SIZE, t->sig_mask, s);
    enter_handler(t, &h, sig, area, s);
    --t->sig_held;
    return 1;
}

static int stack_room(uint32_t low, uint32_t high)
{
    if (low < GMEM_PAGE || low > high) return 0;
    for (uint32_t page = low & ~(uint32_t)(GMEM_PAGE - 1); page < high; page += GMEM_PAGE) {
        int prot = gmem_page_prot(page);
        if (prot < 0 || !(prot & GPROT_W)) return 0;
    }
    return 1;
}

/* The siginfo, ucontext and mcontext a fault's handler sees, on the stack it runs on. 0 when nothing handles it. */
static uint32_t fault_area(struct gthread *t, struct cpu_fault *f, const struct cpu_state *s, struct gsig *h)
{
    int overflow = f->sig == SIGBUS && t == main_thread && f->addr < t->stack_low && t->stack_low - f->addr <= 0x10000;
    if (overflow) f->sig = SIGSEGV;
    if (t->sig_mask & bit(f->sig)) return 0;
    s32_lock(&table_lock);
    *h = table[f->sig];
    uint32_t area = handler_area(h, s->regs[4]);
    int taken = h->handler > G_SIG_IGN && stack_room(area - 1024, area + AREA_SIZE) && (!overflow || (h->flags & G_SA_ONSTACK));
    if (taken && (h->flags & G_SA_RESETHAND)) {
        table[f->sig].handler = G_SIG_DFL;
        table[f->sig].flags &= ~G_SA_SIGINFO;
    }
    s32_unlock(&table_lock);
    if (!taken) return 0;
    uint32_t info = area + 32, uc = info + INFO_SIZE, mc = uc + UC_SIZE;
    memset(g2h(area), 0, 32 + INFO_SIZE);
    gw32(info, (uint32_t)f->sig);
    gw32(info + 8, (uint32_t)f->code);
    gw32(info + 24, f->addr);
    write_context(uc, mc, t->sig_mask, s);
    gw32(mc, (uint32_t)f->trapno);
    gw32(mc + 4, f->err);
    gw32(mc + 8, f->vaddr);
    return area;
}

int s32_signal_fault(struct gthread *t, struct cpu_fault *f, struct cpu_state *s)
{
    struct gsig h;
    if (f->trapno == 14 && gmem_page_prot(s->eip) <= 0) cpu_report_lost(s->eip, s->regs, s->eflags, f->vaddr);
    ++t->sig_held;
    int taken = s32_exception_raise(t, f, s);
    if (taken) {
        set_thread_mask(t, t->sig_mask);
    } else {
        uint32_t area = sigreturn_stub ? fault_area(t, f, s, &h) : 0;
        if (area) s32_end_fault(f->sig, s->eip, f->addr), enter_handler(t, &h, f->sig, area, s);
        taken = area != 0;
    }
    --t->sig_held;
    return taken;
}

static int fault_nested(struct gthread *t, struct cpu_fault *f, struct cpu_state *s)
{
    struct gsig h;
    struct cpu_state before = *s;
    if (s32_exception_raise(t, f, s)) return same_state(&before, s) ? 1 : 2;
    uint32_t area = fault_area(t, f, s, &h);
    if (!area) return 0;
    s32_end_fault(f->sig, s->eip, f->addr);
    uint32_t sp = t->sp, uc = area + 32 + INFO_SIZE;
    uint32_t args[3] = {(uint32_t)f->sig, area + 32, uc};
    set_thread_mask(t, handler_mask(t, &h, f->sig));
    t->sp = area;
    t->sig_sp = s->regs[4];
    cpu_call(h.handler, args, 3);
    t->sp = sp;
    struct cpu_state after;
    memset(&after, 0, sizeof(after));
    set_thread_mask(t, read_context(uc, &after));
    if (same_state(&after, s)) return 1;
    *s = after;
    return 2;
}

int s32_signal_fault_nested(struct gthread *t, struct cpu_fault *f, struct cpu_state *s)
{
    ++t->sig_held;
    int result = fault_nested(t, f, s);
    --t->sig_held;
    return result;
}

static void b_sigreturn(struct gcall *c)
{
    uint32_t area = c->sp - 4 + 20;
    struct gthread *t = gthread_attach();
    struct cpu_state s;
    memset(&s, 0, sizeof(s));
    if (gr32(area + 24) != FRAME_MAGIC) s32_fatal("signal return without a signal frame at 0x%08x", c->sp);
    gw32(area + 24, 0);
    ++t->sig_held; /* one step: a signal comes before it or after it */
    set_thread_mask(t, read_context(area + 32 + INFO_SIZE, &s));
    handler_over(t);
    claim_process_pending(t, ~t->sig_mask);
    if (__atomic_load_n(&t->sig_pending, __ATOMIC_RELAXED)) s32_signal_inject(t, &s);
    --t->sig_held;
    cpu_resume(&s);
}

static int now_after(const struct timespec *deadline)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec > deadline->tv_sec || (now.tv_sec == deadline->tv_sec && now.tv_nsec >= deadline->tv_nsec);
}

static int registered(struct gthread *t)
{
    for (int k = 0; k < thread_count; ++k)
        if (threads[k] == t) return 1;
    return 0;
}

/* mask is that of the thread the signal was for */
static void run_here(int sig, uint32_t mask)
{
    struct gthread *t = gthread_attach_sized(512 * 1024);
    t->sig_mask = mask & ~bit(sig);
    run_handler(t, sig, NULL);
    s32_signal_deliver_nested(t, NULL);
    block_all(NULL);
    t->sig_mask = host_mask_now();
}

static void route(int sig)
{
    int often = __atomic_add_fetch(&reroutes[sig], 1, __ATOMIC_RELAXED) > 4;
    s32_lock(&registry_lock);
    struct gthread *target = NULL;
    int active = 0;
    for (int k = 0; k < thread_count && !target; ++k)
        if (threads[k]->sig_wait & bit(sig)) target = threads[k];
    for (int k = 0; k < thread_count && !target; ++k) {
        struct gthread *t = threads[k];
        if (t->depth > 0) ++active;
        if (t->depth > 0 && t->sig_sleep && !(t->sig_mask & bit(sig))) target = t;
    }
    if (!target && main_thread && main_thread->depth > 0 && !(main_thread->sig_mask & bit(sig))) target = main_thread;
    for (int k = 0; k < thread_count && !target; ++k) {
        struct gthread *t = threads[k];
        if (t->depth > 0 && !(t->sig_mask & bit(sig))) target = t;
    }
    pthread_t host = target ? (pthread_t)target->host_thread : NULL;
    uint32_t mask = target ? target->sig_mask : main_thread ? main_thread->sig_mask : 0;
    s32_unlock(&registry_lock);
    if (often) {
        __atomic_store_n(&reroutes[sig], 0, __ATOMIC_RELAXED);
        run_here(sig, mask);
        return;
    }
    if (host && pthread_kill(host, sig) == 0) return;
    if (active) {
        __atomic_fetch_or(&process_pending, bit(sig), __ATOMIC_SEQ_CST);
        return;
    }
    run_here(sig, mask);
}

static void set_deadline(struct fallback *f)
{
    clock_gettime(CLOCK_MONOTONIC, &f->deadline);
    f->deadline.tv_nsec += f->wait ? f->wait : FALLBACK_NS;
    if (f->deadline.tv_nsec >= 1000000000) {
        f->deadline.tv_nsec -= 1000000000;
        ++f->deadline.tv_sec;
    }
}

/* The thread has not run the handler yet. 0 when it need not any more. */
static int again_there(struct fallback *f)
{
    int waits = 0;
    s32_lock(&registry_lock);
    if (registered(f->thread) && (__atomic_load_n(&f->thread->sig_pending, __ATOMIC_SEQ_CST) & bit(f->sig))) {
        waits = 1;
        if (!__atomic_exchange_n(&f->thread->sig_again, 1, __ATOMIC_SEQ_CST)) {
            __atomic_fetch_add(&here_sent, 1, __ATOMIC_SEQ_CST);
            pthread_kill((pthread_t)f->thread->host_thread, HERE_SIGNAL);
        }
    }
    s32_unlock(&registry_lock);
    if (f->wait < HERE_NS_MOST) f->wait *= 2;
    set_deadline(f);
    return waits;
}

static void *delivery_main(void *unused)
{
    (void)unused;
    block_all(NULL);
    struct fallback pending[64];
    int count = 0;
    for (;;) {
        int timeout = -1;
        if (count) timeout = 5;
        for (int k = 0; k < count; ++k)
            if (pending[k].wait) timeout = 2;
        struct pollfd p = {pipe_fds[0], POLLIN, 0};
        int ready = poll(&p, 1, timeout);
        if (ready > 0 && (p.revents & POLLIN)) {
            struct catch_record r[32];
            ssize_t n = read(pipe_fds[0], r, sizeof(r));
            for (ssize_t k = 0; k < n / (ssize_t)sizeof(r[0]); ++k) {
                if (!valid(r[k].sig)) continue;
                if (!r[k].thread) {
                    route(r[k].sig);
                    continue;
                }
                int known = 0;
                for (int j = 0; j < count; ++j)
                    known |= pending[j].thread == r[k].thread && pending[j].sig == r[k].sig;
                if (known || count == 64) continue;
                pending[count].thread = r[k].thread;
                pending[count].sig = r[k].sig;
                s32_lock(&registry_lock);
                pending[count].wait = registered(r[k].thread) && only_there(r[k].thread, r[k].sig) ? HERE_NS : 0;
                s32_unlock(&registry_lock);
                set_deadline(&pending[count]);
                ++count;
            }
        }
        for (int j = 0; j < count;) {
            if (!now_after(&pending[j].deadline)) {
                ++j;
                continue;
            }
            /* a new thread may be where the old one was */
            s32_lock(&registry_lock);
            if (!pending[j].wait && registered(pending[j].thread) && only_there(pending[j].thread, pending[j].sig)) pending[j].wait = HERE_NS;
            s32_unlock(&registry_lock);
            if (pending[j].wait) {
                if (again_there(&pending[j])) ++j;
                else pending[j] = pending[--count];
                continue;
            }
            int sig = pending[j].sig, taken = 0;
            uint32_t mask = 0;
            s32_lock(&registry_lock);
            if (registered(pending[j].thread)) {
                mask = pending[j].thread->sig_mask;
                taken = (__atomic_fetch_and(&pending[j].thread->sig_pending, ~bit(sig), __ATOMIC_SEQ_CST) & bit(sig)) != 0;
            }
            s32_unlock(&registry_lock);
            pending[j] = pending[--count];
            if (taken) run_here(sig, mask);
        }
    }
    return NULL;
}

static void catch_again(void)
{
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_sigaction = host_catch;
    action.sa_flags = SA_SIGINFO | SA_RESTART;
    sigaction(HERE_SIGNAL, &action, NULL);
}

static void start_delivery_locked(void)
{
    if (delivery_running) return;
    if (pipe_fds[0] < 0) {
        if (pipe(pipe_fds) != 0) return;
        for (int k = 0; k < 2; ++k) fcntl(pipe_fds[k], F_SETFD, FD_CLOEXEC);
        fcntl(pipe_fds[1], F_SETFL, O_NONBLOCK);
    }
    if (!installed[HERE_SIGNAL]) catch_again();
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_t thread;
    if (pthread_create(&thread, &attr, delivery_main, NULL) == 0) delivery_running = 1;
    pthread_attr_destroy(&attr);
}

static void update_host(int sig)
{
    int want = (table[sig].handler > G_SIG_IGN && asynchronous(sig)) || wait_refs[sig] > 0;
    if (want) {
        s32_lock(&delivery_lock);
        start_delivery_locked();
        s32_unlock(&delivery_lock);
        struct sigaction action;
        memset(&action, 0, sizeof(action));
        action.sa_sigaction = host_catch;
        action.sa_flags = SA_SIGINFO | (table[sig].flags & (SA_RESTART | SA_NOCLDSTOP | SA_NOCLDWAIT));
        if (wait_refs[sig] > 0 && table[sig].handler <= G_SIG_IGN) action.sa_flags |= SA_RESTART;
        sigemptyset(&action.sa_mask);
        sigaction(sig, &action, NULL);
        installed[sig] = 1;
        return;
    }
    if (!asynchronous(sig)) return;
    if (sig == HERE_SIGNAL && delivery_running) {
        installed[sig] = 0;
        catch_again();
        return;
    }
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    sigemptyset(&action.sa_mask);
    action.sa_handler = table[sig].handler == G_SIG_IGN ? SIG_IGN : s32_record_default_action(sig);
    action.sa_flags = table[sig].flags & (SA_NOCLDWAIT | SA_NOCLDSTOP);
    sigaction(sig, &action, NULL);
    installed[sig] = 0;
}

/* The program has a handler for its faults from now on. */
void s32_signals_expect_faults(int memory)
{
    s32_fault_handlers = 1;
    if (!memory) return;
    gmem_enforce();
    if (gmem_faults_hook) gmem_faults_hook();
    if (loader_only_code_below(GMEM_LOW)) gmem_close_low();
}

static int set_action(int sig, const struct g_sigaction *act, struct g_sigaction *old)
{
    if (!valid(sig) || (act && (sig == SIGKILL || sig == SIGSTOP) && act->handler != G_SIG_DFL)) {
        guest_set_errno(EINVAL);
        return -1;
    }
    s32_lock(&table_lock);
    if (old) {
        old->handler = table[sig].handler;
        old->mask = table[sig].mask;
        old->flags = table[sig].flags;
    }
    if (act) {
        table[sig].handler = act->handler;
        table[sig].mask = act->mask;
        table[sig].flags = act->flags;
        update_host(sig);
        if (act->handler > G_SIG_IGN && !asynchronous(sig)) s32_signals_expect_faults((bit(sig) & MEMORY_FAULTS) != 0);
    }
    s32_unlock(&table_lock);
    return 0;
}

uint32_t s32_signal_handler(int sig)
{
    return valid(sig) ? table[sig].handler : 0;
}

static int change_mask(int how, const uint32_t *set, uint32_t *old)
{
    struct gthread *t = gthread_attach();
    sigset_t h = set ? *set & ~HOST_FAULTS : 0, o;
    int r = pthread_sigmask(how, set ? &h : NULL, &o);
    if (r) return r;
    uint32_t before = t->sig_mask, faults = before & HOST_FAULTS, given = set ? *set & HOST_FAULTS : 0;
    if (old) *old = (uint32_t)o | faults;
    if (set) faults = how == SIG_BLOCK ? faults | given : how == SIG_UNBLOCK ? faults & ~given : given;
    t->sig_mask = host_mask_now() | faults;
    /* those that came before the program blocked them arrive before that */
    __atomic_or_fetch(&t->sig_force, __atomic_load_n(&t->sig_pending, __ATOMIC_SEQ_CST) & ~before & t->sig_mask, __ATOMIC_RELAXED);
    t->sig_crowd = 0;
    claim_process_pending(t, ~t->sig_mask);
    return 0;
}

/* longjmp and siglongjmp, before the program itself puts its registers back */
static void b_long_jump(struct gcall *c)
{
    const uint32_t buffer = A(c, 0), mask = gr32(buffer + 4), esp = gr32(buffer + 36);
    struct gthread *t = gthread_attach();
    struct cpu_state s;
    change_mask(SIG_SETMASK, &mask, NULL);
    if (!cpu_many_left(esp) || !state_now(t, &s)) return;
    s.regs[0] = A(c, 1) ? A(c, 1) : 1;
    s.regs[3] = gr32(buffer + 12);
    s.regs[7] = gr32(buffer + 24);
    s.regs[6] = gr32(buffer + 28);
    s.regs[5] = gr32(buffer + 32);
    s.regs[4] = esp;
    s.eip = gr32(buffer + 48);
    memcpy(s.fx, g2h(buffer), 2);
    memcpy(s.fx + 24, g2h(buffer + 8), 4);
    if (__atomic_load_n(&t->sig_pending, __ATOMIC_RELAXED)) s32_signal_inject(t, &s);
    cpu_resume(&s);
}

static int guest_raise(int sig, uint32_t from)
{
    if (!valid(sig)) {
        guest_set_errno(EINVAL);
        return -1;
    }
    struct gthread *t = gthread_attach();
    uint32_t handler = table[sig].handler;
    int kept = !asynchronous(sig) && sig != SIGKILL && sig != SIGSTOP; /* the host knows neither a handler nor SIG_IGN */
    if (handler == G_SIG_IGN) return kept ? 0 : kill(getpid(), sig);
    if (handler > G_SIG_IGN && !(t->sig_mask & bit(sig))) {
        t->sig_crowd = 0;
        __atomic_fetch_or(&t->sig_pending, bit(sig), __ATOMIC_SEQ_CST);
        memset(&last_info[sig], 0, sizeof(last_info[sig]));
        last_info[sig].pid = getpid();
        last_info[sig].uid = (int32_t)getuid();
        return 0;
    }
    if (kept && (t->sig_mask & bit(sig))) {
        __atomic_fetch_or(&process_pending, bit(sig), __ATOMIC_SEQ_CST);
        return 0;
    }
    if (!(t->sig_mask & bit(sig)) && note_end(sig, from)) signal(sig, SIG_DFL);
    return raise(sig);
}

void s32_guest_abort(const char *what, uint32_t from)
{
    static __thread int aborting;
    const uint32_t set = bit(SIGABRT);
    struct gthread *t = gthread_attach();
    /* before the program's handler, which may well end the program itself */
    uint32_t offset = 0;
    const char *caller = loader_symbol_for(from, &offset);
    char where[256];
    snprintf(where, sizeof(where), "%s+0x%x", caller ? caller : "?", offset);
    s32_record_crash(what, where);
    change_mask(SIG_UNBLOCK, &set, NULL);
    if (!aborting && table[SIGABRT].handler > G_SIG_IGN) {
        aborting = 1;
        memset(&last_info[SIGABRT], 0, sizeof(last_info[SIGABRT]));
        last_info[SIGABRT].pid = getpid();
        last_info[SIGABRT].uid = (int32_t)getuid();
        run_handler(t, SIGABRT, NULL);
    }
    signal(SIGABRT, SIG_DFL);
    change_mask(SIG_UNBLOCK, &set, NULL);
    abort();
}

static int suspend(uint32_t mask)
{
    struct gthread *t = gthread_attach();
    sigset_t saved;
    block_all(&saved);
    claim_process_pending(t, ~mask);
    if (!(__atomic_load_n(&t->sig_pending, __ATOMIC_SEQ_CST) & ~mask)) {
        uint32_t old = t->sig_mask;
        t->sig_mask = mask;
        t->sig_sleep = 1;
        sigset_t m = mask & ~HOST_FAULTS;
        int point = bridge_cancel_point_begin();
        sigsuspend(&m);
        bridge_cancel_point_end(point);
        t->sig_sleep = 0;
        t->sig_mask = old;
    }
    __atomic_or_fetch(&t->sig_force, __atomic_load_n(&t->sig_pending, __ATOMIC_SEQ_CST) & ~mask, __ATOMIC_RELAXED);
    t->sig_crowd = 0;
    pthread_sigmask(SIG_SETMASK, &saved, NULL);
    guest_set_errno(EINTR);
    return -1;
}

BRIDGE(b_signal)
{
    int sig = (int)A(c, 0);
    struct g_sigaction act = {A(c, 1), 0, (interrupt_mask & (valid(sig) ? bit(sig) : 0)) ? 0 : G_SA_RESTART}, old;
    if (set_action(sig, &act, &old) != 0) {
        R32(c, G_SIG_ERR);
        return;
    }
    R32(c, old.handler);
}

BRIDGE(b_sigaction)
{
    struct g_sigaction act, old;
    if (A(c, 1)) memcpy(&act, AP(c, 1), sizeof(act));
    int r = set_action((int)A(c, 0), A(c, 1) ? &act : NULL, A(c, 2) ? &old : NULL);
    if (!r && A(c, 2)) memcpy(AP(c, 2), &old, sizeof(old));
    R32(c, (uint32_t)r);
}

BRIDGE(b_raise) { R32(c, (uint32_t)guest_raise((int)A(c, 0), c->ret)); }

BRIDGE(b_kill)
{
    pid_t pid = (pid_t)A(c, 0);
    int sig = (int)A(c, 1);
    if (pid == getpid() && valid(sig)) {
        struct gthread *t = gthread_attach();
        int waited = 0;
        s32_lock(&registry_lock);
        for (int k = 0; k < thread_count; ++k) waited |= (threads[k]->sig_wait & bit(sig)) != 0;
        s32_unlock(&registry_lock);
        if (!waited && (!(t->sig_mask & bit(sig)) || !asynchronous(sig))) {
            R32(c, (uint32_t)guest_raise(sig, c->ret));
            return;
        }
    }
    int r = kill(pid, sig);
    if (r) guest_set_errno(errno);
    R32(c, (uint32_t)r);
}

BRIDGE(b_killpg)
{
    int r = killpg((pid_t)A(c, 0), (int)A(c, 1));
    if (r) guest_set_errno(errno);
    R32(c, (uint32_t)r);
}

static void mask_bridge(struct gcall *c, int errno_style)
{
    uint32_t set = A(c, 1) ? gr32(A(c, 1)) : 0, old = 0;
    int how = (int)A(c, 0);
    if (A(c, 1) && how != SIG_BLOCK && how != SIG_UNBLOCK && how != SIG_SETMASK) {
        if (errno_style) guest_set_errno(EINVAL);
        R32(c, errno_style ? (uint32_t)-1 : EINVAL);
        return;
    }
    int r = change_mask(how, A(c, 1) ? &set : NULL, &old);
    if (!r && A(c, 2)) gw32(A(c, 2), old);
    if (r && errno_style) guest_set_errno(r);
    R32(c, errno_style ? (uint32_t)(r ? -1 : 0) : (uint32_t)r);
}

BRIDGE(b_sigprocmask) { mask_bridge(c, 1); }
BRIDGE(b_pthread_sigmask) { mask_bridge(c, 0); }

BRIDGE(b_sigblock)
{
    uint32_t set = A(c, 0), old = 0;
    change_mask(SIG_BLOCK, &set, &old);
    R32(c, old);
}

BRIDGE(b_sigsetmask)
{
    uint32_t set = A(c, 0), old = 0;
    change_mask(SIG_SETMASK, &set, &old);
    R32(c, old);
}

static void one_signal_mask(struct gcall *c, int how)
{
    int sig = (int)A(c, 0);
    if (!valid(sig)) {
        guest_set_errno(EINVAL);
        R32(c, (uint32_t)-1);
        return;
    }
    uint32_t set = bit(sig);
    change_mask(how, &set, NULL);
    R32(c, 0);
}

BRIDGE(b_sighold) { one_signal_mask(c, SIG_BLOCK); }
BRIDGE(b_sigrelse) { one_signal_mask(c, SIG_UNBLOCK); }

BRIDGE(b_sigignore)
{
    struct g_sigaction act = {G_SIG_IGN, 0, 0};
    R32(c, (uint32_t)set_action((int)A(c, 0), &act, NULL));
}

BRIDGE(b_sigset)
{
    int sig = (int)A(c, 0);
    uint32_t disposition = A(c, 1);
    if (!valid(sig)) {
        guest_set_errno(EINVAL);
        R32(c, G_SIG_ERR);
        return;
    }
    struct gthread *t = gthread_attach();
    int was_held = (t->sig_mask & bit(sig)) != 0;
    struct g_sigaction old;
    uint32_t set = bit(sig);
    if (disposition == G_SIG_HOLD) {
        set_action(sig, NULL, &old);
        change_mask(SIG_BLOCK, &set, NULL);
    } else {
        struct g_sigaction act = {disposition, 0, 0};
        if (set_action(sig, &act, &old) != 0) {
            R32(c, G_SIG_ERR);
            return;
        }
        change_mask(SIG_UNBLOCK, &set, NULL);
    }
    R32(c, was_held ? G_SIG_HOLD : old.handler);
}

BRIDGE(b_siginterrupt)
{
    int sig = (int)A(c, 0);
    if (!valid(sig)) {
        guest_set_errno(EINVAL);
        R32(c, (uint32_t)-1);
        return;
    }
    s32_lock(&table_lock);
    if (A(c, 1)) {
        interrupt_mask |= bit(sig);
        table[sig].flags &= ~G_SA_RESTART;
    } else {
        interrupt_mask &= ~bit(sig);
        table[sig].flags |= G_SA_RESTART;
    }
    update_host(sig);
    s32_unlock(&table_lock);
    R32(c, 0);
}

BRIDGE(b_sigvec)
{
    int sig = (int)A(c, 0);
    struct g_sigaction act, old;
    if (A(c, 1)) {
        act.handler = gr32(A(c, 1));
        act.mask = gr32(A(c, 1) + 4);
        act.flags = (int32_t)(gr32(A(c, 1) + 8) ^ G_SV_INTERRUPT);
    }
    int r = set_action(sig, A(c, 1) ? &act : NULL, &old);
    if (!r && A(c, 2)) {
        gw32(A(c, 2), old.handler);
        gw32(A(c, 2) + 4, old.mask);
        gw32(A(c, 2) + 8, (uint32_t)old.flags ^ G_SV_INTERRUPT);
    }
    R32(c, (uint32_t)r);
}

BRIDGE(b_pause) { R32(c, (uint32_t)suspend(gthread_attach()->sig_mask)); }
BRIDGE(b_sigsuspend) { R32(c, (uint32_t)suspend(A(c, 0) ? gr32(A(c, 0)) : 0)); }
BRIDGE(b_sigpause_bsd) { R32(c, (uint32_t)suspend(A(c, 0))); }

BRIDGE(b_sigpause_xsi)
{
    int sig = (int)A(c, 0);
    if (!valid(sig)) {
        guest_set_errno(EINVAL);
        R32(c, (uint32_t)-1);
        return;
    }
    R32(c, (uint32_t)suspend(gthread_attach()->sig_mask & ~bit(sig)));
}

BRIDGE(b_sigpending)
{
    struct gthread *t = gthread_attach();
    sigset_t host;
    sigpending(&host);
    uint32_t set = (uint32_t)host | __atomic_load_n(&t->sig_pending, __ATOMIC_SEQ_CST) |
                   __atomic_load_n(&process_pending, __ATOMIC_SEQ_CST);
    if (A(c, 0)) gw32(A(c, 0), set);
    R32(c, 0);
}

BRIDGE(b_sigwait)
{
    if (!A(c, 0) || !A(c, 1)) {
        R32(c, EINVAL);
        return;
    }
    uint32_t set = gr32(A(c, 0)) & ~(bit(SIGKILL) | bit(SIGSTOP));
    struct gthread *t = gthread_attach();
    uint32_t ready = __atomic_load_n(&process_pending, __ATOMIC_SEQ_CST) & set;
    if (ready) {
        int sig = __builtin_ctz(ready) + 1;
        if (__atomic_fetch_and(&process_pending, ~bit(sig), __ATOMIC_SEQ_CST) & bit(sig)) {
            gw32(A(c, 1), (uint32_t)sig);
            R32(c, 0);
            return;
        }
    }
    s32_lock(&table_lock);
    for (int sig = 1; sig < NSIGNALS; ++sig) {
        if (!(set & bit(sig)) || !asynchronous(sig)) continue;
        ++wait_refs[sig];
        update_host(sig);
    }
    s32_unlock(&table_lock);
    t->sig_wait = set;
    sigset_t host = set;
    int sig = 0;
    int point = bridge_cancel_point_begin();
    int r = sigwait(&host, &sig);
    bridge_cancel_point_end(point);
    t->sig_wait = 0;
    s32_lock(&table_lock);
    for (int s = 1; s < NSIGNALS; ++s) {
        if (!(set & bit(s)) || !asynchronous(s)) continue;
        --wait_refs[s];
        update_host(s);
    }
    s32_unlock(&table_lock);
    if (!r) gw32(A(c, 1), (uint32_t)sig);
    R32(c, (uint32_t)r);
}

BRIDGE(b_sigaltstack)
{
    uint32_t ss = A(c, 0), oss = A(c, 1);
    if (ss && on_alternate_stack(c->sp)) {
        guest_set_errno(EPERM);
        R32(c, (uint32_t)-1);
        return;
    }
    if (oss) {
        gw32(oss, alt_sp);
        gw32(oss + 4, alt_size);
        gw32(oss + 8, alt_flags | (uint32_t)on_alternate_stack(c->sp));
    }
    if (ss) {
        uint32_t flags = gr32(ss + 8);
        if (flags & ~(uint32_t)G_SS_DISABLE) {
            guest_set_errno(EINVAL);
            R32(c, (uint32_t)-1);
            return;
        }
        if (!(flags & G_SS_DISABLE) && gr32(ss + 4) < G_MINSIGSTKSZ) {
            guest_set_errno(ENOMEM);
            R32(c, (uint32_t)-1);
            return;
        }
        alt_sp = gr32(ss);
        alt_size = gr32(ss + 4);
        alt_flags = flags;
        gthread_attach()->sig_alternate = !(flags & G_SS_DISABLE);
    }
    R32(c, 0);
}

BRIDGE(b_psignal)
{
    fflush(stdout);
    psignal((unsigned)A(c, 0), AS(c, 1) ? AS(c, 1) : "");
}

BRIDGE(b_strsignal)
{
    static __thread uint32_t buffer;
    if (!buffer) buffer = gcalloc(1, 64);
    const char *text = strsignal((int)A(c, 0));
    strlcpy(g2h(buffer), text ? text : "", 64);
    R32(c, buffer);
}

BRIDGE(b_pthread_kill)
{
    uint32_t guest = A(c, 0);
    int sig = (int)A(c, 1);
    if (sig < 0 || sig >= NSIGNALS) {
        R32(c, EINVAL);
        return;
    }
    struct gthread *self = gthread_attach();
    if (guest == self->tsd) {
        if (sig) guest_raise(sig, c->ret);
        R32(c, 0);
        return;
    }
    pthread_t host = NULL;
    int waiting = 0;
    s32_lock(&registry_lock);
    for (int k = 0; k < thread_count; ++k)
        if (threads[k]->tsd == guest) {
            host = (pthread_t)threads[k]->host_thread;
            waiting = sig && asynchronous(sig) && only_there(threads[k], sig) && (__atomic_load_n(&threads[k]->sig_pending, __ATOMIC_SEQ_CST) & bit(sig));
        }
    s32_unlock(&registry_lock);
    /* one that waits already stands for both */
    R32(c, !host ? ESRCH : waiting ? 0 : (uint32_t)pthread_kill(host, sig));
}

uintptr_t s32_signals_host_thread(uint32_t guest)
{
    uintptr_t host = 0;
    s32_lock(&registry_lock);
    for (int k = 0; k < thread_count && !host; ++k)
        if (threads[k]->tsd == guest) host = threads[k]->host_thread;
    s32_unlock(&registry_lock);
    return host;
}

int s32_signals_with_thread(uint32_t guest, void (*use)(struct gthread *t, void *context), void *context)
{
    int found = 0;
    s32_lock(&registry_lock);
    for (int k = 0; k < thread_count; ++k) {
        if (guest && threads[k]->tsd != guest) continue;
        use(threads[k], context);
        found = 1;
    }
    s32_unlock(&registry_lock);
    return found;
}

uint32_t s32_signals_guest_for_port(uint32_t port)
{
    uint32_t guest = 0;
    s32_lock(&registry_lock);
    for (int k = 0; k < thread_count && !guest; ++k)
        if (pthread_mach_thread_np((pthread_t)threads[k]->host_thread) == port) guest = threads[k]->tsd;
    s32_unlock(&registry_lock);
    return guest;
}

int s32_signals_with_port(uint32_t port, void (*use)(struct gthread *t, void *context), void *context)
{
    struct gthread *t = NULL;
    s32_lock(&registry_lock);
    for (int k = 0; k < thread_count && !t; ++k)
        if (pthread_mach_thread_np((pthread_t)threads[k]->host_thread) == port) t = threads[k];
    if (t) use(t, context);
    s32_unlock(&registry_lock);
    return t != NULL;
}

void s32_signals_in_fault(struct gthread *t, const struct cpu_fault *f, struct cpu_state *s)
{
    s32_lock(&registry_lock);
    t->fault = f;
    t->fault_state = s;
    s32_unlock(&registry_lock);
}

struct state_query {
    uint32_t *regs;
    uint8_t *fx;
    int error;
};

static void query_state(struct gthread *t, void *context)
{
    struct state_query *q = context;
    q->error = cpu_thread_state(t, q->regs, q->fx);
    const struct cpu_state *s = t->fault_state;
    if (!s) return;
    const uint16_t segments[] = {s32_guest_ds, 0, 0, s32_guest_cs, s32_guest_ds, s32_guest_ds};
    for (int k = 0; k < 8; ++k) q->regs[k] = s->regs[context_order[k]];
    for (int k = 0; k < 6; ++k) q->regs[8 + k] = segments[k];
    q->regs[9] = s->eflags;
    q->regs[10] = s->eip;
    q->regs[14] = s->fs;
    q->regs[15] = s->gs;
    if (q->fx) memcpy(q->fx, s->fx, sizeof(s->fx));
    q->error = 0;
}

int s32_signals_thread_state(uint32_t port, uint32_t regs[16], uint8_t fx[288])
{
    struct state_query q = {regs, fx, -1};
    s32_signals_with_port(port, query_state, &q);
    return q.error;
}

uint32_t s32_signals_thread_ports(uint32_t *ports, uint32_t capacity)
{
    uint32_t n = 0;
    s32_lock(&registry_lock);
    for (int k = 0; k < thread_count && n < capacity; ++k)
        ports[n++] = pthread_mach_thread_np((pthread_t)threads[k]->host_thread);
    s32_unlock(&registry_lock);
    return n;
}

static void after_fork_child(void)
{
    struct gthread *self = gthread_signal_current();
    s32_exceptions_after_fork(self);
    thread_count = 0;
    main_thread = NULL;
    if (self) {
        self->sig_held = self->sig_again = 0;
        threads[thread_count++] = self;
        main_thread = self;
    }
    process_pending = 0;
    here_sent = 0;
    if (pipe_fds[0] >= 0) {
        close(pipe_fds[0]);
        close(pipe_fds[1]);
        pipe_fds[0] = pipe_fds[1] = -1;
    }
    delivery_running = 0;
    int any = 0;
    for (int sig = 1; sig < NSIGNALS; ++sig) any |= installed[sig];
    if (any) start_delivery_locked();
}

static const struct bridge_def defs[] = {
    BFN("_signal", b_signal),
    BFN("_bsd_signal", b_signal),
    BFN("_sigaction", b_sigaction),
    BFN("_raise", b_raise),
    BFN("_kill", b_kill),
    BFN("_kill$UNIX2003", b_kill),
    BFN("_killpg", b_killpg),
    BFN("_sigprocmask", b_sigprocmask),
    BFN("_pthread_sigmask", b_pthread_sigmask),
    BFN("_pthread_kill", b_pthread_kill),
    BFN("_sigblock", b_sigblock),
    BFN("_sigsetmask", b_sigsetmask),
    BFN("_sighold", b_sighold),
    BFN("_sigrelse", b_sigrelse),
    BFN("_sigignore", b_sigignore),
    BFN("_sigset", b_sigset),
    BFN("_siginterrupt", b_siginterrupt),
    BFN("_sigvec", b_sigvec),
    BFN("_pause", b_pause),
    BFN("_pause$UNIX2003", b_pause),
    BFN("_sigsuspend", b_sigsuspend),
    BFN("_sigpause", b_sigpause_bsd),
    BFN("_sigpause$UNIX2003", b_sigpause_xsi),
    BFN("_sigpending", b_sigpending),
    BFN("_sigwait", b_sigwait),
    BFN("_sigaltstack", b_sigaltstack),
    BFN("_s32_long_jump", b_long_jump),
    BFN("_psignal", b_psignal),
    BFN("_strsignal", b_strsignal),
};

void bridge_signals_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
    if (!sigreturn_stub) sigreturn_stub = bridge_callback(b_sigreturn, "_s32_sigreturn");
    static int forked;
    if (!forked) {
        forked = 1;
        s32_fork_lock(&table_lock, 1);
        s32_fork_lock(&delivery_lock, 0);
        s32_fork_lock(&registry_lock, 0);
        pthread_atfork(NULL, NULL, after_fork_child);
    }
}
