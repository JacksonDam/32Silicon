#include "../record.h"
#include "backend.h"
#include "../bridge/bridge.h"
#include "../ending.h"
#include "../footprint.h"
#include "../gmem.h"
#include "../loader/loader.h"
#include "../log.h"

#include <dlfcn.h>
#include <mach/mach.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const struct cpu_backend *backend;
uint16_t s32_guest_cs = 0x1b, s32_guest_ds = 0x23;
static enum cpu_kind current_kind;
static _Thread_local struct gthread *self;
static pthread_key_t thread_key;
static int thread_key_ready;
static uint32_t main_stack_size = 8u << 20;
static uint32_t main_stack_high = GMEM_STACK_TOP;

static void thread_destructor(void *opaque)
{
    struct gthread *t = opaque;
    if (!t) return;
    s32_signals_thread_removed(t);
    if (backend && backend->thread_free) backend->thread_free(t);
    if (t->stack_low && !t->stack_given) gmem_unmap(t->stack_low - 0x10000, t->stack_high - t->stack_low + 0x10000);
    if (t->tsd && !t->keep_tsd) gfree(t->tsd);
    if (t->errno_cell) gfree(t->errno_cell);
    if (self == t) self = NULL;
    free(t);
}

int cpu_available(enum cpu_kind kind)
{
#if defined(__x86_64__)
    if (kind == CPU_COMPAT32) return gmem_identity();
#endif
    return kind == CPU_INTERP;
}

static void describe(char *out, size_t size, uint32_t address);

int cpu_init(enum cpu_kind kind)
{
    if (!cpu_available(kind)) {
        s32_error("CPU backend %d is not available in this build", kind);
        return -1;
    }
#if defined(__x86_64__)
    backend = kind == CPU_COMPAT32 ? &compat32_backend : &interp_backend;
#else
    backend = &interp_backend;
#endif
    current_kind = kind;
    pthread_key_create(&thread_key, thread_destructor);
    thread_key_ready = 1;
    const char *stack_text = getenv("S32_STACK_MB");
    if (stack_text && atoi(stack_text) > 0) main_stack_size = (uint32_t)atoi(stack_text) << 20;
    if (!gmem_map(STUB_BASE, RUNTIME_DATA - STUB_BASE, GPROT_RW, 1)) {
        s32_error("could not map the runtime code region");
        return -1;
    }
    if (!gmem_map(RUNTIME_DATA, RUNTIME_DATA_SIZE, GPROT_RW, 1)) {
        s32_error("could not map the runtime data region");
        return -1;
    }
    if (backend->init() != 0) return -1;
    if (gmem_protect(STUB_BASE, RUNTIME_DATA - STUB_BASE, GPROT_R | GPROT_X) != 0) {
        s32_log_errno("protect runtime code");
        return -1;
    }
    s32_debug("cpu: %s", cpu_name());
    gheap_name_hook = describe;
    gheap_damage_hook = cpu_report_current;
    return 0;
}

enum cpu_kind cpu_current_kind(void)
{
    return current_kind;
}

const char *cpu_name(void)
{
    return !backend ? "none" : backend->title ? backend->title() : backend->name;
}

void cpu_write_stub(uint32_t address, uint32_t id)
{
    if (backend) backend->write_stub(address, id);
}

void cpu_stubs_changed(uint32_t address, uint32_t size)
{
    if (backend && backend->flush) backend->flush(address, size);
}

struct gthread *gthread_current(void)
{
    return self;
}

