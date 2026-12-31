#include "cpu.h"

#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>

enum { BLOCK_INSNS = 64, TABLE_BITS = 16 };

__attribute__((returns_twice)) int x64_place_save(uint64_t place[21]);
__attribute__((noreturn)) void x64_place_jump(uint64_t place[21]);

/* Where the program's code is, in order and without overlaps. Lists are replaced, never changed, so that readers need
   no lock. */
struct range { uint64_t start, end; };
struct ranges { size_t count; struct range at[]; };
static struct ranges *_Atomic code;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER; /* for changes of code, table, engines and dropped */
static struct xblock *_Atomic table[1 << TABLE_BITS];
static _Atomic uint64_t generation = 1;
static struct xengine *engines;
static struct dropped { struct dropped *next; struct xblock *b; uint64_t generation; } *dropped;

static inline unsigned slot(uint64_t rip, unsigned bits)
{
    return (unsigned)((rip * 0x9e3779b97f4a7c15ull) >> (64 - bits));
}

int x64_is_code(uint64_t address)
{
    const struct ranges *r = code;
    size_t low = 0, high = r ? r->count : 0;
    while (low < high) {
        size_t k = (low + high) / 2;
        if (address < r->at[k].start) high = k;
        else if (address >= r->at[k].end) low = k + 1;
        else return 1;
    }
    return 0;
}

static void drop(uint64_t start, uint64_t end)
{
    uint64_t now = generation + 1;
    int any = 0;
    for (unsigned k = 0; k < 1u << TABLE_BITS; ++k) {
        for (struct xblock *b = table[k], *before = NULL, *next; b; b = next) {
            next = b->next;
            if (b->start >= end || b->start + b->size <= start) {
                before = b;
                continue;
            }
            if (before) __atomic_store_n(&before->next, next, __ATOMIC_RELEASE);
            else table[k] = next;
            b->dead = 1;
            struct dropped *d = malloc(sizeof(*d));
            *d = (struct dropped){dropped, b, now};
            dropped = d;
            any = 1;
        }
    }
    if (any) generation = now;
}

/* frees the dropped blocks that no thread can be in */
static void sweep(void)
{
    uint64_t oldest = generation;
    if (!dropped) return;
    for (struct xengine *e = engines; e; e = e->next_engine) {
        uint64_t seen = __atomic_load_n(&e->seen, __ATOMIC_SEQ_CST);
        if (seen < oldest) oldest = seen;
    }
    for (struct dropped **p = &dropped, *d; (d = *p);) {
        if (d->generation > oldest) {
            p = &d->next;
            continue;
        }
        *p = d->next;
        free(d->b->copy);
        free(d->b);
        free(d);
    }
}

void x64_code(uint64_t start, uint64_t size, int add)
{
    uint64_t end = start + size;
    if (!size) return;
    pthread_mutex_lock(&lock);
    const struct ranges *old = code;
    size_t count = old ? old->count : 0, n = 0;
    struct ranges *new = malloc(sizeof(*new) + (count + 2) * sizeof(struct range));
    struct range added = {start, end};
    int placed = !add;
    for (size_t k = 0; k < count; ++k) {
        struct range r = old->at[k];
        if (add && r.end >= added.start && r.start <= added.end) {
            if (r.start < added.start) added.start = r.start;
            if (r.end > added.end) added.end = r.end;
            continue;
        }
        if (!placed && r.start > added.end) {
            new->at[n++] = added;
            placed = 1;
        }
        if (add || r.end <= start || r.start >= end) {
            new->at[n++] = r;
            continue;
        }
        if (r.start < start) new->at[n++] = (struct range){r.start, start};
        if (r.end > end) {
            r.start = end;
            new->at[n++] = r;
        }
    }
    if (!placed) new->at[n++] = added;
    new->count = n;
    code = new; /* the old list stays: another thread may be reading it */
    drop(start, end);
    pthread_mutex_unlock(&lock);
}

void x64_code_changed(uint64_t start, uint64_t size)
{
    pthread_mutex_lock(&lock);
    drop(start, start + size);
    pthread_mutex_unlock(&lock);
}

static int writable(uint64_t address)
{
    mach_vm_address_t at = address;
    mach_vm_size_t size = 0;
    vm_region_basic_info_data_64_t info;
    mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t object = MACH_PORT_NULL;
    if (mach_vm_region(mach_task_self(), &at, &size, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&info, &count, &object)) return 1;
    return at > address || (info.protection & VM_PROT_WRITE);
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
    if (writable(rip) || writable(at - 1)) {
        b->copy = malloc(b->size);
        memcpy(b->copy, (const void *)rip, b->size);
    }
    return b;
}

