#include "jit.h"
#include "call.h"

#include <arm_acle.h>
#include <mach/mach.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/ucontext.h>
#include <unistd.h>

enum { BLOCK_INSNS = 64, TABLE_BITS = 16, PAGE = 0x4000, PAGES = 1 << 14 };

__attribute__((returns_twice)) int x64_place_save(uint64_t place[21]);
__attribute__((noreturn)) void x64_place_jump(uint64_t place[21]);

/* Where the program's code is: one of X64_* for every 4 KB, in parts of 1 GB. */
enum { PART_BITS = 18, PARTS = 1 << 17 };
static uint8_t *_Atomic parts[PARTS];

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER; /* for changes of code, table, engines and dropped */
static struct xblock *_Atomic table[1 << TABLE_BITS], *near_page[1 << 12];
static _Atomic uint64_t generation = 1;
static struct xengine *engines;
static struct xblock *dropped, **dropped_end = &dropped; /* the oldest first */
static unsigned drops, drops_allowed = 4096;
int x64_jit;
static unsigned threshold = 12; /* runs of a block until it is translated */

/* Pages with translated code that the program may write to are closed: the first write opens them again, and what was
   translated is forgotten. From then on the page stays open, and what is translated from it compares the program's code
   each time it runs. */
static struct page { uint64_t at; uint32_t opened; uint32_t closed; } pages[PAGES];
static uint32_t openings = 1; /* X64_CLOSE */
enum { ALIASED = 4 }; /* in parts, next to the kind */

static inline unsigned slot(uint64_t rip, unsigned bits)
{
    return (unsigned)((rip * 0x9e3779b97f4a7c15ull) >> (64 - bits));
}

static sigset_t take(void);
static void give(sigset_t before);

static int all_of(uint64_t address)
{
    uint64_t page = address >> 12;
    const uint8_t *part = page >> PART_BITS < PARTS ? atomic_load_explicit(&parts[page >> PART_BITS], memory_order_acquire) : NULL;
    return part ? part[page & ((1 << PART_BITS) - 1)] : X64_NO_CODE;
}

static int kind_of(uint64_t address) { return all_of(address) & 3; }

int x64_is_code(uint64_t address) { return kind_of(address) != X64_NO_CODE; }

int x64_may_change(uint64_t address)
{
    int all = all_of(address);
    return all == X64_CODE_WRITABLE || all > ALIASED;
}

static struct xblock *in_table(uint64_t rip)
{
    struct xblock *b = table[slot(rip, TABLE_BITS)];
    while (b && b->start != rip) b = __atomic_load_n(&b->next, __ATOMIC_ACQUIRE);
    return b;
}

static void untranslate(struct jblock *t)
{
    struct xblock *b = in_table(t->start);
    if (!b || b->translation != t) return;
    b->translation = NULL;
    b->runs = 0;
}

/* everybody goes through the dispatcher soon */
static void call_all(void)
{
    for (struct xengine *e = engines; e; e = e->next_engine) e->cpu->wanted = 1;
}

/* This also runs in a signal handler, so nothing is allocated or freed. */
static void drop(uint64_t start, uint64_t end)
{
    uint64_t now = generation + 1;
    int any = 0;
    uint64_t first = (start - BLOCK_INSNS * 15) >> 14, pages = ((end - 1) >> 14) - first + 1;
    for (uint64_t k = 0; k < pages && k < 4096; ++k) {
        for (struct xblock **p = &near_page[(first + k) & 4095], *b; (b = *p);) {
            if (b->start >= end || b->start + b->size <= start) {
                p = &b->next_near;
                continue;
            }
            *p = b->next_near;
            struct xblock *_Atomic *top = &table[slot(b->start, TABLE_BITS)], *before = *top;
            if (before == b) {
                *top = b->next;
            } else {
                while (before->next != b) before = before->next;
                __atomic_store_n(&before->next, b->next, __ATOMIC_RELEASE);
            }
            b->dead = 1;
            b->dropped = now;
            b->next_dropped = NULL;
            *dropped_end = b;
            dropped_end = &b->next_dropped;
            ++drops;
            any = 1;
        }
    }
    if (x64_jit) x64_jit_drop(start, end, untranslate);
    if (!any) return;
    generation = now;
    if (x64_jit) call_all();
}