static struct gthread *attach_with_stack(uint32_t stack_size, uint32_t given)
{
    struct gthread *t = calloc(1, sizeof(*t));
    if (!t) s32_fatal("out of host memory for a guest thread");
    if (given) {
        t->stack_given = 1;
        t->stack_low = given - stack_size;
        t->stack_high = given;
    } else {
        stack_size = (stack_size + 0xffff) & ~0xffffu;
        uint32_t region = gmem_map_top_down(stack_size + 0x10000, GMEM_STACK_TOP, GPROT_RW);
        if (!region) s32_fatal("out of guest address space for a thread stack");
        gmem_note(region, stack_size + 0x10000, GKIND_STACK);
        gmem_protect(region, 0x10000, GPROT_NONE);
        t->stack_low = region + 0x10000;
        t->stack_high = region + 0x10000 + stack_size;
    }
    t->tsd = gcalloc(1, 0x480);
    t->errno_cell = gcalloc(1, 16);
    if (!t->tsd || !t->errno_cell) s32_fatal("out of guest memory for thread state");
    gw32(t->tsd, t->tsd);
    t->pthread_self = t->tsd;
    self = t;
    if (backend->thread_init(t) != 0) s32_fatal("could not set up guest thread state");
    pthread_setspecific(thread_key, t);
    t->host_thread = (uintptr_t)pthread_self();
    t->main = pthread_main_np();
    if (t->main) main_stack_high = t->stack_high;
    s32_signals_thread_added(t);
    return t;
}

uint32_t gthread_main_stack_high(void) { return main_stack_high; }

struct gthread *gthread_attach(void)
{
    if (self) return self;
    return attach_with_stack(main_stack_size, 0);
}

struct gthread *gthread_attach_sized(uint32_t stack_size)
{
    if (self) return self;
    if (stack_size < 0x40000) stack_size = 0x40000;
    return attach_with_stack(stack_size, 0);
}

struct gthread *gthread_attach_on(uint32_t stack_high, uint32_t stack_size)
{
    return self ? self : attach_with_stack(stack_size, stack_high);
}

struct gthread *gthread_signal_current(void)
{
    return thread_key_ready ? pthread_getspecific(thread_key) : NULL;
}

uintptr_t s32_signal_entry;

static void called_from(int sig)
{
    (void)sig;
    Dl_info info;
    if (dladdr(__builtin_return_address(0), &info)) s32_signal_entry = (uintptr_t)info.dli_saddr;
}

void s32_find_signal_entry(void)
{
    struct sigaction action = {.sa_handler = called_from}, before;
    sigset_t one, mask;
    sigemptyset(&one);
    sigaddset(&one, SIGEMT);
    if (sigaction(SIGEMT, &action, &before)) return;
    pthread_sigmask(SIG_UNBLOCK, &one, &mask);
    raise(SIGEMT);
    pthread_sigmask(SIG_SETMASK, &mask, NULL);
    sigaction(SIGEMT, &before, NULL);
}

void gthread_hold_signals(void)
{
    struct gthread *t = gthread_signal_current();
    if (t) ++t->sig_held;
}

void gthread_let_signals(void)
{
    struct gthread *t = gthread_signal_current();
    if (t && t->sig_held > 0) --t->sig_held;
}

void gthread_detach(void)
{
    struct gthread *t = self;
    if (!t) return;
    pthread_setspecific(thread_key, NULL);
    thread_destructor(t);
}

void cpu_report_current(const char *what)
{
    if (backend && backend->report_current) backend->report_current(what);
}

uint64_t cpu_call(uint32_t function, const uint32_t *args, unsigned count)
{
    struct gthread *t = gthread_attach();
    return backend->call(t, function, args, count, NULL);
}

void cpu_begun(struct gthread *t)
{
    void (*begun)(void *) = t->begun;
    t->begun = NULL;
    if (begun) begun(t->begun_context);
}

double cpu_call_fp(uint32_t function, const uint32_t *args, unsigned count)
{
    struct gthread *t = gthread_attach();
    double value = 0;
    backend->call(t, function, args, count, &value);
    return value;
}

void cpu_start(uint32_t eip, uint32_t esp)
{
    struct gthread *t = gthread_attach();
    backend->start(t, eip, esp);
}

