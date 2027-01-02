#include "cf.h"
#include "../log.h"

#include <pthread.h>
#include <stdlib.h>

enum { F_NULL, F_CF, F_COPYSTR, F_GUEST };
enum { M_CF, M_RAW };
enum { K_ARRAY, K_DICTIONARY, K_SET, K_BAG, K_HEAP };
enum { CB_VERSION, CB_RETAIN, CB_RELEASE, CB_DESCRIBE, CB_EQUAL, CB_HASH };

struct cbset {
    int mode;
    int kinds[6];
    uint32_t guest[6];
};

struct slot {
    int used;
    int kind;
    struct cbset keys;
    struct cbset values;
    CFAllocatorRef marker;
};

enum { SLOT_COUNT = 64 };

static struct slot slots[SLOT_COUNT];
static pthread_mutex_t slot_lock = PTHREAD_MUTEX_INITIALIZER;
static const struct cbset cf_side = {M_CF, {0}, {0}};

#define W(v) ((uint32_t)(uintptr_t)(v))
#define P(w) ((const void *)(uintptr_t)(uint32_t)(w))

static uint32_t stubs[3];
static pthread_once_t stubs_once = PTHREAD_ONCE_INIT;

static void retain_guest(uint32_t w)
{
    const void *host = handle_host(w);
    if (host && !cf_is_immortal(host)) CFRetain(host);
}

static void release_guest(uint32_t w)
{
    const void *host = handle_host(w);
    if (host && !cf_is_immortal(host)) CFRelease(host);
}

static uint32_t copy_string_guest(uint32_t w)
{
    CFStringRef s = s32_cf_from_guest(w);
    if (!s) return w;
    return cf_give(CFStringCreateCopy(cf_guest_allocator(), s));
}

BRIDGE(b_type_retain)
{
    retain_guest(A(c, 1));
    R32(c, A(c, 1));
}

BRIDGE(b_type_release) { release_guest(A(c, 1)); }
BRIDGE(b_copy_string_retain) { R32(c, copy_string_guest(A(c, 1))); }

static void create_stubs(void)
{
    stubs[0] = bridge_callback(b_type_retain, "kCFTypeCallBacks.retain");
    stubs[1] = bridge_callback(b_type_release, "kCFTypeCallBacks.release");
    stubs[2] = bridge_callback(b_copy_string_retain, "kCFCopyStringCallBacks.retain");
}

static void make_stubs(void)
{
    pthread_once(&stubs_once, create_stubs);
}

uint32_t cf_retain_stub(void)
{
    make_stubs();
    return stubs[0];
}

uint32_t cf_release_stub(void)
{
    make_stubs();
    return stubs[1];
}

uint32_t cf_copy_string_stub(void)
{
    make_stubs();
    return stubs[2];
}

/* A side with callbacks of the program that keep what it is given holds host objects, for Cocoa takes everything in a collection for
   one. What isn't an object stays the word of the program, and so does everything in a side that keeps nothing. */
static const void *held(const struct cbset *b, uint32_t w)
{
    const void *o = b->kinds[CB_RETAIN] == F_NULL ? NULL : s32_cf_from_guest(w);
    return o ? o : P(w);
}

static uint32_t word_of(const struct cbset *b, const void *v)
{
    if ((uintptr_t)v < 0x100000000ull) return W(v);
    if (b->kinds[CB_RETAIN] != F_NULL) return s32_cf_to_guest(v);
    uint32_t h = handle_existing(v); /* a message put it there, and it may be gone by now */
    return h ? h : W(v);
}

static const void *object_of(const void *v)
{
    return (uintptr_t)v < 0x100000000ull ? s32_cf_from_guest(W(v)) : v;
}

static const void *side_retain(const struct cbset *b, const void *v)
{
    uint32_t w = word_of(b, v);
    switch (b->kinds[CB_RETAIN]) {
    case F_CF:
        retain_guest(w);
        return v;
    case F_COPYSTR:
        return held(b, copy_string_guest(w));
    case F_GUEST: {
        const uint32_t args[] = {0, w};
        return held(b, (uint32_t)cpu_call(b->guest[CB_RETAIN], args, 2));
    }
    }
    return v;
}

static void side_release(const struct cbset *b, const void *v)
{
    uint32_t w = word_of(b, v);
    switch (b->kinds[CB_RELEASE]) {
    case F_CF:
        release_guest(w);
        break;
    case F_GUEST: {
        const uint32_t args[] = {0, w};
        cpu_call(b->guest[CB_RELEASE], args, 2);
        break;
    }
    }
}

static CFStringRef side_describe(const struct cbset *b, const void *v)
{
    uint32_t w = word_of(b, v);
    if (b->kinds[CB_DESCRIBE] == F_GUEST) {
        const uint32_t args[] = {w};
        CFStringRef s = s32_cf_from_guest((uint32_t)cpu_call(b->guest[CB_DESCRIBE], args, 1));
        return s;
    }
    const void *o = object_of(v);
    return o ? CFCopyDescription(o) : CFStringCreateWithFormat(kCFAllocatorSystemDefault, NULL, CFSTR("<0x%08x>"), w);
}

static Boolean side_equal(const struct cbset *b, const void *x, const void *y)
{
    if (b->kinds[CB_EQUAL] == F_GUEST) {
        const uint32_t args[] = {word_of(b, x), word_of(b, y)};
        return (cpu_call(b->guest[CB_EQUAL], args, 2) & 0xff) != 0;
    }
    if (x == y) return true;
    const void *a = object_of(x), *z = object_of(y);
    return a && z && CFEqual(a, z);
}

static CFHashCode side_hash(const struct cbset *b, const void *v)
{
    if (b->kinds[CB_HASH] == F_GUEST) {
        const uint32_t args[] = {word_of(b, v)};
        return (uint32_t)cpu_call(b->guest[CB_HASH], args, 1);
    }
    const void *o = object_of(v);
    return o ? CFHash(o) : W(v);
}

#define SLOT_LIST(X) \
    X(0) X(1) X(2) X(3) X(4) X(5) X(6) X(7) X(8) X(9) X(10) X(11) X(12) X(13) X(14) X(15) \
    X(16) X(17) X(18) X(19) X(20) X(21) X(22) X(23) X(24) X(25) X(26) X(27) X(28) X(29) X(30) X(31) \
    X(32) X(33) X(34) X(35) X(36) X(37) X(38) X(39) X(40) X(41) X(42) X(43) X(44) X(45) X(46) X(47) \
    X(48) X(49) X(50) X(51) X(52) X(53) X(54) X(55) X(56) X(57) X(58) X(59) X(60) X(61) X(62) X(63)

#define TRAMPOLINES(n) \
    static const void *vr_##n(CFAllocatorRef a, const void *v) { return side_retain(&slots[n].values, v); } \
    static void vl_##n(CFAllocatorRef a, const void *v) { side_release(&slots[n].values, v); } \
    static CFStringRef vd_##n(const void *v) { return side_describe(&slots[n].values, v); } \
    static Boolean ve_##n(const void *x, const void *y) { return side_equal(&slots[n].values, x, y); } \
    static CFHashCode vh_##n(const void *v) { return side_hash(&slots[n].values, v); } \
    static const void *kr_##n(CFAllocatorRef a, const void *v) { return side_retain(&slots[n].keys, v); } \
    static void kl_##n(CFAllocatorRef a, const void *v) { side_release(&slots[n].keys, v); } \
    static CFStringRef kd_##n(const void *v) { return side_describe(&slots[n].keys, v); } \
    static Boolean ke_##n(const void *x, const void *y) { return side_equal(&slots[n].keys, x, y); } \
    static CFHashCode kh_##n(const void *v) { return side_hash(&slots[n].keys, v); }

SLOT_LIST(TRAMPOLINES)

struct trampolines {
    CFArrayRetainCallBack retain;
    CFArrayReleaseCallBack release;
    CFArrayCopyDescriptionCallBack describe;
    CFArrayEqualCallBack equal;
    CFDictionaryHashCallBack hash;
};

#define VALUE_ENTRY(n) {vr_##n, vl_##n, vd_##n, ve_##n, vh_##n},
#define KEY_ENTRY(n) {kr_##n, kl_##n, kd_##n, ke_##n, kh_##n},
static const struct trampolines value_trampolines[SLOT_COUNT] = {SLOT_LIST(VALUE_ENTRY)};
static const struct trampolines key_trampolines[SLOT_COUNT] = {SLOT_LIST(KEY_ENTRY)};

static void *marker_allocate(CFIndex size, CFOptionFlags hint, void *info)
{
    return CFAllocatorAllocate(cf_guest_allocator(), size, hint);
}

