#include "cf.h"
#include "hid_pads.h"
#include "fixedmap.h"
#include "rlock.h"
#include "../loader/loader.h"
#include "../log.h"

#include <objc/runtime.h>
#include <pthread.h>
#include <stdlib.h>

struct pmap {
    uintptr_t *keys;
    void **values;
    uint32_t capacity;
    uint32_t count;
};

static uint32_t pmap_hash(uintptr_t key)
{
    uint64_t v = (uint64_t)key;
    v ^= v >> 33;
    v *= 0xff51afd7ed558ccdull;
    v ^= v >> 33;
    return (uint32_t)v;
}

static void *pmap_get(const struct pmap *m, uintptr_t key)
{
    if (!m->capacity) return NULL;
    uint32_t mask = m->capacity - 1;
    for (uint32_t h = pmap_hash(key) & mask; m->keys[h]; h = (h + 1) & mask) {
        if (m->keys[h] == key) return m->values[h];
    }
    return NULL;
}

static void pmap_put(struct pmap *m, uintptr_t key, void *value)
{
    if ((m->count + 1) * 2 > m->capacity) {
        uint32_t capacity = m->capacity ? m->capacity * 2 : 1024;
        uintptr_t *keys = calloc(capacity, sizeof(*keys));
        void **values = calloc(capacity, sizeof(*values));
        if (!keys || !values) s32_fatal("out of memory in the CoreFoundation bridge");
        for (uint32_t k = 0; k < m->capacity; ++k) {
            if (!m->keys[k]) continue;
            uint32_t h = pmap_hash(m->keys[k]) & (capacity - 1);
            while (keys[h]) h = (h + 1) & (capacity - 1);
            keys[h] = m->keys[k];
            values[h] = m->values[k];
        }
        free(m->keys);
        free(m->values);
        m->keys = keys;
        m->values = values;
        m->capacity = capacity;
    }
    uint32_t mask = m->capacity - 1;
    uint32_t h = pmap_hash(key) & mask;
    while (m->keys[h] && m->keys[h] != key) h = (h + 1) & mask;
    if (!m->keys[h]) ++m->count;
    m->keys[h] = key;
    m->values[h] = value;
}

static void *pmap_remove(struct pmap *m, uintptr_t key)
{
    if (!m->capacity) return NULL;
    uint32_t mask = m->capacity - 1;
    uint32_t h = pmap_hash(key) & mask;
    while (m->keys[h] && m->keys[h] != key) h = (h + 1) & mask;
    if (!m->keys[h]) return NULL;
    void *value = m->values[h];
    m->keys[h] = 0;
    m->values[h] = NULL;
    --m->count;
    for (uint32_t next = (h + 1) & mask; m->keys[next]; next = (next + 1) & mask) {
        uintptr_t k = m->keys[next];
        void *v = m->values[next];
        m->keys[next] = 0;
        m->values[next] = NULL;
        uint32_t target = pmap_hash(k) & mask;
        while (m->keys[target]) target = (target + 1) & mask;
        m->keys[target] = k;
        m->values[target] = v;
    }
    return value;
}

static void *ga_allocate(CFIndex size, CFOptionFlags hint, void *info)
{
    uint32_t p = gmalloc(size > 0 ? (size_t)size : 1);
    return p ? g2h(p) : NULL;
}

static void *ga_reallocate(void *ptr, CFIndex size, CFOptionFlags hint, void *info)
{
    if (ptr && !h_in_guest(ptr)) return NULL;
    uint32_t p = grealloc(h2g(ptr), size > 0 ? (size_t)size : 1);
    return p ? g2h(p) : NULL;
}

static void ga_deallocate(void *ptr, void *info)
{
    if (ptr && h_in_guest(ptr)) gfree(h2g(ptr));
}

static CFStringRef ga_describe(const void *info)
{
    return CFRetain(CFSTR("32Silicon guest heap"));
}

static CFAllocatorRef guest_heap;
static pthread_once_t guest_heap_once = PTHREAD_ONCE_INIT;

static void make_guest_heap(void)
{
    CFAllocatorContext context = {0, NULL, NULL, NULL, ga_describe, ga_allocate, ga_reallocate, ga_deallocate, NULL};
    guest_heap = CFAllocatorCreate(kCFAllocatorSystemDefault, &context);
}

CFAllocatorRef cf_guest_allocator(void)
{
    pthread_once(&guest_heap_once, make_guest_heap);
    return guest_heap;
}

struct guest_allocator {
    uint32_t context[9];
    CFAllocatorRef host;
};

enum { GA_VERSION, GA_INFO, GA_RETAIN, GA_RELEASE, GA_DESCRIBE, GA_ALLOCATE, GA_REALLOCATE, GA_DEALLOCATE, GA_PREFERRED };