int cpu_fpu_get(struct cpu_fpu *fpu)
{
    struct gthread *t = gthread_current();
    return t && backend && backend->fpu ? backend->fpu(t, fpu, 0) : -1;
}

int cpu_fpu_set(const struct cpu_fpu *fpu)
{
    struct gthread *t = gthread_current();
    struct cpu_fpu copy = *fpu;
    return t && backend && backend->fpu ? backend->fpu(t, &copy, 1) : -1;
}

int cpu_thread_state(struct gthread *t, uint32_t regs[16], uint8_t fx[288])
{
    return t && backend && backend->thread_state ? backend->thread_state(t, regs, fx) : -1;
}

void cpu_breakpoints(struct gthread *t, const uint32_t values[8])
{
    if (backend->breakpoints) backend->breakpoints(t, values);
}

void cpu_resume(const struct cpu_state *s)
{
    struct gthread *t = gthread_attach();
    if (!backend->resume) s32_fatal("the %s backend cannot resume a guest state", backend->name);
    backend->resume(t, s);
}

int cpu_many_left(uint32_t esp) { return backend->many_left(gthread_attach(), esp); }

int cpu_signal_here(void *context, int system_call)
{
    struct gthread *t = gthread_signal_current();
    return t && backend->signal_here ? backend->signal_here(t, context, system_call) : 0;
}

uint32_t cpu_leaf_work(uint32_t (*work)(void *), void *opaque)
{
    return backend->leaf_work ? backend->leaf_work(gthread_attach(), work, opaque) : work(opaque);
}

void cpu_flush_code(uint32_t address, uint32_t size)
{
    if (backend && backend->flush) backend->flush(address, size);
}

void cpu_code_static(uint32_t address, uint32_t size)
{
    if (backend && backend->code_static) backend->code_static(address, size);
}

static void describe(char *out, size_t size, uint32_t address)
{
    uint32_t offset = 0;
    const char *symbol = loader_symbol_for(address, &offset);
    struct gimage *image = loader_image_at(address), *closed = image ? NULL : loader_closed_image_at(address);
    const char *name = image ? strrchr(image->path, '/') : NULL;
    name = name ? name + 1 : image ? image->path : NULL;
    if (address >= STUB_BASE && address < STUB_END) {
        snprintf(out, size, "bridge stub %s", bridge_name((address - STUB_BASE) / STUB_SIZE));
    } else if (symbol && name) {
        snprintf(out, size, "%s+0x%x (%s)", symbol, offset, name);
    } else if (name) {
        snprintf(out, size, "%s+0x%x", name, address - image->low);
    } else if (closed) {
        name = strrchr(closed->path, '/');
        snprintf(out, size, "%s+0x%x, unloaded", name ? name + 1 : closed->path, address - closed->low);
    } else {
        snprintf(out, size, "?");
    }
}

static void print_code(uint32_t address, uint32_t before, uint32_t after)
{
    struct gimage *image = loader_image_at(address);
    uint32_t low = image ? image->low : address & ~0xfffu;
    uint32_t from = address - low < before ? low : address - before;
    while (after > 32 && !gmem_is_mapped(from, address + after - from)) after -= 32;
    if (!gmem_is_mapped(from, address + after - from)) return;
    const uint8_t *p = g2code(from);
    for (uint32_t k = 0; k < address + after - from; ++k) {
        if (!(k % 32)) fprintf(s32_log_stream(), "%s    %08x ", k ? "\n" : "", from + k);
        fprintf(s32_log_stream(), "%s%02x", k % 4 ? "" : " ", p[k]);
    }
    fprintf(s32_log_stream(), "\n");
}

enum { MOST_FRAMES = 32, MOST_THREADS = 16 };
struct walk {
    uint32_t eip, count, frames[MOST_FRAMES];
    int main;
};
struct walks {
    struct gthread *not_this;
    unsigned count;
    struct walk thread[MOST_THREADS];
};

