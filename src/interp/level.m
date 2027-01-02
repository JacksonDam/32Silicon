/* Objective-C only for its exceptions: a level also ends when a host exception unwinds through it. */
#include "interp.h"
#include "../cpu/backend.h"
#include "../log.h"

#if defined(__aarch64__)
__attribute__((naked, noinline, returns_twice)) int place_save(place p)
{
    __asm__("stp x19, x20, [x0]\n stp x21, x22, [x0, #16]\n stp x23, x24, [x0, #32]\n stp x25, x26, [x0, #48]\n"
            "stp x27, x28, [x0, #64]\n stp x29, x30, [x0, #80]\n stp d8, d9, [x0, #96]\n stp d10, d11, [x0, #112]\n"
            "stp d12, d13, [x0, #128]\n stp d14, d15, [x0, #144]\n mov x9, sp\n str x9, [x0, #160]\n mov w0, #0\n ret");
}

__attribute__((naked, noinline, noreturn)) static void place_go(place p, int again)
{
    __asm__("ldp x19, x20, [x0]\n ldp x21, x22, [x0, #16]\n ldp x23, x24, [x0, #32]\n ldp x25, x26, [x0, #48]\n"
            "ldp x27, x28, [x0, #64]\n ldp x29, x30, [x0, #80]\n ldp d8, d9, [x0, #96]\n ldp d10, d11, [x0, #112]\n"
            "ldp d12, d13, [x0, #128]\n ldp d14, d15, [x0, #144]\n ldr x9, [x0, #160]\n mov sp, x9\n mov w0, w1\n ret");
}
#else
#define place_go(p, again) siglongjmp(p, again)
#endif

enum { FRAME_GAP = 128, LEFT_LEVELS = 16 };

/* The same pairs of registers both ways, as one callback's restore is soon read by the next one's save. */
static inline void copy_cpu(uint32_t *to, const uint32_t *from)
{
#if defined(__aarch64__)
    _Static_assert(CPU_WORDS == 17, "copied below");
    __asm__ volatile("ldp q0, q1, [%1]\n ldp q2, q3, [%1, #32]\n stp q0, q1, [%0]\n stp q2, q3, [%0, #32]"
                     : : "r"(to), "r"(from) : "v0", "v1", "v2", "v3", "memory");
    to[16] = from[16];
#else
    memcpy(to, from, CPU_WORDS * 4);
#endif
}

static inline void level_begin(struct level *l, struct icore *t)
{
    l->thread = t;
    l->outer = t->cpu.level;
    copy_cpu(l->saved.cpu, t->cpu.r);
    l->saved.insn_eip = t->cpu.insn_eip;
    l->saved.ras_top = t->ras_top;
    l->saved.sp = t->owner->sp;
    l->saved.depth = t->owner->depth;
    l->saved.held = t->owner->sig_held;
    t->owner->sig_held = 0;
    l->saved.cur = t->cur;
    l->saved.jit_frame = t->jit_frame;
    l->saved.gen = t->gen;
    l->placed = 0;
}

static inline void level_end(struct level *l)
{
    struct icore *t = l->thread;
    copy_cpu(t->cpu.r, l->saved.cpu);
    t->cpu.insn_eip = l->saved.insn_eip;
    t->ras_top = l->saved.ras_top;
    t->owner->sp = l->saved.sp;
    t->owner->depth = l->saved.depth;
    t->owner->sig_held = l->saved.held;
    t->cur = t->gen == l->saved.gen ? l->saved.cur : NULL;
    t->jit_frame = l->saved.jit_frame;
    t->cpu.level = l->outer;
}

static int returned_to(const struct icpu *c, uint32_t slot) { return c->r[R_ESP] - slot - 4 < FRAME_GAP - 4; }