static void *gua_allocate(CFIndex size, CFOptionFlags hint, void *info)
{
    struct guest_allocator *g = info;
    if (!g->context[GA_ALLOCATE]) return NULL;
    const uint32_t args[] = {(uint32_t)size, (uint32_t)hint, g->context[GA_INFO]};
    uint32_t p = (uint32_t)cpu_call(g->context[GA_ALLOCATE], args, 3);
    return gp(p);
}

static void *gua_reallocate(void *ptr, CFIndex size, CFOptionFlags hint, void *info)
{
    struct guest_allocator *g = info;
    if (!g->context[GA_REALLOCATE]) return NULL;
    const uint32_t args[] = {h2g(ptr), (uint32_t)size, (uint32_t)hint, g->context[GA_INFO]};
    uint32_t p = (uint32_t)cpu_call(g->context[GA_REALLOCATE], args, 4);
    return gp(p);
}

static void gua_deallocate(void *ptr, void *info)
{
    struct guest_allocator *g = info;
    if (!g->context[GA_DEALLOCATE] || !ptr) return;
    const uint32_t args[] = {h2g(ptr), g->context[GA_INFO]};
    cpu_call(g->context[GA_DEALLOCATE], args, 2);
}

static CFIndex gua_preferred(CFIndex size, CFOptionFlags hint, void *info)
{
    struct guest_allocator *g = info;
    if (!g->context[GA_PREFERRED]) return size;
    const uint32_t args[] = {(uint32_t)size, (uint32_t)hint, g->context[GA_INFO]};
    return (int32_t)cpu_call(g->context[GA_PREFERRED], args, 3);
}

static void gua_release(const void *info)
{
    const struct guest_allocator *g = info;
    if (g->context[GA_RELEASE]) {
        const uint32_t args[] = {g->context[GA_INFO]};
        cpu_call(g->context[GA_RELEASE], args, 1);
    }
    free((void *)g);
}

static struct guest_allocator *guest_allocator_record(CFAllocatorRef host)
{
    if (!host) return NULL;
    CFAllocatorContext context = {0};
    CFAllocatorGetContext(host, &context);
    return context.allocate == gua_allocate ? context.info : NULL;
}

static uint32_t allocator_cells[6];
enum { AC_SYSTEM, AC_MALLOC, AC_ZONE, AC_NULL };

uint32_t cf_system_allocator_guest(void)
{
    if (!allocator_cells[AC_SYSTEM]) allocator_cells[AC_SYSTEM] = s32_cf_to_guest(kCFAllocatorSystemDefault);
    return allocator_cells[AC_SYSTEM];
}

static CFAllocatorRef host_allocator_of(uint32_t guest)
{
    if (!guest) return NULL;
    if (guest == CF_GUEST_ALLOCATOR_USE_CONTEXT) return kCFAllocatorUseContext;
    return (CFAllocatorRef)handle_host(guest);
}

static __thread CFAllocatorRef thread_default;

CFAllocatorRef cf_allocator_in(uint32_t guest)
{
    CFAllocatorRef host = host_allocator_of(guest);
    if (!host && thread_default) return thread_default;
    if (!host || host == kCFAllocatorSystemDefault || host == kCFAllocatorMalloc ||
        host == kCFAllocatorMallocZone || host == kCFAllocatorDefault || host == kCFAllocatorUseContext)
        return cf_guest_allocator();
    if (host == kCFAllocatorNull) return kCFAllocatorNull;
    if (guest_allocator_record(host)) return host;
    return cf_guest_allocator();
}

CFAllocatorRef cf_deallocator_in(uint32_t guest)
{
    CFAllocatorRef host = host_allocator_of(guest);
    if (!host && thread_default) return thread_default;
    if (host == kCFAllocatorNull) return kCFAllocatorNull;
    if (host && guest_allocator_record(host)) return host;
    return cf_guest_allocator();
}

uint32_t cf_allocator_out(CFAllocatorRef host)
{
    if (!host || host == cf_guest_allocator() || host == kCFAllocatorSystemDefault || host == kCFAllocatorMalloc)
        return cf_system_allocator_guest();
    if (guest_allocator_record(host)) return s32_cf_to_guest(host);
    CFAllocatorContext context = {0};
    CFAllocatorGetContext(host, &context);
    if (context.allocate == ga_allocate) return cf_system_allocator_guest();
    if (host == kCFAllocatorNull) return s32_cf_to_guest(kCFAllocatorNull);
    return cf_system_allocator_guest();
}

struct copy {
    struct copy *next;
    uint32_t kind;
    uint32_t guest;
    uint32_t size;
};

struct pending {
    struct pending *next;
    uint32_t guest;
    CFAllocatorRef deallocator;
};