static unsigned walk_frames(uint32_t frame, uint32_t out[MOST_FRAMES])
{
    unsigned n = 0;
    while (n < MOST_FRAMES && frame && gmem_is_mapped(frame, 8)) {
        uint32_t next = gr32(frame);
        out[n++] = gr32(frame + 4);
        if (next <= frame) break;
        frame = next;
    }
    return n;
}

/* Nothing in here may take a lock that the stopped thread could hold. */
static void walk_thread(struct gthread *t, void *context)
{
    struct walks *w = context;
    if (t == w->not_this || w->count == MOST_THREADS || !t->host_thread) return;
    struct walk *out = &w->thread[w->count];
    mach_port_t port = pthread_mach_thread_np((pthread_t)t->host_thread);
    uint32_t regs[16];
    if (thread_suspend(port) != KERN_SUCCESS) return;
    int known = cpu_thread_state(t, regs, NULL) == 0;
    if (known) {
        out->eip = regs[10];
        if (regs[10] >= STUB_BASE && regs[10] < STUB_END && gmem_is_mapped(regs[7], 4)) {
            out->frames[0] = gr32(regs[7]);
            uint32_t rest[MOST_FRAMES];
            out->count = 1 + walk_frames(regs[6], rest);
            if (out->count > MOST_FRAMES) out->count = MOST_FRAMES;
            memcpy(out->frames + 1, rest, (out->count - 1) * 4);
        } else {
            out->count = walk_frames(regs[6], out->frames);
        }
    }
    thread_resume(port);
    out->main = t->main;
    if (known) ++w->count;
}

static void report_threads(void)
{
    char where[512];
    struct gthread *t = self;
    if (t && t->start_function) {
        describe(where, sizeof(where), t->start_function);
        fprintf(s32_log_stream(), "  this thread runs %08x %s with %08x\n", t->start_function, where, t->start_argument);
        print_code(t->start_function, 0, 96);
        describe(where, sizeof(where), t->start_caller);
        fprintf(s32_log_stream(), "  it was started from %08x %s\n", t->start_caller, where);
        print_code(t->start_caller, 128, 64);
    }
    struct walks *w = calloc(1, sizeof(*w));
    if (!w) return;
    w->not_this = t;
    s32_signals_with_thread(0, walk_thread, w);
    for (unsigned k = 0; k < w->count; ++k) {
        describe(where, sizeof(where), w->thread[k].eip);
        fprintf(s32_log_stream(), "  %s: %08x %s\n", w->thread[k].main ? "main thread" : "another thread", w->thread[k].eip, where);
        for (unsigned n = 0; n < w->thread[k].count; ++n) {
            describe(where, sizeof(where), w->thread[k].frames[n]);
            fprintf(s32_log_stream(), "    #%-2u %08x %s\n", n, w->thread[k].frames[n], where);
        }
    }
    free(w);
}

void cpu_report_threads(void) { report_threads(); }

static void report_library(const struct gimage *image, int closed)
{
    const char *name = image->path ? strrchr(image->path, '/') : NULL;
    fprintf(s32_log_stream(), "    %08x-%08x %s%s\n", image->low, image->high, name ? name + 1 : image->path ? image->path : "?", closed ? ", unloaded" : "");
}

void cpu_report_main_thread(void)
{
    struct walks *w = calloc(1, sizeof(*w));
    if (!w) return;
    s32_signals_with_thread(0, walk_thread, w);
    for (unsigned k = 0; k < w->count; ++k) {
        if (!w->thread[k].main) continue;
        char where[512];
        describe(where, sizeof(where), w->thread[k].eip);
        fprintf(s32_log_stream(), "  main thread: %08x %s\n", w->thread[k].eip, where);
        for (unsigned n = 0; n < w->thread[k].count; ++n) {
            describe(where, sizeof(where), w->thread[k].frames[n]);
            fprintf(s32_log_stream(), "    #%-2u %08x %s\n", n, w->thread[k].frames[n], where);
        }
    }
    free(w);
}

