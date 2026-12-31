#include "call.h"
#include "load.h"
#include "../log.h"

#include <CoreFoundation/CoreFoundation.h>
#include <arm_acle.h>
#include <dlfcn.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <unistd.h>
#include <wchar.h>

_Static_assert(offsetof(struct x64_cpu, x) == 144, "entry.S knows this place");
_Static_assert(offsetof(struct x64_host, q) == 80 && sizeof(struct x64_host) == 208, "entry.S knows this place");

enum { PAGE = 0x4000, RED_ZONE = 128, ENTRIES = PAGE / 16, SLACK = 4096 };

static const uint8_t order[] = {X_RDI, X_RSI, X_RDX, X_RCX, X_R8, X_R9};

/* Threads */

static pthread_key_t thread_key;
static struct x64_thread *threads;
static pthread_mutex_t threads_lock = PTHREAD_MUTEX_INITIALIZER;

static void thread_ends(void *value)
{
    struct x64_thread *t = value;
    if (++t->ending < PTHREAD_DESTRUCTOR_ITERATIONS) { /* the program's own destructors may still have to run */
        pthread_setspecific(thread_key, t);
        return;
    }
    pthread_mutex_lock(&threads_lock);
    for (struct x64_thread **p = &threads; *p; p = &(*p)->next) {
        if (*p != t) continue;
        *p = t->next;
        break;
    }
    pthread_mutex_unlock(&threads_lock);
    x64_engine_end(&t->cpu);
    free(t->dl_error);
    free(t->dl_error_given);
    munmap(t->stack - PAGE, t->stack_size + PAGE);
    free(t);
}

static struct x64_thread *new_thread(void)
{
    struct x64_thread *t = aligned_alloc(16, (sizeof(*t) + 15) & ~(size_t)15);
    memset(t, 0, sizeof(*t));
    size_t size = (pthread_get_stacksize_np(pthread_self()) + PAGE - 1) & ~(size_t)(PAGE - 1);
    uint8_t *memory = mmap(NULL, size + PAGE, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE | MAP_NORESERVE, VM_MAKE_TAG(VM_MEMORY_STACK), 0);
    if (memory == MAP_FAILED) s32_fatal("no memory for the stack of a thread");
    mprotect(memory, PAGE, PROT_NONE);
    t->stack = memory + PAGE;
    t->stack_size = size;
    t->cpu.r[X_RSP] = (uint64_t)t->stack + size - SLACK;
    t->cpu.flags = 0x202;
    t->cpu.mxcsr = 0x1f80;
    uint64_t base;
    __asm__("mrs %0, tpidrro_el0" : "=r"(base));
    t->cpu.gs = base & ~(uint64_t)7; /* the thread's variables lie in the same order on both */
    t->other_stack.ss_flags = SS_DISABLE;
    pthread_setspecific(thread_key, t);
    t->thread = pthread_self();
    pthread_mutex_lock(&threads_lock);
    t->next = threads;
    threads = t;
    pthread_mutex_unlock(&threads_lock);
    if (t->next) x64_shared();
    return t;
}

struct x64_thread *x64_thread_of(mach_port_t port)
{
    pthread_mutex_lock(&threads_lock);
    struct x64_thread *t = threads;
    while (t && pthread_mach_thread_np(t->thread) != port) t = t->next;
    pthread_mutex_unlock(&threads_lock);
    return t;
}

int x64_stack_of(pthread_t thread, uint64_t *start, uint64_t *size)
{
    pthread_mutex_lock(&threads_lock);
    struct x64_thread *t = threads;
    while (t && !pthread_equal(t->thread, thread)) t = t->next;
    if (t) {
        *start = (uint64_t)t->stack;
        *size = t->stack_size;
    }
    pthread_mutex_unlock(&threads_lock);
    return t != NULL;
}

struct x64_cpu *x64_this_thread(void)
{
    struct x64_thread *t = pthread_getspecific(thread_key);
    return &(t ? t : new_thread())->cpu;
}

/* What is known about an address that the program calls */

enum kind { K_PLAIN, K_DESCRIBED, K_REPLACED, K_ENTRY, K_ALIAS, K_MISSING };

struct callee {
    uint64_t address;
    enum kind kind;
    union {
        const struct x64_signature *how;
        int (*run)(struct x64_cpu *c);
        const char *name;
    };
    uint64_t target;
    int kernel; /* a system call that writes where the program says */
};

struct table {
    size_t size, count;
    _Atomic(struct callee *) at[];
};

static _Atomic(struct table *) callees;
static pthread_mutex_t lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;

static size_t place(uint64_t address) { return (size_t)((address >> 2) * 0x9e3779b97f4a7c15 >> 20); }

static struct callee *find(uint64_t address)
{
    struct table *t = atomic_load_explicit(&callees, memory_order_acquire);
    if (!t) return NULL;
    for (size_t k = place(address);; ++k) {
        struct callee *c = atomic_load_explicit(&t->at[k & (t->size - 1)], memory_order_acquire);
        if (!c || c->address == address) return c;
    }
}

static void put(struct table *t, struct callee *c)
{
    size_t k = place(c->address);
    while (atomic_load_explicit(&t->at[k & (t->size - 1)], memory_order_relaxed)) ++k;
    atomic_store_explicit(&t->at[k & (t->size - 1)], c, memory_order_release);
    ++t->count;
}