static void *marker_reallocate(void *ptr, CFIndex size, CFOptionFlags hint, void *info)
{
    return CFAllocatorReallocate(cf_guest_allocator(), ptr, size, hint);
}

static void marker_deallocate(void *ptr, void *info)
{
    CFAllocatorDeallocate(cf_guest_allocator(), ptr);
}

static const struct slot *slot_of(const void *collection)
{
    CFAllocatorRef a = CFGetAllocator(collection);
    if (!a || a == cf_guest_allocator()) return NULL;
    CFAllocatorContext context = {0};
    CFAllocatorGetContext(a, &context);
    return context.allocate == marker_allocate ? context.info : NULL;
}

static void sides_of(const void *collection, const struct cbset **keys, const struct cbset **values)
{
    const struct slot *s = collection ? slot_of(collection) : NULL;
    if (keys) *keys = s ? &s->keys : &cf_side;
    if (values) *values = s ? &s->values : &cf_side;
}

static uint32_t standard_address(const char *name)
{
    return bridge_lookup(name);
}

static void classify(struct cbset *b, uint32_t callbacks, int with_hash, const char *standard_type,
                     const char *standard_copy)
{
    memset(b, 0, sizeof(*b));
    if (!callbacks) {
        b->mode = M_RAW;
        return;
    }
    if (callbacks == standard_address(standard_type)) {
        b->mode = M_CF;
        b->kinds[CB_RETAIN] = b->kinds[CB_RELEASE] = b->kinds[CB_DESCRIBE] = b->kinds[CB_EQUAL] = F_CF;
        if (with_hash) b->kinds[CB_HASH] = F_CF;
        return;
    }
    if (standard_copy && callbacks == standard_address(standard_copy)) {
        b->mode = M_CF;
        b->kinds[CB_RETAIN] = F_COPYSTR;
        b->kinds[CB_RELEASE] = b->kinds[CB_DESCRIBE] = b->kinds[CB_EQUAL] = F_CF;
        if (with_hash) b->kinds[CB_HASH] = F_CF;
        return;
    }
    int count = with_hash ? 6 : 5;
    for (int k = 0; k < count; ++k) b->guest[k] = gr32(callbacks + 4 * k);
    uint32_t cf[6] = {0, cf_retain_stub(), cf_release_stub(), bridge_lookup("_CFCopyDescription"),
                      bridge_lookup("_CFEqual"), bridge_lookup("_CFHash")};
    int any_guest = 0, any_cf = 0;
    for (int k = 1; k < count; ++k) {
        uint32_t f = b->guest[k];
        if (!f) b->kinds[k] = F_NULL;
        else if (f == cf[k]) b->kinds[k] = F_CF;
        else if (k == CB_RETAIN && f == cf_copy_string_stub()) b->kinds[k] = F_COPYSTR;
        else b->kinds[k] = F_GUEST;
        if (b->kinds[k] == F_GUEST) any_guest = 1;
        else if (b->kinds[k] != F_NULL) any_cf = 1;
    }
    b->mode = !any_guest && any_cf ? M_CF : M_RAW;
}

static int same_side(const struct cbset *a, const struct cbset *b)
{
    return a->mode == b->mode && !memcmp(a->kinds, b->kinds, sizeof(a->kinds)) && !memcmp(a->guest, b->guest, sizeof(a->guest));
}

static int slot_for(int kind, const struct cbset *keys, const struct cbset *values)
{
    pthread_mutex_lock(&slot_lock);
    for (int k = 0; k < SLOT_COUNT; ++k) {
        struct slot *s = &slots[k];
        if (s->used && s->kind == kind && same_side(&s->keys, keys) && same_side(&s->values, values)) {
            pthread_mutex_unlock(&slot_lock);
            return k;
        }
    }
    for (int k = 0; k < SLOT_COUNT; ++k) {
        struct slot *s = &slots[k];
        if (s->used) continue;
        s->kind = kind;
        s->keys = *keys;
        s->values = *values;
        CFAllocatorContext context = {0, s, NULL, NULL, NULL, marker_allocate, marker_reallocate, marker_deallocate, NULL};
        s->marker = CFAllocatorCreate(kCFAllocatorSystemDefault, &context);
        s->used = 1;
        pthread_mutex_unlock(&slot_lock);
        return k;
    }
    pthread_mutex_unlock(&slot_lock);
    s32_fatal("too many distinct CoreFoundation collection callback sets");
}

static void host_value_callbacks(const struct cbset *b, int slot, int keys, CFDictionaryKeyCallBacks *out)
{
    memset(out, 0, sizeof(*out));
    if (b->mode == M_CF) {
        const CFDictionaryKeyCallBacks *type = &kCFTypeDictionaryKeyCallBacks;
        out->retain = b->kinds[CB_RETAIN] == F_COPYSTR ? kCFCopyStringDictionaryKeyCallBacks.retain
                      : b->kinds[CB_RETAIN] == F_CF    ? type->retain
                                                       : NULL;
        out->release = b->kinds[CB_RELEASE] == F_CF ? type->release : NULL;
        out->copyDescription = b->kinds[CB_DESCRIBE] == F_CF ? type->copyDescription : NULL;
        out->equal = b->kinds[CB_EQUAL] == F_CF ? type->equal : NULL;
        out->hash = b->kinds[CB_HASH] == F_CF ? type->hash : NULL;
        return;
    }
    if (slot < 0) return;
    const struct trampolines *t = keys ? &key_trampolines[slot] : &value_trampolines[slot];
    if (b->kinds[CB_RETAIN] != F_NULL) out->retain = t->retain;
    if (b->kinds[CB_RELEASE] != F_NULL) out->release = t->release;
    if (b->kinds[CB_DESCRIBE] != F_NULL) out->copyDescription = t->describe;
    if (b->kinds[CB_EQUAL] != F_NULL) out->equal = t->equal;
    if (b->kinds[CB_HASH] != F_NULL) out->hash = t->hash;
}

static const void *value_in(const struct cbset *b, uint32_t w, int *ok)
{
    if (b->mode == M_RAW) return held(b, w);
    const void *o = s32_cf_from_guest(w);
    if (!o && ok) {
        *ok = 0;
        s32_warn("a CoreFoundation collection was given 0x%08x, which is not a CoreFoundation object", w);
    }
    return o;
}

static uint32_t value_out(const struct cbset *b, const void *v)
{
    return b->mode == M_RAW ? word_of(b, v) : s32_cf_to_guest(v);
}

CFArrayRef cf_array_of_objects(CFArrayRef array)
{
    if (!array) return NULL;
    const struct cbset *v;
    sides_of(array, NULL, &v);
    if (v->mode == M_CF) return CFRetain(array);
    CFIndex n = CFArrayGetCount(array);
    CFMutableArrayRef out = CFArrayCreateMutable(NULL, n, &kCFTypeArrayCallBacks);
    for (CFIndex k = 0; k < n; ++k) {
        const void *o = s32_cf_from_guest(value_out(v, CFArrayGetValueAtIndex(array, k)));
        if (!o) {
            CFRelease(out);
            return NULL;
        }
        CFArrayAppendValue(out, o);
    }
    return out;
}