void x64_shared(void)
{
    if (!__atomic_load_n(&x64_solo, __ATOMIC_ACQUIRE)) return;
    sigset_t mask = take();
    if (x64_solo) {
        thread_act_t other = engines && engines->thread != pthread_mach_thread_np(pthread_self()) ? engines->thread : MACH_PORT_NULL;
        arm_thread_state64_t state;
        mach_msg_type_number_t count = ARM_THREAD_STATE64_COUNT;
        if (other && (thread_suspend(other) || thread_get_state(other, ARM_THREAD_STATE64, (thread_state_t)&state, &count))) other = MACH_PORT_NULL;
        x64_jit_share();
        if (other) thread_resume(other);
    }
    give(mask);
}

/* A thread in a function of the system that translated code has called goes back to the dispatcher when wanted is set.
   sure: such threads count as being nowhere, which takes a look at each while it stands still. */
static int in_direct_call(const struct xengine *e)
{
    if (!e->cpu->translated[JS_DIRECT] || e->thread == pthread_mach_thread_np(pthread_self()) || thread_suspend(e->thread)) return 0;
    arm_thread_state64_t state;
    mach_msg_type_number_t count = ARM_THREAD_STATE64_COUNT;
    int there = !thread_get_state(e->thread, ARM_THREAD_STATE64, (thread_state_t)&state, &count) && e->cpu->translated[JS_DIRECT];
    thread_resume(e->thread);
    return there;
}

static uint64_t oldest(int sure)
{
    uint64_t all = generation;
    if (sure) call_all();
    for (struct xengine *e = engines; e; e = e->next_engine) {
        uint64_t seen = __atomic_load_n(&e->seen, __ATOMIC_SEQ_CST);
        if (seen < all && !(sure && in_direct_call(e))) all = seen;
    }
    return all;
}

/* frees the dropped blocks that no thread can be in */
static void sweep(void)
{
    if (!dropped) return;
    int many = drops > drops_allowed;
    uint64_t in_use = oldest(many);
    for (struct xblock *b; (b = dropped) && b->dropped <= in_use;) {
        if (!(dropped = b->next_dropped)) dropped_end = &dropped;
        --drops;
        free(b->copy);
        free(b);
    }
    if (many) drops_allowed = 2 * drops + 4096;
}

/* A signal must not find the lock taken by its thread: the program's handler may run right there. */
static sigset_t take(void)
{
    sigset_t all, before;
    sigfillset(&all);
    pthread_sigmask(SIG_BLOCK, &all, &before);
    pthread_mutex_lock(&lock);
    return before;
}

static void give(sigset_t before)
{
    pthread_mutex_unlock(&lock);
    pthread_sigmask(SIG_SETMASK, &before, NULL);
}

static struct page *page_of(uint64_t address)
{
    uint64_t at = address & ~(uint64_t)(PAGE - 1);
    for (unsigned k = slot(at, 14), n = 0; n < 64; k = (k + 1) & (PAGES - 1), ++n)
        if (!pages[k].at || pages[k].at == at) return &pages[k];
    return NULL;
}

/* the next page from here on that is code; end: none */
static uint64_t next_code(uint64_t at, uint64_t end)
{
    while (at < end && !kind_of(at)) at = at >> 30 < PARTS && !parts[at >> 30] ? ((at >> 30) + 1) << 30 : at + 4096;
    return at < end ? at : end;
}