static struct callee *remember(struct callee new)
{
    pthread_mutex_lock(&lock);
    struct callee *c = find(new.address);
    if (!c) {
        struct table *t = atomic_load(&callees);
        if (!t || t->count * 2 >= t->size) {
            size_t size = t ? 2 * t->size : 4096;
            struct table *larger = calloc(1, sizeof(*larger) + size * sizeof(larger->at[0]));
            larger->size = size;
            for (size_t k = 0; t && k < t->size; ++k)
                if (t->at[k]) put(larger, t->at[k]);
            atomic_store_explicit(&callees, larger, memory_order_release); /* readers may still be in the old one */
            t = larger;
        }
        c = malloc(sizeof(*c));
        *c = new;
        put(t, c);
    }
    pthread_mutex_unlock(&lock);
    return c;
}

/* Replaced and missing functions */

struct replaced {
    const char *name;
    uint64_t address;
    struct replaced *next;
};
static struct replaced *replaced[1024];

static unsigned name_place(const char *name)
{
    unsigned h = 5381;
    while (*name) h = h * 33 + (uint8_t)*name++;
    return h % (sizeof(replaced) / sizeof(replaced[0]));
}

void x64_replace(const struct x64_replacement *list)
{
    for (; list->name; ++list) {
        struct replaced *r = malloc(sizeof(*r));
        unsigned at = name_place(list->name);
        *r = (struct replaced){list->name, (uint64_t)list->run, replaced[at]};
        replaced[at] = r;
        remember((struct callee){.address = r->address, .kind = K_REPLACED, .run = list->run});
    }
}

uint64_t x64_replaced(const char *name)
{
    for (struct replaced *r = replaced[name_place(name)]; r; r = r->next)
        if (!strcmp(r->name, name)) return r->address;
    return 0;
}

/* An address that nothing else has. */
static uint64_t free_address(void)
{
    enum { ROOM = 0x100000 };
    static uint8_t *area;
    static size_t used;
    if (!area || used == ROOM) {
        area = mmap(NULL, ROOM, PROT_NONE, MAP_ANON | MAP_PRIVATE, -1, 0);
        used = 0;
    }
    used += 16;
    return (uint64_t)area + used - 16;
}

uint64_t x64_missing(const char *name)
{
    pthread_mutex_lock(&lock);
    uint64_t address = free_address();
    remember((struct callee){.address = address, .kind = K_MISSING, .name = strdup(name)});
    pthread_mutex_unlock(&lock);
    return address;
}

uint64_t x64_alias(uint64_t function, const struct x64_signature *how)
{
    static struct alias {
        struct callee *callee;
        struct alias *next;
    } *aliases;
    pthread_mutex_lock(&lock);
    struct alias *a = aliases;
    while (a && (a->callee->target != function || a->callee->how != how)) a = a->next;
    if (!a) {
        a = malloc(sizeof(*a));
        *a = (struct alias){remember((struct callee){.address = free_address(), .kind = K_ALIAS, .how = how, .target = function}), aliases};
        aliases = a;
    }
    pthread_mutex_unlock(&lock);
    return a->callee->address;
}

/* Entries: addresses in executable memory that stand for functions of the program */

struct entry {
    uint64_t function;
    const struct x64_signature *how;
    uint64_t address;
    struct entry *next;
};

struct slot {
    const void *common;
    struct entry *entry;
};

static struct entry *entries[4096];
static struct slot *slots;
static unsigned slots_used = ENTRIES;

static struct slot *more_slots(void)
{
    mach_vm_address_t base = 0;
    if (mach_vm_allocate(mach_task_self(), &base, 2 * PAGE, VM_FLAGS_ANYWHERE) != KERN_SUCCESS) s32_fatal("no memory for entries");
    mach_vm_address_t code = base + PAGE;
    vm_prot_t now, most;
    kern_return_t failed = mach_vm_remap(mach_task_self(), &code, PAGE, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, mach_task_self(),
                                         (mach_vm_address_t)x64_entry_page, FALSE, &now, &most, VM_INHERIT_SHARE);
    if (failed) s32_fatal("could not map the entries: %s", mach_error_string(failed));
    return (struct slot *)base;
}

void *x64_entry(uint64_t function, const struct x64_signature *how)
{
    if (!function) return NULL;
    if (!x64_is_code(function)) {
        struct callee *c = find(function);
        if (!c || c->kind < K_REPLACED || c->kind == K_ENTRY) return (void *)function;
    }
    struct entry **list = &entries[(place(function) ^ (uintptr_t)how >> 4) % (sizeof(entries) / sizeof(entries[0]))];
    pthread_mutex_lock(&lock);
    struct entry *e = *list;
    while (e && (e->function != function || e->how != how)) e = e->next;
    if (!e) {
        if (slots_used == ENTRIES) {
            slots = more_slots();
            slots_used = 0;
        }
        struct slot *s = &slots[slots_used++];
        e = malloc(sizeof(*e));
        *e = (struct entry){function, how, (uint64_t)s + PAGE, *list};
        s->entry = e;
        s->common = x64_entry_common;
        remember((struct callee){.address = e->address, .kind = K_ENTRY, .target = function});
        atomic_thread_fence(memory_order_release);
        *list = e;
    }
    pthread_mutex_unlock(&lock);
    return (void *)e->address;
}

