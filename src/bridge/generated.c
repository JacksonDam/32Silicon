#include "bridge.h"
#include "cf.h"
#include "cfm.h"
#include "handles.h"
#include "window.h"
#include "../cpu/cpu.h"
#include "../gmem.h"
#include "../log.h"

#include <dlfcn.h>
#include <errno.h>
#include <ffi/ffi.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct generated_function {
    const char *name;
    const char *sig;
    int keeps_errno;
};

struct generated_field {
    char code;
    uint16_t guest;
    uint16_t host;
    uint16_t param;
};

struct generated_struct {
    uint16_t guest_size;
    uint16_t host_size;
    uint16_t first;
    uint16_t count;
};

#include "generated_c.h"
#include "newer_functions.h"

enum { OLD_COUNT = sizeof(generated_functions) / sizeof(generated_functions[0]),
       NEW_COUNT = sizeof(newer_functions) / sizeof(newer_functions[0]), COUNT = OLD_COUNT + NEW_COUNT, MAX_ARGS = 16, MAX_FLOATS = 16,
       MAX_ELEMENTS = 1 << 20 };

struct token {
    char code;
    uint16_t a, b;
};

enum { DIRECT_NONE, DIRECT_INT, DIRECT_FLOAT, DIRECT_DOUBLE };
enum { RR_NONE, RR_RELEASE, RR_RETAIN };

struct suppressed;

struct prepared {
    int state;
    void *fn;
    ffi_cif cif;
    ffi_type *types[MAX_ARGS];
    struct token tokens[MAX_ARGS + 1];
    unsigned nargs;
    const struct suppressed *quiet;
    uint8_t retain_release;
    uint8_t direct;
    uint8_t keeps_errno;
    uint8_t takes_numbers;
};

static struct prepared prepared[COUNT];
static int32_t *index_by_stub;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static ffi_type *point_elements[] = {&ffi_type_double, &ffi_type_double, NULL};
static ffi_type point_type = {0, 0, FFI_TYPE_STRUCT, point_elements};
static ffi_type *rect_elements[] = {&point_type, &point_type, NULL};
static ffi_type rect_type = {0, 0, FFI_TYPE_STRUCT, rect_elements};
static ffi_type *transform_elements[] = {&ffi_type_double, &ffi_type_double, &ffi_type_double,
                                         &ffi_type_double, &ffi_type_double, &ffi_type_double, NULL};
static ffi_type transform_type = {0, 0, FFI_TYPE_STRUCT, transform_elements};
static ffi_type *range_elements[] = {&ffi_type_slong, &ffi_type_slong, NULL};
static ffi_type range_type = {0, 0, FFI_TYPE_STRUCT, range_elements};
static ffi_type *wide_elements[] = {&ffi_type_uint32, &ffi_type_uint32, NULL};
static ffi_type wide_type = {0, 0, FFI_TYPE_STRUCT, wide_elements};

static ffi_type *words_elements[] = {&ffi_type_uint64, &ffi_type_uint64, &ffi_type_uint64, &ffi_type_uint64, &ffi_type_uint64,
                                     &ffi_type_uint64, &ffi_type_uint64, &ffi_type_uint64, &ffi_type_uint64, &ffi_type_uint64,
                                     &ffi_type_uint64, &ffi_type_uint64, NULL};
enum { MAX_WORDS = sizeof(words_elements) / sizeof(words_elements[0]) - 1 };
static ffi_type words_types[MAX_WORDS + 1];

/* a structure of 8-byte words, the same on both sides and too large for registers */
static ffi_type *words_type(unsigned count)
{
    if (count < 3 || count > MAX_WORDS) return NULL;
    words_types[count].type = FFI_TYPE_STRUCT;
    words_types[count].elements = &words_elements[MAX_WORDS - count];
    return &words_types[count];
}

static ffi_type *host_type(const struct token *t)
{
    switch (t->code) {
    case 'v': return &ffi_type_void;
    case 'c': return &ffi_type_sint8;
    case 'C': case 'B': return &ffi_type_uint8;
    case 's': return &ffi_type_sint16;
    case 'S': return &ffi_type_uint16;
    case 'i': return &ffi_type_sint32;
    case 'I': return &ffi_type_uint32;
    case 'l': return &ffi_type_slong;
    case 'L': return &ffi_type_ulong;
    case 'q': return &ffi_type_sint64;
    case 'Q': return &ffi_type_uint64;
    case 'f': return &ffi_type_float;
    case 'd': case 'g': return &ffi_type_double;
    case 'p': case 'o': case 'k': case 'O': case 'b': case 't': case 'h': case 'Y': case 'A': case 'H': case 'w':
    case 'W': case 'K': case 'F': case 'r': case 'u': case 'j': case 'e': case 'm': case 'a': case 'M': case 'n':
    case 'x': case 'z': case 'y': case 'G': case 'V': case 'D': case 'X':
        return &ffi_type_pointer;
    case 'P': case 'Z': return &point_type;
    case 'R': return &rect_type;
    case 'T': return &transform_type;
    case 'N': return &range_type;
    case 'U': return &wide_type;
    case 'J': return &ffi_type_pointer;
    case 'E': return words_type(t->a);
    default: return NULL;
    }
}

static const struct generated_function *function_at(int index)
{
    return index < OLD_COUNT ? &generated_functions[index] : &newer_functions[index - OLD_COUNT];
}

static int find_between(const char *name, size_t low, size_t high)
{
    while (low < high) {
        size_t mid = (low + high) / 2;
        int order = strcmp(function_at((int)mid)->name, name);
        if (!order) return (int)mid;
        if (order < 0) low = mid + 1;
        else high = mid;
    }
    return -1;
}