static uint8_t *part_for(uint64_t at)
{
    uint8_t *part = parts[at >> 30];
    if (!part) {
        if (!(part = calloc(1 << PART_BITS, 1))) abort();
        atomic_store_explicit(&parts[at >> 30], part, memory_order_release);
    }
    return &part[at >> 12 & ((1 << PART_BITS) - 1)];
}

void x64_aliased(uint64_t start, uint64_t size, int yes)
{
    uint64_t end = (start + size + 4095) & ~4095ull;
    if (end >> 30 >= PARTS) return;
    sigset_t mask = take();
    for (uint64_t at = start & ~4095ull; at < end; at += 4096) {
        if (yes) *part_for(at) |= ALIASED;
        else if (parts[at >> 30]) *part_for(at) &= ~ALIASED;
    }
    if (yes) drop(start & ~4095ull, end);
    give(mask);
}

void x64_code(uint64_t start, uint64_t size, int kind)
{
    uint64_t end = (start + size + 4095) & ~4095ull;
    start &= ~4095ull;
    if (!size || end >> 30 >= PARTS || (kind == X64_NO_CODE && next_code(start, end) == end)) return;
    sigset_t mask = take();
    for (uint64_t at = start; at < end; at += 4096) {
        uint8_t *place = part_for(at);
        *place = (uint8_t)(kind | (*place & ALIASED));
    }
    drop(start, end);
    for (unsigned k = 0; k < PAGES; ++k) if (pages[k].at + PAGE > start && pages[k].at < end) pages[k].closed = pages[k].opened = 0;
    if (x64_jit) x64_jit_forget_targets();
    give(mask);
}

static void untranslate_soon(struct jblock *t)
{
    struct xblock *b = in_table(t->start);
    untranslate(t);
    if (b && !b->translation) b->runs = threshold;
}

void x64_jit_other_kind(struct x64_cpu *c, uint64_t start)
{
    sigset_t mask = take();
    if (x64_jit_change_kind(c, start)) x64_jit_drop(start, start + 1, untranslate_soon);
    give(mask);
}

void x64_code_changed(uint64_t start, uint64_t size)
{
    sigset_t mask = take();
    drop(start, start + size);
    give(mask);
}

static _Atomic int any_closed;

/* 0: nothing there is to be translated */
static int close_pages(uint64_t start, uint64_t end)
{
    if (all_of(start) > ALIASED || all_of(end - 1) > ALIASED) return 0;
    for (uint64_t at = start & ~(uint64_t)(PAGE - 1); at < end; at += PAGE) {
        struct page *p = page_of(at);
        if (!p) return 0;
        if (p->at && p->closed) continue;
        if (p->opened >= openings) return 0;
        p->at = at;
        p->closed = 1;
        any_closed = 1;
        if (mprotect((void *)at, PAGE, PROT_READ)) return p->closed = 0;
    }
    return 1;
}

/* the program or the system for it writes to a closed page */
static int open_page(uint64_t address)
{
    sigset_t mask = take();
    struct page *p = page_of(address);
    int ours = p && p->at && (p->closed || p->opened); /* another thread may have been first */
    if (ours && p->closed) {
        drop(p->at, p->at + PAGE);
        mprotect((void *)p->at, PAGE, PROT_READ | PROT_WRITE);
        p->closed = 0;
        ++p->opened;
    }
    give(mask);
    return ours;
}

/* macOS itself opens nothing: a write of its kernel to a closed page is an error for the program */
void x64_kernel_writes(uint64_t start, uint64_t size)
{
    uint64_t end = start + size;
    if (!any_closed) return;
    for (uint64_t at = next_code(start, end); at < end; at = next_code((at & ~(uint64_t)(PAGE - 1)) + PAGE, end))
        if (x64_may_change(at)) open_page(at);
}