uint64_t x64_entry_target(const void *entry)
{
    struct callee *c = entry ? find((uint64_t)entry) : NULL;
    return c && c->kind == K_ENTRY ? c->target : 0;
}

/* The Intel long double */

double x64_from_long_double(const void *bytes)
{
    uint64_t m;
    uint16_t se;
    memcpy(&m, bytes, 8);
    memcpy(&se, (const char *)bytes + 8, 2);
    uint64_t sign = (uint64_t)(se >> 15) << 63, bits;
    int e = se & 0x7fff;
    if (e == 0x7fff) {
        bits = 0x7ff0000000000000 | (m << 1 ? (m << 1 >> 12) | 0x8000000000000 : 0);
    } else if (!m) {
        bits = 0;
    } else {
        int shift = __builtin_clzll(m);
        m <<= shift;
        e -= shift + 16383;
        if (!(se & 0x7fff)) ++e;
        if (e > 1023) {
            bits = 0x7ff0000000000000;
        } else {
            int drop = 11;
            if (e < -1022) drop += -1022 - e;
            if (drop > 64) return sign ? -0.0 : 0.0;
            uint64_t kept = drop < 64 ? m >> drop : 0, rest = drop < 64 ? m << (64 - drop) : m;
            if (rest > (uint64_t)1 << 63 || (rest == (uint64_t)1 << 63 && kept & 1)) ++kept;
            bits = e < -1022 ? kept : kept + ((uint64_t)(e + 1022) << 52);
        }
    }
    bits |= sign;
    double value;
    memcpy(&value, &bits, 8);
    return value;
}

void x64_to_long_double(double value, void *bytes)
{
    uint64_t bits, m;
    memcpy(&bits, &value, 8);
    uint16_t se = (uint16_t)(bits >> 63 << 15);
    int e = (int)(bits >> 52 & 0x7ff);
    m = bits << 12 >> 1;
    if (e == 0x7ff) {
        se |= 0x7fff;
        m |= (uint64_t)1 << 63;
    } else if (e) {
        se |= (uint16_t)(e - 1023 + 16383);
        m |= (uint64_t)1 << 63;
    } else if (m) {
        int shift = __builtin_clzll(m);
        m <<= shift;
        se |= (uint16_t)(1 - 1023 + 16383 - shift);
    }
    memcpy(bytes, &m, 8);
    memcpy((char *)bytes + 8, &se, 2);
}

/* Variable arguments */

struct intel_list { /* a va_list */
    uint32_t integers, vectors; /* offsets of the next ones in saved */
    uint8_t *stack, *saved;
};

struct words {
    uint64_t *at;
    unsigned count, room;
    uint64_t few[48];
};

static void word(struct words *w, uint64_t value)
{
    if (w->count == w->room) {
        uint64_t *more = malloc(16 * w->room);
        memcpy(more, w->at, 8 * w->count);
        if (w->at != w->few) free(w->at);
        w->at = more;
        w->room *= 2;
    }
    w->at[w->count++] = value;
}

static uint64_t next_integer(struct intel_list *l)
{
    uint64_t value;
    if (l->integers < 48) {
        memcpy(&value, l->saved + l->integers, 8);
        l->integers += 8;
    } else {
        memcpy(&value, l->stack, 8);
        l->stack += 8;
    }
    return value;
}

static uint64_t next_double(struct intel_list *l)
{
    uint64_t value;
    if (l->vectors < 176) {
        memcpy(&value, l->saved + l->vectors, 8);
        l->vectors += 16;
    } else {
        memcpy(&value, l->stack, 8);
        l->stack += 8;
    }
    return value;
}

static uint64_t next_long_double(struct intel_list *l)
{
    l->stack = (uint8_t *)(((uintptr_t)l->stack + 15) & ~(uintptr_t)15);
    double value = x64_from_long_double(l->stack);
    uint64_t bits;
    memcpy(&bits, &value, 8);
    l->stack += 16;
    return bits;
}

/* The format as bytes, whatever kind of string it is. */
static char *format_text(uint64_t format, int kind, int *allocated)
{
    *allocated = 0;
    if (!format) return "";
    if (!kind) return (char *)format;
    *allocated = 1;
    if (kind == 2) {
        size_t length = wcslen((const wchar_t *)format);
        char *text = malloc(length + 1);
        for (size_t k = 0; k <= length; ++k) text[k] = ((const wchar_t *)format)[k] < 128 ? (char)((const wchar_t *)format)[k] : '?';
        return text;
    }
    CFIndex length = CFStringGetLength((CFStringRef)format), used = 0;
    char *text = malloc((size_t)length + 1);
    CFStringGetBytes((CFStringRef)format, CFRangeMake(0, length), kCFStringEncodingASCII, '?', false, (UInt8 *)text, length, &used);
    text[used] = '\0';
    return text;
}

enum { WANTS = 256 };

