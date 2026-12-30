#include "bridge.h"
#include "gabi.h"
#include "../cpu/backend.h"
#include "../loader/loader.h"
#include "../record.h"
#include "../log.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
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
    FRAME_MAGIC = 0x53494746,
    FAULT_FRAME_MAGIC = 0x53494747,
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
enum { MEMORY_FAULTS = 1u << (SIGSEGV - 1) | 1u << (SIGBUS - 1) };
#if defined(__x86_64__)
#define HOST_FAULTS (cpu_current_kind() == CPU_COMPAT32 ? MEMORY_FAULTS | 1u << (SIGFPE - 1) | 1u << (SIGILL - 1) | 1u << (SIGTRAP - 1) : MEMORY_FAULTS)
#else
#define HOST_FAULTS MEMORY_FAULTS
#endif

static uint32_t host_mask_now(void)
{
    sigset_t m;
    pthread_sigmask(SIG_BLOCK, NULL, &m);
    return (uint32_t)m;
}

void s32_signals_thread_added(struct gthread *t)
{
    t->sig_mask = host_mask_now();
    pthread_mutex_lock(&registry_lock);
    if (thread_count < MAX_THREADS) threads[thread_count++] = t;
    if (pthread_main_np()) main_thread = t;
    pthread_mutex_unlock(&registry_lock);
}

void s32_signals_thread_removed(struct gthread *t)
{
    pthread_mutex_lock(&registry_lock);
    for (int k = 0; k < thread_count; ++k) {
        if (threads[k] == t) {
            threads[k] = threads[--thread_count];
            break;
        }
    }
    if (main_thread == t) main_thread = NULL;
    uint32_t left = __atomic_exchange_n(&t->sig_pending, 0, __ATOMIC_SEQ_CST);
    pthread_mutex_unlock(&registry_lock);
    s32_exceptions_forget(t);
    if (left) __atomic_fetch_or(&process_pending, left, __ATOMIC_SEQ_CST);
}