static int ends_block(const struct xinsn *i)
{
    switch (i->op) {
    case 0x70 ... 0x7f: case 0xc2: case 0xc3: case 0xcc: case 0xcd: case 0xe0 ... 0xe3: case 0xe8: case 0xe9: case 0xeb:
    case 0xf1: case 0xf4: case 0x105: case 0x10b: case 0x180 ... 0x18f:
        return 1;
    case 0xff:
        return (i->reg & 7) >= 2 && (i->reg & 7) <= 5;
    }
    return 0;
}

static struct xblock *build(uint64_t rip)
{
    struct xinsn in[BLOCK_INSNS];
    unsigned n = 0;
    uint64_t at = rip;
    while (n < BLOCK_INSNS && x64_is_code(at)) {
        if (!x64_decode(at, &in[n])) {
            if (n) break;
            in[0].op = 0x10b; /* raises #UD when it is reached */
            in[0].next = at + 1;
            ++n;
            ++at;
            break;
        }
        at = in[n].next;
        if (ends_block(&in[n++])) break;
    }
    struct xblock *b = malloc(sizeof(*b) + n * sizeof(in[0]));
    *b = (struct xblock){.start = rip, .size = (uint32_t)(at - rip), .count = (uint16_t)n};
    memcpy(b->in, in, n * sizeof(in[0]));
    if (x64_may_change(rip) || x64_may_change(at - 1)) {
        b->copy = malloc(b->size);
        memcpy(b->copy, (const void *)rip, b->size);
    }
    return b;
}

/* NULL when it is not the program's code */
static struct xblock *find(struct xengine *e, uint64_t rip)
{
    struct xblock *b = in_table(rip);
    if (!b) {
        if (!x64_is_code(rip)) return NULL;
        struct xblock *made = build(rip);
        pthread_mutex_lock(&lock);
        b = in_table(rip);
        if (b) {
            free(made->copy);
            free(made);
        } else {
            b = made;
            b->next = table[slot(rip, TABLE_BITS)];
            table[slot(rip, TABLE_BITS)] = b;
            b->next_near = near_page[rip >> 14 & 4095];
            near_page[rip >> 14 & 4095] = b;
            const struct xinsn *last = &b->in[b->count - 1];
            if (x64_jit && last->op == 0xe8 && last->imm) x64_private_entry(last->next + last->imm);
        }
        sweep();
        pthread_mutex_unlock(&lock);
    }
    e->near[slot(rip, NEAR_BITS)] = b;
    return b;
}

static void translate(struct x64_cpu *c, struct xblock *b)
{
    pthread_mutex_lock(&lock);
    if (!b->dead && !b->translation) {
        if (x64_jit_full()) {
            /* the other half is free when everybody has been in the dispatcher since it was left */
            static uint64_t left;
            if (x64_jit_other_half(oldest(1) >= left)) {
                for (unsigned k = 0; k < 1u << TABLE_BITS; ++k) {
                    for (struct xblock *other = table[k]; other; other = other->next) {
                        other->translation = NULL;
                        other->runs = 0;
                    }
                }
                left = ++generation;
                call_all();
            }
        } else {
            /* pages are closed before the code is read */
            uint64_t end = (b->start + b->size + PAGE - 1) & ~(uint64_t)(PAGE - 1);
            if (!b->copy && !x64_may_change(end)) end += PAGE;
            struct jblock *t = x64_translate(c, b->start, end, b->copy && !close_pages(b->start, end));
            __atomic_store_n(&b->translation, t, __ATOMIC_RELEASE);
        }
    }
    b->runs = 0;
    pthread_mutex_unlock(&lock);
}

const uint32_t *x64_jit_goes_to(uint64_t rip, uint32_t *data)
{
    pthread_mutex_lock(&lock);
    struct jblock *b = x64_jit_find(rip);
    if (b && data) x64_jit_link(data, b);
    pthread_mutex_unlock(&lock);
    return b ? b->entry : NULL;
}