/* What each variable argument is: i, d, D, or L for a pointer to a long double. */
static unsigned wanted_arguments(const char *p, int scan, char want[WANTS])
{
    unsigned next = 0, count = 0;
#define WANT(position, kind) \
    do { \
        unsigned at_ = (position); \
        if (at_ < WANTS) { \
            while (count <= at_) want[count++] = 'i'; \
            want[at_] = (kind); \
        } \
    } while (0)
    while ((p = strchr(p, '%'))) {
        ++p;
        if (*p == '%') {
            ++p;
            continue;
        }
        unsigned number = 0, position = 0;
        int wide = 0, ignored = 0;
        for (;; ++p) {
            if (*p >= '0' && *p <= '9') {
                number = number * 10 + (unsigned)(*p - '0');
            } else if (*p == '$') {
                position = number;
                number = 0;
            } else if (*p == '*') {
                if (scan) {
                    ignored = 1;
                    continue;
                }
                unsigned which = 0;
                const char *q = p + 1;
                while (*q >= '0' && *q <= '9') which = which * 10 + (unsigned)(*q++ - '0');
                if (*q == '$' && which) {
                    WANT(which - 1, 'i');
                    p = q;
                } else {
                    WANT(next, 'i');
                    ++next;
                }
            } else if (*p == 'L') {
                wide = 1;
            } else if (!*p || !strchr("-+ #'.,_:;hlqjztwv", *p)) {
                break;
            } else {
                number = 0;
            }
        }
        if (!*p) break;
        char c = *p++;
        if (c == '%' || c == 'm') continue;
        if (scan && c == '[') {
            if (*p == '^') ++p;
            if (*p == ']') ++p;
            while (*p && *p != ']') ++p;
            if (*p) ++p;
        }
        if (ignored) continue;
        int floating = strchr("aAeEfFgG", c) != NULL;
        char kind = !floating ? 'i' : scan ? (wide ? 'L' : 'i') : wide ? 'D' : 'd';
        if (position) {
            WANT(position - 1, kind);
        } else {
            WANT(next, kind);
            ++next;
        }
    }
#undef WANT
    return count;
}

/* The variable arguments one after another, 8 bytes each, as the native side wants them. */
static void collect(const struct x64_signature *s, uint64_t format, struct intel_list *l, struct words *w, char want[WANTS], unsigned *wants)
{
    *wants = 0;
    switch (s->varies) {
    case V_WORDS:
        for (unsigned k = 0; k < s->format; ++k) word(w, next_integer(l));
        break;
    case V_SENTINEL: {
        uint64_t value;
        do {
            value = next_integer(l);
            word(w, value);
        } while (value);
        for (unsigned k = 0; k < s->format; ++k) word(w, next_integer(l));
        break;
    }
    case V_PAIRS: { /* a number and an object, until there is no object */
        uint64_t value;
        do {
            word(w, next_double(l));
            word(w, value = next_integer(l));
        } while (value);
        break;
    }
    case V_DOUBLES:
        for (unsigned k = 0; k < 16; ++k) word(w, next_double(l));
        break;
    case V_PRINTF:
    case V_SCANF: {
        int allocated;
        char *text = format_text(format, s->text_format, &allocated);
        *wants = wanted_arguments(text, s->varies == V_SCANF, want);
        for (unsigned k = 0; k < *wants; ++k) word(w, want[k] == 'd' ? next_double(l) : want[k] == 'D' ? next_long_double(l) : next_integer(l));
        if (allocated) free(text);
        break;
    }
    default: {
        unsigned left = l->integers < 48 ? (48 - l->integers) / 8 : 0;
        for (unsigned k = 0; k < left + 16; ++k) word(w, next_integer(l));
    }
    }
}

/* Calls of the system */

struct call {
    struct x64_cpu *c;
    uint64_t function;
    struct x64_host *h;
    const void *stack;
    size_t bytes;
    uint64_t take;
};

static void perform(void *context)
{
    struct call *k = context;
    x64_invoke(k->function, k->h, k->stack, k->bytes, k->take);
}

static void perform_plain(void *context)
{
    struct call *k = context;
    x64_invoke_plain(k->c, k->function, k->take);
}

static int guarded(struct call *k, void (*how)(void *))
{
    struct x64_thread *t = X64_THREAD(k->c);
    static const uint64_t modes[] = {0, 2 << 22, 1 << 22, 3 << 22};
    uint64_t rounding = __arm_rsr64("fpcr"), wanted = modes[k->c->mxcsr >> 13 & 3];
    if (__builtin_expect(rounding != wanted, 0)) __arm_wsr64("fpcr", wanted);
    uint32_t outer = t->in_system;
    t->in_system = 1;
    if (__builtin_expect(t->signals, 0)) x64_signals_in_system(k->c);
    k->take = (uint64_t)x64_takes_result(*(uint64_t *)k->c->r[X_RSP]);
    int thrown = x64_guarded(k->c, how, k);
    if (k->take && !thrown) x64_give_result(k->c, k->h ? k->h->x[0] : k->c->r[X_RAX]);
    t->in_system = outer;
    if (__builtin_expect(rounding != wanted, 0)) __arm_wsr64("fpcr", rounding);
    return thrown;
}

/* A function pointer that the program gets: its own function, or one of the system's whose type is known from here. */
static uint64_t function_in(uint64_t function, const struct x64_signature *how)
{
    uint64_t target = x64_entry_target((void *)function);
    if (target || function < 4096 || !how || find(function) || x64_is_code(function)) return target ? target : function;
    const struct x64_signature *named = x64_signature_of(function);
    if (named) how = named;
    remember((struct callee){.address = function, .kind = how->plain_out ? K_PLAIN : K_DESCRIBED, .how = how});
    return function;
}