static CFTypeRef objects_within(CFTypeRef o, int depth)
{
    CFTypeID type = CFGetTypeID(o);
    int array = type == CFArrayGetTypeID();
    if (depth > 512 || (!array && type != CFDictionaryGetTypeID())) return CFRetain(o);
    const struct cbset *k = &cf_side, *v = &cf_side;
    CFIndex n = array ? CFArrayGetCount(o) : CFDictionaryGetCount(o);
    if (array) sides_of(o, NULL, &v);
    else sides_of(o, &k, &v);
    const void **from = calloc((size_t)(n > 0 ? n : 1) * 4, sizeof(*from));
    if (!from) s32_fatal("out of memory in the CoreFoundation bridge");
    const void **values = from + n, **keys = values + n, **out = keys + n;
    if (n > 0 && array) CFArrayGetValues(o, CFRangeMake(0, n), from);
    else if (n > 0) CFDictionaryGetKeysAndValues(o, keys, from);
    int changed = k->mode == M_RAW || v->mode == M_RAW, ok = 1;
    for (CFIndex j = 0; j < n && ok; ++j) {
        if (!array && k->mode == M_RAW) keys[j] = object_of(keys[j]);
        values[j] = v->mode == M_RAW ? object_of(from[j]) : from[j];
        if (!values[j] || (!array && !keys[j])) ok = 0;
        else if (!(out[j] = objects_within(values[j], depth + 1))) ok = 0;
        else if (out[j] != values[j]) changed = 1;
    }
    CFTypeRef result = NULL;
    if (ok && !changed) result = CFRetain(o);
    else if (ok && array) result = CFArrayCreate(NULL, out, n, &kCFTypeArrayCallBacks);
    else if (ok) result = CFDictionaryCreate(NULL, keys, out, n, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    for (CFIndex j = 0; j < n; ++j) {
        if (out[j]) CFRelease(out[j]);
    }
    free(from);
    return result;
}

/* The property list with every container made without callbacks, at any depth, replaced by one of host objects: the
   host would take the guest addresses in it for objects. NULL if one of them isn't an object. The caller releases it. */
CFPropertyListRef cf_plist_of_objects(CFPropertyListRef plist)
{
    return plist ? objects_within(plist, 0) : NULL;
}

CFArrayRef cf_array_of_words(const uint32_t *words, CFIndex count)
{
    const struct cbset raw = {M_RAW, {0}, {0}};
    int slot = slot_for(K_ARRAY, &cf_side, &raw);
    const void **values = calloc(count > 0 ? (size_t)count : 1, sizeof(*values));
    if (!values) s32_fatal("out of memory in the CoreFoundation bridge");
    for (CFIndex k = 0; k < count; ++k) values[k] = P(words[k]);
    CFArrayRef array = CFArrayCreate(slots[slot].marker, values, count > 0 ? count : 0, NULL);
    free(values);
    return array;
}

struct created {
    struct cbset keys, values;
    int slot;
    CFAllocatorRef allocator;
};

static void prepare(struct created *x, int kind, uint32_t allocator, uint32_t key_callbacks, uint32_t value_callbacks)
{
    if (kind == K_ARRAY) {
        memset(&x->keys, 0, sizeof(x->keys));
        x->keys.mode = M_CF;
        classify(&x->values, value_callbacks, 0, "_kCFTypeArrayCallBacks", NULL);
    } else if (kind == K_DICTIONARY) {
        classify(&x->keys, key_callbacks, 1, "_kCFTypeDictionaryKeyCallBacks", "_kCFCopyStringDictionaryKeyCallBacks");
        classify(&x->values, value_callbacks, 0, "_kCFTypeDictionaryValueCallBacks", NULL);
    } else if (kind == K_SET) {
        memset(&x->keys, 0, sizeof(x->keys));
        x->keys.mode = M_CF;
        classify(&x->values, value_callbacks, 1, "_kCFTypeSetCallBacks", "_kCFCopyStringSetCallBacks");
    } else if (kind == K_BAG) {
        memset(&x->keys, 0, sizeof(x->keys));
        x->keys.mode = M_CF;
        classify(&x->values, value_callbacks, 1, "_kCFTypeBagCallBacks", "_kCFCopyStringBagCallBacks");
    } else {
        memset(&x->keys, 0, sizeof(x->keys));
        x->keys.mode = M_CF;
        classify(&x->values, value_callbacks, 0, "_kCFStringBinaryHeapCallBacks", NULL);
    }
    x->slot = -1;
    x->allocator = cf_allocator_in(allocator);
    if (x->keys.mode == M_RAW || x->values.mode == M_RAW) {
        x->slot = slot_for(kind, &x->keys, &x->values);
        x->allocator = slots[x->slot].marker;
    }
}

static const void **values_in(const struct cbset *b, uint32_t array, int32_t count)
{
    if (count <= 0) return NULL;
    const void **out = calloc((size_t)count, sizeof(*out));
    if (!out) s32_fatal("out of memory in the CoreFoundation bridge");
    for (int32_t k = 0; k < count; ++k) {
        int ok = 1;
        out[k] = value_in(b, gr32(array + 4 * (uint32_t)k), &ok);
        if (!ok || (b->mode == M_CF && !out[k])) out[k] = kCFNull;
    }
    return out;
}

static const void *coll_arg(struct gcall *c, unsigned i)
{
    const void *o = CFA(c, i);
    if (!o && A(c, i)) s32_warn("%s: argument %u (0x%08x) is not a CoreFoundation object", bridge_current_name(c), i, A(c, i));
    return o;
}

static int index_ok(CFIndex count, int32_t index, struct gcall *c)
{
    if (index >= 0 && index < count) return 1;
    s32_warn("%s: index %d out of bounds (count %ld) from 0x%08x", bridge_current_name(c), index, (long)count, c->ret);
    return 0;
}

static CFAllocatorRef copy_allocator(const void *source, uint32_t guest_allocator)
{
    const struct slot *s = source ? slot_of(source) : NULL;
    return s ? s->marker : cf_allocator_in(guest_allocator);
}

struct applier {
    uint32_t function;
    uint32_t context;
    const struct cbset *keys;
    const struct cbset *values;
};

static void array_applier(const void *value, void *context)
{
    struct applier *a = context;
    const uint32_t args[] = {value_out(a->values, value), a->context};
    cpu_call(a->function, args, 2);
}

static void dictionary_applier(const void *key, const void *value, void *context)
{
    struct applier *a = context;
    const uint32_t args[] = {value_out(a->keys, key), value_out(a->values, value), a->context};
    cpu_call(a->function, args, 3);
}

static CFComparisonResult comparator(const void *x, const void *y, void *context)
{
    struct applier *a = context;
    const uint32_t args[] = {value_out(a->values, x), value_out(a->values, y), a->context};
    return (int32_t)(uint32_t)cpu_call(a->function, args, 3);
}

#define ARR(i) ((CFArrayRef)coll_arg(c, i))
#define MARR(i) ((CFMutableArrayRef)coll_arg(c, i))

CFArrayRef cf_array_of_raw_values(CFArrayRef array)
{
    if (!array) return NULL;
    CFIndex n = CFArrayGetCount(array);
    const void **values = calloc((size_t)(n > 0 ? n : 1), sizeof(*values));
    if (!values) s32_fatal("out of memory in the CoreFoundation bridge");
    if (n > 0) CFArrayGetValues(array, CFRangeMake(0, n), values);
    for (CFIndex k = 0; k < n; ++k) values[k] = P(W(values[k]));
    struct created x;
    prepare(&x, K_ARRAY, 0, 0, 0);
    CFArrayRef out = CFArrayCreate(x.allocator, values, n > 0 ? n : 0, NULL);
    free(values);
    return out;
}

BRIDGE(b_CFArrayGetTypeID) { R32(c, (uint32_t)CFArrayGetTypeID()); }

BRIDGE(b_CFArrayCreate)
{
    struct created x;
    prepare(&x, K_ARRAY, A(c, 0), 0, A(c, 3));
    CFDictionaryKeyCallBacks host;
    host_value_callbacks(&x.values, x.slot, 0, &host);
    CFArrayCallBacks cb = {0, host.retain, host.release, host.copyDescription, host.equal};
    int32_t n = (int32_t)A(c, 2);
    const void **values = values_in(&x.values, A(c, 1), n);
    RGIVE(c, CFArrayCreate(x.allocator, values, n > 0 ? n : 0, A(c, 3) || x.slot >= 0 ? &cb : NULL));
    free(values);
}

BRIDGE(b_CFArrayCreateMutable)
{
    struct created x;
    prepare(&x, K_ARRAY, A(c, 0), 0, A(c, 2));
    CFDictionaryKeyCallBacks host;
    host_value_callbacks(&x.values, x.slot, 0, &host);
    CFArrayCallBacks cb = {0, host.retain, host.release, host.copyDescription, host.equal};
    RGIVE(c, CFArrayCreateMutable(x.allocator, (int32_t)A(c, 1), A(c, 2) || x.slot >= 0 ? &cb : NULL));
}

BRIDGE(b_CFArrayCreateCopy)
{
    CFArrayRef a = ARR(1);
    RGIVE(c, a ? CFArrayCreateCopy(copy_allocator(a, A(c, 0)), a) : NULL);
}

BRIDGE(b_CFArrayCreateMutableCopy)
{
    CFArrayRef a = ARR(2);
    RGIVE(c, a ? CFArrayCreateMutableCopy(copy_allocator(a, A(c, 0)), (int32_t)A(c, 1), a) : NULL);
}

BRIDGE(b_CFArrayGetCount)
{
    CFArrayRef a = ARR(0);
    R32(c, a ? cf_clamp_index(CFArrayGetCount(a)) : 0);
}

BRIDGE(b_CFArrayGetValueAtIndex)
{
    CFArrayRef a = ARR(0);
    if (!a || !index_ok(CFArrayGetCount(a), (int32_t)A(c, 1), c)) {
        R32(c, 0);
        return;
    }
    const struct cbset *v;
    sides_of(a, NULL, &v);
    R32(c, value_out(v, CFArrayGetValueAtIndex(a, (int32_t)A(c, 1))));
}

BRIDGE(b_CFArrayGetValues)
{
    CFArrayRef a = ARR(0);
    CFRange r = cf_checked_range(c, 1, a ? CFArrayGetCount(a) : 0);
    if (!a || r.length <= 0 || !A(c, 3)) return;
    const struct cbset *v;
    sides_of(a, NULL, &v);
    const void **values = calloc((size_t)r.length, sizeof(*values));
    CFArrayGetValues(a, r, values);
    for (CFIndex k = 0; k < r.length; ++k) gw32(A(c, 3) + 4 * (uint32_t)k, value_out(v, values[k]));
    free(values);
}

BRIDGE(b_CFArrayGetCountOfValue)
{
    CFArrayRef a = ARR(0);
    const struct cbset *v;
    sides_of(a, NULL, &v);
    int ok = 1;
    const void *value = a ? value_in(v, A(c, 3), &ok) : NULL;
    R32(c, a && ok ? cf_clamp_index(CFArrayGetCountOfValue(a, cf_checked_range(c, 1, CFArrayGetCount(a)), value)) : 0);
}

BRIDGE(b_CFArrayContainsValue)
{
    CFArrayRef a = ARR(0);
    const struct cbset *v;
    sides_of(a, NULL, &v);
    int ok = 1;
    const void *value = a ? value_in(v, A(c, 3), &ok) : NULL;
    RBOOL(c, a && ok && CFArrayContainsValue(a, cf_checked_range(c, 1, CFArrayGetCount(a)), value));
}

BRIDGE(b_CFArrayGetFirstIndexOfValue)
{
    CFArrayRef a = ARR(0);
    const struct cbset *v;
    sides_of(a, NULL, &v);
    int ok = 1;
    const void *value = a ? value_in(v, A(c, 3), &ok) : NULL;
    R32(c, a && ok ? cf_clamp_index(CFArrayGetFirstIndexOfValue(a, cf_checked_range(c, 1, CFArrayGetCount(a)), value)) : (uint32_t)-1);
}

BRIDGE(b_CFArrayGetLastIndexOfValue)
{
    CFArrayRef a = ARR(0);
    const struct cbset *v;
    sides_of(a, NULL, &v);
    int ok = 1;
    const void *value = a ? value_in(v, A(c, 3), &ok) : NULL;
    R32(c, a && ok ? cf_clamp_index(CFArrayGetLastIndexOfValue(a, cf_checked_range(c, 1, CFArrayGetCount(a)), value)) : (uint32_t)-1);
}

BRIDGE(b_CFArrayApplyFunction)
{
    CFArrayRef a = ARR(0);
    if (!a || !A(c, 3)) return;
    struct applier ap = {A(c, 3), A(c, 4), NULL, NULL};
    sides_of(a, NULL, &ap.values);
    CFArrayApplyFunction(a, cf_checked_range(c, 1, CFArrayGetCount(a)), array_applier, &ap);
}

BRIDGE(b_CFArrayBSearchValues)
{
    CFArrayRef a = ARR(0);
    if (!a || !A(c, 4)) {
        R32(c, A(c, 1));
        return;
    }
    struct applier ap = {A(c, 4), A(c, 5), NULL, NULL};
    sides_of(a, NULL, &ap.values);
    const void *value = value_in(ap.values, A(c, 3), NULL);
    R32(c, cf_clamp_index(CFArrayBSearchValues(a, cf_checked_range(c, 1, CFArrayGetCount(a)), value, comparator, &ap)));
}

BRIDGE(b_CFArraySortValues)
{
    CFMutableArrayRef a = MARR(0);
    if (!a || !A(c, 3)) return;
    struct applier ap = {A(c, 3), A(c, 4), NULL, NULL};
    sides_of(a, NULL, &ap.values);
    CFArraySortValues(a, cf_checked_range(c, 1, CFArrayGetCount(a)), comparator, &ap);
}

BRIDGE(b_CFArrayAppendValue)
{
    CFMutableArrayRef a = MARR(0);
    const struct cbset *v;
    sides_of(a, NULL, &v);
    int ok = 1;
    const void *value = a ? value_in(v, A(c, 1), &ok) : NULL;
    if (a && ok) CFArrayAppendValue(a, value);
}

BRIDGE(b_CFArrayInsertValueAtIndex)
{
    CFMutableArrayRef a = MARR(0);
    const struct cbset *v;
    sides_of(a, NULL, &v);
    int ok = 1;
    const void *value = a ? value_in(v, A(c, 2), &ok) : NULL;
    int32_t i = (int32_t)A(c, 1);
    if (a && ok && (i == CFArrayGetCount(a) || index_ok(CFArrayGetCount(a), i, c))) CFArrayInsertValueAtIndex(a, i, value);
}

BRIDGE(b_CFArraySetValueAtIndex)
{
    CFMutableArrayRef a = MARR(0);
    const struct cbset *v;
    sides_of(a, NULL, &v);
    int ok = 1;
    const void *value = a ? value_in(v, A(c, 2), &ok) : NULL;
    int32_t i = (int32_t)A(c, 1);
    if (a && ok && (i == CFArrayGetCount(a) || index_ok(CFArrayGetCount(a), i, c))) CFArraySetValueAtIndex(a, i, value);
}

BRIDGE(b_CFArrayRemoveValueAtIndex)
{
    CFMutableArrayRef a = MARR(0);
    if (a && index_ok(CFArrayGetCount(a), (int32_t)A(c, 1), c)) CFArrayRemoveValueAtIndex(a, (int32_t)A(c, 1));
}

BRIDGE(b_CFArrayRemoveAllValues)
{
    CFMutableArrayRef a = MARR(0);
    if (a) CFArrayRemoveAllValues(a);
}

BRIDGE(b_CFArrayReplaceValues)
{
    CFMutableArrayRef a = MARR(0);
    if (!a) return;
    const struct cbset *v;
    sides_of(a, NULL, &v);
    int32_t n = (int32_t)A(c, 4);
    const void **values = A(c, 3) ? values_in(v, A(c, 3), n) : NULL;
    CFArrayReplaceValues(a, cf_checked_range(c, 1, CFArrayGetCount(a)), values, values ? n : 0);
    free(values);
}

BRIDGE(b_CFArrayExchangeValuesAtIndices)
{
    CFMutableArrayRef a = MARR(0);
    if (!a) return;
    CFIndex n = CFArrayGetCount(a);
    if (index_ok(n, (int32_t)A(c, 1), c) && index_ok(n, (int32_t)A(c, 2), c))
        CFArrayExchangeValuesAtIndices(a, (int32_t)A(c, 1), (int32_t)A(c, 2));
}

BRIDGE(b_CFArrayAppendArray)
{
    CFMutableArrayRef a = MARR(0);
    CFArrayRef other = ARR(1);
    if (!a || !other) return;
    const struct cbset *va, *vo;
    sides_of(a, NULL, &va);
    sides_of(other, NULL, &vo);
    if (va->mode == vo->mode) {
        CFArrayAppendArray(a, other, cf_checked_range(c, 2, CFArrayGetCount(other)));
        return;
    }
    CFRange r = cf_checked_range(c, 2, CFArrayGetCount(other));
    for (CFIndex k = r.location; k < r.location + r.length; ++k) {
        uint32_t w = value_out(vo, CFArrayGetValueAtIndex(other, k));
        CFArrayAppendValue(a, value_in(va, w, NULL));
    }
}

#define DICT(i) ((CFDictionaryRef)coll_arg(c, i))
#define MDICT(i) ((CFMutableDictionaryRef)coll_arg(c, i))

BRIDGE(b_CFDictionaryGetTypeID) { R32(c, (uint32_t)CFDictionaryGetTypeID()); }

static void dictionary_callbacks(const struct created *x, uint32_t key_cb, uint32_t value_cb,
                                 CFDictionaryKeyCallBacks *keys, CFDictionaryValueCallBacks *values,
                                 const CFDictionaryKeyCallBacks **kp, const CFDictionaryValueCallBacks **vp)
{
    host_value_callbacks(&x->keys, x->slot, 1, keys);
    CFDictionaryKeyCallBacks v;
    host_value_callbacks(&x->values, x->slot, 0, &v);
    values->version = 0;
    values->retain = v.retain;
    values->release = v.release;
    values->copyDescription = v.copyDescription;
    values->equal = v.equal;
    *kp = key_cb || x->slot >= 0 ? keys : NULL;
    *vp = value_cb || x->slot >= 0 ? values : NULL;
}

BRIDGE(b_CFDictionaryCreate)
{
    struct created x;
    prepare(&x, K_DICTIONARY, A(c, 0), A(c, 4), A(c, 5));
    CFDictionaryKeyCallBacks kcb;
    CFDictionaryValueCallBacks vcb;
    const CFDictionaryKeyCallBacks *kp;
    const CFDictionaryValueCallBacks *vp;
    dictionary_callbacks(&x, A(c, 4), A(c, 5), &kcb, &vcb, &kp, &vp);
    int32_t n = (int32_t)A(c, 3);
    const void **keys = values_in(&x.keys, A(c, 1), n);
    const void **values = values_in(&x.values, A(c, 2), n);
    RGIVE(c, CFDictionaryCreate(x.allocator, keys, values, n > 0 ? n : 0, kp, vp));
    free(keys);
    free(values);
}

BRIDGE(b_CFDictionaryCreateMutable)
{
    struct created x;
    prepare(&x, K_DICTIONARY, A(c, 0), A(c, 2), A(c, 3));
    CFDictionaryKeyCallBacks kcb;
    CFDictionaryValueCallBacks vcb;
    const CFDictionaryKeyCallBacks *kp;
    const CFDictionaryValueCallBacks *vp;
    dictionary_callbacks(&x, A(c, 2), A(c, 3), &kcb, &vcb, &kp, &vp);
    RGIVE(c, CFDictionaryCreateMutable(x.allocator, (int32_t)A(c, 1), kp, vp));
}

BRIDGE(b_CFDictionaryCreateCopy)
{
    CFDictionaryRef d = DICT(1);
    RGIVE(c, d ? CFDictionaryCreateCopy(copy_allocator(d, A(c, 0)), d) : NULL);
}

BRIDGE(b_CFDictionaryCreateMutableCopy)
{
    CFDictionaryRef d = DICT(2);
    RGIVE(c, d ? CFDictionaryCreateMutableCopy(copy_allocator(d, A(c, 0)), (int32_t)A(c, 1), d) : NULL);
}

BRIDGE(b_CFDictionaryGetCount)
{
    CFDictionaryRef d = DICT(0);
    R32(c, d ? cf_clamp_index(CFDictionaryGetCount(d)) : 0);
}

BRIDGE(b_CFDictionaryGetCountOfKey)
{
    CFDictionaryRef d = DICT(0);
    const struct cbset *k;
    sides_of(d, &k, NULL);
    int ok = 1;
    const void *key = d ? value_in(k, A(c, 1), &ok) : NULL;
    R32(c, d && ok ? cf_clamp_index(CFDictionaryGetCountOfKey(d, key)) : 0);
}

BRIDGE(b_CFDictionaryGetCountOfValue)
{
    CFDictionaryRef d = DICT(0);
    const struct cbset *v;
    sides_of(d, NULL, &v);
    int ok = 1;
    const void *value = d ? value_in(v, A(c, 1), &ok) : NULL;
    R32(c, d && ok ? cf_clamp_index(CFDictionaryGetCountOfValue(d, value)) : 0);
}

BRIDGE(b_CFDictionaryContainsKey)
{
    CFDictionaryRef d = DICT(0);
    const struct cbset *k;
    sides_of(d, &k, NULL);
    int ok = 1;
    const void *key = d ? value_in(k, A(c, 1), &ok) : NULL;
    RBOOL(c, d && ok && CFDictionaryContainsKey(d, key));
}

BRIDGE(b_CFDictionaryContainsValue)
{
    CFDictionaryRef d = DICT(0);
    const struct cbset *v;
    sides_of(d, NULL, &v);
    int ok = 1;
    const void *value = d ? value_in(v, A(c, 1), &ok) : NULL;
    RBOOL(c, d && ok && CFDictionaryContainsValue(d, value));
}

BRIDGE(b_CFDictionaryGetValue)
{
    CFDictionaryRef d = DICT(0);
    const struct cbset *k, *v;
    sides_of(d, &k, &v);
    int ok = 1;
    const void *key = d ? value_in(k, A(c, 1), &ok) : NULL;
    R32(c, d && ok ? value_out(v, CFDictionaryGetValue(d, key)) : 0);
}

BRIDGE(b_CFDictionaryGetValueIfPresent)
{
    CFDictionaryRef d = DICT(0);
    const struct cbset *k, *v;
    sides_of(d, &k, &v);
    int ok = 1;
    const void *key = d ? value_in(k, A(c, 1), &ok) : NULL;
    const void *value = NULL;
    Boolean found = d && ok && CFDictionaryGetValueIfPresent(d, key, &value);
    if (found && A(c, 2)) gw32(A(c, 2), value_out(v, value));
    RBOOL(c, found);
}

static int whole_number(const void *key)
{
    return key && CFGetTypeID(key) == CFNumberGetTypeID() && !CFNumberIsFloatType(key);
}

static int by_number(const void *x, const void *y)
{
    return (int)CFNumberCompare(*(const void *const *)x, *(const void *const *)y, NULL);
}

/* Programs of Mac OS X 10.4's time count on getting a dictionary whose keys are small whole numbers in the order of these
   numbers. Today's order is mixed from four keys on. */
static int cf_order_number_keys(const void **keys, const void **values, CFIndex n)
{
    for (CFIndex k = 0; k < n; ++k) {
        if (!whole_number(keys[k])) return 0;
    }
    const void **pairs = calloc((size_t)n * 2, sizeof(*pairs));
    if (!pairs) return 0;
    for (CFIndex k = 0; k < n; ++k) pairs[2 * k] = keys[k], pairs[2 * k + 1] = values[k];
    qsort(pairs, (size_t)n, 2 * sizeof(*pairs), by_number);
    for (CFIndex k = 0; k < n; ++k) keys[k] = pairs[2 * k], values[k] = pairs[2 * k + 1];
    free(pairs);
    return 1;
}

CFArrayRef cf_copy_number_keys(CFDictionaryRef d)
{
    const struct cbset *k;
    sides_of(d, &k, NULL);
    CFIndex n = CFDictionaryGetCount(d);
    if (k->mode == M_RAW || n < 2) return NULL;
    const void **keys = calloc((size_t)n * 2, sizeof(*keys));
    if (!keys) return NULL;
    CFDictionaryGetKeysAndValues(d, keys, keys + n);
    CFArrayRef list = cf_order_number_keys(keys, keys + n, n) ? CFArrayCreate(NULL, keys, n, &kCFTypeArrayCallBacks) : NULL;
    free(keys);
    return list;
}

BRIDGE(b_CFDictionaryGetKeysAndValues)
{
    CFDictionaryRef d = DICT(0);
    if (!d) return;
    const struct cbset *k, *v;
    sides_of(d, &k, &v);
    CFIndex n = CFDictionaryGetCount(d);
    if (n <= 0) return;
    const void **keys = calloc((size_t)n, sizeof(*keys));
    const void **values = calloc((size_t)n, sizeof(*values));
    CFDictionaryGetKeysAndValues(d, keys, values);
    if (k->mode == M_CF) cf_order_number_keys(keys, values, n);
    for (CFIndex i = 0; i < n; ++i) {
        if (A(c, 1)) gw32(A(c, 1) + 4 * (uint32_t)i, value_out(k, keys[i]));
        if (A(c, 2)) gw32(A(c, 2) + 4 * (uint32_t)i, value_out(v, values[i]));
    }
    free(keys);
    free(values);
}

BRIDGE(b_CFDictionaryApplyFunction)
{
    CFDictionaryRef d = DICT(0);
    if (!d || !A(c, 1)) return;
    struct applier ap = {A(c, 1), A(c, 2), NULL, NULL};
    sides_of(d, &ap.keys, &ap.values);
    CFArrayRef keys = cf_copy_number_keys(d);
    for (CFIndex k = 0; keys && k < CFArrayGetCount(keys); ++k) {
        const void *key = CFArrayGetValueAtIndex(keys, k), *value;
        if (CFDictionaryGetValueIfPresent(d, key, &value)) dictionary_applier(key, value, &ap);
    }
    if (keys) CFRelease(keys);
    else CFDictionaryApplyFunction(d, dictionary_applier, &ap);
}

typedef void (*dictionary_setter)(CFMutableDictionaryRef, const void *, const void *);

static void set_pair(struct gcall *c, dictionary_setter set)
{
    CFMutableDictionaryRef d = MDICT(0);
    if (!d) return;
    const struct cbset *k, *v;
    sides_of(d, &k, &v);
    int ok = 1;
    const void *key = value_in(k, A(c, 1), &ok);
    const void *value = value_in(v, A(c, 2), &ok);
    if (ok) set(d, key, value);
}

BRIDGE(b_CFDictionaryAddValue) { set_pair(c, CFDictionaryAddValue); }
BRIDGE(b_CFDictionarySetValue) { set_pair(c, CFDictionarySetValue); }
BRIDGE(b_CFDictionaryReplaceValue) { set_pair(c, CFDictionaryReplaceValue); }

BRIDGE(b_CFDictionaryRemoveValue)
{
    CFMutableDictionaryRef d = MDICT(0);
    if (!d) return;
    const struct cbset *k;
    sides_of(d, &k, NULL);
    int ok = 1;
    const void *key = value_in(k, A(c, 1), &ok);
    if (ok) CFDictionaryRemoveValue(d, key);
}

BRIDGE(b_CFDictionaryRemoveAllValues)
{
    CFMutableDictionaryRef d = MDICT(0);
    if (d) CFDictionaryRemoveAllValues(d);
}

#define SET(i) ((CFSetRef)coll_arg(c, i))
#define MSET(i) ((CFMutableSetRef)coll_arg(c, i))

BRIDGE(b_CFSetGetTypeID) { R32(c, (uint32_t)CFSetGetTypeID()); }

static void set_callbacks(const struct created *x, CFSetCallBacks *out)
{
    CFDictionaryKeyCallBacks k;
    host_value_callbacks(&x->values, x->slot, 0, &k);
    out->version = 0;
    out->retain = k.retain;
    out->release = k.release;
    out->copyDescription = k.copyDescription;
    out->equal = k.equal;
    out->hash = k.hash;
}

BRIDGE(b_CFSetCreate)
{
    struct created x;
    prepare(&x, K_SET, A(c, 0), 0, A(c, 3));
    CFSetCallBacks cb;
    set_callbacks(&x, &cb);
    int32_t n = (int32_t)A(c, 2);
    const void **values = values_in(&x.values, A(c, 1), n);
    RGIVE(c, CFSetCreate(x.allocator, values, n > 0 ? n : 0, A(c, 3) || x.slot >= 0 ? &cb : NULL));
    free(values);
}

BRIDGE(b_CFSetCreateMutable)
{
    struct created x;
    prepare(&x, K_SET, A(c, 0), 0, A(c, 2));
    CFSetCallBacks cb;
    set_callbacks(&x, &cb);
    RGIVE(c, CFSetCreateMutable(x.allocator, (int32_t)A(c, 1), A(c, 2) || x.slot >= 0 ? &cb : NULL));
}

BRIDGE(b_CFSetCreateCopy)
{
    CFSetRef s = SET(1);
    RGIVE(c, s ? CFSetCreateCopy(copy_allocator(s, A(c, 0)), s) : NULL);
}

BRIDGE(b_CFSetCreateMutableCopy)
{
    CFSetRef s = SET(2);
    RGIVE(c, s ? CFSetCreateMutableCopy(copy_allocator(s, A(c, 0)), (int32_t)A(c, 1), s) : NULL);
}

BRIDGE(b_CFSetGetCount)
{
    CFSetRef s = SET(0);
    R32(c, s ? cf_clamp_index(CFSetGetCount(s)) : 0);
}

BRIDGE(b_CFSetGetCountOfValue)
{
    CFSetRef s = SET(0);
    const struct cbset *v;
    sides_of(s, NULL, &v);
    int ok = 1;
    const void *value = s ? value_in(v, A(c, 1), &ok) : NULL;
    R32(c, s && ok ? cf_clamp_index(CFSetGetCountOfValue(s, value)) : 0);
}

BRIDGE(b_CFSetContainsValue)
{
    CFSetRef s = SET(0);
    const struct cbset *v;
    sides_of(s, NULL, &v);
    int ok = 1;
    const void *value = s ? value_in(v, A(c, 1), &ok) : NULL;
    RBOOL(c, s && ok && CFSetContainsValue(s, value));
}

BRIDGE(b_CFSetGetValue)
{
    CFSetRef s = SET(0);
    const struct cbset *v;
    sides_of(s, NULL, &v);
    int ok = 1;
    const void *value = s ? value_in(v, A(c, 1), &ok) : NULL;
    R32(c, s && ok ? value_out(v, CFSetGetValue(s, value)) : 0);
}

BRIDGE(b_CFSetGetValueIfPresent)
{
    CFSetRef s = SET(0);
    const struct cbset *v;
    sides_of(s, NULL, &v);
    int ok = 1;
    const void *candidate = s ? value_in(v, A(c, 1), &ok) : NULL;
    const void *value = NULL;
    Boolean found = s && ok && CFSetGetValueIfPresent(s, candidate, &value);
    if (found && A(c, 2)) gw32(A(c, 2), value_out(v, value));
    RBOOL(c, found);
}

BRIDGE(b_CFSetGetValues)
{
    CFSetRef s = SET(0);
    if (!s || !A(c, 1)) return;
    const struct cbset *v;
    sides_of(s, NULL, &v);
    CFIndex n = CFSetGetCount(s);
    if (n <= 0) return;
    const void **values = calloc((size_t)n, sizeof(*values));
    CFSetGetValues(s, values);
    for (CFIndex k = 0; k < n; ++k) gw32(A(c, 1) + 4 * (uint32_t)k, value_out(v, values[k]));
    free(values);
}

BRIDGE(b_CFSetApplyFunction)
{
    CFSetRef s = SET(0);
    if (!s || !A(c, 1)) return;
    struct applier ap = {A(c, 1), A(c, 2), NULL, NULL};
    sides_of(s, NULL, &ap.values);
    CFSetApplyFunction(s, array_applier, &ap);
}

typedef void (*set_setter)(CFMutableSetRef, const void *);

static void set_value(struct gcall *c, set_setter set)
{
    CFMutableSetRef s = MSET(0);
    if (!s) return;
    const struct cbset *v;
    sides_of(s, NULL, &v);
    int ok = 1;
    const void *value = value_in(v, A(c, 1), &ok);
    if (ok) set(s, value);
}

/* a hint for the size to come */
BRIDGE(b_CFSetCapacityHint) { (void)c; }

BRIDGE(b_CFSetAddValue) { set_value(c, CFSetAddValue); }
BRIDGE(b_CFSetReplaceValue) { set_value(c, CFSetReplaceValue); }
BRIDGE(b_CFSetSetValue) { set_value(c, CFSetSetValue); }
BRIDGE(b_CFSetRemoveValue) { set_value(c, CFSetRemoveValue); }

BRIDGE(b_CFSetRemoveAllValues)
{
    CFMutableSetRef s = MSET(0);
    if (s) CFSetRemoveAllValues(s);
}

#define BAG(i) ((CFBagRef)coll_arg(c, i))
#define MBAG(i) ((CFMutableBagRef)coll_arg(c, i))

static void bag_callbacks(const struct created *x, CFBagCallBacks *out)
{
    CFDictionaryKeyCallBacks k;
    host_value_callbacks(&x->values, x->slot, 0, &k);
    out->version = 0;
    out->retain = k.retain;
    out->release = k.release;
    out->copyDescription = k.copyDescription;
    out->equal = k.equal;
    out->hash = k.hash;
}

BRIDGE(b_CFBagCreate)
{
    struct created x;
    prepare(&x, K_BAG, A(c, 0), 0, A(c, 3));
    CFBagCallBacks cb;
    bag_callbacks(&x, &cb);
    int32_t n = (int32_t)A(c, 2);
    const void **values = values_in(&x.values, A(c, 1), n);
    RGIVE(c, CFBagCreate(x.allocator, values, n > 0 ? n : 0, A(c, 3) || x.slot >= 0 ? &cb : NULL));
    free(values);
}

BRIDGE(b_CFBagCreateMutable)
{
    struct created x;
    prepare(&x, K_BAG, A(c, 0), 0, A(c, 2));
    CFBagCallBacks cb;
    bag_callbacks(&x, &cb);
    RGIVE(c, CFBagCreateMutable(x.allocator, (int32_t)A(c, 1), A(c, 2) || x.slot >= 0 ? &cb : NULL));
}

BRIDGE(b_CFBagCreateCopy)
{
    CFBagRef b = BAG(1);
    RGIVE(c, b ? CFBagCreateCopy(copy_allocator(b, A(c, 0)), b) : NULL);
}

BRIDGE(b_CFBagCreateMutableCopy)
{
    CFBagRef b = BAG(2);
    RGIVE(c, b ? CFBagCreateMutableCopy(copy_allocator(b, A(c, 0)), (int32_t)A(c, 1), b) : NULL);
}

static const void *bag_value(struct gcall *c, CFBagRef b, uint32_t w, const struct cbset **v, int *ok)
{
    sides_of(b, NULL, v);
    *ok = 1;
    return b ? value_in(*v, w, ok) : NULL;
}

BRIDGE(b_CFBagGetCountOfValue)
{
    CFBagRef b = BAG(0);
    const struct cbset *v;
    int ok;
    const void *value = bag_value(c, b, A(c, 1), &v, &ok);
    R32(c, b && ok ? cf_clamp_index(CFBagGetCountOfValue(b, value)) : 0);
}

BRIDGE(b_CFBagContainsValue)
{
    CFBagRef b = BAG(0);
    const struct cbset *v;
    int ok;
    const void *value = bag_value(c, b, A(c, 1), &v, &ok);
    RBOOL(c, b && ok && CFBagContainsValue(b, value));
}

BRIDGE(b_CFBagGetValue)
{
    CFBagRef b = BAG(0);
    const struct cbset *v;
    int ok;
    const void *value = bag_value(c, b, A(c, 1), &v, &ok);
    R32(c, b && ok ? value_out(v, CFBagGetValue(b, value)) : 0);
}

BRIDGE(b_CFBagGetValueIfPresent)
{
    CFBagRef b = BAG(0);
    const struct cbset *v;
    int ok;
    const void *candidate = bag_value(c, b, A(c, 1), &v, &ok);
    const void *value = NULL;
    Boolean found = b && ok && CFBagGetValueIfPresent(b, candidate, &value);
    if (found && A(c, 2)) gw32(A(c, 2), value_out(v, value));
    RBOOL(c, found);
}

BRIDGE(b_CFBagGetValues)
{
    CFBagRef b = BAG(0);
    if (!b || !A(c, 1)) return;
    const struct cbset *v;
    sides_of(b, NULL, &v);
    CFIndex n = CFBagGetCount(b);
    if (n <= 0) return;
    const void **values = calloc((size_t)n, sizeof(*values));
    CFBagGetValues(b, values);
    for (CFIndex k = 0; k < n; ++k) gw32(A(c, 1) + 4 * (uint32_t)k, value_out(v, values[k]));
    free(values);
}

BRIDGE(b_CFBagApplyFunction)
{
    CFBagRef b = BAG(0);
    if (!b || !A(c, 1)) return;
    struct applier ap = {A(c, 1), A(c, 2), NULL, NULL};
    sides_of(b, NULL, &ap.values);
    CFBagApplyFunction(b, array_applier, &ap);
}

typedef void (*bag_setter)(CFMutableBagRef, const void *);

static void bag_set(struct gcall *c, bag_setter set)
{
    CFMutableBagRef b = MBAG(0);
    const struct cbset *v;
    int ok;
    const void *value = bag_value(c, b, A(c, 1), &v, &ok);
    if (b && ok) set(b, value);
}

BRIDGE(b_CFBagAddValue) { bag_set(c, CFBagAddValue); }
BRIDGE(b_CFBagReplaceValue) { bag_set(c, CFBagReplaceValue); }
BRIDGE(b_CFBagSetValue) { bag_set(c, CFBagSetValue); }
BRIDGE(b_CFBagRemoveValue) { bag_set(c, CFBagRemoveValue); }

struct heap_order {
    uint32_t function;
    uint32_t info;
    uint32_t retain;
    uint32_t release;
    struct cbset values;
};

static const void *heap_order_retain(const void *info)
{
    struct heap_order *o = (struct heap_order *)info;
    if (o->retain) {
        const uint32_t args[] = {o->info};
        cpu_call(o->retain, args, 1);
    }
    return info;
}

static void heap_order_release(const void *info)
{
    struct heap_order *o = (struct heap_order *)info;
    if (o->release) {
        const uint32_t args[] = {o->info};
        cpu_call(o->release, args, 1);
    }
}

static CFComparisonResult heap_compare(const void *x, const void *y, void *context)
{
    struct heap_order *o = context;
    const uint32_t args[] = {value_out(&o->values, x), value_out(&o->values, y), o->info};
    return (int32_t)(uint32_t)cpu_call(o->function, args, 3);
}

#define HEAP(i) ((CFBinaryHeapRef)coll_arg(c, i))

BRIDGE(b_CFBinaryHeapCreate)
{
    struct created x;
    prepare(&x, K_HEAP, A(c, 0), 0, A(c, 2));
    int32_t capacity = (int32_t)A(c, 1);
    if (!A(c, 2) || A(c, 2) == standard_address("_kCFStringBinaryHeapCallBacks")) {
        RGIVE(c, CFBinaryHeapCreate(x.allocator, capacity, A(c, 2) ? &kCFStringBinaryHeapCallBacks : NULL, NULL));
        return;
    }
    CFDictionaryKeyCallBacks k;
    host_value_callbacks(&x.values, x.slot, 0, &k);
    CFBinaryHeapCallBacks cb = {0, k.retain, k.release, k.copyDescription, NULL};
    struct heap_order *o = NULL;
    CFBinaryHeapCompareContext context = {0};
    if (x.values.guest[CB_EQUAL]) {
        o = calloc(1, sizeof(*o));
        o->function = x.values.guest[CB_EQUAL];
        o->values = x.values;
        uint32_t guest = A(c, 3);
        if (guest) {
            o->info = gr32(guest + 4);
            o->retain = gr32(guest + 8);
            o->release = gr32(guest + 12);
        }
        cb.compare = heap_compare;
        context = (CFBinaryHeapCompareContext){0, o, heap_order_retain, heap_order_release, NULL};
    }
    RGIVE(c, CFBinaryHeapCreate(x.allocator, capacity, &cb, o ? &context : NULL));
}

BRIDGE(b_CFBinaryHeapCreateCopy)
{
    CFBinaryHeapRef h = HEAP(2);
    RGIVE(c, h ? CFBinaryHeapCreateCopy(copy_allocator(h, A(c, 0)), (int32_t)A(c, 1), h) : NULL);
}

static const void *heap_value(CFBinaryHeapRef h, uint32_t w, const struct cbset **v, int *ok)
{
    sides_of(h, NULL, v);
    *ok = 1;
    return h ? value_in(*v, w, ok) : NULL;
}

BRIDGE(b_CFBinaryHeapGetCountOfValue)
{
    CFBinaryHeapRef h = HEAP(0);
    const struct cbset *v;
    int ok;
    const void *value = heap_value(h, A(c, 1), &v, &ok);
    R32(c, h && ok ? cf_clamp_index(CFBinaryHeapGetCountOfValue(h, value)) : 0);
}

BRIDGE(b_CFBinaryHeapContainsValue)
{
    CFBinaryHeapRef h = HEAP(0);
    const struct cbset *v;
    int ok;
    const void *value = heap_value(h, A(c, 1), &v, &ok);
    RBOOL(c, h && ok && CFBinaryHeapContainsValue(h, value));
}

BRIDGE(b_CFBinaryHeapAddValue)
{
    CFBinaryHeapRef h = HEAP(0);
    const struct cbset *v;
    int ok;
    const void *value = heap_value(h, A(c, 1), &v, &ok);
    if (h && ok) CFBinaryHeapAddValue(h, value);
}

BRIDGE(b_CFBinaryHeapGetMinimum)
{
    CFBinaryHeapRef h = HEAP(0);
    if (!h || CFBinaryHeapGetCount(h) <= 0) {
        R32(c, 0);
        return;
    }
    const struct cbset *v;
    sides_of(h, NULL, &v);
    R32(c, value_out(v, CFBinaryHeapGetMinimum(h)));
}

BRIDGE(b_CFBinaryHeapGetMinimumIfPresent)
{
    CFBinaryHeapRef h = HEAP(0);
    const void *value = NULL;
    Boolean found = h && CFBinaryHeapGetMinimumIfPresent(h, &value);
    if (found && A(c, 1)) {
        const struct cbset *v;
        sides_of(h, NULL, &v);
        gw32(A(c, 1), value_out(v, value));
    }
    RBOOL(c, found);
}

BRIDGE(b_CFBinaryHeapGetValues)
{
    CFBinaryHeapRef h = HEAP(0);
    if (!h || !A(c, 1)) return;
    const struct cbset *v;
    sides_of(h, NULL, &v);
    CFIndex n = CFBinaryHeapGetCount(h);
    if (n <= 0) return;
    const void **values = calloc((size_t)n, sizeof(*values));
    CFBinaryHeapGetValues(h, values);
    for (CFIndex k = 0; k < n; ++k) gw32(A(c, 1) + 4 * (uint32_t)k, value_out(v, values[k]));
    free(values);
}

BRIDGE(b_CFBinaryHeapApplyFunction)
{
    CFBinaryHeapRef h = HEAP(0);
    if (!h || !A(c, 1)) return;
    struct applier ap = {A(c, 1), A(c, 2), NULL, NULL};
    sides_of(h, NULL, &ap.values);
    CFBinaryHeapApplyFunction(h, array_applier, &ap);
}

static void init_string_heap(uint32_t a)
{
    gw32(a, 0);
    gw32(a + 4, cf_retain_stub());
    gw32(a + 8, cf_release_stub());
    gw32(a + 12, bridge_lookup("_CFCopyDescription"));
    gw32(a + 16, bridge_lookup("_CFStringCompare"));
}

static void write_callbacks(uint32_t a, int retain_kind, int with_hash)
{
    gw32(a, 0);
    gw32(a + 4, retain_kind == F_COPYSTR ? cf_copy_string_stub() : cf_retain_stub());
    gw32(a + 8, cf_release_stub());
    gw32(a + 12, bridge_lookup("_CFCopyDescription"));
    gw32(a + 16, bridge_lookup("_CFEqual"));
    if (with_hash) gw32(a + 20, bridge_lookup("_CFHash"));
}

static void init_type_array(uint32_t a) { write_callbacks(a, F_CF, 0); }
static void init_type_key(uint32_t a) { write_callbacks(a, F_CF, 1); }
static void init_copy_key(uint32_t a) { write_callbacks(a, F_COPYSTR, 1); }

static const struct bridge_def defs[] = {
    BDATA("_kCFTypeArrayCallBacks", 20, init_type_array),
    BDATA("_kCFTypeDictionaryKeyCallBacks", 24, init_type_key),
    BDATA("_kCFCopyStringDictionaryKeyCallBacks", 24, init_copy_key),
    BDATA("_kCFTypeDictionaryValueCallBacks", 20, init_type_array),
    BDATA("_kCFTypeSetCallBacks", 24, init_type_key),
    BDATA("_kCFCopyStringSetCallBacks", 24, init_copy_key),
    BDATA("_kCFTypeBagCallBacks", 24, init_type_key),
    BDATA("_kCFCopyStringBagCallBacks", 24, init_copy_key),
    BDATA("_kCFStringBinaryHeapCallBacks", 20, init_string_heap),
    BFN("_CFArrayGetTypeID", b_CFArrayGetTypeID),
    BFN("_CFArrayCreate", b_CFArrayCreate),
    BFN("_CFArrayCreateMutable", b_CFArrayCreateMutable),
    BFN("_CFArrayCreateCopy", b_CFArrayCreateCopy),
    BFN("_CFArrayCreateMutableCopy", b_CFArrayCreateMutableCopy),
    BFN("_CFArrayGetCount", b_CFArrayGetCount),
    BFN("_CFArrayGetValueAtIndex", b_CFArrayGetValueAtIndex),
    BFN("_CFArrayGetValues", b_CFArrayGetValues),
    BFN("_CFArrayGetCountOfValue", b_CFArrayGetCountOfValue),
    BFN("_CFArrayContainsValue", b_CFArrayContainsValue),
    BFN("_CFArrayGetFirstIndexOfValue", b_CFArrayGetFirstIndexOfValue),
    BFN("_CFArrayGetLastIndexOfValue", b_CFArrayGetLastIndexOfValue),
    BFN("_CFArrayApplyFunction", b_CFArrayApplyFunction),
    BFN("_CFArrayBSearchValues", b_CFArrayBSearchValues),
    BFN("_CFArraySortValues", b_CFArraySortValues),
    BFN("_CFArrayAppendValue", b_CFArrayAppendValue),
    BFN("_CFArrayInsertValueAtIndex", b_CFArrayInsertValueAtIndex),
    BFN("_CFArraySetValueAtIndex", b_CFArraySetValueAtIndex),
    BFN("_CFArrayRemoveValueAtIndex", b_CFArrayRemoveValueAtIndex),
    BFN("_CFArrayRemoveAllValues", b_CFArrayRemoveAllValues),
    BFN("_CFArrayReplaceValues", b_CFArrayReplaceValues),
    BFN("_CFArrayExchangeValuesAtIndices", b_CFArrayExchangeValuesAtIndices),
    BFN("_CFArrayAppendArray", b_CFArrayAppendArray),
    BFN("_CFDictionaryGetTypeID", b_CFDictionaryGetTypeID),
    BFN("_CFDictionaryCreate", b_CFDictionaryCreate),
    BFN("_CFDictionaryCreateMutable", b_CFDictionaryCreateMutable),
    BFN("_CFDictionaryCreateCopy", b_CFDictionaryCreateCopy),
    BFN("_CFDictionaryCreateMutableCopy", b_CFDictionaryCreateMutableCopy),
    BFN("_CFDictionaryGetCount", b_CFDictionaryGetCount),
    BFN("_CFDictionaryGetCountOfKey", b_CFDictionaryGetCountOfKey),
    BFN("_CFDictionaryGetCountOfValue", b_CFDictionaryGetCountOfValue),
    BFN("_CFDictionaryContainsKey", b_CFDictionaryContainsKey),
    BFN("_CFDictionaryContainsValue", b_CFDictionaryContainsValue),
    BFN("_CFDictionaryGetValue", b_CFDictionaryGetValue),
    BFN("_CFDictionaryGetValueIfPresent", b_CFDictionaryGetValueIfPresent),
    BFN("_CFDictionaryGetKeysAndValues", b_CFDictionaryGetKeysAndValues),
    BFN("_CFDictionaryApplyFunction", b_CFDictionaryApplyFunction),
    BFN("_CFDictionaryAddValue", b_CFDictionaryAddValue),
    BFN("_CFDictionarySetValue", b_CFDictionarySetValue),
    BFN("_CFDictionaryReplaceValue", b_CFDictionaryReplaceValue),
    BFN("_CFDictionaryRemoveValue", b_CFDictionaryRemoveValue),
    BFN("_CFDictionaryRemoveAllValues", b_CFDictionaryRemoveAllValues),
    BFN("_CFSetGetTypeID", b_CFSetGetTypeID),
    BFN("_CFSetCreate", b_CFSetCreate),
    BFN("_CFSetCreateMutable", b_CFSetCreateMutable),
    BFN("_CFSetCreateCopy", b_CFSetCreateCopy),
    BFN("_CFSetCreateMutableCopy", b_CFSetCreateMutableCopy),
    BFN("_CFSetGetCount", b_CFSetGetCount),
    BFN("_CFSetGetCountOfValue", b_CFSetGetCountOfValue),
    BFN("_CFSetContainsValue", b_CFSetContainsValue),
    BFN("_CFSetGetValue", b_CFSetGetValue),
    BFN("_CFSetGetValueIfPresent", b_CFSetGetValueIfPresent),
    BFN("_CFSetGetValues", b_CFSetGetValues),
    BFN("_CFSetApplyFunction", b_CFSetApplyFunction),
    BFN("_CFSetAddValue", b_CFSetAddValue),
    BFN("__CFSetSetCapacity", b_CFSetCapacityHint),
    BFN("_CFSetReplaceValue", b_CFSetReplaceValue),
    BFN("_CFSetSetValue", b_CFSetSetValue),
    BFN("_CFSetRemoveValue", b_CFSetRemoveValue),
    BFN("_CFSetRemoveAllValues", b_CFSetRemoveAllValues),
    BFN("_CFBagCreate", b_CFBagCreate),
    BFN("_CFBagCreateMutable", b_CFBagCreateMutable),
    BFN("_CFBagCreateCopy", b_CFBagCreateCopy),
    BFN("_CFBagCreateMutableCopy", b_CFBagCreateMutableCopy),
    BFN("_CFBagGetCountOfValue", b_CFBagGetCountOfValue),
    BFN("_CFBagContainsValue", b_CFBagContainsValue),
    BFN("_CFBagGetValue", b_CFBagGetValue),
    BFN("_CFBagGetValueIfPresent", b_CFBagGetValueIfPresent),
    BFN("_CFBagGetValues", b_CFBagGetValues),
    BFN("_CFBagApplyFunction", b_CFBagApplyFunction),
    BFN("_CFBagAddValue", b_CFBagAddValue),
    BFN("_CFBagReplaceValue", b_CFBagReplaceValue),
    BFN("_CFBagSetValue", b_CFBagSetValue),
    BFN("_CFBagRemoveValue", b_CFBagRemoveValue),
    BFN("_CFBinaryHeapCreate", b_CFBinaryHeapCreate),
    BFN("_CFBinaryHeapCreateCopy", b_CFBinaryHeapCreateCopy),
    BFN("_CFBinaryHeapGetCountOfValue", b_CFBinaryHeapGetCountOfValue),
    BFN("_CFBinaryHeapContainsValue", b_CFBinaryHeapContainsValue),
    BFN("_CFBinaryHeapAddValue", b_CFBinaryHeapAddValue),
    BFN("_CFBinaryHeapGetMinimum", b_CFBinaryHeapGetMinimum),
    BFN("_CFBinaryHeapGetMinimumIfPresent", b_CFBinaryHeapGetMinimumIfPresent),
    BFN("_CFBinaryHeapGetValues", b_CFBinaryHeapGetValues),
    BFN("_CFBinaryHeapApplyFunction", b_CFBinaryHeapApplyFunction),
};

void cf_collections_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