/* From translated code to the system and back without the way through run. */
const uint32_t *x64_jit_host(struct x64_cpu *c)
{
    struct xengine *e = E(c);
    struct xlevel *l = e->level;
    uint64_t rip = c->rip;
    e->lf_op = LF_RAW;
    e->at = NULL;
    if (c->wanted || rip == X64_RETURN || x64_is_code(rip)) return NULL;
    c->translated[JS_DIRECT] = 1;
    x64_call_host(c, rip);
    e->level = l;
    uint64_t *slow = &e->slow[rip >> 2 & 63];
    if (*slow != rip) *slow = x64_jit_target_host(rip) ? 0 : rip;
    c->translated[JS_DIRECT] = 0;
    atomic_signal_fence(memory_order_seq_cst);
    if (generation != e->near_gen || c->wanted) return NULL;
    const uint32_t *to = x64_jit_returns(c);
    if (!to) {
        struct xblock *b = e->near[slot(c->rip, NEAR_BITS)];
        struct jblock *t = b && b->start == c->rip ? __atomic_load_n(&b->translation, __ATOMIC_ACQUIRE) : NULL;
        if (!t) return NULL;
        to = t->entry;
    }
    x64_jit_ready(c);
    return to;
}

void x64_jit_method(uint64_t method, uint64_t selector, uint64_t program, int how)
{
    if (!x64_jit || (!program && !how)) return;
    sigset_t mask = take();
    struct jblock *b = program ? x64_jit_find(program) : NULL;
    if (b || !program) x64_jit_set_method(method, selector, b ? b->entry : NULL, how);
    give(mask);
}

void x64_engine_fork(int when)
{
    if (when == FORK_BEFORE) {
        pthread_mutex_lock(&lock);
    } else if (when == FORK_PARENT) {
        pthread_mutex_unlock(&lock);
    } else {
        lock = (pthread_mutex_t)PTHREAD_MUTEX_INITIALIZER;
        engines = x64_this_thread()->engine; /* the other threads are not there */
        if (engines) {
            engines->next_engine = NULL;
            engines->thread = pthread_mach_thread_np(pthread_self());
        }
        if (x64_jit) x64_jit_in_child();
    }
}

static void engine_free(void *at)
{
    struct xengine *e = at;
    pthread_mutex_lock(&lock);
    for (struct xengine **p = &engines; *p; p = &(*p)->next_engine) {
        if (*p != e) continue;
        *p = e->next_engine;
        break;
    }
    pthread_mutex_unlock(&lock);
    if (e->returns) munmap(e->returns - PAGE, RETURNS + 2 * PAGE);
    free(e);
}

static void start(void)
{
    const char *runs = getenv("X64_JIT_AFTER"), *close = getenv("X64_CLOSE");
    if (close) openings = (uint32_t)atoi(close);
    if (runs && *runs) threshold = (unsigned)atoi(runs);
    x64_jit_init();
}

void x64_engine_start(void)
{
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, start);
}