static void patch_callbacks(uint64_t structure, const struct x64_callbacks *list)
{
    if (!structure) return;
    for (unsigned k = 0; k < list->count; ++k) {
        uint64_t *at = (uint64_t *)(structure + list->at[k].offset);
        if (*at && x64_is_code(*at)) *at = (uint64_t)x64_entry(*at, list->at[k].how);
    }
}

static void move_out(const struct x64_moves *list, const uint8_t *cpu, const uint8_t *arguments, uint8_t *h, uint8_t *stack)
{
    for (const struct x64_move *m = list->move, *end = m + list->count; m < end; ++m) {
        const uint8_t *from = (m->from_stack ? arguments : cpu) + m->from;
        uint8_t *to = (m->to_stack ? stack : h) + m->to;
        uint64_t value;
        switch (m->kind) {
        case M_COPY:
            if (m->size == 8) memcpy(to, from, 8);
            else if (m->size == 4) memcpy(to, from, 4);
            else memcpy(to, from, m->size);
            break;
        case M_ADDRESS:
            value = (uint64_t)from;
            memcpy(to, &value, 8);
            break;
        case M_LONG_DOUBLE: {
            double number = x64_from_long_double(from);
            memcpy(to, &number, 8);
            break;
        }
        case M_FUNCTION:
            memcpy(&value, from, 8);
            value = (uint64_t)x64_entry(value, m->more);
            memcpy(to, &value, 8);
            break;
        case M_CALLBACKS:
            memcpy(&value, from, 8);
            patch_callbacks(value, m->more);
            memcpy(to, &value, 8);
            break;
        case M_BLOCK:
            memcpy(&value, from, 8);
            if (value) x64_block_out(value, m->more);
            memcpy(to, &value, 8);
            break;
        case M_EXCHANGED:
            memcpy(&value, from, 8);
            value = x64_exchanged(value, m->more);
            memcpy(to, &value, 8);
            break;
        default: memcpy(to, from, 8);
        }
    }
}

static void save_registers(const struct x64_cpu *c, uint8_t saved[176])
{
    for (unsigned k = 0; k < 6; ++k) memcpy(saved + 8 * k, &c->r[order[k]], 8);
    memcpy(saved + 48, &c->x[0], 128);
}

static const struct x64_move *list_argument(const struct x64_moves *list)
{
    for (unsigned k = 0; k < list->count; ++k)
        if (list->move[k].kind == M_VA_LIST) return &list->move[k];
    return NULL;
}

static int call_described(struct x64_cpu *c, uint64_t function, const struct x64_signature *s)
{
    struct x64_host h;
    uint8_t *arguments = (uint8_t *)c->r[X_RSP] + 8, *result = (uint8_t *)c->r[X_RDI];
    struct words w = {.at = w.few, .room = sizeof(w.few) / 8};
    char want[WANTS];
    unsigned wants = 0;
    const struct x64_move *list = s->varies || s->out.count ? list_argument(&s->out) : NULL;
    if (s->varies || list) {
        uint64_t format;
        memcpy(&format, (s->format_stack ? arguments : (uint8_t *)c) + s->format_at, 8);
        struct { /* a format of a class of the program is read by its methods, in these registers */
            uint64_t r[16];
            x64_xmm x[8];
        } kept;
        if (s->text_format == 1) {
            memcpy(kept.r, c->r, sizeof(kept.r));
            memcpy(kept.x, c->x, sizeof(kept.x));
        }
        if (list) {
            struct intel_list *given, copy;
            memcpy(&given, (list->from_stack ? arguments : (uint8_t *)c) + list->from, 8);
            copy = *given;
            collect(s, format, &copy, &w, want, &wants);
        } else {
            uint8_t saved[176];
            save_registers(c, saved);
            struct intel_list l = {8u * s->integers, 48 + 16u * s->vectors, arguments + s->guest_stack, saved};
            collect(s, format, &l, &w, want, &wants);
        }
        if (s->text_format == 1) {
            memcpy(c->r, kept.r, sizeof(kept.r));
            memcpy(c->x, kept.x, sizeof(kept.x));
        }
    }
    size_t bytes = (s->host_stack + (list ? 0 : 8u * w.count) + 15) & ~(size_t)15;
    uint8_t stack[bytes + 16];
    move_out(&s->out, (uint8_t *)c, arguments, (uint8_t *)&h, stack);
    if (list) {
        uint64_t at = (uint64_t)w.at;
        memcpy((list->to_stack ? stack : (uint8_t *)&h) + list->to, &at, 8);
    } else if (w.count) {
        memcpy(stack + s->host_stack, w.at, 8 * w.count);
    }
    if (s->result == R_MEMORY) h.x[8] = (uint64_t)result;
    int thrown = guarded(&(struct call){c, function, &h, stack, bytes, 0}, perform);
    if (!thrown) {
        for (unsigned k = 0, done = 0; s->varies == V_SCANF && k < wants && done < (unsigned)h.x[0] && (int)h.x[0] > 0; ++k, ++done) {
            double number;
            if (want[k] != 'L') continue;
            memcpy(&number, (void *)w.at[k], 8);
            x64_to_long_double(number, (void *)w.at[k]);
        }
        switch (s->result) {
        case R_LONG_DOUBLES: x64_push_st0(c, h.q[1].fd[0]); __attribute__((fallthrough));
        case R_LONG_DOUBLE: x64_push_st0(c, h.q[0].fd[0]); break;
        case R_MEMORY:
        case R_MEMORY_HERE:
            move_out(&s->back, (uint8_t *)&h, NULL, NULL, result);
            c->r[X_RAX] = (uint64_t)result;
            break;
        default:
            for (unsigned k = 0; k < s->back.count; ++k) memcpy((uint8_t *)c + s->back.move[k].to, (uint8_t *)&h + s->back.move[k].from, s->back.move[k].size);
            if (s->back.count && s->back.move[0].kind == M_EXCHANGED) c->r[X_RAX] = x64_exchanged(c->r[X_RAX], s->back.move[0].more);
            if (s->back.count && s->back.move[0].kind == M_FUNCTION) c->r[X_RAX] = function_in(c->r[X_RAX], s->back.move[0].more);
        }
    }
    if (w.at != w.few) free(w.at);
    return thrown;
}