struct extra {
    const void *object;
    uint32_t handle;
    uint32_t constant;
    int immortal;
    int watched;
    struct copy *copies;
    struct pending *frees;
};

static struct s32_rlock lock = S32_RLOCK_INIT;
static struct pmap extras;
static struct pmap constants;
FIXED_MAP(fixed_constants, 14);
FIXED_MAP(fixed_host_constants, 14);
static int host_constants_overflowed;
static char watch_key;
static CFAllocatorRef watch_allocator;

int cf_is_tagged(const void *p)
{
#if defined(__arm64__) || defined(__aarch64__)
    return (intptr_t)p < 0;
#else
    return ((uintptr_t)p & 1) != 0;
#endif
}

static void release_extra(struct extra *x)
{
    if (x->handle && handle_host(x->handle) == x->object) handle_drop(x->handle);
    for (struct copy *k = x->copies, *next; k; k = next) {
        next = k->next;
        gfree(k->guest);
        free(k);
    }
    for (struct pending *p = x->frees, *next; p; p = next) {
        next = p->next;
        if (p->deallocator != kCFAllocatorNull) CFAllocatorDeallocate(p->deallocator, g2h(p->guest));
        if (p->deallocator) CFRelease(p->deallocator);
        free(p);
    }
    free(x);
}

void cf_note_dying(const void *object)
{
    s32_rlock_lock(&lock);
    struct extra *x = pmap_remove(&extras, (uintptr_t)object);
    s32_rlock_unlock(&lock);
    if (x) release_extra(x);
}

static void watcher_deallocate(void *ptr, void *info)
{
    const void *object = *(const void **)ptr;
    free(ptr);
    cf_note_dying(object);
}

static void make_watch_allocator(void)
{
    CFAllocatorContext context = {0};
    context.deallocate = watcher_deallocate;
    watch_allocator = CFAllocatorCreate(kCFAllocatorSystemDefault, &context);
}

static int mortal(const void *object)
{
    return !cf_is_tagged(object) && CFGetRetainCount(object) < INT32_MAX;
}

static void attach_watcher(const void *object)
{
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, make_watch_allocator);
    const void **cell = malloc(sizeof(*cell));
    if (!cell) return;
    *cell = object;
    CFDataRef watcher = CFDataCreateWithBytesNoCopy(kCFAllocatorSystemDefault, (const UInt8 *)cell, sizeof(*cell),
                                                     watch_allocator);
    objc_setAssociatedObject((id)(uintptr_t)object, &watch_key, (id)(uintptr_t)watcher,
                             OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    CFRelease(watcher);
}

static struct extra *extra_locked(const void *object, int *created)
{
    struct extra *x = pmap_get(&extras, (uintptr_t)object);
    if (x) return x;
    x = calloc(1, sizeof(*x));
    if (!x) s32_fatal("out of memory in the CoreFoundation bridge");
    x->object = object;
    pmap_put(&extras, (uintptr_t)object, x);
    if (created) *created = 1;
    return x;
}

static void ensure_watched(const void *object)
{
    int created = 0;
    s32_rlock_lock(&lock);
    struct extra *x = extra_locked(object, &created);
    int attach = !x->watched && !x->immortal && !x->constant;
    if (attach) x->watched = 1;
    s32_rlock_unlock(&lock);
    if (attach) {
        if (mortal(object)) attach_watcher(object);
        else {
            s32_rlock_lock(&lock);
            x->immortal = 1;
            s32_rlock_unlock(&lock);
        }
    }
}

uint32_t s32_cf_to_guest(const void *object)
{
    if (!object) return 0;
    uint64_t constant;
    if (fixed_get(&fixed_host_constants, (uintptr_t)object, &constant)) return (uint32_t)constant;
    s32_rlock_lock(&lock);
    struct extra *x = pmap_get(&extras, (uintptr_t)object);
    if (x) {
        if (x->constant) {
            uint32_t g = x->constant;
            s32_rlock_unlock(&lock);
            return g;
        }
        if ((x->watched || x->immortal) && x->handle && handle_host(x->handle) == object) {
            uint32_t h = x->handle;
            s32_rlock_unlock(&lock);
            return h;
        }
    }
    s32_rlock_unlock(&lock);
    if (cf_is_tagged(object)) return handle_for(object);
    uint32_t h = handle_for(object);
    ensure_watched(object);
    s32_rlock_lock(&lock);
    x = pmap_get(&extras, (uintptr_t)object);
    if (x) x->handle = h;
    s32_rlock_unlock(&lock);
    return h;
}

