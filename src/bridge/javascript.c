#include "bridge.h"
#include "handles.h"
#include "../log.h"

#include <JavaScriptCore/JavaScriptCore.h>
#include <dlfcn.h>
#include <ffi/ffi.h>
#include <pthread.h>
#include <stdlib.h>

/*
 * The host's collector cannot see values on the program's stack, so every value the program gets is protected until a
 * scan of that stack no longer finds its handle. An object keeps its handle for good: the program may hold on to one
 * that only a script refers to.
 */

enum { MAX_ARGS = 6, FIRST_SWEEP = 1024, CLASS_WORDS = 17 };

struct value {
    struct value *next;
    JSValueRef host;
    JSContextGroupRef group;
    struct gthread *thread;
    uint32_t handle;
    uint32_t protects;
    uint32_t seen;
    uint8_t pinned, cell, shared;
};

struct string {
    struct string *next;
    JSStringRef host;
    uint32_t handle;
    uint32_t claims;
    uint32_t characters;
};

struct context {
    struct context *next;
    JSGlobalContextRef host;
    JSContextGroupRef group;
    uint32_t references;
};

struct names {
    struct names *next;
    JSPropertyNameArrayRef host;
    uint32_t references;
    size_t count;
    uint32_t handles[];
};

struct callback {
    struct callback *next;
    const char *shape;
    uint32_t guest;
    unsigned count;
    ffi_cif cif;
    ffi_type *types[MAX_ARGS];
    ffi_closure *closure;
    void *code;
};