static int call(struct x64_cpu *c, uint64_t function, const struct x64_signature *how)
{
    if (!how || how->plain_out) return guarded(&(struct call){.c = c, .function = function}, perform_plain);
    return call_described(c, function, how);
}

static int by_text(const void *name, const void *entry) { return strcmp(name, *(const char *const *)entry); }

static int is_one_of(uint64_t function, const char *const *names, size_t count)
{
    Dl_info info;
    char name[32];
    if (!dladdr((void *)function, &info) || (uint64_t)info.dli_saddr != function || !info.dli_sname) return 0;
    snprintf(name, sizeof(name), "%.*s", (int)strcspn(info.dli_sname, "$"), info.dli_sname);
    return bsearch(name, names, count, sizeof(names[0]), by_text) != NULL;
}

static int is_system_call(uint64_t function)
{
    static const char *const names[] = {
        "accept", "fcntl", "fgetattrlist", "fgetxattr", "flistxattr", "fread", "fstat", "fstatat", "fstatfs", "getattrlist", "getattrlistat", "getattrlistbulk",
        "getdirentries", "getentropy", "getfsstat", "getgroups", "getitimer", "getpeername", "getrlimit", "getrusage", "getsockname", "getsockopt", "gettimeofday",
        "getxattr", "ioctl", "kevent", "kevent64", "listxattr", "lstat", "mach_msg", "mach_msg_overwrite", "mach_vm_read_overwrite", "pipe", "poll", "pread", "preadv",
        "proc_pidinfo", "pselect", "read", "readlink", "readlinkat", "readv", "recv", "recvfrom", "recvmsg", "select", "sigpending", "sigprocmask", "socketpair",
        "stat", "statfs", "vm_read_overwrite", "wait", "wait3", "wait4", "waitpid"};
    return is_one_of(function, names, sizeof(names) / sizeof(names[0]));
}

/* do_mmap looks at its arguments instead */
static int shares_memory(uint64_t function)
{
    static const char *const names[] = {
        "IOConnectMapMemory", "IOConnectMapMemory64", "IOSurfaceLock", "mach_make_memory_entry", "mach_make_memory_entry_64", "mach_vm_map", "shmat", "vm_map"};
    return is_one_of(function, names, sizeof(names) / sizeof(names[0]));
}

/* Where the call may write: every argument that is an address, as far as a later argument could mean. */
static void open_pages(struct x64_cpu *c)
{
    for (unsigned k = 0; k < 6; ++k) {
        uint64_t at = c->r[order[k]], size = 1;
        if (at < 1ull << 32) continue;
        for (unsigned m = k + 1; m < 6; ++m) {
            uint64_t value = c->r[order[m]], both = m < 5 && value < 1u << 30 && c->r[order[m + 1]] < 1u << 30 ? value * c->r[order[m + 1]] : 0;
            if (value < 1u << 30 && value > size) size = value;
            if (both < 1u << 30 && both > size) size = both;
        }
        x64_kernel_writes(at, size);
    }
}

static void open_vectors(const struct iovec *list, uint64_t count)
{
    for (uint64_t k = 0; k < count && k < 1024; ++k) x64_kernel_writes((uint64_t)list[k].iov_base, list[k].iov_len);
}

/* 0, or the signal for a jump to memory that is not code, neither the program's nor the system's */
static int no_code(uint64_t function)
{
    Dl_info info;
    mach_vm_address_t at = function;
    mach_vm_size_t size = 0;
    vm_region_basic_info_data_64_t region;
    mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t object;
    if (dladdr((void *)function, &info)) return 0;
    if (mach_vm_region(mach_task_self(), &at, &size, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&region, &count, &object) || at > function) return SIGSEGV;
    return region.protection & VM_PROT_EXECUTE ? 0 : SIGBUS;
}

static struct callee *learn(struct x64_cpu *c, uint64_t function)
{
    int number = no_code(function);
    if (number) {
        x64_signal(c, number, number == SIGBUS ? BUS_ADRERR : SEGV_MAPERR, function);
        return NULL;
    }
    struct callee new = {.address = function, .kind = K_PLAIN, .kernel = is_system_call(function)};
    const struct x64_signature *how = x64_signature_of(function);
    if (shares_memory(function)) x64_shared();
    if (!how) how = x64_block_signature(c, function);
    if (how && !how->plain_out) new.kind = K_DESCRIBED;
    new.how = how;
    return remember(new);
}