const void *cf_settle(const void *object)
{
    if (!object || !cf_is_tagged(object) || CFGetTypeID(object) != CFStringGetTypeID()) return object;
    CFAllocatorRef heap = cf_guest_allocator();
    CFIndex n = CFStringGetLength(object);
    UniChar *chars = CFAllocatorAllocate(heap, (n > 0 ? n : 1) * (CFIndex)sizeof(UniChar), 0);
    if (!chars) return object;
    CFStringGetCharacters(object, CFRangeMake(0, n), chars);
    CFStringRef settled = CFStringCreateWithCharactersNoCopy(heap, chars, n, heap);
    if (!settled) {
        CFAllocatorDeallocate(heap, chars);
        return object;
    }
    CFRelease(object);
    return settled;
}

uint32_t cf_give(const void *object)
{
    return s32_cf_to_guest(cf_settle(object));
}

void cf_make_immortal(const void *host)
{
    if (!host) return;
    s32_rlock_lock(&lock);
    struct extra *x = extra_locked(host, NULL);
    const int first = !x->immortal;
    x->immortal = 1;
    s32_rlock_unlock(&lock);
    for (int k = 0; first && k < 1000; ++k) CFRetain(host); /* for a program that sends it release */
}

int cf_is_immortal(const void *host)
{
    uint64_t constant;
    if (fixed_get(&fixed_host_constants, (uintptr_t)host, &constant)) return 1;
    s32_rlock_lock(&lock);
    struct extra *x = pmap_get(&extras, (uintptr_t)host);
    int result = x && (x->immortal || x->constant);
    s32_rlock_unlock(&lock);
    return result;
}

uint32_t cf_constant_for_host(const void *host)
{
    uint64_t constant;
    if (fixed_get(&fixed_host_constants, (uintptr_t)host, &constant)) return (uint32_t)constant;
    if (!__atomic_load_n(&host_constants_overflowed, __ATOMIC_ACQUIRE)) return 0;
    s32_rlock_lock(&lock);
    struct extra *x = pmap_get(&extras, (uintptr_t)host);
    uint32_t g = x ? x->constant : 0;
    s32_rlock_unlock(&lock);
    return g;
}

uint32_t cf_guest_copy(const void *object, uint32_t kind, const void *bytes, uint32_t size)
{
    s32_rlock_lock(&lock);
    struct extra *x = extra_locked(object, NULL);
    struct copy **link = &x->copies;
    for (struct copy *k = x->copies; k; link = &k->next, k = k->next) {
        if (k->kind != kind) continue;
        if (k->size == size && !memcmp(g2h(k->guest), bytes, size)) {
            uint32_t g = k->guest;
            s32_rlock_unlock(&lock);
            return g;
        }
        *link = k->next;
        gfree(k->guest);
        free(k);
        break;
    }
    struct copy *k = malloc(sizeof(*k));
    uint32_t g = gmalloc(size ? size : 1);
    if (!k || !g) s32_fatal("out of memory copying a CoreFoundation buffer for the guest");
    memcpy(g2h(g), bytes, size);
    k->kind = kind;
    k->guest = g;
    k->size = size;
    k->next = x->copies;
    x->copies = k;
    int watch = !x->watched && !x->immortal && !x->constant;
    if (watch) x->watched = 1;
    s32_rlock_unlock(&lock);
    if (watch) {
        if (mortal(object)) attach_watcher(object);
        else cf_make_immortal(object);
    }
    return g;
}

void cf_free_with_object(const void *object, uint32_t guest_pointer, CFAllocatorRef deallocator)
{
    if (!guest_pointer || deallocator == kCFAllocatorNull) return;
    struct pending *p = malloc(sizeof(*p));
    if (!p) return;
    p->guest = guest_pointer;
    p->deallocator = deallocator ? CFRetain(deallocator) : NULL;
    s32_rlock_lock(&lock);
    struct extra *x = extra_locked(object, NULL);
    p->next = x->frees;
    x->frees = p;
    int watch = !x->watched && !x->immortal && !x->constant;
    if (watch) x->watched = 1;
    s32_rlock_unlock(&lock);
    if (watch && mortal(object)) attach_watcher(object);
}

struct constant {
    CFStringRef host;
    uint32_t bytes;
    uint32_t length;
    int unicode;
};

/* What a compiler makes of a constant string. Nobody counts who holds it, so a program may release it as often as it likes. */
struct laid_out {
    const void *isa;
    uint64_t flags;
    const void *text;
    long length;
};

extern const int __CFConstantStringClassReference[];

static CFStringRef lay_out(const void *text, size_t count, int wide)
{
    const size_t size = count * (wide ? 2 : 1);
    struct laid_out *s = calloc(1, sizeof(*s) + size + 2);
    if (!s) s32_fatal("out of memory in the CoreFoundation bridge");
    *s = (struct laid_out){__CFConstantStringClassReference, wide ? 0x7d0 : 0x7c8, s + 1, (long)count};
    if (size) memcpy(s + 1, text, size);
    return (CFStringRef)s;
}