static int find_index(const char *name)
{
    const int index = find_between(name, 0, OLD_COUNT);
    return index >= 0 ? index : find_between(name, OLD_COUNT, COUNT);
}

/* The signature of a callback, by number in the generated table or written out in the newer one. */
enum { WRITTEN_OUT = 1000, MAX_WRITTEN_OUT = 256 };
static const char *written_out[MAX_WRITTEN_OUT];
static pthread_mutex_t written_out_lock = PTHREAD_MUTEX_INITIALIZER;

static const char *callback_signature(unsigned index)
{
    return index < WRITTEN_OUT ? generated_callbacks[index] : written_out[index - WRITTEN_OUT];
}

static uint16_t written_out_index(const char *text, size_t length)
{
    unsigned k = 0;
    pthread_mutex_lock(&written_out_lock);
    while (k < MAX_WRITTEN_OUT && written_out[k] && (strncmp(written_out[k], text, length) || written_out[k][length])) ++k;
    if (k < MAX_WRITTEN_OUT && !written_out[k]) written_out[k] = strndup(text, length);
    pthread_mutex_unlock(&written_out_lock);
    if (k == MAX_WRITTEN_OUT) s32_fatal("too many kinds of callbacks");
    return (uint16_t)(WRITTEN_OUT + k);
}

static int tokenize(const char *sig, struct token *out, unsigned max)
{
    unsigned n = 0;
    while (*sig) {
        if (n == max) return -1;
        struct token t = {*sig++, 0, 0};
        if (*sig == '{') {
            char *end;
            t.a = (uint16_t)strtoul(sig + 1, &end, 10);
            if (*end == ',') t.b = (uint16_t)strtoul(end + 1, &end, 10);
            if (*end != '}') return -1;
            sig = end + 1;
        } else if (*sig == '(') {
            const char *end = strchr(sig, ')');
            if (!end) return -1;
            t.a = written_out_index(sig + 1, (size_t)(end - sig - 1));
            sig = end + 1;
        }
        out[n++] = t;
    }
    return (int)n;
}

static const struct suppressed *suppression(const char *name);

#if defined(__x86_64__)
enum { DIRECT_INTS = 6 };
#else
enum { DIRECT_INTS = 8 };
#endif
enum { DIRECT_FLOATS = 8 };

static int direct_shape(const struct prepared *p)
{
    unsigned ints = 0, floats = 0;
    for (unsigned k = 0; k < p->nargs; ++k) {
        switch (p->tokens[k + 1].code) {
        case 'c': case 'C': case 'B': case 's': case 'S': case 'i': case 'l': case 'I': case 'L': case 'q': case 'Q':
        case 'p': case 'o': case 'h': case 'F': case 'G':
            ++ints;
            break;
        case 'f': case 'g': case 'd': ++floats; break;
        default: return DIRECT_NONE;
        }
    }
    if (ints > DIRECT_INTS || floats > DIRECT_FLOATS) return DIRECT_NONE;
    switch (p->tokens[0].code) {
    case 'v': case 'c': case 'C': case 'B': case 's': case 'S': case 'i': case 'I': case 'l': case 'L': case 'q':
    case 'Q': case 'o': case 'h': case 'F': case 'Y': case 'k':
        return DIRECT_INT;
    case 'f': return DIRECT_FLOAT;
    case 'd': case 'g': return DIRECT_DOUBLE;
    default: return DIRECT_NONE;
    }
}

static void classify(struct prepared *p, int index)
{
    const char *sig = function_at(index)->sig;
    const char *name = function_at(index)->name;
    size_t length = strlen(name);
    if (!strcmp(sig, "vo") && length > 7 && !strcmp(name + length - 7, "Release")) p->retain_release = RR_RELEASE;
    if (!strcmp(sig, "oo") && length > 6 && !strcmp(name + length - 6, "Retain")) p->retain_release = RR_RETAIN;
    /* Their arrays hold window numbers. */
    p->takes_numbers = !strncmp(name, "_CGWindowListCreate", 19);
    p->quiet = suppression(name);
    p->keeps_errno = function_at(index)->keeps_errno != 0;
    p->direct = p->quiet ? DIRECT_NONE : (uint8_t)direct_shape(p);
}