int x64_direct_as(const struct x64_signature *how)
{
    if (how && !how->plain_out) return X64_BY_DISPATCHER;
    return how && !how->guest_stack ? X64_DIRECT : X64_DIRECT_STACK;
}

int x64_direct(uint64_t function)
{
    const struct callee *k = find(function);
    if (!k) return X64_BY_DISPATCHER;
    if (k->kind == K_REPLACED) return k->run == x64_thread_variable ? X64_THREAD_VARIABLE : x64_runtime_function(function);
    if (k->kind != K_PLAIN || k->kernel) return X64_BY_DISPATCHER;
    return x64_keeps_mode(function) ? X64_DIRECT_MODE : x64_direct_as(k->how);
}

static void leave_call(struct x64_cpu *c, uint64_t rsp)
{
    c->rip = *(uint64_t *)rsp;
    c->r[X_RSP] = rsp + 8;
}

void x64_call_host(struct x64_cpu *c, uint64_t function)
{
    uint64_t rsp = c->r[X_RSP];
    struct callee *k = find(function);
    if (!k && !(k = learn(c, function))) return;
    if (__builtin_expect(k->kernel, 0)) {
        open_pages(c);
        if (function == (uint64_t)readv || function == (uint64_t)preadv) open_vectors((const struct iovec *)c->r[X_RSI], c->r[X_RDX]);
        if (function == (uint64_t)recvmsg) open_vectors(((const struct msghdr *)c->r[X_RSI])->msg_iov, (uint64_t)((const struct msghdr *)c->r[X_RSI])->msg_iovlen);
    }
    switch (k->kind) {
    case K_ENTRY: c->rip = k->target; return;
    case K_REPLACED:
        if (k->run(c)) return;
        break;
    case K_DESCRIBED:
        if (call_described(c, function, k->how)) return;
        break;
    case K_ALIAS:
        if (call(c, k->target, k->how)) return;
        break;
    case K_MISSING:
        fflush(NULL);
        s32_fatal("the program calls %s, which this macOS does not have", k->name[0] == '_' ? k->name + 1 : k->name);
    default:
        if (call(c, function, NULL)) return;
    }
    leave_call(c, rsp);
}

void x64_call_host_as(struct x64_cpu *c, uint64_t function, const struct x64_signature *how)
{
    uint64_t rsp = c->r[X_RSP], target = x64_entry_target((void *)function);
    if (target) {
        c->rip = target;
        return;
    }
    if (call(c, function, how)) return;
    leave_call(c, rsp);
}

/* Calls from the system */

void x64_enter(struct x64_cpu *c, uint64_t function, uint64_t rsp)
{
    struct x64_thread *t = X64_THREAD(c);
    struct x64_frame f;
    f.outer = t->frame;
    f.serial = ++t->frames;
    f.depth = ++c->depth;
    uint32_t in_system = t->in_system;
    uint64_t rounding = __arm_rsr64("fpcr");
    rsp -= 8;
    *(uint64_t *)rsp = X64_RETURN;
    c->r[X_RSP] = rsp;
    c->rip = function;
    c->flags &= ~(uint64_t)0x400;
    f.rsp = rsp;
    t->frame = &f;
    t->in_system = 0;
    x64_run(c);
    t->frame = f.outer;
    t->in_system = in_system;
    c->depth = f.depth - 1;
    if (__arm_rsr64("fpcr") != rounding) __arm_wsr64("fpcr", rounding);
}

static uint64_t below(const struct x64_cpu *c, size_t size) { return (c->r[X_RSP] - RED_ZONE - size) & ~(uint64_t)15; }

static uint8_t *vary_in(struct x64_cpu *c, const struct x64_signature *s, uint64_t format, const uint64_t *from, uint8_t *stack)
{
    char want[WANTS];
    unsigned wants = 6 - (s->integers < 6 ? s->integers : 6) + 8, integers = s->integers, vectors = s->vectors;
    memset(want, 'i', sizeof(want));
    if (s->varies == V_WORDS) {
        wants = s->format;
    } else if (s->varies == V_PRINTF || s->varies == V_SCANF) {
        int allocated;
        char *text = format_text(format, s->text_format, &allocated);
        wants = wanted_arguments(text, s->varies == V_SCANF, want);
        if (allocated) free(text);
    }
    if (wants > 60) wants = 60;
    for (unsigned k = 0; k < wants; ++k) {
        if (want[k] == 'D') {
            stack = (uint8_t *)(((uintptr_t)stack + 15) & ~(uintptr_t)15);
            x64_to_long_double(*(const double *)&from[k], stack);
            stack += 16;
        } else if (want[k] == 'd' && vectors < 8) {
            c->x[vectors++].q[0] = from[k];
        } else if (want[k] != 'd' && integers < 6) {
            c->r[order[integers++]] = from[k];
        } else {
            memcpy(stack, &from[k], 8);
            stack += 8;
        }
    }
    c->r[X_RAX] = vectors;
    return stack;
}