CFStringRef cf_lasting_string(CFStringRef text)
{
    const CFIndex count = CFStringGetLength(text);
    UniChar *wide = malloc((size_t)count * 2 + 2);
    if (!wide) s32_fatal("out of memory in the CoreFoundation bridge");
    CFStringGetCharacters(text, CFRangeMake(0, count), wide);
    CFIndex plain = 0;
    while (plain < count && wide[plain] < 0x80) ++plain;
    if (plain == count)
        for (CFIndex k = 0; k < count; ++k) ((char *)wide)[k] = (char)wide[k];
    CFStringRef made = lay_out(wide, (size_t)count, plain < count);
    free(wide);
    return made;
}

static CFStringRef make_constant_string(uint32_t bytes, uint32_t length, int unicode)
{
    if (!length) return lay_out(NULL, 0, 0);
    if (!gmem_is_mapped(bytes, unicode ? length * 2 : length)) return NULL;
    if (unicode) return lay_out(g2h(bytes), length, 1);
    CFStringRef s = CFStringCreateWithBytes(kCFAllocatorSystemDefault, g2h(bytes), (CFIndex)length,
                                            kCFStringEncodingUTF8, false);
    if (!s) s = CFStringCreateWithBytes(kCFAllocatorSystemDefault, g2h(bytes), (CFIndex)length,
                                        kCFStringEncodingMacRoman, false);
    if (!s) return NULL;
    CFStringRef made = cf_lasting_string(s);
    CFRelease(s);
    return made;
}

static int constant_layout(uint32_t value, uint32_t *bytes, uint32_t *length, int *unicode)
{
    struct gimage *image = loader_image_at(value);
    if (!image) return 0;
    for (unsigned k = 0; k < image->nsections; ++k) {
        const struct gsection *s = &image->sections[k];
        if (value < s->addr || value >= s->addr + s->size) continue;
        if (!strcmp(s->sectname, "__cfstring")) {
            if ((value - s->addr) % 16 || value + 16 > s->addr + s->size) return 0;
            uint32_t flags = gr32(value + 4);
            *unicode = (flags & 0x10) != 0;
            *bytes = gr32(value + 8);
            *length = gr32(value + 12);
            return 1;
        }
        if (!strcmp(s->segname, "__OBJC") && !strcmp(s->sectname, "__cstring_object")) {
            if ((value - s->addr) % 12 || value + 12 > s->addr + s->size) return 0;
            *unicode = 0;
            *bytes = gr32(value + 4);
            *length = gr32(value + 8);
            return 1;
        }
        return 0;
    }
    return 0;
}

static struct constant *constant_entry(uint32_t value)
{
    uint64_t found;
    if (fixed_get(&fixed_constants, value, &found)) return (struct constant *)(uintptr_t)found;
    s32_rlock_lock(&lock);
    struct constant *k = pmap_get(&constants, value);
    if (k) fixed_put(&fixed_constants, value, (uintptr_t)k);
    s32_rlock_unlock(&lock);
    if (k) return k;
    uint32_t bytes = 0, length = 0;
    int unicode = 0;
    if (!constant_layout(value, &bytes, &length, &unicode)) return NULL;
    CFStringRef host = make_constant_string(bytes, length, unicode);
    if (!host) return NULL;
    s32_rlock_lock(&lock);
    k = pmap_get(&constants, value);
    if (k) {
        s32_rlock_unlock(&lock);
        free((void *)host);
        return k;
    }
    k = malloc(sizeof(*k));
    if (!k) s32_fatal("out of memory in the CoreFoundation bridge");
    k->host = host;
    k->bytes = bytes;
    k->length = length;
    k->unicode = unicode;
    pmap_put(&constants, value, k);
    fixed_put(&fixed_constants, value, (uintptr_t)k);
    struct extra *x = extra_locked(host, NULL);
    if (!x->constant) {
        x->constant = value;
        if (!fixed_put(&fixed_host_constants, (uintptr_t)host, value))
            __atomic_store_n(&host_constants_overflowed, 1, __ATOMIC_RELEASE);
    }
    x->immortal = 1;
    s32_rlock_unlock(&lock);
    return k;
}

uint32_t cf_constant_string_bytes(uint32_t guest, int *unicode, uint32_t *length)
{
    struct constant *k = constant_entry(guest);
    if (!k) return 0;
    if (unicode) *unicode = k->unicode;
    if (length) *length = k->length;
    return k->bytes;
}

__attribute__((weak)) const void *s32_guest_object_host(uint32_t value)
{
    (void)value;
    return NULL;
}