void cpu_describe(char *out, size_t size, uint32_t address) { describe(out, size, address); }

static void report_state(const char *title, const char *what, uint32_t eip, const uint32_t regs[8],
                         uint32_t eflags, uint32_t fault_address);

void cpu_report_crash(const char *what, uint32_t eip, const uint32_t regs[8],
                      uint32_t eflags, uint32_t fault_address)
{
    static int told;
    report_state("guest crash", what, eip, regs, eflags, fault_address);
    if (__atomic_exchange_n(&told, 1, __ATOMIC_SEQ_CST)) return;
    if (loader_image_at(eip)) print_code(eip, 64, 32);
    else if (gmem_is_mapped(regs[4], 4)) print_code(gr32(regs[4]), 64, 32);
    report_threads();
    fprintf(s32_log_stream(), "  libraries:\n");
    loader_each_library(report_library);
    char damage[600];
    if (!gheap_check(damage, sizeof(damage))) fprintf(s32_log_stream(), "  %s\n", damage);
    s32_end_report(regs[4], self ? self->stack_high : 0, 1);
}

int cpu_follows_call(uint32_t address)
{
    if (address < 0x1000 || address >= STUB_BASE || !gmem_is_mapped(address - 7, 7) || gmem_page_prot(address) <= 0) return 0;
    const uint8_t *p = g2code(address);
    if (p[-5] == 0xe8) return 1;
    for (int n = 2; n <= 7; ++n) {
        unsigned mode = p[1 - n] >> 6, rm = p[1 - n] & 7u;
        if (p[-n] != 0xff || (p[1 - n] & 0x38) != 0x10) continue;
        int sib = mode != 3 && rm == 4, wide = mode == 2 || (!mode && (rm == 5 || (sib && n > 2 && (p[2 - n] & 7) == 5)));
        if (n == 2 + sib + (wide ? 4 : mode == 1)) return 1;
    }
    return 0;
}

/* A program that handles its faults says little about a jump that went wrong: a return left its address below esp, a
   call left its place on top of the stack, and code that had not run before was translated last. */
void cpu_report_lost(uint32_t eip, const uint32_t regs[8], uint32_t eflags, uint32_t fault_address)
{
    enum { BELOW = 8, WORDS = 32, CALLS = 5, NEW = 8 };
    static int told;
    if (__atomic_fetch_add(&told, 1, __ATOMIC_RELAXED) >= 3) return;
    int jump = fault_address == eip, returned = jump && gmem_is_mapped(regs[4] - 4, 4) && gr32(regs[4] - 4) == eip;
    report_state("guest fault", returned ? "a return to an address without code"
                                : jump   ? "a jump to an address without code"
                                         : "a page fault at an address without code",
                 eip, regs, eflags, fault_address);
    char where[512];
    uint32_t from = regs[4] - BELOW * 4, seen[CALLS], fresh[NEW];
    unsigned calls = 0;
    for (unsigned k = 0; k < WORDS && gmem_is_mapped(from + k * 4, 4); ++k)
        fprintf(s32_log_stream(), "%s%08x%s", k % 8 ? " " : k ? "\n    " : "  stack from 32 bytes below esp\n    ", gr32(from + k * 4), k == WORDS - 1 ? "\n" : "");
    const struct signal_return *last = s32_signal_last_return();
    if (last->count)
        fprintf(s32_log_stream(), "  the last of %u signals here went on at %08x with esp=%08x, %.3f ms ago\n", last->count, last->eip, last->esp,
                (double)(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - last->at) / 1e6);
    else
        fprintf(s32_log_stream(), "  no signal ended in this thread\n");
    if (gmem_is_mapped(regs[4], 4)) print_code(seen[calls++] = gr32(regs[4]), 96, 160);
    for (unsigned k = 0; k < WORDS && calls < CALLS && gmem_is_mapped(from + k * 4, 4); ++k) {
        uint32_t address = gr32(from + k * 4);
        int known = !cpu_follows_call(address);
        for (unsigned n = 0; n < calls; ++n) known |= seen[n] == address;
        if (known) continue;
        seen[calls++] = address;
        describe(where, sizeof(where), address);
        fprintf(s32_log_stream(), "  return address at esp%+d: %08x %s\n", ((int)k - BELOW) * 4, address, where);
        print_code(address, 96, 160);
    }
    if (gmem_is_mapped(regs[5], 8)) print_code(gr32(regs[5] + 4), 32, 32);
    unsigned count = backend && backend->new_code && self ? backend->new_code(self, fresh, NEW) : 0;
    for (unsigned k = 0; k < count; ++k) {
        describe(where, sizeof(where), fresh[k]);
        fprintf(s32_log_stream(), "  %s: %08x %s\n", k ? "translated before that" : "last code translated", fresh[k], where);
        if (!loader_image_at(fresh[k])) print_code(fresh[k], 0, 64);
    }
}