static struct xengine *engine_new(struct x64_cpu *c)
{
    x64_engine_start();
    struct xengine *e = calloc(1, sizeof(*e));
    x87_reset(e);
    e->seen = ~0ull;
    e->cpu = c;
    e->thread = pthread_mach_thread_np(pthread_self());
    c->engine = e;
    c->flags |= F_FIXED;
    if (!c->mxcsr) c->mxcsr = 0x1f80;
    if (x64_jit) {
        uint8_t *returns = mmap(NULL, RETURNS + 2 * PAGE, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (returns == MAP_FAILED || mprotect(returns + PAGE, RETURNS, PROT_READ | PROT_WRITE)) abort();
        e->returns = returns + PAGE;
        c->translated[JS_SHADOW] = 0;
    }
    pthread_mutex_lock(&lock);
    e->next_engine = engines;
    engines = e;
    pthread_mutex_unlock(&lock);
    return e;
}

void x64_engine_end(struct x64_cpu *c)
{
    if (c->engine) engine_free(c->engine);
    c->engine = NULL;
}

/* A fault that is not the program's: a write to a closed page, an access across 16 bytes, the end of the stack of
   return addresses. 1: go back and try again */
int x64_engine_fault(struct x64_cpu *c, void *context)
{
    ucontext_t *u = context;
    uint64_t pc = u->uc_mcontext->__ss.__pc, address = u->uc_mcontext->__es.__far;
    uint32_t esr = u->uc_mcontext->__es.__esr;
    struct xengine *e = c->engine ? E(c) : NULL;
    if (!x64_jit || !e || (esr >> 26 != 0x24 && esr >> 26 != 0x25)) return 0;
    int translated = x64_jit_has(pc);
    if ((esr & 0x3f) == 0x21) {
        if (!translated) return 0;
        sigset_t mask = take();
        int done = x64_jit_split(pc);
        give(mask);
        if (done) return 1;
    } else if ((translated || x64_jit_is_stub(pc)) && address >= (uint64_t)e->returns - PAGE && address < (uint64_t)e->returns) {
        uint64_t *top = (uint64_t *)(e->returns + RETURNS);
        x64_jit_forget_returns((uint64_t *)e->returns, top);
        u->uc_mcontext->__ss.__x[R_SHADOW] = (uint64_t)(top - 64);
        return 1;
    } else {
        if (!(esr >> 6 & 1) || !open_page(address)) return 0;
        if (!translated) {
            e->changed = 1;
            return 1;
        }
    }
    if (!x64_jit_state(c, context)) return 0;
    e->alone = 1;
    pthread_sigmask(SIG_SETMASK, &u->uc_sigmask, NULL);
    x64_resume(c);
}

int x64_at_fault(struct x64_cpu *c, void *context)
{
    struct xengine *e = c->engine ? E(c) : NULL;
    if (!e) return 0;
    if (!x64_jit || !x64_jit_state(c, context)) {
        if (!e->at) return 0;
        c->rip = e->at->rip;
    }
    x64_flags(c);
    return 1;
}

int x64_read_class(struct x64_cpu *c)
{
    struct xinsn *i = &E(c)->one;
    if (!x64_decode(c->rip, i) || !i->has_modrm || i->mod == 3 || i->base == 0xff || i->index != 0xff || i->disp || i->seg || i->osz != 8) return 0;
    if (i->op != 0x8b && i->op != 0x23 && i->op != 0x3b && i->op != 0x39 && i->op != 0x85) return 0;
    uint64_t object = c->r[i->base], class = x64_tagged_class(object);
    if (!class) return 0;
    c->r[i->base] = (uint64_t)&class;
    c->rip = i->next;
    x64_exec(c, i);
    x64_flags(c);
    if (c->r[i->base] == (uint64_t)&class) c->r[i->base] = object;
    return 1;
}

int x64_inside(struct x64_cpu *c) { return c->engine && E(c)->level; }

uint64_t x64_level(struct x64_cpu *c, uint64_t *serial)
{
    *serial = E(c)->level->serial;
    return (uint64_t)E(c)->level;
}

void x64_resume_at(struct x64_cpu *c, uint64_t level, uint64_t serial)
{
    struct xlevel *l = E(c)->level;
    while (l && ((uint64_t)l != level || l->serial != serial)) l = l->outer;
    if (!l || l == E(c)->level) return;
    E(c)->level = l;
    X64_THREAD(c)->in_system = 0;
    x64_resume(c);
}

void x64_resume(struct x64_cpu *c)
{
    struct xlevel *l = E(c)->level;
    E(c)->at = NULL;
    if (l->at) x64_place_jump(l->at);
    x64_jit_resume(c, l);
}

/* ends the instruction being carried out, which has changed nothing */
void x64_raise(struct x64_cpu *c, int kind)
{
    static const struct {
        uint8_t number, code;
    } signals[] = {{SIGFPE, FPE_INTDIV}, {SIGTRAP, TRAP_TRACE}, {SIGTRAP, TRAP_BRKPT}, {SIGILL, ILL_ILLOPC}, {SIGSEGV, SEGV_MAPERR},
                   {SIGFPE, FPE_FLTINV}, {SIGFPE, FPE_FLTINV}};
    struct xengine *e = E(c);
    uint64_t rip = e->at->rip;
    c->rip = kind == X_EXC_BP ? e->at->next : rip;
    x64_flags(c);
    x64_signal(c, signals[kind].number, signals[kind].code, kind == X_EXC_GP ? 0 : rip);
    x64_resume(c);
}

/* translations that return addresses belong to may be gone */
static void forget_returns(struct x64_cpu *c, const struct xlevel *l)
{
    uint64_t lowest = c->translated[JS_SHADOW];
    for (; l; l = l->outer) if (l->returns && l->returns < lowest) lowest = l->returns;
    if (lowest) x64_jit_forget_returns((uint64_t *)lowest, (uint64_t *)(E(c)->returns + RETURNS));
}

static __attribute__((noinline)) void run(struct x64_cpu *c, struct xlevel *l)
{
    c->translated[JS_DIRECT] = 0;
    atomic_signal_fence(memory_order_seq_cst);
    struct xengine *e = E(c);
    int returned = 0;
    for (;;) {
        uint64_t rip = c->rip, now = generation;
        if (e->seen != now && !l->held) {
            __atomic_store_n(&e->seen, now, __ATOMIC_SEQ_CST);
            continue;
        }
        if (__builtin_expect(e->near_gen != now, 0)) {
            memset(e->near, 0, sizeof(e->near));
            e->near_gen = now;
            if (x64_jit) forget_returns(c, l);
        }
        if (__builtin_expect(c->wanted, 0)) {
            x64_flags(c);
            e->at = NULL;
            if (!l->held) __atomic_store_n(&e->seen, ~0ull, __ATOMIC_RELEASE);
            x64_wanted(c);
            e->level = l;
            continue;
        }
        if (returned) {
            returned = 0;
            const uint32_t *to = x64_jit_returns(c);
            if (to) {
                x64_jit_run(c, to);
                continue;
            }
        }
        struct xblock *b = e->near[slot(rip, NEAR_BITS)];
        if (!b || b->start != rip) {
            b = find(e, rip);
            if (!b) {
                if (rip == X64_RETURN) return;
                if (e->lf_op != LF_RAW) x64_flags(c);
                e->at = NULL;
                if (x64_jit) {
                    x64_jit_ready(c);
                    c->translated[JS_DIRECT] = 1;
                } else if (!l->held) {
                    __atomic_store_n(&e->seen, ~0ull, __ATOMIC_RELEASE);
                }
                x64_call_host(c, rip);
                e->level = l;
                c->translated[JS_DIRECT] = 0;
                atomic_signal_fence(memory_order_seq_cst);
                returned = x64_jit;
                continue;
            }
        }
        struct jblock *t = __atomic_load_n(&b->translation, __ATOMIC_ACQUIRE);
        if (t && !e->alone) {
            x64_jit_run(c, t->entry);
            continue;
        }
        if (b->copy && memcmp(b->copy, (const void *)rip, b->size)) {
            x64_code_changed(rip, b->size);
            continue;
        }
        if (x64_jit && !t && ++b->runs >= threshold) {
            translate(c, b);
            if (b->translation) continue;
        }
        const struct xinsn *i = b->in, *end = i + (e->alone ? 1 : b->count);
        e->alone = 0;
        do {
            /* one of the instructions before may have written here */
            if (b->copy && i > b->in && memcmp(b->copy + (i->rip - rip), (const void *)i->rip, i->next - i->rip)) break;
            e->at = i;
            c->rip = i->next;
            x64_exec(c, i);
        } while (++i < end);
    }
}

/* callbacks, most of the time */
static int quick_run(struct x64_cpu *c, const struct xlevel *l)
{
    struct xengine *e = E(c);
    c->translated[JS_DIRECT] = 0;
    atomic_signal_fence(memory_order_seq_cst);
    if (!l->direct || e->alone || c->wanted || e->near_gen != generation || e->seen != e->near_gen) return 0;
    struct xblock *b = e->near[slot(c->rip, NEAR_BITS)];
    struct jblock *t = b && b->start == c->rip ? __atomic_load_n(&b->translation, __ATOMIC_ACQUIRE) : NULL;
    if (!t) return 0;
    x64_jit_run(c, t->entry);
    return c->rip == X64_RETURN && !c->wanted;
}

static void begin(struct x64_cpu *c, struct xlevel *l)
{
    struct xengine *e = c->engine ? E(c) : engine_new(c);
    const struct xinsn *at = e->at;
    uint64_t place[21];
    l->outer = e->level;
    l->rsp = c->r[X_RSP];
    l->held = at || (l->outer && l->outer->held);
    l->returns = c->translated[JS_SHADOW];
    l->direct = c->translated[JS_DIRECT] != 0;
    l->seen = e->seen;
    l->serial = ++e->serial;
    l->at = place;
    l->kind = 0;
    e->level = l;
    if (x64_jit) x64_jit_enter_level(c);
    if (x64_place_save(place) || !quick_run(c, l)) run(c, l);
    e->at = at;
}

static void end(struct x64_cpu *c, struct xlevel *l)
{
    struct xengine *e = E(c);
    c->translated[JS_SHADOW] = l->returns;
    if (l->direct) {
        e->lf_op = LF_RAW; /* as the translated code leaves them that goes on now */
        if (e->seen != l->seen) c->wanted = 1; /* the caller's code may be gone */
        c->translated[JS_DIRECT] = 1;
    } else if (!l->held) {
        __atomic_store_n(&e->seen, ~0ull, __ATOMIC_RELEASE);
    }
    e->level = l->outer;
}

static void back_to_system(struct x64_cpu *c, struct xlevel *l)
{
    end(c, l);
    c->r[X_RSP] = l->caller_rsp;
    c->rip = l->caller_rip;
    X64_THREAD(c)->in_system = l->in_system;
    if (l->in_system && X64_THREAD(c)->signals) x64_signals_in_system(c);
}

void x64_run(struct x64_cpu *c)
{
    struct xlevel l;
    begin(c, &l);
    end(c, &l);
}

void x64_enter(struct x64_cpu *c, uint64_t function, uint64_t rsp)
{
    struct xlevel l = {.caller_rsp = c->r[X_RSP], .caller_rip = c->rip, .in_system = X64_THREAD(c)->in_system};
    uint64_t rounding = __arm_rsr64("fpcr");
    rsp -= 8;
    *(uint64_t *)rsp = X64_RETURN;
    c->r[X_RSP] = rsp;
    c->rip = function;
    c->flags &= ~(uint64_t)0x400;
    X64_THREAD(c)->in_system = 0;
    begin(c, &l);
    back_to_system(c, &l);
    if (__arm_rsr64("fpcr") != rounding) __arm_wsr64("fpcr", rounding);
}

void x64_leave_level(struct x64_cpu *c) { back_to_system(c, E(c)->level); }

/* For a level in a frame of the translator, when its code does not go on: the rest of it. */
void x64_jit_level(struct x64_cpu *c, struct xlevel *l)
{
    run(c, l);
    E(c)->at = NULL;
    back_to_system(c, l);
    c->r[X_RAX] = x64_narrow(l->kind - 1, c->r[X_RAX]);
}

long double x64_st0(struct x64_cpu *c)
{
    if (!c->engine) engine_new(c);
    return f80_to_double(x87_pop(E(c)));
}

void x64_push_st0(struct x64_cpu *c, double value)
{
    if (!c->engine) engine_new(c);
    x87_push(E(c), f80_from_double(value));
}