__attribute__((weak)) CFStringRef s32_guest_object_description(uint32_t value)
{
    (void)value;
    return NULL;
}

__attribute__((weak)) CFStringRef s32_guest_object_formatted(uint32_t value, const void *locale)
{
    (void)value, (void)locale;
    return NULL;
}

const void *s32_cf_from_guest(uint32_t value)
{
    if (!value) return NULL;
    void *host = handle_host(value);
    if (host) return host;
    struct constant *k = constant_entry(value);
    if (k) return k->host;
    return s32_guest_object_host(value);
}

CFRange cf_checked_range(struct gcall *c, unsigned i, CFIndex length)
{
    CFRange r = ARANGE(c, i);
    if (r.location >= 0 && r.length >= 0 && r.location <= length && r.length <= length - r.location) return r;
    static uint32_t told;
    if (told != c->ret || s32_verbose) {
        uint32_t offset = 0;
        const char *caller = loader_symbol_for(c->ret, &offset);
        s32_warn("%s: range {%ld, %ld} is outside 0..%ld (from %s+0x%x); clamping", bridge_current_name(c), (long)r.location,
                 (long)r.length, (long)length, caller ? caller : "?", offset);
        told = c->ret;
    }
    if (r.location < 0) r.location = 0;
    if (r.location > length) r.location = length;
    if (r.length < 0) r.length = 0;
    if (r.length > length - r.location) r.length = length - r.location;
    return r;
}

static const void *need(struct gcall *c, unsigned i)
{
    const void *object = CFA(c, i);
    if (!object) {
        uint32_t offset = 0;
        const char *caller = loader_symbol_for(c->ret, &offset);
        s32_warn("%s: argument %u (0x%08x) is not a CoreFoundation object (from %s+0x%x)", bridge_current_name(c), i,
                 A(c, i), caller ? caller : "?", offset);
    }
    return object;
}

BRIDGE(b_CFRetain)
{
    const void *host = handle_host(A(c, 0));
    const struct handle_class *cls = host && !cf_is_immortal(host) && handle_is_opaque(A(c, 0)) ? handle_class_of(A(c, 0)) : NULL;
    if (cls) cls->count(A(c, 0), 1);
    if (host && !cf_is_immortal(host) && !handle_is_opaque(A(c, 0))) CFRetain(host);
    R32(c, A(c, 0));
}

BRIDGE(b_CFRelease)
{
    const void *host = handle_host(A(c, 0));
    if (!host) {
        if (!A(c, 0)) s32_warn("CFRelease(NULL) called from 0x%08x", c->ret);
        return;
    }
    if (cf_is_immortal(host)) return;
    if (!handle_is_opaque(A(c, 0))) {
        cf_bundle_releasing(host);
        CFRelease(host);
        if (__atomic_load_n(&pads_managers, __ATOMIC_RELAXED)) pads_manager_released(host);
        return;
    }
    const struct handle_class *cls = handle_class_of(A(c, 0));
    if (cls) cls->count(A(c, 0), -1);
}

BRIDGE(b_CFMakeCollectable) { R32(c, A(c, 0)); }

BRIDGE(b_CFGetRetainCount)
{
    const void *host = handle_host(A(c, 0));
    if (!host) {
        R32(c, A(c, 0) ? INT32_MAX : 0);
        return;
    }
    const struct handle_class *cls = handle_class_of(A(c, 0));
    if (cls && handle_is_opaque(A(c, 0))) {
        R32(c, (uint32_t)cls->count(A(c, 0), 0));
        return;
    }
    R32(c, cf_is_immortal(host) ? INT32_MAX : cf_clamp_index(CFGetRetainCount(host)));
}

__attribute__((weak)) uint32_t s32_guest_type_id(const void *host)
{
    (void)host;
    return 0;
}

BRIDGE(b_CFGetTypeID)
{
    const struct handle_class *cls = handle_class_of(A(c, 0));
    if (cls && handle_is_opaque(A(c, 0))) {
        R32(c, cls->type);
        return;
    }
    const void *o = need(c, 0);
    uint32_t special = o ? s32_guest_type_id(o) : 0;
    R32(c, special ? special : o ? (uint32_t)CFGetTypeID(o) : 0);
}

BRIDGE(b_CFCopyTypeIDDescription) { RGIVE(c, CFCopyTypeIDDescription(A(c, 0))); }

BRIDGE(b_CFEqual)
{
    const void *a = CFA(c, 0), *b = CFA(c, 1);
    if (A(c, 0) == A(c, 1)) RBOOL(c, 1);
    else if (handle_class_of(A(c, 0)) || handle_class_of(A(c, 1))) RBOOL(c, 0);
    else RBOOL(c, a && b && CFEqual(a, b));
}