void x64_entered(const struct slot *slot, struct x64_host *h, const uint8_t *host_stack)
{
    const struct entry *e = slot->entry;
    const struct x64_signature *s = e->how;
    struct x64_cpu *c = x64_this_thread();
    uint64_t rsp = c->r[X_RSP], rip = c->rip;
    if (!s || s->plain_in) {
        uint64_t at = below(c, 80);
        memcpy((void *)at, &h->x[6], 16);
        memcpy((void *)(at + 16), host_stack, 64);
        for (unsigned k = 0; k < 6; ++k) c->r[order[k]] = h->x[k];
        memcpy(&c->x[0], &h->q[0], 128);
        c->r[X_RAX] = 8;
        x64_enter(c, e->function, at);
        h->x[0] = c->r[X_RAX];
        h->x[1] = c->r[X_RDX];
        memcpy(&h->q[0], &c->x[0], 32);
    } else {
        uint8_t memory[s->result == R_MEMORY_HERE ? s->result_size + 16 : 16] __attribute__((aligned(16)));
        struct intel_list list = {48, 176, NULL, NULL};
        uint64_t at = below(c, s->guest_stack + (s->varies ? 640u : 0));
        for (const struct x64_move *m = s->in.move, *end = m + s->in.count; m < end; ++m) {
            const uint8_t *from = (m->from_stack ? host_stack : (uint8_t *)h) + m->from;
            uint8_t *to = (m->to_stack ? (uint8_t *)at : (uint8_t *)c) + m->to;
            uint64_t value = 0;
            switch (m->kind) {
            case M_SIGNED:
            case M_UNSIGNED:
                memcpy(&value, from, m->size);
                if (m->kind == M_SIGNED) value = (uint64_t)((int64_t)(value << (64 - 8 * m->size)) >> (64 - 8 * m->size));
                memcpy(to, &value, 8);
                break;
            case M_CONTENTS: memcpy(to, *(const void *const *)from, m->size); break;
            case M_LONG_DOUBLE: x64_to_long_double(*(const double *)from, to); break;
            case M_EXCHANGED:
                memcpy(&value, from, 8);
                value = x64_exchanged(value, m->more);
                memcpy(to, &value, 8);
                break;
            case M_FUNCTION:
                memcpy(&value, from, 8);
                value = function_in(value, m->more);
                memcpy(to, &value, 8);
                break;
            case M_VA_LIST:
                memcpy(&list.stack, from, 8);
                value = (uint64_t)&list;
                memcpy(to, &value, 8);
                break;
            default: memcpy(to, from, m->size);
            }
        }
        if (s->varies && !list.stack) {
            uint64_t format;
            memcpy(&format, (s->format_stack ? (uint8_t *)at : (uint8_t *)c) + s->format_at, 8);
            vary_in(c, s, format, (const uint64_t *)(host_stack + s->host_stack), (uint8_t *)at + s->guest_stack);
        } else {
            c->r[X_RAX] = 8;
        }
        if (s->result == R_MEMORY) c->r[X_RDI] = h->x[8];
        else if (s->result == R_MEMORY_HERE) c->r[X_RDI] = (uint64_t)memory;
        x64_enter(c, e->function, at);
        if (s->result == R_LONG_DOUBLE || s->result == R_LONG_DOUBLES) {
            h->q[0].fd[0] = (double)x64_st0(c);
            if (s->result == R_LONG_DOUBLES) h->q[1].fd[0] = (double)x64_st0(c);
        } else {
            for (const struct x64_move *m = s->give.move, *end = m + s->give.count; m < end; ++m) {
                const uint8_t *from = (m->from_stack ? memory : (uint8_t *)c) + m->from;
                uint64_t value = 0;
                if (m->kind == M_COPY) {
                    memcpy((uint8_t *)h + m->to, from, m->size);
                } else {
                    memcpy(&value, from, m->kind == M_FUNCTION ? 8 : m->size);
                    if (m->kind == M_SIGNED) value = (uint64_t)((int64_t)(value << (64 - 8 * m->size)) >> (64 - 8 * m->size));
                    else if (m->kind == M_FUNCTION) value = (uint64_t)x64_entry(value, m->more);
                    else if (m->kind == M_EXCHANGED) value = x64_exchanged(value, m->more);
                    memcpy((uint8_t *)h + m->to, &value, 8);
                }
            }
        }
    }
    c->r[X_RSP] = rsp;
    c->rip = rip;
}

uint64_t x64_call(uint64_t function, int count, const uint64_t *arguments)
{
    struct x64_cpu *c = x64_this_thread();
    uint64_t rsp = c->r[X_RSP], rip = c->rip, at = below(c, count > 6 ? 8 * (size_t)(count - 6) : 0);
    for (int k = 0; k < count; ++k) {
        if (k < 6) c->r[order[k]] = arguments[k];
        else ((uint64_t *)at)[k - 6] = arguments[k];
    }
    c->r[X_RAX] = 0;
    x64_enter(c, function, at);
    c->r[X_RSP] = rsp;
    c->rip = rip;
    return c->r[X_RAX];
}

static void before_fork(void)
{
    pthread_mutex_lock(&lock);
    x64_signatures_fork(FORK_BEFORE);
    x64_engine_fork(FORK_BEFORE);
}

static void after_fork(void)
{
    x64_engine_fork(FORK_PARENT);
    x64_signatures_fork(FORK_PARENT);
    pthread_mutex_unlock(&lock);
}

static void in_child(void)
{
    lock = (pthread_mutex_t)PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
    x64_signatures_fork(FORK_CHILD);
    x64_engine_fork(FORK_CHILD);
}

void x64_call_start(void)
{
    pthread_atfork(before_fork, after_fork, in_child);
    pthread_key_create(&thread_key, thread_ends);
}