/* the program's exception port hears of a fault first; most end the program or start its crash reporter */
void cpu_report_taken(int kind, uint32_t eip, const uint32_t regs[8], uint32_t eflags, uint32_t fault_address)
{
    static int told;
    if (__atomic_fetch_add(&told, 1, __ATOMIC_RELAXED) >= 3) return;
    char what[64];
    snprintf(what, sizeof(what), "exception %d goes to a port of the program", kind);
    report_state("guest fault", what, eip, regs, eflags, fault_address);
    if (kind == EXC_BAD_INSTRUCTION) print_code(eip, 64, 64);
}

static _Thread_local uint32_t sampled_esp;

void cpu_report_sample(const char *what, uint32_t eip, const uint32_t regs[8], uint32_t eflags)
{
    sampled_esp = regs[4];
    report_state("guest sample", what, eip, regs, eflags, 0);
}

void cpu_report_end(const char *what)
{
    sampled_esp = 0;
    cpu_report_current(what);
    s32_end_report(sampled_esp, self ? self->stack_high : 0, 0);
}

static void report_state(const char *title, const char *what, uint32_t eip, const uint32_t regs[8],
                         uint32_t eflags, uint32_t fault_address)
{
    char where[512];
    describe(where, sizeof(where), eip);
    if (!strcmp(title, "guest crash")) s32_record_crash(what, where);
    if (strcmp(title, "guest sample")) fflush(stdout); /* a signal ends a program without that, and a fork's copy would come twice */
    fprintf(s32_log_stream(), "32silicon: %s: %s\n", title, what);
    fprintf(s32_log_stream(), "  eip=%08x %s\n", eip, where);
    if (fault_address) fprintf(s32_log_stream(), "  fault address=%08x\n", fault_address);
    fprintf(s32_log_stream(), "  eax=%08x ebx=%08x ecx=%08x edx=%08x eflags=%08x\n",
            regs[0], regs[3], regs[1], regs[2], eflags);
    fprintf(s32_log_stream(), "  esi=%08x edi=%08x ebp=%08x esp=%08x\n", regs[6], regs[7], regs[5], regs[4]);
    if (gmem_is_mapped(regs[4], 16)) {
        uint32_t ret = gr32(regs[4]);
        describe(where, sizeof(where), ret);
        fprintf(s32_log_stream(), "  [esp]=%08x %s\n", ret, where);
    }
    uint32_t frames[MOST_FRAMES];
    unsigned count = walk_frames(regs[5], frames);
    for (unsigned k = 0; k < count; ++k) {
        describe(where, sizeof(where), frames[k]);
        fprintf(s32_log_stream(), "  #%-2u %08x %s\n", k, frames[k], where);
    }
    if (eip < 0x1000) bridge_print_not_found(s32_log_stream());
    fprintf(s32_log_stream(), "  backend: %s\n", cpu_name());
}