BRIDGE(b_CFHash)
{
    const void *o = CFA(c, 0);
    R32(c, o && !handle_class_of(A(c, 0)) ? (uint32_t)CFHash(o) : A(c, 0));
}

BRIDGE(b_CFCopyDescription)
{
    const void *o = CFA(c, 0);
    if (!o && A(c, 0)) {
        CFStringRef d = s32_guest_object_description(A(c, 0));
        if (!d) d = CFStringCreateWithFormat(cf_guest_allocator(), NULL, CFSTR("<guest object 0x%08x>"), A(c, 0));
        RGIVE(c, d);
        return;
    }
    RGIVE(c, o ? CFCopyDescription(o) : NULL);
}

BRIDGE(b_CFShow)
{
    const void *o = CFA(c, 0);
    fflush(stdout);
    if (o) CFShow(o);
    else if (!A(c, 0)) fprintf(stderr, "(null)\n");
    else fprintf(stderr, "<guest object 0x%08x>\n", A(c, 0));
    fflush(stderr);
}

BRIDGE(b_CFGetAllocator)
{
    const void *o = need(c, 0);
    R32(c, o ? cf_allocator_out(CFGetAllocator(o)) : 0);
}

BRIDGE(b_CFAllocatorGetDefault) { R32(c, cf_allocator_out(thread_default)); }

BRIDGE(b_CFAllocatorSetDefault)
{
    CFAllocatorRef host = A(c, 0) ? host_allocator_of(A(c, 0)) : NULL;
    if (!host || host == kCFAllocatorUseContext) return;
    thread_default = guest_allocator_record(host) || host == kCFAllocatorNull ? CFRetain(host) : NULL;
}

BRIDGE(b_CFAllocatorGetTypeID) { R32(c, (uint32_t)CFAllocatorGetTypeID()); }

static uint32_t guest_allocate(uint32_t allocator, uint32_t size, uint32_t hint)
{
    CFAllocatorRef host = cf_allocator_in(allocator);
    if (host == kCFAllocatorNull || (int32_t)size <= 0) return 0;
    if (host == cf_guest_allocator()) return gmalloc(size);
    return h2g(CFAllocatorAllocate(host, (int32_t)size, hint));
}

BRIDGE(b_CFAllocatorAllocate) { R32(c, guest_allocate(A(c, 0), A(c, 1), A(c, 2))); }

BRIDGE(b_CFAllocatorReallocate)
{
    CFAllocatorRef host = cf_allocator_in(A(c, 0));
    uint32_t ptr = A(c, 1);
    int32_t size = (int32_t)A(c, 2);
    if (host == kCFAllocatorNull) {
        R32(c, 0);
        return;
    }
    if (!ptr) {
        R32(c, guest_allocate(A(c, 0), (uint32_t)size, A(c, 3)));
        return;
    }
    if (size <= 0) {
        if (host == cf_guest_allocator()) gfree(ptr);
        else CFAllocatorDeallocate(host, g2h(ptr));
        R32(c, 0);
        return;
    }
    if (host == cf_guest_allocator()) R32(c, grealloc(ptr, (size_t)size));
    else R32(c, h2g(CFAllocatorReallocate(host, g2h(ptr), size, A(c, 3))));
}

BRIDGE(b_CFAllocatorDeallocate)
{
    CFAllocatorRef host = cf_allocator_in(A(c, 0));
    if (!A(c, 1) || host == kCFAllocatorNull) return;
    if (host == cf_guest_allocator()) gfree(A(c, 1));
    else CFAllocatorDeallocate(host, g2h(A(c, 1)));
}

BRIDGE(b_CFAllocatorGetPreferredSizeForSize)
{
    CFAllocatorRef host = cf_allocator_in(A(c, 0));
    struct guest_allocator *g = guest_allocator_record(host);
    if (g) R32(c, (uint32_t)gua_preferred((int32_t)A(c, 1), A(c, 2), g));
    else R32(c, (A(c, 1) + 15) & ~15u);
}

BRIDGE(b_CFAllocatorCreate)
{
    uint32_t context = A(c, 1);
    if (!context || !gr32(context + 4 * GA_ALLOCATE)) {
        R32(c, 0);
        return;
    }
    struct guest_allocator *g = calloc(1, sizeof(*g));
    if (!g) s32_fatal("out of memory in the CoreFoundation bridge");
    for (int k = 0; k < 9; ++k) g->context[k] = gr32(context + 4 * k);
    if (g->context[GA_RETAIN]) {
        const uint32_t args[] = {g->context[GA_INFO]};
        g->context[GA_INFO] = (uint32_t)cpu_call(g->context[GA_RETAIN], args, 1);
    }
    CFAllocatorContext host_context = {0, g, NULL, gua_release, NULL, gua_allocate, gua_reallocate, gua_deallocate,
                                       gua_preferred};
    g->host = CFAllocatorCreate(kCFAllocatorSystemDefault, &host_context);
    RCF(c, g->host);
}