static void host_catch(int sig, siginfo_t *info, void *uc)
{
    (void)uc;
    int saved = errno;
    if (valid(sig)) {
        struct host_info *i = &last_info[sig];
        i->pid = info ? info->si_pid : 0;
        i->uid = info ? (int32_t)info->si_uid : 0;
        i->code = info ? info->si_code : 0;
        i->value = info ? info->si_value.sival_int : 0;
        i->status = info ? info->si_status : 0;
        i->addr = info ? (uint32_t)(uintptr_t)info->si_addr : 0;
        struct gthread *t = gthread_signal_current();
        struct catch_record r = {sig, t && t->depth > 0 ? t : NULL};
        if (r.thread) __atomic_fetch_or(&r.thread->sig_pending, bit(sig), __ATOMIC_SEQ_CST);
        if (pipe_fds[1] >= 0) {
            ssize_t ignored = write(pipe_fds[1], &r, sizeof(r));
            (void)ignored;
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

static void write_context(uint32_t uc, uint32_t mc, uint32_t mask, const uint32_t *regs, uint32_t eip, uint32_t eflags)
{
    memset(g2h(uc), 0, UC_SIZE);
    memset(g2h(mc), 0, MC_SIZE);
    gw32(uc + 4, mask);
    gw32(uc + 24, MC_SIZE);
    gw32(uc + 28, mc);
    if (!regs) return;
    for (int k = 0; k < 8; ++k) gw32(mc + 12 + 4 * k, regs[context_order[k]]);
    gw32(mc + 12 + 32, 0x1f);
    gw32(mc + 12 + 36, eflags);
    gw32(mc + 12 + 40, eip);
    gw32(mc + 12 + 44, 0x17);
    gw32(mc + 12 + 48, 0x1f);
    gw32(mc + 12 + 52, 0x1f);
    gw32(mc + 12 + 56, 0x1f);
    gw32(mc + 12 + 60, 0x37);
}

static void set_thread_mask(struct gthread *t, uint32_t mask)
{
    sigset_t m = mask & ~HOST_FAULTS;
    pthread_sigmask(SIG_SETMASK, &m, NULL);
    t->sig_mask = host_mask_now() | (mask & HOST_FAULTS);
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
        cpu_report_current(what);
        s32_record_crash(what, where);
        s32_record_exit_from("signal from itself", sig, where);
    } else if (from) bridge_note_exit("signal from itself", sig, from);
    else s32_record_exit("signal", sig);
    s32_record_write();
    return 1;
}

static int take_handler(int sig, struct gsig *out)
{
    pthread_mutex_lock(&table_lock);
    *out = table[sig];
    if ((out->flags & G_SA_RESETHAND) && out->handler > G_SIG_IGN) {
        table[sig].handler = G_SIG_DFL;
        table[sig].flags &= ~G_SA_SIGINFO;
        update_host(sig);
    }
    pthread_mutex_unlock(&table_lock);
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

static __thread uint32_t alt_sp, alt_size, alt_flags = G_SS_DISABLE;

static int on_alternate_stack(uint32_t esp)
{
    return !(alt_flags & G_SS_DISABLE) && esp > alt_sp && esp - alt_sp <= alt_size;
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

/* where a handler's frame goes for a thread that is at esp */
static uint32_t stack_for(const struct gsig *h, uint32_t esp)
{
    if (!(h->flags & G_SA_ONSTACK) || (alt_flags & G_SS_DISABLE) || on_alternate_stack(esp) || !stack_room(alt_sp, alt_sp + alt_size)) return esp;
    return alt_sp + alt_size;
}

static void run_handler(struct gthread *t, int sig)
{
    struct gsig h;
    if (!take_handler(sig, &h)) return;
    __atomic_store_n(&reroutes[sig], 0, __ATOMIC_RELAXED);
    const uint32_t old = t->sig_mask, sp = t->sp;
    set_thread_mask(t, old | h.mask | ((h.flags & G_SA_NODEFER) ? 0 : bit(sig)));
    t->sp = stack_for(&h, sp);
    if (h.flags & G_SA_SIGINFO) {
        uint32_t block = gcalloc(1, INFO_SIZE + UC_SIZE + MC_SIZE);
        write_info(block, sig);
        write_context(block + INFO_SIZE, block + INFO_SIZE + UC_SIZE, old, NULL, 0, 0);
        uint32_t args[3] = {(uint32_t)sig, block, block + INFO_SIZE};
        cpu_call(h.handler, args, 3);
        gfree(block);
    } else {
        uint32_t arg = (uint32_t)sig;
        cpu_call(h.handler, &arg, 1);
    }
    t->sp = sp;
    set_thread_mask(t, old);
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
    int sig = claim(t, deliverable(t));
    if (sig) __atomic_and_fetch(&t->sig_force, ~bit(sig), __ATOMIC_RELAXED);
    return sig;
}

void s32_signal_deliver_nested(struct gthread *t)
{
    for (int sig; (sig = claim_deliverable(t));) run_handler(t, sig);
}

void s32_signal_inject(struct gthread *t, uint32_t regs[8], uint32_t *eip, uint32_t eflags)
{
    if (!sigreturn_stub) {
        s32_signal_deliver_nested(t);
        return;
    }
    int sig = claim_deliverable(t);
    if (!sig) return;
    struct gsig h;
    if (!take_handler(sig, &h)) return;
    __atomic_store_n(&reroutes[sig], 0, __ATOMIC_RELAXED);
    uint32_t esp = regs[4];
    uint32_t area = (stack_for(&h, esp) - AREA_SIZE - 64) & ~15u;
    uint32_t frame = area - 20;
    uint32_t old = t->sig_mask;
    gw32(area, *eip);
    gw32(area + 4, regs[0]);
    gw32(area + 8, regs[2]);
    gw32(area + 12, esp);
    gw32(area + 16, old);
    gw32(area + 20, (uint32_t)sig);
    gw32(area + 24, FRAME_MAGIC);
    gw32(area + 28, regs[1]);
    uint32_t info = area + 32, uc = info + INFO_SIZE, mc = uc + UC_SIZE;
    write_info(info, sig);
    write_context(uc, mc, old, regs, *eip, eflags);
    gw32(frame, sigreturn_stub);
    gw32(frame + 4, (uint32_t)sig);
    gw32(frame + 8, info);
    gw32(frame + 12, uc);
    set_thread_mask(t, old | h.mask | ((h.flags & G_SA_NODEFER) ? 0 : bit(sig)));
    regs[4] = frame;
    *eip = h.handler;
}

/* The siginfo, ucontext and mcontext a fault's handler sees, on the stack it runs on. 0 when nothing handles it. */
static uint32_t fault_area(struct gthread *t, struct cpu_fault *f, const struct cpu_state *s, struct gsig *h)
{
    int overflow = f->sig == SIGBUS && t == main_thread && f->addr < t->stack_low && t->stack_low - f->addr <= 0x10000;
    if (overflow) f->sig = SIGSEGV;
    if (t->sig_mask & bit(f->sig)) return 0;
    uint32_t esp = s->regs[4];
    int on_alternate = on_alternate_stack(esp);
    pthread_mutex_lock(&table_lock);
    *h = table[f->sig];
    uint32_t top = (h->flags & G_SA_ONSTACK) && !on_alternate && !(alt_flags & G_SS_DISABLE) ? alt_sp + alt_size : esp - 64;
    uint32_t area = (top - AREA_SIZE) & ~15u;
    int taken = h->handler > G_SIG_IGN && stack_room(area - 1024, top) && (!overflow || (h->flags & G_SA_ONSTACK));
    if (taken && (h->flags & G_SA_RESETHAND)) {
        table[f->sig].handler = G_SIG_DFL;
        table[f->sig].flags &= ~G_SA_SIGINFO;
    }
    pthread_mutex_unlock(&table_lock);
    if (!taken) return 0;
    uint32_t info = area + 32, uc = info + INFO_SIZE, mc = uc + UC_SIZE;
    memset(g2h(area), 0, 32 + INFO_SIZE);
    gw32(info, (uint32_t)f->sig);
    gw32(info + 8, (uint32_t)f->code);
    gw32(info + 24, f->addr);
    write_context(uc, mc, t->sig_mask, s->regs, s->eip, s->eflags);
    gw32(mc + 12 + 56, s->fs);
    gw32(mc + 12 + 60, s->gs);
    gw32(uc, (uint32_t)on_alternate);
    gw32(uc + 8, area - 20);
    gw32(uc + 12, alt_size);
    gw32(uc + 16, (uint32_t)on_alternate);
    gw32(mc, (uint32_t)f->trapno);
    gw32(mc + 4, f->err);
    gw32(mc + 8, f->vaddr);
    memcpy(g2h(mc + 12 + 64 + 8), s->fx, sizeof(s->fx));
    return area;
}

static uint32_t read_context(uint32_t uc, struct cpu_state *s)
{
    uint32_t mc = gr32(uc + 28);
    for (int k = 0; k < 8; ++k) s->regs[context_order[k]] = gr32(mc + 12 + 4 * k);
    s->eflags = gr32(mc + 12 + 36);
    s->eip = gr32(mc + 12 + 40);
    s->fs = gr16(mc + 12 + 56);
    s->gs = gr16(mc + 12 + 60);
    memcpy(s->fx, g2h(mc + 12 + 64 + 8), sizeof(s->fx));
    return gr32(uc + 4);
}

static int same_state(const struct cpu_state *a, const struct cpu_state *b)
{
    return !memcmp(a->regs, b->regs, sizeof(a->regs)) && a->eip == b->eip && !memcmp(a->fx, b->fx, sizeof(a->fx));
}

static uint32_t handler_mask(const struct gthread *t, const struct gsig *h, int sig)
{
    return t->sig_mask | h->mask | ((h->flags & G_SA_NODEFER) ? 0 : bit(sig));
}

int s32_signal_fault(struct gthread *t, struct cpu_fault *f, struct cpu_state *s)
{
    struct gsig h;
    if (f->trapno == 14 && gmem_page_prot(s->eip) <= 0) cpu_report_lost(s->eip, s->regs, s->eflags, f->vaddr);
    if (s32_exception_raise(t, f, s)) {
        set_thread_mask(t, t->sig_mask);
        return 1;
    }
    uint32_t area = sigreturn_stub ? fault_area(t, f, s, &h) : 0;
    if (!area) return 0;
    gw32(area + 24, FAULT_FRAME_MAGIC);
    uint32_t frame = area - 20;
    gw32(frame, sigreturn_stub);
    gw32(frame + 4, (uint32_t)f->sig);
    gw32(frame + 8, area + 32);
    gw32(frame + 12, area + 32 + INFO_SIZE);
    set_thread_mask(t, handler_mask(t, &h, f->sig));
    s->regs[4] = frame;
    s->eip = h.handler;
    s->eflags &= ~0x400u;
    return 1;
}

int s32_signal_fault_nested(struct gthread *t, struct cpu_fault *f, struct cpu_state *s)
{
    struct gsig h;
    struct cpu_state before = *s;
    if (s32_exception_raise(t, f, s)) return same_state(&before, s) ? 1 : 2;
    uint32_t area = fault_area(t, f, s, &h);
    if (!area) return 0;
    uint32_t sp = t->sp, uc = area + 32 + INFO_SIZE;
    uint32_t args[3] = {(uint32_t)f->sig, area + 32, uc};
    set_thread_mask(t, handler_mask(t, &h, f->sig));
    t->sp = area;
    cpu_call(h.handler, args, 3);
    t->sp = sp;
    struct cpu_state after;
    memset(&after, 0, sizeof(after));
    set_thread_mask(t, read_context(uc, &after));
    if (same_state(&after, s)) return 1;
    *s = after;
    return 2;
}

static void b_sigreturn(struct gcall *c)
{
    uint32_t area = c->sp - 4 + 20;
    if (gr32(area + 24) == FAULT_FRAME_MAGIC) {
        struct cpu_state s;
        memset(&s, 0, sizeof(s));
        gw32(area + 24, 0);
        set_thread_mask(gthread_attach(), read_context(area + 32 + INFO_SIZE, &s));
        cpu_resume(&s);
    }
    if (gr32(area + 24) != FRAME_MAGIC) s32_fatal("signal return without a signal frame at 0x%08x", c->sp);
    struct gthread *t = gthread_attach();
    gw32(area + 24, 0);
    set_thread_mask(t, gr32(area + 16));
    c->eax = gr32(area + 4);
    c->edx = gr32(area + 8);
    c->ret = gr32(area);
    c->pop = gr32(area + 12) - (c->sp + 4);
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
    sigset_t all;
    sigfillset(&all);
    t->sig_mask = mask & ~bit(sig);
    run_handler(t, sig);
    s32_signal_deliver_nested(t);
    pthread_sigmask(SIG_BLOCK, &all, NULL);
    t->sig_mask = host_mask_now();
}

static void route(int sig)
{
    int often = __atomic_add_fetch(&reroutes[sig], 1, __ATOMIC_RELAXED) > 4;
    pthread_mutex_lock(&registry_lock);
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
    pthread_mutex_unlock(&registry_lock);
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

static void *delivery_main(void *unused)
{
    (void)unused;
    sigset_t all;
    sigfillset(&all);
    pthread_sigmask(SIG_BLOCK, &all, NULL);
    struct fallback pending[64];
    int count = 0;
    for (;;) {
        int timeout = -1;
        if (count) timeout = 5;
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
                clock_gettime(CLOCK_MONOTONIC, &pending[count].deadline);
                pending[count].deadline.tv_nsec += FALLBACK_NS;
                if (pending[count].deadline.tv_nsec >= 1000000000) {
                    pending[count].deadline.tv_nsec -= 1000000000;
                    ++pending[count].deadline.tv_sec;
                }
                ++count;
            }
        }
        for (int j = 0; j < count;) {
            if (!now_after(&pending[j].deadline)) {
                ++j;
                continue;
            }
            int sig = pending[j].sig, taken = 0;
            uint32_t mask = 0;
            pthread_mutex_lock(&registry_lock);
            if (registered(pending[j].thread)) {
                mask = pending[j].thread->sig_mask;
                taken = (__atomic_fetch_and(&pending[j].thread->sig_pending, ~bit(sig), __ATOMIC_SEQ_CST) & bit(sig)) != 0;
            }
            pthread_mutex_unlock(&registry_lock);
            pending[j] = pending[--count];
            if (taken) run_here(sig, mask);
        }
    }
    return NULL;
}

static void start_delivery_locked(void)
{
    if (delivery_running) return;
    if (pipe_fds[0] < 0) {
        if (pipe(pipe_fds) != 0) return;
        for (int k = 0; k < 2; ++k) fcntl(pipe_fds[k], F_SETFD, FD_CLOEXEC);
        fcntl(pipe_fds[1], F_SETFL, O_NONBLOCK);
    }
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
        pthread_mutex_lock(&delivery_lock);
        start_delivery_locked();
        pthread_mutex_unlock(&delivery_lock);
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
    pthread_mutex_lock(&table_lock);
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
    pthread_mutex_unlock(&table_lock);
    return 0;
}

uint32_t s32_signal_handler(int sig)
{
    return valid(sig) ? table[sig].handler : 0;
}

static void claim_process_pending(struct gthread *t, uint32_t allowed)
{
    uint32_t pending = __atomic_load_n(&process_pending, __ATOMIC_SEQ_CST) & allowed;
    if (!pending) return;
    uint32_t taken = __atomic_fetch_and(&process_pending, ~pending, __ATOMIC_SEQ_CST) & pending;
    if (taken) __atomic_fetch_or(&t->sig_pending, taken, __ATOMIC_SEQ_CST);
}

static int change_mask(int how, const uint32_t *set, uint32_t *old)
{
    struct gthread *t = gthread_attach();
    sigset_t h = set ? *set & ~HOST_FAULTS : 0, o;
    int r = pthread_sigmask(how, set ? &h : NULL, &o);
    if (r) return r;
    uint32_t faults = t->sig_mask & HOST_FAULTS, given = set ? *set & HOST_FAULTS : 0;
    if (old) *old = (uint32_t)o | faults;
    if (set) faults = how == SIG_BLOCK ? faults | given : how == SIG_UNBLOCK ? faults & ~given : given;
    t->sig_mask = host_mask_now() | faults;
    claim_process_pending(t, ~t->sig_mask);
    return 0;
}

static int guest_raise(int sig, uint32_t from)
{
    if (!valid(sig)) {
        guest_set_errno(EINVAL);
        return -1;
    }
    struct gthread *t = gthread_attach();
    uint32_t handler = table[sig].handler;
    if (handler == G_SIG_IGN) return bit(sig) & HOST_FAULTS ? 0 : kill(getpid(), sig);
    if (handler > G_SIG_IGN && installed[sig]) {
        if (t->sig_mask & bit(sig)) return raise(sig);
        __atomic_fetch_or(&t->sig_pending, bit(sig), __ATOMIC_SEQ_CST);
        memset(&last_info[sig], 0, sizeof(last_info[sig]));
        last_info[sig].pid = getpid();
        last_info[sig].uid = (int32_t)getuid();
        return 0;
    }
    if (t->sig_mask & bit(sig) & HOST_FAULTS) {
        __atomic_fetch_or(&process_pending, bit(sig), __ATOMIC_SEQ_CST);
        return 0;
    }
    if (handler > G_SIG_IGN) {
        memset(&last_info[sig], 0, sizeof(last_info[sig]));
        last_info[sig].pid = getpid();
        run_handler(t, sig);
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
        run_handler(t, SIGABRT);
    }
    signal(SIGABRT, SIG_DFL);
    change_mask(SIG_UNBLOCK, &set, NULL);
    abort();
}

static int suspend(uint32_t mask)
{
    struct gthread *t = gthread_attach();
    sigset_t all, saved;
    sigfillset(&all);
    pthread_sigmask(SIG_BLOCK, &all, &saved);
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
        pthread_mutex_lock(&registry_lock);
        for (int k = 0; k < thread_count; ++k) waited |= (threads[k]->sig_wait & bit(sig)) != 0;
        pthread_mutex_unlock(&registry_lock);
        if (!waited && !(t->sig_mask & bit(sig))) {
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
    pthread_mutex_lock(&table_lock);
    if (A(c, 1)) {
        interrupt_mask |= bit(sig);
        table[sig].flags &= ~G_SA_RESTART;
    } else {
        interrupt_mask &= ~bit(sig);
        table[sig].flags |= G_SA_RESTART;
    }
    update_host(sig);
    pthread_mutex_unlock(&table_lock);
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
    pthread_mutex_lock(&table_lock);
    for (int sig = 1; sig < NSIGNALS; ++sig) {
        if (!(set & bit(sig)) || !asynchronous(sig)) continue;
        ++wait_refs[sig];
        update_host(sig);
    }
    pthread_mutex_unlock(&table_lock);
    t->sig_wait = set;
    sigset_t host = set;
    int sig = 0;
    int point = bridge_cancel_point_begin();
    int r = sigwait(&host, &sig);
    bridge_cancel_point_end(point);
    t->sig_wait = 0;
    pthread_mutex_lock(&table_lock);
    for (int s = 1; s < NSIGNALS; ++s) {
        if (!(set & bit(s)) || !asynchronous(s)) continue;
        --wait_refs[s];
        update_host(s);
    }
    pthread_mutex_unlock(&table_lock);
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
    pthread_mutex_lock(&registry_lock);
    for (int k = 0; k < thread_count; ++k)
        if (threads[k]->tsd == guest) host = (pthread_t)threads[k]->host_thread;
    pthread_mutex_unlock(&registry_lock);
    R32(c, host ? (uint32_t)pthread_kill(host, sig) : ESRCH);
}

uintptr_t s32_signals_host_thread(uint32_t guest)
{
    uintptr_t host = 0;
    pthread_mutex_lock(&registry_lock);
    for (int k = 0; k < thread_count && !host; ++k)
        if (threads[k]->tsd == guest) host = threads[k]->host_thread;
    pthread_mutex_unlock(&registry_lock);
    return host;
}

int s32_signals_with_thread(uint32_t guest, void (*use)(struct gthread *t, void *context), void *context)
{
    int found = 0;
    pthread_mutex_lock(&registry_lock);
    for (int k = 0; k < thread_count; ++k) {
        if (guest && threads[k]->tsd != guest) continue;
        use(threads[k], context);
        found = 1;
    }
    pthread_mutex_unlock(&registry_lock);
    return found;
}

uint32_t s32_signals_guest_for_port(uint32_t port)
{
    uint32_t guest = 0;
    pthread_mutex_lock(&registry_lock);
    for (int k = 0; k < thread_count && !guest; ++k)
        if (pthread_mach_thread_np((pthread_t)threads[k]->host_thread) == port) guest = threads[k]->tsd;
    pthread_mutex_unlock(&registry_lock);
    return guest;
}

int s32_signals_with_port(uint32_t port, void (*use)(struct gthread *t, void *context), void *context)
{
    struct gthread *t = NULL;
    pthread_mutex_lock(&registry_lock);
    for (int k = 0; k < thread_count && !t; ++k)
        if (pthread_mach_thread_np((pthread_t)threads[k]->host_thread) == port) t = threads[k];
    if (t) use(t, context);
    pthread_mutex_unlock(&registry_lock);
    return t != NULL;
}

void s32_signals_in_fault(struct gthread *t, const struct cpu_fault *f, struct cpu_state *s)
{
    pthread_mutex_lock(&registry_lock);
    t->fault = f;
    t->fault_state = s;
    pthread_mutex_unlock(&registry_lock);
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
    static const uint8_t segments[] = {0x1f, 0, 0, 0x17, 0x1f, 0x1f};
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

/* The debug registers of a thread: kept for the program, without an effect */
static void read_debug_state(struct gthread *t, void *values) { memcpy(values, t->debug_state, sizeof(t->debug_state)); }
static void write_debug_state(struct gthread *t, void *values) { memcpy(t->debug_state, values, sizeof(t->debug_state)); }

int s32_signals_debug_state(uint32_t port, uint32_t values[8], int set)
{
    return s32_signals_with_port(port, set ? write_debug_state : read_debug_state, values) ? 0 : -1;
}

uint32_t s32_signals_thread_ports(uint32_t *ports, uint32_t capacity)
{
    uint32_t n = 0;
    pthread_mutex_lock(&registry_lock);
    for (int k = 0; k < thread_count && n < capacity; ++k)
        ports[n++] = pthread_mach_thread_np((pthread_t)threads[k]->host_thread);
    pthread_mutex_unlock(&registry_lock);
    return n;
}

static void after_fork_child(void)
{
    struct gthread *self = gthread_signal_current();
    s32_exceptions_after_fork(self);
    thread_count = 0;
    main_thread = NULL;
    if (self) {
        threads[thread_count++] = self;
        main_thread = self;
    }
    process_pending = 0;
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
        pthread_atfork(NULL, NULL, after_fork_child);
    }
}