static struct prepared *prepare(int index)
{
    struct prepared *p = &prepared[index];
    if (__atomic_load_n(&p->state, __ATOMIC_ACQUIRE)) return p->state > 0 ? p : NULL;
    pthread_mutex_lock(&lock);
    if (!p->state) {
        const char *sig = function_at(index)->sig;
        const char *symbol = function_at(index)->name + 1;
        int count = sig[0] == '@' ? 0 : tokenize(sig, p->tokens, MAX_ARGS + 1);
        p->fn = sig[0] == '@' ? (void *)prepare : dlsym(RTLD_DEFAULT, symbol);
        const char *suffix = strchr(symbol, '$');
        if (!p->fn && suffix) {
            char base[256];
            snprintf(base, sizeof(base), "%.*s", (int)(suffix - symbol), symbol);
            p->fn = dlsym(RTLD_DEFAULT, base);
        }
        p->nargs = count > 0 ? (unsigned)count - 1 : 0;
        int ok = p->fn && (sig[0] == '@' || count > 0);
        for (unsigned k = 0; ok && sig[0] != '@' && k < p->nargs; ++k)
            ok = (p->types[k] = host_type(&p->tokens[k + 1])) != NULL;
        ok = ok && (sig[0] == '@' ||
                    ffi_prep_cif(&p->cif, FFI_DEFAULT_ABI, p->nargs, host_type(&p->tokens[0]), p->types) == FFI_OK);
        if (!ok) s32_warn("bridge: cannot call the host's %s", function_at(index)->name + 1);
        if (ok && sig[0] != '@') classify(p, index);
        __atomic_store_n(&p->state, ok ? 1 : -1, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&lock);
    return p->state > 0 ? p : NULL;
}

static float slot_float(uint32_t slot)
{
    float value;
    memcpy(&value, &slot, 4);
    return value;
}

static uint32_t float_slot(double value)
{
    float narrow = (float)value;
    uint32_t slot;
    memcpy(&slot, &narrow, 4);
    return slot;
}

union value {
    int64_t i;
    uint64_t u;
    float f;
    double d;
    void *p;
    double v[6];
    long r[2];
    uint64_t w[MAX_WORDS];
};

enum { WHEN_HEADLESS = 1, WHEN_MUTED = 2 };

static const struct suppressed {
    const char *prefix;
    int when;
    uint32_t result;
} suppressed[] = {
    {"_CGEventPost", WHEN_HEADLESS, 1000},
    {"_CGPostKeyboardEvent", WHEN_HEADLESS, 1000},
    {"_CGPostMouseEvent", WHEN_HEADLESS, 1000},
    {"_CGPostScrollWheelEvent", WHEN_HEADLESS, 1000},
    {"_CGInhibitLocalEvents", WHEN_HEADLESS, 1000},
    {"_CGDisplayCreateImage", WHEN_HEADLESS, 1000},
    {"_CGWindowListCreateImage", WHEN_HEADLESS, 1000},
    {"_CGDisplayStream", WHEN_HEADLESS, 1000},
    {"_CGEventTapPostEvent", WHEN_HEADLESS, 0},
    {"_ICLaunchURL", WHEN_HEADLESS, 0},
    {"_CGEventTapCreate", WHEN_HEADLESS, 0},
    {"_UAZoomChangeFocus", WHEN_HEADLESS, 0},
    {"_Speak", WHEN_MUTED, 0},
    {"_AudioServicesPlay", WHEN_MUTED, 0},
    {"_MIDISend", WHEN_MUTED, 0},
    {"_MIDIReceived", WHEN_MUTED, 0},
};

static const struct suppressed *suppression(const char *name)
{
    for (size_t k = 0; k < sizeof(suppressed) / sizeof(suppressed[0]); ++k) {
        const struct suppressed *e = &suppressed[k];
        if (strncmp(name, e->prefix, strlen(e->prefix))) continue;
        if ((e->when == WHEN_HEADLESS && s32_headless()) || (e->when == WHEN_MUTED && s32_muted())) return e;
    }
    return NULL;
}

static void write_struct(uint32_t address, char code, const union value *v)
{
    unsigned count = code == 'R' ? 4 : code == 'T' ? 6 : 2;
    for (unsigned k = 0; k < count; ++k) gw32(address + 4 * k, code == 'N' ? (uint32_t)v->r[k] : float_slot(v->v[k]));
}

enum { MAX_CALLBACK_ARGS = 12 };

struct closure {
    uint32_t guest;
    unsigned index;
    unsigned block;
    struct token tokens[MAX_CALLBACK_ARGS + 1];
    unsigned nargs;
    ffi_cif cif;
    ffi_type *types[MAX_CALLBACK_ARGS + 1];
    ffi_closure *closure;
    void *code;
    struct closure *next;
};

static struct closure *closures;
static pthread_mutex_t closure_lock = PTHREAD_MUTEX_INITIALIZER;

static uint32_t guest_context(const void *host)
{
    if (!host) return 0;
    if (h_in_guest(host)) return h2g(host);
    s32_warn("bridge: a host callback passed a pointer outside guest memory; the guest sees NULL");
    return 0;
}

/* What the host sees for one of the program's blocks: a block whose copies keep a copy of the program's alive. */
struct block_holder {
    int32_t references;
    uint32_t guest;
};

struct host_block {
    void *isa;
    int32_t flags;
    int32_t reserved;
    void *invoke;
    const struct host_block_layout *layout;
    struct block_holder *holder;
};

struct host_block_layout {
    unsigned long reserved;
    unsigned long size;
    void (*copy)(struct host_block *to, const struct host_block *from);
    void (*dispose)(const struct host_block *block);
};

extern void *_NSConcreteStackBlock[];

static void holder_release(struct block_holder *holder)
{
    if (!holder || __atomic_sub_fetch(&holder->references, 1, __ATOMIC_ACQ_REL)) return;
    s32_block_release(holder->guest);
    free(holder);
}

static void host_block_copy(struct host_block *to, const struct host_block *from)
{
    to->holder = from->holder;
    __atomic_add_fetch(&to->holder->references, 1, __ATOMIC_RELAXED);
}

static void host_block_dispose(const struct host_block *block) { holder_release(block->holder); }

static const struct host_block_layout block_layout = {0, sizeof(struct host_block), host_block_copy, host_block_dispose};

static void closure_call(ffi_cif *cif, void *ret, void **args, void *data)
{
    struct closure *k = data;
    uint32_t words[2 * MAX_CALLBACK_ARGS + 2 * MAX_WORDS + 1];
    uint32_t temps[MAX_CALLBACK_ARGS];
    uint32_t guest = k->guest;
    unsigned w = 0;
    if (k->block) {
        const struct host_block *block = *(struct host_block **)*args++;
        words[w++] = block->holder->guest;
        guest = gr32(block->holder->guest + 12);
    }
    for (unsigned i = 0; i < k->nargs; ++i) {
        const struct token *t = &k->tokens[i + 1];
        void *v = args[i];
        temps[i] = 0;
        switch (t->code) {
        case 'c': words[w++] = (uint32_t)(int32_t) * (int8_t *)v; break;
        case 'C': case 'B': words[w++] = *(uint8_t *)v; break;
        case 's': words[w++] = (uint32_t)(int32_t) * (int16_t *)v; break;
        case 'S': words[w++] = *(uint16_t *)v; break;
        case 'i': case 'I': words[w++] = *(uint32_t *)v; break;
        case 'l': words[w++] = (uint32_t) * (long *)v; break;
        case 'L': words[w++] = (uint32_t) * (unsigned long *)v; break;
        case 'q': case 'Q': case 'd': {
            uint64_t q;
            memcpy(&q, v, 8);
            words[w++] = (uint32_t)q;
            words[w++] = (uint32_t)(q >> 32);
            break;
        }
        case 'f': memcpy(&words[w++], v, 4); break;
        case 'g': words[w++] = float_slot(*(double *)v); break;
        case 'o': words[w++] = s32_cf_to_guest(*(void **)v); break;
        case 'h': words[w++] = handle_for_opaque(*(void **)v); break;
        case 'x': words[w++] = guest_context(*(void **)v); break;
        case 'z': temps[i] = *(char **)v ? gstrdup(*(char **)v) : 0; words[w++] = temps[i]; break;
        case 'E':
            memcpy(&words[w], v, 8u * t->a);
            w += 2u * t->a;
            break;
        case 'y': temps[i] = *(void **)v ? gmemdup(*(void **)v, t->a) : 0; words[w++] = temps[i]; break;
        default: words[w++] = 0; break;
        }
    }
    char result = k->tokens[0].code;
    uint64_t r = 0;
    double fr = 0;
    if (result == 'f' || result == 'd' || result == 'g') fr = cpu_call_fp(guest, words, w);
    else r = cpu_call(guest, words, w);
    for (unsigned i = 0; i < k->nargs; ++i) {
        if (!temps[i]) continue;
        if (k->tokens[i + 1].code == 'y') memcpy(*(void **)args[i], g2h(temps[i]), k->tokens[i + 1].a);
        gfree(temps[i]);
    }
    switch (result) {
    case 'c': case 's': case 'i': *(ffi_sarg *)ret = result == 'c' ? (int8_t)r : result == 's' ? (int16_t)r : (int32_t)r; break;
    case 'C': case 'B': case 'S': case 'I':
        *(ffi_arg *)ret = result == 'S' ? (uint16_t)r : result == 'I' ? (uint32_t)r : (uint8_t)r;
        break;
    case 'l': *(long *)ret = (int32_t)r; break;
    case 'L': *(unsigned long *)ret = (uint32_t)r; break;
    case 'q': case 'Q': *(uint64_t *)ret = r; break;
    case 'f': *(float *)ret = (float)fr; break;
    case 'd': case 'g': *(double *)ret = fr; break;
    case 'o': *(const void **)ret = s32_cf_from_guest((uint32_t)r); break;
    case 'h': *(void **)ret = handle_host((uint32_t)r); break;
    case 'x': *(void **)ret = gp((uint32_t)r); break;
    }
    (void)cif;
}

static void *closure_make(uint32_t guest, unsigned index, unsigned block)
{
    pthread_mutex_lock(&closure_lock);
    struct closure *k = closures;
    while (k && (k->guest != guest || k->index != index || k->block != block)) k = k->next;
    if (!k && (k = calloc(1, sizeof(*k)))) {
        int n = tokenize(callback_signature(index), k->tokens, MAX_CALLBACK_ARGS + 1);
        int ok = n > 0;
        k->guest = guest;
        k->index = index;
        k->block = block;
        k->nargs = ok ? (unsigned)n - 1 : 0;
        if (block) k->types[0] = &ffi_type_pointer;
        for (unsigned i = 0; ok && i < k->nargs; ++i) ok = (k->types[block + i] = host_type(&k->tokens[i + 1])) != NULL;
        ok = ok && ffi_prep_cif(&k->cif, FFI_DEFAULT_ABI, block + k->nargs, host_type(&k->tokens[0]), k->types) == FFI_OK;
        k->closure = ok ? ffi_closure_alloc(sizeof(ffi_closure), &k->code) : NULL;
        if (!k->closure || ffi_prep_closure_loc(k->closure, &k->cif, closure_call, k, k->code) != FFI_OK) {
            s32_warn("bridge: cannot make a host callback for guest function 0x%08x", guest);
            if (k->closure) ffi_closure_free(k->closure);
            free(k);
            k = NULL;
        } else {
            k->next = closures;
            closures = k;
        }
    }
    pthread_mutex_unlock(&closure_lock);
    return k ? k->code : NULL;
}

static void *closure_code(uint32_t guest, unsigned index) { return guest ? closure_make(guest, index, 0) : NULL; }

static struct host_block *block_argument(uint32_t guest, unsigned index)
{
    void *code = guest ? closure_make(0, index, 1) : NULL;
    struct host_block *block = code ? calloc(1, sizeof(*block)) : NULL;
    if (!block) return NULL;
    block->isa = _NSConcreteStackBlock;
    block->flags = 1 << 25; /* it has functions to copy and dispose */
    block->invoke = code;
    block->layout = &block_layout;
    block->holder = calloc(1, sizeof(*block->holder));
    block->holder->references = 1;
    block->holder->guest = s32_block_copy(guest);
    return block;
}

static void *closure_any(uint32_t guest)
{
    pthread_mutex_lock(&closure_lock);
    struct closure *k = closures;
    while (k && k->guest != guest) k = k->next;
    void *code = k ? k->code : NULL;
    pthread_mutex_unlock(&closure_lock);
    return code;
}

static uint32_t closure_guest(const void *code)
{
    if (!code) return 0;
    pthread_mutex_lock(&closure_lock);
    struct closure *k = closures;
    while (k && k->code != code) k = k->next;
    uint32_t guest = k ? k->guest : 0;
    pthread_mutex_unlock(&closure_lock);
    if (!guest) s32_warn("bridge: a host function pointer has no guest function; the guest sees NULL");
    return guest;
}

static void struct_in(const struct generated_struct *d, uint32_t guest, uint8_t *host)
{
    memset(host, 0, d->host_size);
    for (unsigned k = 0; k < d->count; ++k) {
        const struct generated_field *f = &generated_fields[d->first + k];
        uint8_t *at = host + f->host;
        uint32_t from = guest + f->guest, word = gr32(from);
        long wide = f->code == 'l' ? (long)(int32_t)word : (long)word;
        double real = slot_float(word);
        void *pointer = NULL;
        switch (f->code) {
        case 'c': case 'C': case 'B': *at = gr8(from); break;
        case 's': case 'S': memcpy(at, g2h(from), 2); break;
        case 'i': case 'I': case 'f': memcpy(at, g2h(from), 4); break;
        case 'q': case 'Q': case 'd': memcpy(at, g2h(from), 8); break;
        case 'l': case 'L': memcpy(at, &wide, sizeof(wide)); break;
        case 'g': memcpy(at, &real, sizeof(real)); break;
        case 'x': pointer = gp(word); memcpy(at, &pointer, sizeof(pointer)); break;
        case 'o': pointer = (void *)s32_cf_from_guest(word); memcpy(at, &pointer, sizeof(pointer)); break;
        case 'h': pointer = handle_host(word); memcpy(at, &pointer, sizeof(pointer)); break;
        case 'F': pointer = closure_code(word, f->param); memcpy(at, &pointer, sizeof(pointer)); break;
        }
    }
}

static void struct_out(const struct generated_struct *d, const uint8_t *host, uint32_t guest)
{
    for (unsigned k = 0; k < d->count; ++k) {
        const struct generated_field *f = &generated_fields[d->first + k];
        const uint8_t *at = host + f->host;
        uint32_t to = guest + f->guest;
        void *pointer = NULL;
        long wide = 0;
        double real = 0;
        memcpy(&pointer, at, f->code == 'x' || f->code == 'o' || f->code == 'h' || f->code == 'F' ? sizeof(pointer) : 0);
        switch (f->code) {
        case 'c': case 'C': case 'B': gw8(to, *at); break;
        case 's': case 'S': memcpy(g2h(to), at, 2); break;
        case 'i': case 'I': case 'f': memcpy(g2h(to), at, 4); break;
        case 'q': case 'Q': case 'd': memcpy(g2h(to), at, 8); break;
        case 'l': case 'L': memcpy(&wide, at, sizeof(wide)); gw32(to, (uint32_t)wide); break;
        case 'g': memcpy(&real, at, sizeof(real)); gw32(to, float_slot(real)); break;
        case 'x': gw32(to, guest_context(pointer)); break;
        case 'o': gw32(to, s32_cf_to_guest(pointer)); break;
        case 'h': gw32(to, handle_for_opaque(pointer)); break;
        case 'F': gw32(to, closure_guest(pointer)); break;
        }
    }
}

static void *read_floats(uint32_t address, size_t count, double *fixed)
{
    double *values = count <= MAX_FLOATS ? fixed : malloc(count * sizeof(double));
    for (size_t k = 0; values && k < count; ++k) values[k] = slot_float(gr32(address + 4 * (uint32_t)k));
    return values;
}

static void write_floats(uint32_t address, size_t count, const double *values)
{
    for (size_t k = 0; k < count; ++k) gw32(address + 4 * (uint32_t)k, float_slot(values[k]));
}

static void invoke_upp(struct gcall *c, const char *sig)
{
    unsigned words = sig[1] == 'n' || sig[1] == 'd' ? 0 : (unsigned)strtoul(sig + 3, NULL, 10);
    uint32_t function = sig[1] == 'n' || sig[1] == 'd' ? 0 : c->args[words];
    if (sig[1] == 'n') R32(c, c->args[0]);
    else if (sig[1] == 'd') R32(c, 0);
    else if (sig[1] == 'f') RD(c, function ? cpu_call_fp(function, c->args, words) : 0);
    else R64(c, function ? cpu_call(function, c->args, words) : 0);
}

#if defined(__x86_64__)
#define DIRECT_INT_PARAMS uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t
#define DIRECT_INT_ARGS(i) i[0], i[1], i[2], i[3], i[4], i[5]
#else
#define DIRECT_INT_PARAMS uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t
#define DIRECT_INT_ARGS(i) i[0], i[1], i[2], i[3], i[4], i[5], i[6], i[7]
#endif
#define DIRECT_FLOAT_PARAMS double, double, double, double, double, double, double, double
#define DIRECT_FLOAT_ARGS(f) f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7]

typedef uint64_t (*direct_int)(DIRECT_INT_PARAMS);
typedef uint64_t (*direct_int_fp)(DIRECT_INT_PARAMS, DIRECT_FLOAT_PARAMS);
typedef float (*direct_float)(DIRECT_INT_PARAMS, DIRECT_FLOAT_PARAMS);
typedef double (*direct_double)(DIRECT_INT_PARAMS, DIRECT_FLOAT_PARAMS);

/* The arrays that stood in for the program's own during one call. */
struct stand_ins {
    CFArrayRef arrays[MAX_ARGS];
    unsigned count;
};

static const void *array_argument(const void *object, struct stand_ins *made) __attribute__((noinline));

static const void *array_argument(const void *object, struct stand_ins *made)
{
    if (CFGetTypeID(object) != CFArrayGetTypeID()) return object;
    CFArrayRef array = cf_array_of_objects(object);
    if (!array) return object;
    made->arrays[made->count++] = array;
    return array;
}

/* An array made without callbacks holds the program's 32-bit values, which the host would follow as pointers, so the
   host gets one of the objects they stand for. Such an array is always in guest memory. */
static inline const void *object_argument(const struct prepared *p, uint32_t value, struct stand_ins *made)
{
    const void *object = s32_cf_from_guest(value);
    return object && !p->takes_numbers && h_in_guest(object) ? array_argument(object, made) : object;
}

static inline void release_stand_ins(const struct stand_ins *made)
{
    for (unsigned k = 0; k < made->count; ++k) CFRelease(made->arrays[k]);
}

static void direct_call(struct gcall *c, const struct prepared *p)
{
    struct stand_ins made;
    made.count = 0;
    uint64_t ints[DIRECT_INTS] = {0};
    double floats[DIRECT_FLOATS] = {0};
    unsigned ni = 0, nf = 0, at = 0;
    for (unsigned k = 0; k < p->nargs; ++k) {
        const struct token *t = &p->tokens[k + 1];
        uint32_t a = c->args[at++];
        switch (t->code) {
        case 'c': ints[ni++] = (uint64_t)(int64_t)(int8_t)a; break;
        case 'C': case 'B': ints[ni++] = (uint8_t)a; break;
        case 's': ints[ni++] = (uint64_t)(int64_t)(int16_t)a; break;
        case 'S': ints[ni++] = (uint16_t)a; break;
        case 'i': case 'l': ints[ni++] = (uint64_t)(int64_t)(int32_t)a; break;
        case 'I': case 'L': ints[ni++] = a; break;
        case 'q': case 'Q': ints[ni++] = (uint64_t)AQ(c, at - 1); ++at; break;
        case 'p': ints[ni++] = (uintptr_t)gp(a); break;
        case 'o': ints[ni++] = (uintptr_t)object_argument(p, a, &made); break;
        case 'h': ints[ni++] = (uintptr_t)handle_host(a); break;
        case 'F': ints[ni++] = (uintptr_t)closure_code(a, t->a); break;
        case 'G': ints[ni++] = a ? (uintptr_t)closure_any(a) : 0; break;
        case 'f': {
            uint64_t bits = a;
            memcpy(&floats[nf++], &bits, sizeof(bits));
            break;
        }
        case 'g': floats[nf++] = slot_float(a); break;
        case 'd': floats[nf++] = AD(c, at - 1); ++at; break;
        }
    }
    if (p->keeps_errno) errno = guest_errno_value();
    uint64_t r = 0;
    double d = 0;
    float f = 0;
    if (p->direct == DIRECT_INT && !nf) r = ((direct_int)p->fn)(DIRECT_INT_ARGS(ints));
    else if (p->direct == DIRECT_INT) r = ((direct_int_fp)p->fn)(DIRECT_INT_ARGS(ints), DIRECT_FLOAT_ARGS(floats));
    else if (p->direct == DIRECT_FLOAT) f = ((direct_float)p->fn)(DIRECT_INT_ARGS(ints), DIRECT_FLOAT_ARGS(floats));
    else d = ((direct_double)p->fn)(DIRECT_INT_ARGS(ints), DIRECT_FLOAT_ARGS(floats));
    if (p->keeps_errno) guest_set_errno(errno);
    void *pointer = (void *)(uintptr_t)r;
    switch (p->tokens[0].code) {
    case 'v': R32(c, 0); break;
    case 'c': R32(c, (uint32_t)(int32_t)(int8_t)r); break;
    case 'C': case 'B': R32(c, (uint8_t)r); break;
    case 's': R32(c, (uint32_t)(int32_t)(int16_t)r); break;
    case 'S': R32(c, (uint16_t)r); break;
    case 'i': case 'I': case 'l': case 'L': R32(c, (uint32_t)r); break;
    case 'q': case 'Q': R64(c, r); break;
    case 'f': RD(c, f); break;
    case 'd': RD(c, d); break;
    case 'g': RD(c, (float)d); break;
    case 'o': RCF(c, pointer); break;
    case 'h': R32(c, handle_for_opaque(pointer)); break;
    case 'F': R32(c, closure_guest(pointer)); break;
    case 'Y': R32(c, pointer && h_in_guest(pointer) ? h2g(pointer) : s32_static_string(pointer)); break;
    case 'k': RGIVE(c, pointer); break;
    }
    release_stand_ins(&made);
}

static void general_call(struct gcall *c, struct prepared *p, int index) __attribute__((noinline));

static void generated_call(struct gcall *c)
{
    if (__builtin_expect(!index_by_stub, 0)) {
        pthread_mutex_lock(&lock);
        if (!index_by_stub) index_by_stub = calloc(STUB_CAPACITY, sizeof(*index_by_stub));
        pthread_mutex_unlock(&lock);
    }
    int32_t index = c->id < STUB_CAPACITY ? index_by_stub[c->id] - 1 : -1;
    if (__builtin_expect(index < 0, 0)) {
        index = find_index(bridge_current_name(c));
        if (index >= 0 && c->id < STUB_CAPACITY) index_by_stub[c->id] = index + 1;
    }
    struct prepared *p = index >= 0 ? prepare(index) : NULL;
    if (!p) {
        R64(c, 0);
        return;
    }
    const char *sig = function_at(index)->sig;
    if (sig[0] == '@') {
        invoke_upp(c, sig);
        return;
    }
    if (p->retain_release) {
        const void *object = s32_cf_from_guest(A(c, 0));
        if (object && cf_is_immortal(object)) {
            R32(c, p->retain_release == RR_RETAIN ? A(c, 0) : 0);
            return;
        }
    }
    if (p->direct) direct_call(c, p);
    else general_call(c, p, index);
}

static void general_call(struct gcall *c, struct prepared *p, int index)
{
    const struct token *tokens = p->tokens;
    char result = tokens[0].code;
    int hidden = result == 'R' || result == 'T' || result == 'E';
    unsigned at = hidden ? 1 : 0;
    union value values[MAX_ARGS];
    void *pointers[MAX_ARGS];
    void *outs[MAX_ARGS];
    uint32_t out_addresses[MAX_ARGS];
    int out_owned[MAX_ARGS];
    double transforms[MAX_ARGS][MAX_FLOATS];
    void *handles[MAX_ARGS];
    void *scratch[MAX_ARGS];
    long longs[MAX_ARGS];
    long ranges[MAX_ARGS][2];
    uint32_t guest[MAX_ARGS];
    unsigned nouts = 0;
    struct stand_ins made;
    made.count = 0;
    for (unsigned k = 0; k < p->nargs; ++k) {
        union value *v = &values[k];
        const struct token *t = &tokens[k + 1];
        memset(v, 0, sizeof(*v));
        uint32_t a = c->args[at];
        guest[k] = a;
        scratch[k] = NULL;
        switch (t->code) {
        case 'c': v->i = (int8_t)a; ++at; break;
        case 'C': case 'B': v->u = (uint8_t)a; ++at; break;
        case 's': v->i = (int16_t)a; ++at; break;
        case 'S': v->u = (uint16_t)a; ++at; break;
        case 'i': case 'l': v->i = (int32_t)a; ++at; break;
        case 'I': case 'L': v->u = a; ++at; break;
        case 'q': case 'Q': case 'U': v->i = AQ(c, at); at += 2; break;
        case 'f': v->f = slot_float(a); ++at; break;
        case 'g': v->d = slot_float(a); ++at; break;
        case 'd': v->d = AD(c, at); at += 2; break;
        case 'p': v->p = gp(a); ++at; break;
        case 't':
            if (a)
                for (unsigned n = 0; n < 6; ++n) transforms[k][n] = slot_float(gr32(a + 4 * n));
            v->p = a ? transforms[k] : NULL;
            ++at;
            break;
        case 'e': case 'm':
            v->p = a && t->a <= MAX_FLOATS ? read_floats(a, t->a, transforms[k]) : NULL;
            ++at;
            break;
        case 'a': case 'M': ++at; break;
        case 'n':
            ranges[k][0] = a ? (int32_t)gr32(a) : 0;
            ranges[k][1] = a ? (int32_t)gr32(a + 4) : 0;
            v->p = a ? ranges[k] : NULL;
            ++at;
            break;
        case 'o': v->p = (void *)object_argument(p, a, &made); ++at; break;
        case 'D': v->p = s32_dispatch_queue_host(a); ++at; break;
        case 'V': v->p = scratch[k] = block_argument(a, t->a); ++at; break;
        case 'X':
            if (a && (scratch[k] = calloc(2, sizeof(void *)))) {
                ((void **)scratch[k])[0] = closure_code(gr32(a), t->a);
                ((void **)scratch[k])[1] = gp(gr32(a + 4));
            }
            v->p = scratch[k];
            ++at;
            break;
        case 'E':
            memcpy(v->w, &c->args[at], 8u * t->a);
            at += 2u * t->a;
            break;
        case 'K':
            v->p = (void *)s32_cf_from_guest(a);
            if (v->p) CFRetain(v->p);
            ++at;
            break;
        case 'h': v->p = handle_host(a); ++at; break;
        case 'F': v->p = closure_code(a, t->a); ++at; break;
        case 'G': v->p = a ? closure_any(a) : NULL; ++at; break;
        case 'r': case 'u': case 'j': {
            const struct generated_struct *d = &generated_structs[t->a];
            scratch[k] = a ? calloc(1, d->host_size) : NULL;
            if (scratch[k] && t->code != 'j') struct_in(d, a, scratch[k]);
            v->p = scratch[k];
            ++at;
            break;
        }
        case 'H':
            handles[k] = a ? handle_host(gr32(a)) : NULL;
            v->p = a ? &handles[k] : NULL;
            ++at;
            break;
        case 'w': case 'W':
            longs[k] = a ? (t->code == 'W' ? (long)(int32_t)gr32(a) : (long)gr32(a)) : 0;
            v->p = a ? &longs[k] : NULL;
            ++at;
            break;
        case 'O': case 'b':
            outs[nouts] = NULL;
            out_owned[nouts] = t->code == 'O';
            out_addresses[nouts] = a;
            v->p = a ? &outs[nouts] : NULL;
            ++nouts;
            ++at;
            break;
        case 'P': case 'Z':
            v->v[0] = slot_float(c->args[at]);
            v->v[1] = slot_float(c->args[at + 1]);
            at += 2;
            break;
        case 'R':
            for (unsigned n = 0; n < 4; ++n) v->v[n] = slot_float(c->args[at + n]);
            at += 4;
            break;
        case 'T':
            for (unsigned n = 0; n < 6; ++n) v->v[n] = slot_float(c->args[at + n]);
            at += 6;
            break;
        case 'N':
            v->r[0] = (int32_t)c->args[at];
            v->r[1] = (int32_t)c->args[at + 1];
            at += 2;
            break;
        }
        pointers[k] = v;
    }
    for (unsigned k = 0; k < p->nargs; ++k) {
        const struct token *t = &tokens[k + 1];
        if (t->code != 'a' && t->code != 'M') continue;
        long count = t->b < p->nargs ? (long)values[t->b].i : 0;
        size_t total = count > 0 && count < MAX_ELEMENTS ? (size_t)count * t->a : 0;
        double *floats = guest[k] && total ? read_floats(guest[k], total, transforms[k]) : NULL;
        if (floats != transforms[k]) scratch[k] = floats;
        values[k].p = floats;
    }
    const struct suppressed *quiet = p->quiet;
    if (quiet) {
        R32(c, result == 'i' ? quiet->result : 0);
        for (unsigned k = 0; k < p->nargs; ++k) {
            if (tokens[k + 1].code == 'V' && scratch[k]) holder_release(((struct host_block *)scratch[k])->holder);
            free(scratch[k]);
        }
        release_stand_ins(&made);
        return;
    }
    union value r;
    memset(&r, 0, sizeof(r));
    int keeps_errno = p->keeps_errno;
    if (keeps_errno) errno = guest_errno_value();
    ffi_call(&p->cif, FFI_FN(p->fn), &r, pointers);
    if (keeps_errno) guest_set_errno(errno);
    for (unsigned k = 0; k < nouts; ++k) {
        const void *object = outs[k];
        if (out_addresses[k] && object) gw32(out_addresses[k], out_owned[k] ? cf_give(object) : s32_cf_to_guest(object));
    }
    for (unsigned k = 0; k < p->nargs; ++k) {
        const struct token *t = &tokens[k + 1];
        uint32_t a = guest[k];
        if (t->code == 'H' && a) gw32(a, handles[k] ? handle_for_opaque(handles[k]) : 0);
        if ((t->code == 'w' || t->code == 'W') && a) gw32(a, (uint32_t)longs[k]);
        if (t->code == 'm' && values[k].p) write_floats(a, t->a, values[k].p);
        if (t->code == 'M' && values[k].p) {
            long count = (long)values[t->b].i;
            write_floats(a, (size_t)count * t->a, values[k].p);
        }
        if (t->code == 'n' && a) {
            gw32(a, cf_clamp_index(ranges[k][0]));
            gw32(a + 4, cf_clamp_index(ranges[k][1]));
        }
        if (t->code == 'V' && scratch[k]) holder_release(((struct host_block *)scratch[k])->holder);
        if ((t->code == 'u' || t->code == 'j') && scratch[k]) struct_out(&generated_structs[t->a], scratch[k], a);
        free(scratch[k]);
    }
    switch (result) {
    case 'v': R32(c, 0); break;
    case 'c': R32(c, (uint32_t)(int32_t)(int8_t)r.i); break;
    case 'C': case 'B': R32(c, (uint8_t)r.u); break;
    case 's': R32(c, (uint32_t)(int32_t)(int16_t)r.i); break;
    case 'S': R32(c, (uint16_t)r.u); break;
    case 'i': case 'I': case 'l': case 'L': R32(c, (uint32_t)r.u); break;
    case 'q': case 'Q': case 'U': R64(c, r.u); break;
    case 'J': R32(c, tokens[0].a < p->nargs ? guest[tokens[0].a] : 0); break;
    case 'f': RD(c, r.f); break;
    case 'd': RD(c, r.d); break;
    case 'g': RD(c, (float)r.d); break;
    case 'o': RCF(c, r.p); break;
    case 'h': R32(c, handle_for_opaque(r.p)); break;
    case 'F': R32(c, closure_guest(r.p)); break;
    case 'Y': R32(c, r.p && h_in_guest(r.p) ? h2g(r.p) : s32_static_string(r.p)); break;
    case 'A': R32(c, c->args[at - 1]); break;
    case 'k': RGIVE(c, r.p); break;
    case 'x': R32(c, r.p && h_in_guest(r.p) ? h2g(r.p) : 0); break;
    case 'D': R32(c, s32_dispatch_queue_guest(r.p)); break;
    case 'E':
        if (c->args[0]) memcpy(g2h(c->args[0]), r.w, 8u * tokens[0].a);
        c->pop = 4;
        R32(c, c->args[0]);
        break;
    case 'P': case 'Z': R64(c, (uint64_t)float_slot(r.v[1]) << 32 | float_slot(r.v[0])); break;
    case 'N': R64(c, (uint64_t)(uint32_t)r.r[1] << 32 | (uint32_t)r.r[0]); break;
    case 'R': case 'T':
        if (c->args[0]) write_struct(c->args[0], result, &r);
        c->pop = 4;
        R32(c, c->args[0]);
        break;
    }
    release_stand_ins(&made);
}

static struct bridge_def definitions[COUNT];

void bridge_generated_register(void)
{
    for (size_t k = 0; k < COUNT; ++k) definitions[k] = (struct bridge_def)BFN(function_at((int)k)->name, generated_call);
    bridge_register(definitions, COUNT);
}