BRIDGE(b_CFAllocatorGetContext)
{
    uint32_t out = A(c, 1);
    if (!out) return;
    struct guest_allocator *g = guest_allocator_record(cf_allocator_in(A(c, 0)));
    for (int k = 0; k < 9; ++k) gw32(out + 4 * k, g ? g->context[k] : 0);
}

BRIDGE(b_CFNullGetTypeID) { R32(c, (uint32_t)CFNullGetTypeID()); }

static void init_allocator_system(uint32_t a) { gw32(a, cf_system_allocator_guest()); }
static void init_allocator_malloc(uint32_t a) { gw32(a, s32_cf_to_guest(kCFAllocatorMalloc)); }
static void init_allocator_zone(uint32_t a) { gw32(a, s32_cf_to_guest(kCFAllocatorMallocZone)); }
static void init_allocator_null(uint32_t a) { gw32(a, s32_cf_to_guest(kCFAllocatorNull)); }
static void init_allocator_context(uint32_t a) { gw32(a, CF_GUEST_ALLOCATOR_USE_CONTEXT); }
static void init_null(uint32_t a) { gw32(a, s32_cf_to_guest(kCFNull)); }
static void init_interval_1970(uint32_t a)
{
    double v = kCFAbsoluteTimeIntervalSince1970;
    memcpy(g2h(a), &v, sizeof(v));
}

static void init_constant_string_class(uint32_t a)
{
    for (int k = 0; k < 24; ++k) gw32(a + 4 * k, 0);
}

static void init_cf_version(uint32_t address)
{
    double version, foundation, appkit;
    s32_framework_versions(&version, &foundation, &appkit);
    memcpy(g2h(address), &version, sizeof(version));
}

static const struct bridge_def defs[] = {
    BFN("_CFRetain", b_CFRetain),
    BFN("_CFRelease", b_CFRelease),
    BFN("_CFMakeCollectable", b_CFMakeCollectable),
    BFN("_CFGetRetainCount", b_CFGetRetainCount),
    BFN("_CFGetTypeID", b_CFGetTypeID),
    BFN("_CFCopyTypeIDDescription", b_CFCopyTypeIDDescription),
    BFN("_CFEqual", b_CFEqual),
    BFN("_CFHash", b_CFHash),
    BFN("_CFCopyDescription", b_CFCopyDescription),
    BFN("_CFShow", b_CFShow),
    BFN("_CFGetAllocator", b_CFGetAllocator),
    BFN("_CFAllocatorGetDefault", b_CFAllocatorGetDefault),
    BFN("_CFAllocatorSetDefault", b_CFAllocatorSetDefault),
    BFN("_CFAllocatorGetTypeID", b_CFAllocatorGetTypeID),
    BFN("_CFAllocatorAllocate", b_CFAllocatorAllocate),
    BFN("_CFAllocatorReallocate", b_CFAllocatorReallocate),
    BFN("_CFAllocatorDeallocate", b_CFAllocatorDeallocate),
    BFN("_CFAllocatorGetPreferredSizeForSize", b_CFAllocatorGetPreferredSizeForSize),
    BFN("_CFAllocatorCreate", b_CFAllocatorCreate),
    BFN("_CFAllocatorGetContext", b_CFAllocatorGetContext),
    BFN("_CFNullGetTypeID", b_CFNullGetTypeID),
    BDATA("_kCFAllocatorDefault", 4, NULL),
    BDATA("_kCFAllocatorSystemDefault", 4, init_allocator_system),
    BDATA("_kCFAllocatorMalloc", 4, init_allocator_malloc),
    BDATA("_kCFAbsoluteTimeIntervalSince1970", 8, init_interval_1970),
    BDATA("_kCFAllocatorMallocZone", 4, init_allocator_zone),
    BDATA("_kCFAllocatorNull", 4, init_allocator_null),
    BDATA("_kCFAllocatorUseContext", 4, init_allocator_context),
    BDATA("_kCFNull", 4, init_null),
    BDATA("_kCFCoreFoundationVersionNumber", 8, init_cf_version),
    BDATA("___CFConstantStringClassReference", 96, init_constant_string_class),
};

void cf_core_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}

void bridge_cf_register(void)
{
    cf_core_register();
    cf_string_register();
    cf_collections_register();
    cf_types_register();
    cf_url_register();
    cf_bundle_register();
    cf_prefs_register();
    cf_runloop_register();
    cf_stream_register();
}