static struct xblock *in_table(uint64_t rip)
{
    struct xblock *b = table[slot(rip, TABLE_BITS)];
    while (b && b->start != rip) b = __atomic_load_n(&b->next, __ATOMIC_ACQUIRE);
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
        }
        sweep();
        pthread_mutex_unlock(&lock);
    }
    e->near[slot(rip, NEAR_BITS)] = b;
    return b;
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
    free(e);
}

static struct xengine *engine_new(struct x64_cpu *c)
{
    struct xengine *e = calloc(1, sizeof(*e));
    x87_reset(e);
    e->seen = ~0ull;
    c->engine = e;
    c->flags |= F_FIXED;
    if (!c->mxcsr) c->mxcsr = 0x1f80;
    pthread_mutex_lock(&lock);
    e->next_engine = engines;
    engines = e;
    pthread_mutex_unlock(&lock);
    return e;
}

static pthread_key_t thread_key;

static void thread_free(void *at)
{
    struct x64_cpu *c = at;
    if (c->engine) engine_free(c->engine);
    free(c);
}

static void thread_key_make(void)
{
    pthread_key_create(&thread_key, thread_free);
}

struct x64_cpu *x64_this_thread(void)
{
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    static _Thread_local struct x64_cpu *mine;
    if (mine) return mine;
    pthread_once(&once, thread_key_make);
    struct x64_cpu *c = NULL;
    if (posix_memalign((void **)&c, 64, sizeof(*c))) abort();
    memset(c, 0, sizeof(*c));
    engine_new(c);
    pthread_setspecific(thread_key, c);
    return mine = c;
}

static const char *kind_name(int kind)
{
    static const char *const names[] = {"divide error", "single step", "breakpoint", "invalid instruction",
                                        "general protection fault", "x87 exception", "SSE exception", "system call"};
    return names[kind];
}

/* ends the instruction being carried out, which has changed nothing */
void x64_raise(struct x64_cpu *c, int kind)
{
    static const uint8_t signals[] = {SIGFPE, SIGTRAP, SIGTRAP, SIGILL, SIGSEGV, SIGFPE, SIGFPE, SIGSYS};
    struct xengine *e = E(c);
    c->rip = kind == X_EXC_BP ? e->at->next : e->at->rip;
    x64_flags(c);
    fprintf(stderr, "x64: %s at %#llx:", kind_name(kind), e->at->rip);
    for (unsigned k = 0; k < (e->at->len ? e->at->len : 8); ++k) fprintf(stderr, " %02x", ((const uint8_t *)e->at->rip)[k]);
    fprintf(stderr, "\n");
    e->at = NULL;
    signal(signals[kind], SIG_DFL);
    raise(signals[kind]);
    abort();
}

static void run(struct x64_cpu *c, struct xlevel *l)
{
    struct xengine *e = E(c);
    for (;;) {
        uint64_t rip = c->rip, now = generation;
        if (e->seen != now && !l->held) {
            __atomic_store_n(&e->seen, now, __ATOMIC_SEQ_CST);
            continue;
        }
        if (__builtin_expect(e->near_gen != now, 0)) {
            memset(e->near, 0, sizeof(e->near));
            e->near_gen = now;
        }
        if (__builtin_expect(c->wanted, 0)) {
            x64_flags(c);
            e->at = NULL;
            if (!l->held) __atomic_store_n(&e->seen, ~0ull, __ATOMIC_RELEASE);
            x64_wanted(c);
            e->level = l;
            continue;
        }
        struct xblock *b = e->near[slot(rip, NEAR_BITS)];
        if (!b || b->start != rip) {
            b = find(e, rip);
            if (!b) {
                x64_flags(c);
                e->at = NULL;
                if (!l->held) __atomic_store_n(&e->seen, ~0ull, __ATOMIC_RELEASE);
                if (rip == X64_RETURN) return;
                x64_call_host(c, rip);
                e->level = l; /* a longjmp may have left other levels behind */
                continue;
            }
        }
        if (b->copy && memcmp(b->copy, (const void *)rip, b->size)) {
            x64_code_changed(rip, b->size);
            continue;
        }
        const struct xinsn *i = b->in, *end = i + b->count;
        do {
            e->at = i;
            c->rip = i->next;
            x64_exec(c, i);
        } while (++i < end);
    }
}

void x64_run(struct x64_cpu *c)
{
    struct xengine *e = c->engine ? E(c) : engine_new(c);
    const struct xinsn *at = e->at;
    struct xlevel l = {.outer = e->level, .rsp = c->r[X_RSP], .held = at || (e->level && e->level->held)};
    e->level = &l;
    x64_place_save(l.at);
    run(c, &l);
    e->level = l.outer;
    e->at = at;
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