/* Goes on in the run loop of l, wherever the host is now, with the guest state in c. */
__attribute__((noreturn)) static void level_go(struct icpu *c, struct level *l, int why)
{
    struct icore *t = (struct icore *)c;
    void *frame = t->jit_frame;
    for (const struct level *k = c->level; k != l; k = k->outer) frame = k->saved.jit_frame;
    c->level = l;
    t->jit_frame = NULL;
    t->owner->sp = l->saved.sp;
    t->owner->depth = l->saved.depth + 1;
    t->owner->sig_held = 0;
    interp_arrive(c, why);
    if (frame) interp_leave_frame(c, frame);
    if (!l->placed) s32_fatal("no run loop to go back to");
    place_go(l->at, 1);
}

static void returned_elsewhere(struct icpu *c)
{
    for (struct level *l = c->level->outer; l; l = l->outer)
        if (returned_to(c, l->slot)) level_go(c, l, LEVEL_RETURN);
}

uint64_t interp_call(struct gthread *g, uint32_t function, const uint32_t *args, unsigned count, double *fp)
{
    struct icore *t = g->backend;
    struct icpu *c = &t->cpu;
    int first = !c->level;
    if (__builtin_expect(first, 0)) interp_first_run(t);
    __attribute__((cleanup(level_end))) struct level level;
    level_begin(&level, t);
    /* a leaf doesn't say where the stack is: the system called back from it */
    if (!first && !g->sig_sp && !t->cur && c->insn_eip >= STUB_BASE && c->insn_eip < STUB_END) g->sp = c->r[R_ESP];
    g->sig_sp = 0;
    uint32_t sp = level.slot = cpu_frame_top(g, count + 1);
    mw32(sp, EXIT_STUB);
    for (unsigned k = 0; k < count; ++k) mw32(sp + 4 + 4 * k, args[k]);
    c->r[R_ESP] = sp;
    c->eip = function;
    ++g->depth;
    t->jit_frame = NULL;
    c->level = &level;
    if (__builtin_expect(first, 0) && g->begun) interp_run_begin(c);
    interp_run(c);
    if (__builtin_expect(!returned_to(c, sp), 0)) returned_elsewhere(c);
    if (fp) *fp = x87_pop(c);
    return ((uint64_t)c->r[R_EDX] << 32) | c->r[R_EAX];
}

__attribute__((noreturn)) void interp_start(struct gthread *g, uint32_t eip, uint32_t esp)
{
    struct icore *t = g->backend;
    struct icpu *c = &t->cpu;
    interp_first_run(t);
    __attribute__((cleanup(level_end))) struct level level;
    level_begin(&level, t);
    level.slot = 0;
    c->r[R_ESP] = esp;
    c->eip = eip;
    ++g->depth;
    c->level = &level;
    interp_run(c);
    s32_fatal("guest entry point returned");
}

/* Whether the guest has popped its stack past the call that led to l. Stacks of its own making are not judged. */
static int left(const struct icpu *c, const struct level *l, uint32_t now)
{
    const struct gthread *g = c->thread;
    uint32_t call = l->saved.cpu[R_ESP];
    return l->saved.depth && call >= g->stack_low && call <= now && now <= g->stack_high;
}

/* A guest longjmp out of a callback leaves the callback's level, and the host functions below it, on the host stack.
   This is the level that runs the code at esp, once many have been left; otherwise the innermost. */
static struct level *level_running(struct icpu *c, uint32_t esp)
{
    struct level *l = c->level;
    unsigned n = 0;
    while (l->outer && left(c, l, esp)) {
        l = l->outer;
        ++n;
    }
    return n < LEFT_LEVELS ? c->level : l;
}

int interp_many_left(struct icpu *c, uint32_t esp) { return c->level && level_running(c, esp) != c->level; }

__attribute__((noreturn)) void interp_jump(struct icpu *c, int why)
{
    if (c->fault_jump) siglongjmp(*c->fault_jump, why);
    level_go(c, level_running(c, c->r[R_ESP]), why);
}