struct frame {
    struct frame *next;
    uint32_t block, words;
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct value **values;
static struct string *strings[256];
static struct context *contexts;
static struct names *arrays;
static struct callback *callbacks;
static uint32_t buckets, value_count, pinned_count, sweep_at = FIRST_SWEEP, sweep_id;
static __thread struct frame *frames;

static void *host_function(const char *name)
{
    static void *library;
    if (!library) library = dlopen("/System/Library/Frameworks/JavaScriptCore.framework/JavaScriptCore", RTLD_LAZY);
    void *fn = library ? dlsym(library, name) : NULL;
    if (!fn) s32_fatal("macOS has no %s", name);
    return fn;
}

#define HOST(name)                                                                                                     \
    ({                                                                                                                 \
        static __typeof__(&name) fn;                                                                                   \
        if (!fn) fn = (__typeof__(&name))host_function(#name);                                                         \
        fn;                                                                                                            \
    })

static void *opaque_in(uint32_t handle) { return handle_is_opaque(handle) ? handle_host(handle) : NULL; }

static uint32_t bucket(uint32_t handle) { return (handle / HANDLE_STRIDE) & (buckets - 1); }

static struct value *find_value(uint32_t handle)
{
    struct value *e = buckets ? values[bucket(handle)] : NULL;
    while (e && e->handle != handle) e = e->next;
    return e;
}

static struct value *add_value(uint32_t handle, JSValueRef host, int cell)
{
    if (value_count >= buckets) {
        uint32_t old = buckets;
        struct value **before = values;
        buckets = buckets ? buckets * 2 : 1024;
        values = calloc(buckets, sizeof(*values));
        if (!values) s32_fatal("out of memory for script values");
        for (uint32_t k = 0; k < old; ++k) {
            for (struct value *e = before[k], *next; e; e = next) {
                next = e->next;
                e->next = values[bucket(e->handle)];
                values[bucket(e->handle)] = e;
            }
        }
        free(before);
    }
    struct value *e = calloc(1, sizeof(*e));
    if (!e) s32_fatal("out of memory for script values");
    *e = (struct value){.next = values[bucket(handle)], .host = host, .handle = handle, .cell = (uint8_t)cell};
    values[bucket(handle)] = e;
    ++value_count;
    return e;
}

static void remove_value(struct value *e)
{
    struct value **at = &values[bucket(e->handle)];
    while (*at != e) at = &(*at)->next;
    *at = e->next;
    --value_count;
    if (!e->cell) handle_drop(e->handle);
    free(e);
}

static int is_cell(JSContextRef ctx, JSValueRef v) { return HOST(JSValueGetType)(ctx, v) >= kJSTypeString; }

static uint32_t value_out(JSContextRef ctx, JSValueRef v)
{
    if (!v) return 0;
    int cell = is_cell(ctx, v), protect;
    JSContextGroupRef group = HOST(JSContextGetGroup)(ctx);
    struct gthread *thread = gthread_current();
    pthread_mutex_lock(&lock);
    uint32_t handle = handle_for_opaque(v);
    struct value *e = find_value(handle);
    if (!e) e = add_value(handle, v, cell);
    protect = !e->pinned;
    if (protect) {
        e->pinned = 1;
        e->shared = 0;
        e->thread = thread;
        e->group = group;
        ++pinned_count;
    } else if (e->thread != thread) {
        e->shared = 1;
    }
    pthread_mutex_unlock(&lock);
    if (protect && cell) HOST(JSValueProtect)(ctx, v);
    return handle;
}

static JSValueRef value_in(uint32_t handle) { return opaque_in(handle); }

static void see(uint32_t word)
{
    if (word < HANDLE_BASE || word - HANDLE_BASE >= HANDLE_SIZE || word % HANDLE_STRIDE) return;
    struct value *e = find_value(word);
    if (e) e->seen = sweep_id;
}

static void unpin(JSContextRef ctx, const uint32_t *regs, uint32_t stack, struct gthread *thread)
{
    JSContextGroupRef group = HOST(JSContextGetGroup)(ctx);
    JSValueRef *loose = NULL;
    size_t count = 0;
    pthread_mutex_lock(&lock);
    ++sweep_id;
    if (thread) {
        for (int k = 0; k < 16; ++k) see(regs[k]);
        for (uint32_t at = stack; at + 4 <= thread->stack_high; at += 4) see(gr32(at));
        for (struct frame *f = frames; f; f = f->next)
            for (uint32_t k = 0; k < f->words; ++k) see(gr32(f->block + 4 * k));
    }
    if (pinned_count) loose = malloc(pinned_count * sizeof(*loose));
    for (uint32_t k = 0; loose && k < buckets; ++k) {
        for (struct value *e = values[k], *next; e; e = next) {
            next = e->next;
            if (!e->pinned || e->group != group || (thread && (e->thread != thread || e->shared || e->seen == sweep_id))) continue;
            e->pinned = 0;
            --pinned_count;
            if (e->cell) loose[count++] = e->host;
            if (!e->protects) remove_value(e);
        }
    }
    sweep_at = pinned_count * 2 > FIRST_SWEEP ? pinned_count * 2 : FIRST_SWEEP;
    pthread_mutex_unlock(&lock);
    for (size_t k = 0; k < count; ++k) HOST(JSValueUnprotect)(ctx, loose[k]);
    free(loose);
}

static void sweep(struct gcall *c, JSContextRef ctx)
{
    struct gthread *thread = gthread_current();
    uint32_t regs[16] = {0};
    if (!thread || c->sp < thread->stack_low || c->sp >= thread->stack_high || cpu_thread_state(thread, regs, NULL) != 0) return;
    unpin(ctx, regs, c->sp & ~3u, thread);
}

static struct string **string_slot(uint32_t handle)
{
    struct string **at = &strings[handle / HANDLE_STRIDE % 256];
    while (*at && (*at)->handle != handle) at = &(*at)->next;
    return at;
}

static uint32_t string_claim(JSStringRef host)
{
    if (!host) return 0;
    pthread_mutex_lock(&lock);
    uint32_t handle = handle_for_opaque(host);
    struct string **at = string_slot(handle);
    if (!*at) {
        *at = calloc(1, sizeof(**at));
        if (!*at) s32_fatal("out of memory for script strings");
        (*at)->host = host;
        (*at)->handle = handle;
    }
    ++(*at)->claims;
    pthread_mutex_unlock(&lock);
    return handle;
}

static int string_unclaim(uint32_t handle)
{
    pthread_mutex_lock(&lock);
    struct string **at = string_slot(handle), *s = *at;
    if (s && !--s->claims) {
        *at = s->next;
        gfree(s->characters);
        handle_drop(handle);
        free(s);
    }
    pthread_mutex_unlock(&lock);
    return s != NULL;
}

static uint32_t string_characters(uint32_t handle)
{
    pthread_mutex_lock(&lock);
    struct string *s = *string_slot(handle);
    if (s && !s->characters) {
        size_t size = HOST(JSStringGetLength)(s->host) * sizeof(JSChar);
        s->characters = gcalloc(1, size + sizeof(JSChar));
        if (s->characters) memcpy(g2h(s->characters), HOST(JSStringGetCharactersPtr)(s->host), size);
    }
    uint32_t characters = s ? s->characters : 0;
    pthread_mutex_unlock(&lock);
    return characters;
}

/*
 * Shapes: result:arguments. c context, j value, o object or null, O object, x object being finalized, s string,
 * a accumulator, n count, v that many values, e exception, k class, g group, i integer, b boolean, p the program's
 * own pointer.
 */
static void callback_entry(ffi_cif *cif, void *result, void **args, void *user)
{
    const struct callback *k = user;
    const char *shape = k->shape + 2;
    uint32_t g[MAX_ARGS] = {0}, r;
    JSContextRef ctx = NULL;
    size_t count = 0;
    struct frame frame = {frames, 0, 0};
    (void)cif;
    for (unsigned i = 0; i < k->count; ++i)
        if (shape[i] == 'n') count = *(size_t *)args[i];
    if (strpbrk(shape, "ve")) {
        frame.block = gcalloc(count + 1, 4);
        frame.words = (uint32_t)count + 1;
        frames = &frame;
    }
    for (unsigned i = 0; i < k->count; ++i) {
        void *p = strchr("nt", shape[i]) ? NULL : *(void **)args[i];
        switch (shape[i]) {
        case 'c': ctx = p; g[i] = handle_for_opaque(p); break;
        case 'j': g[i] = value_out(ctx, p); break;
        case 's': g[i] = string_claim(p); break;
        case 'n': g[i] = (uint32_t)count; break;
        case 't': g[i] = (uint32_t)*(int *)args[i]; break;
        case 'e': g[i] = frame.block; break;
        case 'v':
            for (size_t n = 0; n < count; ++n) gw32(frame.block + 4 + 4 * (uint32_t)n, value_out(ctx, ((JSValueRef *)p)[n]));
            g[i] = frame.block + 4;
            break;
        default: g[i] = handle_for_opaque(p); break;
        }
    }
    r = (uint32_t)cpu_call(k->guest, g, k->count);
    if (k->shape[0] == 'b') *(ffi_arg *)result = (r & 0xff) != 0;
    else if (k->shape[0] == 'j') *(JSValueRef *)result = value_in(r);
    for (unsigned i = 0; i < k->count; ++i) {
        if (shape[i] == 's') string_unclaim(g[i]);
        if (shape[i] == 'a' || shape[i] == 'x') handle_drop(g[i]);
        if (shape[i] == 'e' && *(JSValueRef **)args[i] && gr32(frame.block)) **(JSValueRef **)args[i] = value_in(gr32(frame.block));
    }
    if (frame.block) {
        frames = frame.next;
        gfree(frame.block);
    }
}

static void *callback_for(const char *shape, uint32_t guest)
{
    if (!guest) return NULL;
    pthread_mutex_lock(&lock);
    struct callback *k = callbacks;
    while (k && (k->guest != guest || strcmp(k->shape, shape))) k = k->next;
    if (!k && (k = calloc(1, sizeof(*k)))) {
        k->shape = shape;
        k->guest = guest;
        k->count = (unsigned)strlen(shape + 2);
        for (unsigned i = 0; i < k->count; ++i)
            k->types[i] = shape[2 + i] == 'n' ? &ffi_type_uint64 : shape[2 + i] == 't' ? &ffi_type_sint32 : &ffi_type_pointer;
        ffi_type *type = shape[0] == 'v' ? &ffi_type_void : shape[0] == 'b' ? &ffi_type_uint8 : &ffi_type_pointer;
        k->closure = ffi_closure_alloc(sizeof(ffi_closure), &k->code);
        if (!k->closure || ffi_prep_cif(&k->cif, FFI_DEFAULT_ABI, k->count, type, k->types) != FFI_OK ||
            ffi_prep_closure_loc(k->closure, &k->cif, callback_entry, k, k->code) != FFI_OK)
            s32_fatal("cannot make a script callback");
        k->next = callbacks;
        callbacks = k;
    }
    pthread_mutex_unlock(&lock);
    return k ? k->code : NULL;
}

#define CALL_FUNCTION "j:cjjnve"
#define CALL_CONSTRUCTOR "j:cjnve"

typedef uint64_t (*any_function)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);

static void call(struct gcall *c, void *function, const char *shape)
{
    uint64_t a[MAX_ARGS] = {0}, r;
    JSContextRef ctx = NULL;
    JSValueRef exception = NULL, *list = NULL;
    uint32_t exception_at = 0;
    int refused = 0;
    for (unsigned i = 0; shape[2 + i]; ++i) {
        uint32_t g = A(c, i), count;
        void *p = strchr("inbpve", shape[2 + i]) ? NULL : opaque_in(g);
        a[i] = (uint64_t)(uintptr_t)p;
        switch (shape[2 + i]) {
        case 'c': ctx = p; refused |= !p; break;
        case 'O': case 's': refused |= !p; break;
        case 'j':
            if (!p && ctx) a[i] = (uint64_t)(uintptr_t)HOST(JSValueMakeNull)(ctx);
            break;
        case 'b': a[i] = (g & 0xff) != 0; break;
        case 'i': case 'n': case 'p': a[i] = g; break;
        case 'v':
            count = g ? A(c, i - 1) : 0;
            a[i - 1] = count;
            list = calloc((size_t)count + 1, sizeof(*list));
            for (uint32_t k = 0; list && k < count; ++k) {
                list[k] = value_in(gr32(g + 4 * k));
                if (!list[k] && ctx) list[k] = HOST(JSValueMakeUndefined)(ctx);
            }
            a[i] = (uint64_t)(uintptr_t)list;
            break;
        case 'e':
            exception_at = g;
            a[i] = (uint64_t)(uintptr_t)&exception;
            break;
        }
    }
    if (refused) {
        free(list);
        R32(c, 0);
        return;
    }
    if (ctx && pinned_count >= sweep_at) sweep(c, ctx);
    r = ((any_function)function)(a[0], a[1], a[2], a[3], a[4], a[5]);
    free(list);
    if (exception_at && exception) gw32(exception_at, value_out(ctx, exception));
    switch (shape[0]) {
    case 'b': R32(c, (r & 0xff) != 0); break;
    case 'i': R32(c, (uint32_t)r); break;
    case 'j': R32(c, value_out(ctx, (JSValueRef)(uintptr_t)r)); break;
    case 's': R32(c, string_claim((JSStringRef)(uintptr_t)r)); break;
    case 'p': R32(c, r <= UINT32_MAX ? (uint32_t)r : 0); break;
    case 'k': R32(c, handle_for_opaque((void *)(uintptr_t)r)); break;
    }
}

#define PLAIN(X)                                                                                                       \
    X(JSEvaluateScript, "j:csozie") X(JSCheckScriptSyntax, "b:cszie") X(JSContextGetGlobalObject, "j:c")               \
    X(JSContextGetGroup, "k:c") X(JSContextGroupCreate, "k:") X(JSContextGroupRetain, "k:k")                           \
    X(JSContextGroupRelease, "v:O") X(JSClassRetain, "k:k") X(JSClassRelease, "v:O") X(JSObjectMake, "j:ckp")          \
    X(JSObjectMakeArray, "j:cnve") X(JSObjectMakeDate, "j:cnve") X(JSObjectMakeError, "j:cnve")                        \
    X(JSObjectMakeRegExp, "j:cnve") X(JSObjectGetPrototype, "j:cO") X(JSObjectSetPrototype, "v:cOj")                   \
    X(JSObjectHasProperty, "b:cOs") X(JSObjectGetProperty, "j:cOse") X(JSObjectSetProperty, "v:cOsjie")                \
    X(JSObjectDeleteProperty, "b:cOse") X(JSObjectGetPropertyAtIndex, "j:cOie")                                        \
    X(JSObjectSetPropertyAtIndex, "v:cOije") X(JSObjectGetPrivate, "p:O") X(JSObjectSetPrivate, "b:Op")                \
    X(JSObjectIsFunction, "b:cO") X(JSObjectCallAsFunction, "j:cOonve") X(JSObjectIsConstructor, "b:cO")               \
    X(JSObjectCallAsConstructor, "j:cOnve") X(JSPropertyNameAccumulatorAddName, "v:Os")                                \
    X(JSStringGetLength, "i:s") X(JSStringIsEqual, "b:ss") X(JSStringGetMaximumUTF8CStringSize, "i:s")                 \
    X(JSValueGetType, "i:cj") X(JSValueIsUndefined, "b:cj") X(JSValueIsNull, "b:cj") X(JSValueIsBoolean, "b:cj")       \
    X(JSValueIsNumber, "b:cj") X(JSValueIsString, "b:cj") X(JSValueIsObject, "b:cj")                                   \
    X(JSValueIsObjectOfClass, "b:cjO") X(JSValueIsEqual, "b:cjje") X(JSValueIsStrictEqual, "b:cjj") X(JSValueIsArray, "b:cj") X(JSValueIsDate, "b:cj")                    \
    X(JSValueIsInstanceOfConstructor, "b:cjOe") X(JSValueMakeUndefined, "j:c") X(JSValueMakeNull, "j:c")               \
    X(JSValueMakeBoolean, "j:cb") X(JSValueMakeString, "j:cs") X(JSValueMakeFromJSONString, "j:cs")                    \
    X(JSValueCreateJSONString, "s:cjie") X(JSValueToBoolean, "b:cj") X(JSValueToStringCopy, "s:cje")                   \
    X(JSValueToObject, "j:cje")

#define PLAIN_BRIDGE(name, shape)                                                                                      \
    BRIDGE(b_##name) { call(c, (void *)HOST(name), shape); }
PLAIN(PLAIN_BRIDGE)

BRIDGE(b_JSGarbageCollect)
{
    JSContextRef ctx = opaque_in(A(c, 0));
    if (!ctx) return;
    sweep(c, ctx);
    static void (*collect_now)(JSContextRef);
    static int looked;
    if (!looked) {
        void *library = dlopen("/System/Library/Frameworks/JavaScriptCore.framework/JavaScriptCore", RTLD_LAZY);
        if (library) collect_now = dlsym(library, "JSSynchronousGarbageCollectForDebugging");
        looked = 1;
    }
    if (collect_now) collect_now(ctx);
    else HOST(JSGarbageCollect)(ctx);
}

BRIDGE(b_JSValueMakeNumber)
{
    JSContextRef ctx = opaque_in(A(c, 0));
    if (ctx && pinned_count >= sweep_at) sweep(c, ctx);
    R32(c, ctx ? value_out(ctx, HOST(JSValueMakeNumber)(ctx, AD(c, 1))) : 0);
}

BRIDGE(b_JSValueToNumber)
{
    JSContextRef ctx = opaque_in(A(c, 0));
    JSValueRef value = value_in(A(c, 1)), exception = NULL;
    double number = 0;
    if (ctx) number = HOST(JSValueToNumber)(ctx, value ? value : HOST(JSValueMakeNull)(ctx), &exception);
    if (exception && A(c, 2)) gw32(A(c, 2), value_out(ctx, exception));
    RD(c, number);
}

BRIDGE(b_JSValueProtect)
{
    JSContextRef ctx = opaque_in(A(c, 0));
    JSValueRef v = value_in(A(c, 1));
    if (!ctx || !v) return;
    int cell = is_cell(ctx, v);
    pthread_mutex_lock(&lock);
    struct value *e = find_value(A(c, 1));
    if (!e) e = add_value(A(c, 1), v, cell);
    ++e->protects;
    pthread_mutex_unlock(&lock);
    if (cell) HOST(JSValueProtect)(ctx, v);
}

BRIDGE(b_JSValueUnprotect)
{
    JSContextRef ctx = opaque_in(A(c, 0));
    JSValueRef v = NULL;
    if (!ctx) return;
    pthread_mutex_lock(&lock);
    struct value *e = find_value(A(c, 1));
    if (e && e->protects) {
        if (e->cell) v = e->host;
        if (!--e->protects && !e->pinned) remove_value(e);
    }
    pthread_mutex_unlock(&lock);
    if (v) HOST(JSValueUnprotect)(ctx, v);
}

static uint32_t track(JSGlobalContextRef ctx)
{
    struct context *k = ctx ? calloc(1, sizeof(*k)) : NULL;
    if (!k) return 0;
    *k = (struct context){.host = ctx, .group = HOST(JSContextGetGroup)(ctx), .references = 1};
    pthread_mutex_lock(&lock);
    k->next = contexts;
    contexts = k;
    pthread_mutex_unlock(&lock);
    return handle_for_opaque(ctx);
}

BRIDGE(b_JSGlobalContextCreate) { R32(c, track(HOST(JSGlobalContextCreate)(opaque_in(A(c, 0))))); }

BRIDGE(b_JSGlobalContextCreateInGroup)
{
    R32(c, track(HOST(JSGlobalContextCreateInGroup)(opaque_in(A(c, 0)), opaque_in(A(c, 1)))));
}

BRIDGE(b_JSGlobalContextRetain)
{
    JSGlobalContextRef ctx = opaque_in(A(c, 0));
    pthread_mutex_lock(&lock);
    for (struct context *k = contexts; k; k = k->next)
        if (k->host == ctx) ++k->references;
    pthread_mutex_unlock(&lock);
    if (ctx) HOST(JSGlobalContextRetain)(ctx);
    R32(c, ctx ? A(c, 0) : 0);
}

BRIDGE(b_JSGlobalContextRelease)
{
    JSGlobalContextRef ctx = opaque_in(A(c, 0));
    if (!ctx) return;
    int last = 0;
    pthread_mutex_lock(&lock);
    struct context **at = &contexts;
    while (*at && (*at)->host != ctx) at = &(*at)->next;
    struct context *k = *at;
    if (k && !--k->references) {
        *at = k->next;
        last = 1;
        for (struct context *other = contexts; other; other = other->next)
            if (other->group == k->group) last = 0;
        free(k);
    }
    pthread_mutex_unlock(&lock);
    if (last) unpin(ctx, NULL, 0, NULL);
    HOST(JSGlobalContextRelease)(ctx);
}

BRIDGE(b_JSClassCreate)
{
    static const char *const shapes[] = {"v:cj", "v:x", "b:cjs", "j:cjse", "b:cjsje", "b:cjse", "v:cja", CALL_FUNCTION, CALL_CONSTRUCTOR, "b:cjje", "j:cjte"};
    void *entries[sizeof(shapes) / sizeof(shapes[0])];
    uint32_t g = A(c, 0), values_at, functions_at, nvalues = 0, nfunctions = 0;
    if (!g) {
        R32(c, 0);
        return;
    }
    values_at = gr32(g + 16);
    functions_at = gr32(g + 20);
    while (values_at && gr32(values_at + 16 * nvalues)) ++nvalues;
    while (functions_at && gr32(functions_at + 12 * nfunctions)) ++nfunctions;
    JSStaticValue *fields = calloc(nvalues + 1, sizeof(*fields));
    JSStaticFunction *functions = calloc(nfunctions + 1, sizeof(*functions));
    if (!fields || !functions) s32_fatal("out of memory for a script class");
    for (uint32_t k = 0, at = values_at; k < nvalues; ++k, at += 16) {
        JSStaticValue field = {gp(gr32(at)), callback_for("j:cjse", gr32(at + 4)), callback_for("b:cjsje", gr32(at + 8)), gr32(at + 12)};
        memcpy(&fields[k], &field, sizeof(field));
    }
    for (uint32_t k = 0, at = functions_at; k < nfunctions; ++k, at += 12) {
        JSStaticFunction function = {gp(gr32(at)), callback_for(CALL_FUNCTION, gr32(at + 4)), gr32(at + 8)};
        memcpy(&functions[k], &function, sizeof(function));
    }
    for (uint32_t k = 0; k < sizeof(shapes) / sizeof(shapes[0]); ++k) entries[k] = callback_for(shapes[k], gr32(g + 24 + 4 * k));
    const JSClassDefinition definition = {
        .attributes = gr32(g + 4),
        .className = gr32(g + 8) ? gp(gr32(g + 8)) : NULL,
        .parentClass = opaque_in(gr32(g + 12)),
        .staticValues = nvalues ? fields : NULL,
        .staticFunctions = nfunctions ? functions : NULL,
        .initialize = entries[0],
        .finalize = entries[1],
        .hasProperty = entries[2],
        .getProperty = entries[3],
        .setProperty = entries[4],
        .deleteProperty = entries[5],
        .getPropertyNames = entries[6],
        .callAsFunction = entries[7],
        .callAsConstructor = entries[8],
        .hasInstance = entries[9],
        .convertToType = entries[10],
    };
    JSClassRef made = HOST(JSClassCreate)(&definition);
    free(fields);
    free(functions);
    R32(c, handle_for_opaque(made));
}

BRIDGE(b_JSObjectMakeFunctionWithCallback)
{
    JSContextRef ctx = opaque_in(A(c, 0));
    JSObjectRef made = ctx ? HOST(JSObjectMakeFunctionWithCallback)(ctx, opaque_in(A(c, 1)), callback_for(CALL_FUNCTION, A(c, 2))) : NULL;
    R32(c, value_out(ctx, made));
}

BRIDGE(b_JSObjectMakeConstructor)
{
    JSContextRef ctx = opaque_in(A(c, 0));
    JSObjectRef made = ctx ? HOST(JSObjectMakeConstructor)(ctx, opaque_in(A(c, 1)), callback_for(CALL_CONSTRUCTOR, A(c, 2))) : NULL;
    R32(c, value_out(ctx, made));
}

BRIDGE(b_JSObjectMakeFunction)
{
    JSContextRef ctx = opaque_in(A(c, 0));
    JSStringRef body = opaque_in(A(c, 4));
    uint32_t count = A(c, 3) ? A(c, 2) : 0;
    JSStringRef *names = calloc((size_t)count + 1, sizeof(*names));
    JSValueRef exception = NULL;
    JSObjectRef made = NULL;
    int fine = ctx && body && names;
    for (uint32_t k = 0; fine && k < count; ++k) fine = (names[k] = opaque_in(gr32(A(c, 3) + 4 * k))) != NULL;
    if (fine) made = HOST(JSObjectMakeFunction)(ctx, opaque_in(A(c, 1)), count, names, body, opaque_in(A(c, 5)), (int)A(c, 6), &exception);
    free(names);
    if (exception && A(c, 7)) gw32(A(c, 7), value_out(ctx, exception));
    R32(c, value_out(ctx, made));
}

BRIDGE(b_JSObjectCopyPropertyNames)
{
    JSContextRef ctx = opaque_in(A(c, 0));
    JSObjectRef object = opaque_in(A(c, 1));
    JSPropertyNameArrayRef host = ctx && object ? HOST(JSObjectCopyPropertyNames)(ctx, object) : NULL;
    size_t count = host ? HOST(JSPropertyNameArrayGetCount)(host) : 0;
    struct names *n = host ? calloc(1, sizeof(*n) + count * sizeof(n->handles[0])) : NULL;
    if (n) {
        n->host = host;
        n->references = 1;
        n->count = count;
        pthread_mutex_lock(&lock);
        n->next = arrays;
        arrays = n;
        pthread_mutex_unlock(&lock);
    }
    R32(c, n ? handle_for_opaque(host) : 0);
}

static struct names **names_in(struct gcall *c)
{
    void *host = opaque_in(A(c, 0));
    struct names **at = &arrays;
    while (*at && (*at)->host != host) at = &(*at)->next;
    return at;
}

BRIDGE(b_JSPropertyNameArrayRetain)
{
    pthread_mutex_lock(&lock);
    struct names *n = *names_in(c);
    if (n) ++n->references;
    pthread_mutex_unlock(&lock);
    R32(c, n ? A(c, 0) : 0);
}

BRIDGE(b_JSPropertyNameArrayRelease)
{
    pthread_mutex_lock(&lock);
    struct names **at = names_in(c), *n = *at;
    int last = n && !--n->references;
    if (last) *at = n->next;
    pthread_mutex_unlock(&lock);
    if (!last) return;
    for (size_t k = 0; k < n->count; ++k)
        if (n->handles[k]) string_unclaim(n->handles[k]);
    handle_drop(A(c, 0));
    HOST(JSPropertyNameArrayRelease)(n->host);
    free(n);
}

BRIDGE(b_JSPropertyNameArrayGetCount)
{
    pthread_mutex_lock(&lock);
    struct names *n = *names_in(c);
    R32(c, n ? (uint32_t)n->count : 0);
    pthread_mutex_unlock(&lock);
}

BRIDGE(b_JSPropertyNameArrayGetNameAtIndex)
{
    pthread_mutex_lock(&lock);
    struct names *n = *names_in(c);
    pthread_mutex_unlock(&lock);
    uint32_t index = A(c, 1);
    if (!n || index >= n->count) {
        R32(c, 0);
        return;
    }
    if (!n->handles[index]) n->handles[index] = string_claim(HOST(JSPropertyNameArrayGetNameAtIndex)(n->host, index));
    R32(c, n->handles[index]);
}

BRIDGE(b_JSStringCreateWithCharacters) { R32(c, string_claim(HOST(JSStringCreateWithCharacters)(gp(A(c, 0)), A(c, 1)))); }
BRIDGE(b_JSStringCreateWithUTF8CString) { R32(c, string_claim(HOST(JSStringCreateWithUTF8CString)(gp(A(c, 0))))); }

BRIDGE(b_JSStringCreateWithCFString)
{
    CFStringRef string = s32_cf_from_guest(A(c, 0));
    R32(c, string ? string_claim(HOST(JSStringCreateWithCFString)(string)) : 0);
}

BRIDGE(b_JSStringCopyCFString)
{
    JSStringRef string = opaque_in(A(c, 1));
    R32(c, string ? s32_cf_to_guest(HOST(JSStringCopyCFString)(NULL, string)) : 0);
}

BRIDGE(b_JSStringRetain)
{
    JSStringRef string = opaque_in(A(c, 0));
    R32(c, string ? string_claim(HOST(JSStringRetain)(string)) : 0);
}

BRIDGE(b_JSContextGetGlobalContext)
{
    JSContextRef ctx = opaque_in(A(c, 0));
    R32(c, ctx ? handle_for_opaque(HOST(JSContextGetGlobalContext)(ctx)) : 0);
}
BRIDGE(b_JSGlobalContextCopyName)
{
    JSGlobalContextRef ctx = opaque_in(A(c, 0));
    JSStringRef name = ctx ? HOST(JSGlobalContextCopyName)(ctx) : NULL;
    R32(c, name ? string_claim(name) : 0);
}
BRIDGE(b_JSGlobalContextSetName)
{
    JSGlobalContextRef ctx = opaque_in(A(c, 0));
    if (ctx) HOST(JSGlobalContextSetName)(ctx, opaque_in(A(c, 1)));
}

BRIDGE(b_JSStringRelease)
{
    JSStringRef string = opaque_in(A(c, 0));
    if (string && string_unclaim(A(c, 0))) HOST(JSStringRelease)(string);
}

BRIDGE(b_JSStringGetCharactersPtr) { R32(c, string_characters(A(c, 0))); }

BRIDGE(b_JSStringGetUTF8CString)
{
    JSStringRef string = opaque_in(A(c, 0));
    R32(c, string && A(c, 1) ? (uint32_t)HOST(JSStringGetUTF8CString)(string, gp(A(c, 1)), A(c, 2)) : 0);
}

BRIDGE(b_JSStringIsEqualToUTF8CString)
{
    JSStringRef string = opaque_in(A(c, 0));
    R32(c, string && A(c, 1) && HOST(JSStringIsEqualToUTF8CString)(string, gp(A(c, 1))));
}

#define NAME(name) BFN("_" #name, b_##name),
#define PLAIN_NAME(name, shape) NAME(name)

static const struct bridge_def defs[] = {
    PLAIN(PLAIN_NAME)
    NAME(JSGarbageCollect) NAME(JSValueMakeNumber) NAME(JSValueToNumber) NAME(JSValueProtect) NAME(JSValueUnprotect)
    NAME(JSGlobalContextCreate) NAME(JSGlobalContextCreateInGroup) NAME(JSGlobalContextRetain) NAME(JSGlobalContextRelease)
    NAME(JSContextGetGlobalContext) NAME(JSGlobalContextCopyName) NAME(JSGlobalContextSetName)
    NAME(JSClassCreate) NAME(JSObjectMakeFunctionWithCallback) NAME(JSObjectMakeConstructor) NAME(JSObjectMakeFunction)
    NAME(JSObjectCopyPropertyNames) NAME(JSPropertyNameArrayRetain) NAME(JSPropertyNameArrayRelease)
    NAME(JSPropertyNameArrayGetCount) NAME(JSPropertyNameArrayGetNameAtIndex) NAME(JSStringCreateWithCharacters)
    NAME(JSStringCreateWithUTF8CString) NAME(JSStringCreateWithCFString) NAME(JSStringCopyCFString) NAME(JSStringRetain)
    NAME(JSStringRelease) NAME(JSStringGetCharactersPtr) NAME(JSStringGetUTF8CString) NAME(JSStringIsEqualToUTF8CString)
    BDATA("_kJSClassDefinitionEmpty", CLASS_WORDS * 4, NULL),
};

void bridge_javascript_register(void) { bridge_register(defs, sizeof(defs) / sizeof(defs[0])); }
