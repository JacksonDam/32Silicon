#include "../record.h"
#include "cf.h"
#include "fixedmap.h"
#include "longtail.h"
#include "objc_internal.h"
#include "../log.h"

#import <Foundation/Foundation.h>
#include <dlfcn.h>
#include <errno.h>
#include <malloc/malloc.h>
#include <objc/objc-sync.h>
#include <pthread.h>
#include <time.h>

#include <stdlib.h>
#include <string.h>

struct s32_rlock objc_lock = S32_RLOCK_INIT;

static uint64_t mix(uint64_t v)
{
    v ^= v >> 33;
    v *= 0xff51afd7ed558ccdull;
    v ^= v >> 33;
    return v;
}

static void umap_grow(struct umap *m)
{
    uint32_t capacity = m->capacity ? m->capacity * 2 : 64;
    uint64_t *keys = calloc(capacity, sizeof(*keys));
    uint64_t *values = calloc(capacity, sizeof(*values));
    for (uint32_t k = 0; k < m->capacity; ++k) {
        if (!m->keys[k]) continue;
        uint32_t h = (uint32_t)mix(m->keys[k]) & (capacity - 1);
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

int umap_get(const struct umap *m, uint64_t key, uint64_t *value)
{
    if (!m->capacity || !key) return 0;
    uint32_t h = (uint32_t)mix(key) & (m->capacity - 1);
    while (m->keys[h]) {
        if (m->keys[h] == key) {
            if (value) *value = m->values[h];
            return 1;
        }
        h = (h + 1) & (m->capacity - 1);
    }
    return 0;
}

void umap_put(struct umap *m, uint64_t key, uint64_t value)
{
    if (!key) return;
    if ((m->count + 1) * 2 > m->capacity) umap_grow(m);
    uint32_t h = (uint32_t)mix(key) & (m->capacity - 1);
    while (m->keys[h] && m->keys[h] != key) h = (h + 1) & (m->capacity - 1);
    if (!m->keys[h]) ++m->count;
    m->keys[h] = key;
    m->values[h] = value;
}

void umap_del(struct umap *m, uint64_t key)
{
    if (!m->capacity || !key) return;
    uint32_t h = (uint32_t)mix(key) & (m->capacity - 1);
    while (m->keys[h] && m->keys[h] != key) h = (h + 1) & (m->capacity - 1);
    if (!m->keys[h]) return;
    m->keys[h] = 0;
    --m->count;
    uint32_t next = (h + 1) & (m->capacity - 1);
    while (m->keys[next]) {
        uint64_t k = m->keys[next], v = m->values[next];
        m->keys[next] = 0;
        --m->count;
        umap_put(m, k, v);
        next = (next + 1) & (m->capacity - 1);
    }
}

static uint32_t hash_string(const char *s)
{
    uint32_t h = 2166136261u;
    for (; *s; ++s) h = (h ^ (uint8_t)*s) * 16777619u;
    return h;
}

void *smap_get(const struct smap *m, const char *key)
{
    if (!m->capacity) return NULL;
    for (struct smap_entry *e = m->buckets[hash_string(key) & (m->capacity - 1)]; e; e = e->next) {
        if (!strcmp(e->key, key)) return e->value;
    }
    return NULL;
}

void smap_put(struct smap *m, const char *key, void *value)
{
    if (!m->capacity) {
        m->capacity = 1024;
        m->buckets = calloc(m->capacity, sizeof(*m->buckets));
    }
    uint32_t h = hash_string(key) & (m->capacity - 1);
    for (struct smap_entry *e = m->buckets[h]; e; e = e->next) {
        if (!strcmp(e->key, key)) {
            e->value = value;
            return;
        }
    }
    struct smap_entry *e = malloc(sizeof(*e));
    e->key = strdup(key);
    e->value = value;
    e->next = m->buckets[h];
    m->buckets[h] = e;
    ++m->count;
}

static struct smap sel_by_name;
static struct umap sel_alias;
static struct umap sel_to_host;
static struct umap host_to_sel;
FIXED_MAP(fixed_alias, 16);
FIXED_MAP(fixed_sel_host, 15);
FIXED_MAP(fixed_host_sel, 15);
uint32_t objc_cache_generation;

static uint32_t sel_register_locked(const char *name, uint32_t preferred)
{
    void *found = smap_get(&sel_by_name, name);
    if (found) return (uint32_t)(uintptr_t)found;
    uint32_t gsel = preferred ? preferred : gstrdup(name);
    smap_put(&sel_by_name, name, (void *)(uintptr_t)gsel);
    umap_put(&sel_alias, gsel, gsel);
    SEL host = sel_registerName(name);
    umap_put(&sel_to_host, gsel, (uintptr_t)(void *)host);
    umap_put(&host_to_sel, (uintptr_t)(void *)host, gsel);
    fixed_put(&fixed_alias, gsel, gsel);
    fixed_put(&fixed_sel_host, gsel, (uintptr_t)(void *)host);
    fixed_put(&fixed_host_sel, (uintptr_t)(void *)host, gsel);
    return gsel;
}

uint32_t sel_guest_name(const char *name)
{
    if (!name) return 0;
    s32_rlock_lock(&objc_lock);
    uint32_t gsel = sel_register_locked(name, 0);
    s32_rlock_unlock(&objc_lock);
    return gsel;
}

static uint32_t sel_unique_image_string(uint32_t address)
{
    uint64_t canonical;
    if (umap_get(&sel_alias, address, &canonical)) return (uint32_t)canonical;
    uint32_t gsel = sel_register_locked(g2h(address), address);
    umap_put(&sel_alias, address, gsel);
    fixed_put(&fixed_alias, address, gsel);
    return gsel;
}

uint32_t sel_canonical_stable(uint32_t gsel, int *stable)
{
    *stable = 0;
    if (!gsel) return 0;
    uint64_t canonical;
    if (fixed_get(&fixed_alias, gsel, &canonical)) {
        *stable = 1;
        return (uint32_t)canonical;
    }
    s32_rlock_lock(&objc_lock);
    if (umap_get(&sel_alias, gsel, &canonical)) {
        fixed_put(&fixed_alias, gsel, canonical);
        s32_rlock_unlock(&objc_lock);
        *stable = 1;
        return (uint32_t)canonical;
    }
    uint32_t result = sel_register_locked(g2h(gsel), 0);
    if (loader_image_at(gsel)) {
        umap_put(&sel_alias, gsel, result);
        fixed_put(&fixed_alias, gsel, result);
        *stable = 1;
    }
    s32_rlock_unlock(&objc_lock);
    return result;
}

uint32_t sel_canonical(uint32_t gsel)
{
    int stable;
    return sel_canonical_stable(gsel, &stable);
}

SEL sel_host(uint32_t gsel)
{
    if (!gsel) return NULL;
    uint32_t canonical = sel_canonical(gsel);
    uint64_t host = 0;
    if (fixed_get(&fixed_sel_host, canonical, &host)) return (SEL)(void *)(uintptr_t)host;
    s32_rlock_lock(&objc_lock);
    umap_get(&sel_to_host, canonical, &host);
    s32_rlock_unlock(&objc_lock);
    return (SEL)(void *)(uintptr_t)host;
}

uint32_t sel_guest(SEL sel)
{
    if (!sel) return 0;
    uint64_t found;
    if (fixed_get(&fixed_host_sel, (uintptr_t)(void *)sel, &found)) return (uint32_t)found;
    s32_rlock_lock(&objc_lock);
    uint64_t gsel;
    uint32_t result = umap_get(&host_to_sel, (uintptr_t)(void *)sel, &gsel) ? (uint32_t)gsel
                                                                     : sel_register_locked(sel_getName(sel), 0);
    s32_rlock_unlock(&objc_lock);
    return result;
}

static struct umap class_at;
static struct smap class_by_name;
static struct umap class_by_shadow;
static struct umap host_class_cache;
static struct umap find_cache;
static struct umap mirror_by_class;
static struct umap class_by_mirror;
static struct umap category_by_class;
static struct umap protocol_names;
static struct smap protocol_by_name;
static struct gclass *pending_classes;
static int host_category_count;

struct pending_ref {
    uint32_t slot;
    const char *name;
    struct pending_ref *next;
};
static struct pending_ref *pending_refs;

struct pending_category {
    uint32_t address;
    struct gimage *image;
    struct pending_category *next;
};
static struct pending_category *pending_categories;

static Class class_substitute(const char *name)
{
    if (!strcmp(name, "NSUserDefaults")) {
        Class replacement = objc_getClass("S32UserDefaults");
        if (replacement) return replacement;
    }
    return objc_getClass(name);
}

Class objc_host_class_named(const char *name)
{
    return name ? class_substitute(name) : Nil;
}

int s32_objc_host_class_exists(const char *name)
{
    return objc_host_class_named(name) != Nil;
}

FIXED_MAP(fixed_class_at, 14);
FIXED_MAP(fixed_class_by_mirror, 14);

struct gclass *gclass_at(uint32_t address)
{
    if (!address) return NULL;
    uint64_t v = 0;
    if (fixed_get(&fixed_class_at, address, &v)) return (struct gclass *)(uintptr_t)v;
    if (fixed_get(&fixed_class_by_mirror, address, &v)) return NULL;
    v = 0;
    s32_rlock_lock(&objc_lock);
    umap_get(&class_at, address, &v);
    s32_rlock_unlock(&objc_lock);
    return (struct gclass *)(uintptr_t)v;
}

struct gclass *gclass_named(const char *name)
{
    s32_rlock_lock(&objc_lock);
    struct gclass *c = smap_get(&class_by_name, name);
    s32_rlock_unlock(&objc_lock);
    return c && c->resolved ? c : NULL;
}

FIXED_MAP(fixed_host_class, 14);

struct gclass *gclass_for_host_class(Class cls)
{
    if (!cls) return NULL;
    uint64_t v;
    if (fixed_get(&fixed_host_class, (uintptr_t)cls, &v)) return v == 1 ? NULL : (struct gclass *)(uintptr_t)v;
    s32_rlock_lock(&objc_lock);
    if (umap_get(&host_class_cache, (uintptr_t)cls, &v)) {
        fixed_put(&fixed_host_class, (uintptr_t)cls, v);
        s32_rlock_unlock(&objc_lock);
        return v == 1 ? NULL : (struct gclass *)(uintptr_t)v;
    }
    struct gclass *found = NULL;
    for (Class c = cls; c && !found; c = class_getSuperclass(c)) {
        uint64_t r;
        if (umap_get(&class_by_shadow, (uintptr_t)c, &r)) found = (struct gclass *)(uintptr_t)r;
    }
    umap_put(&host_class_cache, (uintptr_t)cls, found ? (uintptr_t)found : 1);
    fixed_put(&fixed_host_class, (uintptr_t)cls, found ? (uintptr_t)found : 1);
    s32_rlock_unlock(&objc_lock);
    return found;
}

struct gmethod *gclass_find_own(struct gclass *cls, uint32_t gsel)
{
    uint64_t v;
    return cls && umap_get(&cls->methods, gsel, &v) ? (struct gmethod *)(uintptr_t)v : NULL;
}

struct gmethod *gclass_find(struct gclass *cls, uint32_t gsel)
{
    if (!cls || !gsel) return NULL;
    uint64_t key = ((uint64_t)cls->addr << 32) | gsel;
    s32_rlock_lock(&objc_lock);
    uint64_t v;
    if (umap_get(&find_cache, key, &v)) {
        s32_rlock_unlock(&objc_lock);
        return v == 1 ? NULL : (struct gmethod *)(uintptr_t)v;
    }
    struct gmethod *m = NULL;
    for (struct gclass *c = cls; c && !m; c = c->super) m = gclass_find_own(c, gsel);
    umap_put(&find_cache, key, m ? (uintptr_t)m : 1);
    s32_rlock_unlock(&objc_lock);
    return m;
}

void gclass_flush_cache(void)
{
    s32_rlock_lock(&objc_lock);
    free(find_cache.keys);
    free(find_cache.values);
    memset(&find_cache, 0, sizeof(find_cache));
    __atomic_fetch_add(&objc_cache_generation, 1, __ATOMIC_RELEASE);
    s32_rlock_unlock(&objc_lock);
}

static pthread_mutex_t init_lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;

void gclass_ensure_initialized(struct gclass *cls)
{
    if (!cls) return;
    if (cls->meta) cls = cls->peer;
    if (__atomic_load_n(&cls->init_state, __ATOMIC_ACQUIRE) == 2) return;
    pthread_mutex_lock(&init_lock);
    if (cls->init_state) {
        pthread_mutex_unlock(&init_lock);
        return;
    }
    cls->init_state = 1;
    if (cls->super) gclass_ensure_initialized(cls->super);
    uint32_t gsel = sel_guest_name("initialize");
    struct gmethod *m = gclass_find(cls->peer, gsel);
    if (m) {
        const uint32_t args[] = {cls->addr, gsel};
        cpu_call(m->imp, args, 2);
    }
    gw32(cls->addr + GC_INFO, gr32(cls->addr + GC_INFO) | GCLS_INITIALIZED);
    __atomic_store_n(&cls->init_state, 2, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&init_lock);
}

uint32_t gclass_find_ivar(struct gclass *cls, const char *name, uint32_t *type)
{
    for (struct gclass *c = cls; c; c = c->super) {
        uint32_t list = c->ivars;
        if (!list) continue;
        uint32_t count = gr32(list);
        for (uint32_t k = 0; k < count; ++k) {
            uint32_t ivar = list + 4 + 12 * k;
            uint32_t ivar_name = gr32(ivar);
            if (ivar_name && !strcmp(g2h(ivar_name), name)) {
                if (type) *type = gr32(ivar + 4);
                return ivar;
            }
        }
    }
    return 0;
}

static void run_structors(struct gclass *cls, uint32_t object, const char *name, int reverse)
{
    struct gclass *chain[64];
    int n = 0;
    for (struct gclass *c = cls; c && n < 64; c = c->super) chain[n++] = c;
    uint32_t gsel = sel_guest_name(name);
    for (int k = 0; k < n; ++k) {
        struct gclass *c = chain[reverse ? k : n - 1 - k];
        struct gmethod *m = gclass_find_own(c, gsel);
        if (m) {
            const uint32_t args[] = {object, gsel};
            cpu_call(m->imp, args, 2);
        }
    }
}

void gclass_construct(struct gclass *cls, uint32_t object)
{
    run_structors(cls, object, ".cxx_construct", 0);
}

void gclass_destruct(struct gclass *cls, uint32_t object)
{
    run_structors(cls, object, ".cxx_destruct", 1);
}

#include "class_sizes.h"

/* what 32-bit programs were told; the host's own classes are bigger */
static uint32_t listed_size(Class cls)
{
    const char *name = class_getName(cls);
    size_t low = 0, high = sizeof(class_sizes) / sizeof(class_sizes[0]);
    while (low < high) {
        size_t middle = (low + high) / 2;
        int order = strcmp(class_sizes[middle].name, name);
        if (!order) return class_sizes[middle].size;
        if (order < 0) low = middle + 1;
        else high = middle;
    }
    return 0;
}

static uint32_t legacy_size(Class cls)
{
    if (class_isMetaClass(cls)) return GC_STRUCT;
    return listed_size(cls) ?: (uint32_t)class_getInstanceSize(cls);
}

/* of the nearest class that programs knew */
static uint32_t known_size(Class cls)
{
    uint32_t size = 0;
    while (cls && !size) size = listed_size(cls), cls = class_getSuperclass(cls);
    return size;
}

uint32_t objc_mirror(Class cls)
{
    if (!cls) return 0;
    s32_rlock_lock(&objc_lock);
    uint64_t v;
    if (umap_get(&class_by_shadow, (uintptr_t)cls, &v)) {
        struct gclass *g = (struct gclass *)(uintptr_t)v;
        s32_rlock_unlock(&objc_lock);
        return g->addr;
    }
    if (umap_get(&mirror_by_class, (uintptr_t)cls, &v)) {
        s32_rlock_unlock(&objc_lock);
        return (uint32_t)v;
    }
    uint32_t m = gcalloc(1, GC_STRUCT + 4);
    umap_put(&mirror_by_class, (uintptr_t)cls, m);
    umap_put(&class_by_mirror, m, (uintptr_t)cls);
    fixed_put(&fixed_class_by_mirror, m, (uintptr_t)cls);
    gw32(m + GC_NAME, gstrdup(class_getName(cls)));
    gw32(m + GC_INFO, class_isMetaClass(cls) ? GCLS_META | GCLS_INITIALIZED : GCLS_CLASS | GCLS_INITIALIZED);
    gw32(m + GC_SIZE, legacy_size(cls));
    gw32(m + GC_KNOWN, known_size(cls));
    gw32(m + GC_SUPER, objc_mirror(class_getSuperclass(cls)));
    gw32(m + GC_ISA, objc_mirror(object_getClass((id)cls)));
    s32_rlock_unlock(&objc_lock);
    if (!class_isMetaClass(cls)) objc_longtail_image_loaded(); /* dyld tells of a library before its classes are there */
    return m;
}

uint32_t objc_class_guest(Class cls)
{
    return objc_mirror(cls);
}

Class objc_class_host(uint32_t guest)
{
    if (!guest) return Nil;
    if (handle_is(guest)) {
        id object = handle_host(guest);
        return object_isClass(object) ? (Class)object : object_getClass(object);
    }
    struct gclass *g = gclass_at(guest);
    if (g) return g->shadow;
    uint64_t v = 0;
    if (fixed_get(&fixed_class_by_mirror, guest, &v)) return (Class)(uintptr_t)v;
    s32_rlock_lock(&objc_lock);
    umap_get(&class_by_mirror, guest, &v);
    s32_rlock_unlock(&objc_lock);
    return (Class)(uintptr_t)v;
}

static struct umap posed;

void objc_set_posed(uint32_t original, uint32_t imposter)
{
    s32_rlock_lock(&objc_lock);
    umap_put(&posed, original, imposter);
    s32_rlock_unlock(&objc_lock);
}

static uint32_t stand_in(uint32_t cls)
{
    uint64_t v;
    if (!posed.count) return cls;
    s32_rlock_lock(&objc_lock);
    while (umap_get(&posed, cls, &v)) cls = (uint32_t)v;
    s32_rlock_unlock(&objc_lock);
    return cls;
}

uint32_t objc_original_class_named(const char *name)
{
    if (!name) return 0;
    struct gclass *g = gclass_named(name);
    if (g) return g->addr;
    Class host = objc_host_class_named(name);
    g = host ? gclass_for_host_class(host) : NULL;
    if (g && g->forgotten && g->shadow == host) return 0;
    return host ? objc_mirror(host) : 0;
}

uint32_t objc_guest_class_named(const char *name)
{
    return stand_in(objc_original_class_named(name));
}

static struct umap twin_g2h;
static struct umap twin_h2g;
static __thread int bypass_hooks;
static __thread uint32_t twin_extra;

uint32_t twin_guest(id object)
{
    if (!object) return 0;
    s32_rlock_lock(&objc_lock);
    uint64_t v;
    if (umap_get(&twin_h2g, (uintptr_t)object, &v)) {
        s32_rlock_unlock(&objc_lock);
        return (uint32_t)v;
    }
    const uint32_t old = objc_leaving_block(object);
    struct gclass *g = old ? NULL : gclass_for_host_class(object_getClass(object));
    if (!g || g->meta) {
        s32_rlock_unlock(&objc_lock);
        return old;
    }
    uint32_t size = g->instance_size > 4 ? g->instance_size : 4;
    uint32_t block = gcalloc(1, size + twin_extra);
    gw32(block, g->addr);
    umap_put(&twin_h2g, (uintptr_t)object, block);
    umap_put(&twin_g2h, block, (uintptr_t)object);
    s32_rlock_unlock(&objc_lock);
    if (gr32(g->addr + GC_INFO) & GCLS_HAS_CXX_STRUCTORS) gclass_construct(g, block);
    return block;
}

uint32_t objc_twin_with_extra(id object, uint32_t extra)
{
    twin_extra = extra;
    uint32_t block = twin_guest(object);
    twin_extra = 0;
    return block;
}

void objc_copy_fields(id object, id copy)
{
    if (!copy || copy == object || object_getClass(copy) != object_getClass(object)) return;
    struct gclass *g = gclass_for_host_class(object_getClass(object));
    if (!g || g->meta || g->instance_size <= 4) return;
    uint32_t from = twin_guest(object), to = twin_guest(copy);
    if (!from || !to) return;
    memcpy(g2h(to + 4), g2h(from + 4), g->instance_size - 4);
    twin_refresh(to);
}

id twin_host(uint32_t guest)
{
    if (!guest) return nil;
    s32_rlock_lock(&objc_lock);
    uint64_t v;
    int found = umap_get(&twin_g2h, guest, &v);
    s32_rlock_unlock(&objc_lock);
    if (found) return (id)(uintptr_t)v;
    if (!gmem_is_mapped(guest, 4)) return nil;
    struct gclass *g = gclass_at(gr32(guest));
    if (!g || g->meta || !g->shadow) return nil;
    id object = class_createInstance(g->shadow, 0);
    s32_rlock_lock(&objc_lock);
    if (umap_get(&twin_g2h, guest, &v)) {
        s32_rlock_unlock(&objc_lock);
        object_dispose(object);
        return (id)(uintptr_t)v;
    }
    umap_put(&twin_h2g, (uintptr_t)object, guest);
    umap_put(&twin_g2h, guest, (uintptr_t)object);
    s32_rlock_unlock(&objc_lock);
    return object;
}

int twin_is_block(uint32_t guest)
{
    s32_rlock_lock(&objc_lock);
    int found = umap_get(&twin_g2h, guest, NULL);
    s32_rlock_unlock(&objc_lock);
    return found;
}

uint32_t twin_detach(id object)
{
    s32_rlock_lock(&objc_lock);
    uint64_t v = 0;
    if (umap_get(&twin_h2g, (uintptr_t)object, &v)) umap_del(&twin_h2g, (uintptr_t)object);
    s32_rlock_unlock(&objc_lock);
    return (uint32_t)v;
}

void twin_refresh(uint32_t block)
{
    s32_rlock_lock(&objc_lock);
    uint64_t v = 0;
    umap_get(&twin_g2h, block, &v);
    s32_rlock_unlock(&objc_lock);
    struct gclass *g = v ? gclass_at(gr32(block)) : NULL;
    if (g) objc_fill_variables((id)(uintptr_t)v, block, g, NULL);
}

void twin_free(uint32_t block)
{
    s32_rlock_lock(&objc_lock);
    umap_del(&twin_g2h, block);
    s32_rlock_unlock(&objc_lock);
    struct gclass *g = gclass_at(gr32(block));
    if (g && (gr32(g->addr + GC_INFO) & GCLS_HAS_CXX_STRUCTORS)) gclass_destruct(g, block);
    objc_forget_variables(g, block);
    gfree(block);
}

static uint32_t identity_for_host(const void *pointer)
{
    if (bypass_hooks || !pointer) return 0;
    id object = (id)pointer;
    uint32_t constant = cf_constant_for_host(pointer);
    if (constant) return constant;
    if (object_isClass(object)) return objc_mirror((Class)object);
    struct gclass *g = gclass_for_host_class(object_getClass(object));
    return g && !g->meta ? twin_guest(object) : 0;
}

static void *identity_for_guest(uint32_t guest)
{
    if (bypass_hooks || !guest) return NULL;
    uint64_t v;
    if (fixed_get(&fixed_class_by_mirror, guest, &v)) return (void *)(uintptr_t)v;
    if (fixed_get(&fixed_class_at, guest, &v)) {
        void *shadow = __atomic_load_n((void **)&((struct gclass *)(uintptr_t)v)->shadow, __ATOMIC_ACQUIRE);
        if (shadow) return shadow;
    }
    s32_rlock_lock(&objc_lock);
    void *result = NULL;
    if (umap_get(&twin_g2h, guest, &v)) {
        result = (void *)(uintptr_t)v;
    } else if (umap_get(&class_at, guest, &v)) {
        result = ((struct gclass *)(uintptr_t)v)->shadow;
    } else if (umap_get(&class_by_mirror, guest, &v)) {
        result = (void *)(uintptr_t)v;
    }
    s32_rlock_unlock(&objc_lock);
    if (result) return result;
    if (gmem_is_mapped(guest, 4) && gclass_at(gr32(guest))) return twin_host(guest);
    return NULL;
}

uint32_t objc_isa_and_size(const void *host, uint32_t *size)
{
    uint64_t v;
    Class cls = object_getClass((id)host);
    uint32_t isa = objc_mirror(cls);
    s32_rlock_lock(&objc_lock);
    *size = umap_get(&class_by_shadow, (uintptr_t)cls, &v) ? 0 : gr32(isa + GC_KNOWN);
    s32_rlock_unlock(&objc_lock);
    if (!*size && !strncmp(class_getName(cls), "NSKVONotifying_", 15)) *size = gr32(objc_mirror(class_getSuperclass(cls)) + GC_KNOWN);
    return isa;
}

static Class font_class(void)
{
    static void *font;
    void *found = __atomic_load_n(&font, __ATOMIC_ACQUIRE);
    if (!found) {
        found = (__bridge void *)NSClassFromString(@"NSFont");
        __atomic_store_n(&font, found, __ATOMIC_RELEASE);
    }
    return (__bridge Class)found;
}

static int is_host_class(uintptr_t isa)
{
    static uintptr_t known[8];
    if (isa < 0x100000000ull || (isa & 7)) return 0;
    uintptr_t *cached = &known[(isa >> 3) & 7];
    if (__atomic_load_n(cached, __ATOMIC_ACQUIRE) == isa) return 1;
    Dl_info info;
    if (!dladdr((const void *)isa, &info) && !malloc_size((const void *)isa)) return 0;
    if (!object_isClass((id)isa)) return 0;
    __atomic_store_n(cached, isa, __ATOMIC_RELEASE);
    return 1;
}

int on_this_stack(uintptr_t address)
{
    const uintptr_t top = (uintptr_t)pthread_get_stackaddr_np(pthread_self());
    return address > (uintptr_t)__builtin_frame_address(0) && address < top;
}

/* whether a value that came without a type is an object of the host */
int objc_is_object(uintptr_t value)
{
#if defined(__x86_64__)
    const int tagged = value & 1;
#else
    const int tagged = value >> 63;
#endif
    if (tagged && !on_this_stack(value)) {
        const char *name = class_getName(object_getClass((id)value));
        return strcmp(name, "nil") && !strstr(name, "Unrecognized");
    }
    Dl_info info;
    if (value < 0x100000000ull || (value & 7)) return 0;
    if (!on_this_stack(value) && malloc_size((const void *)value) < 16 && !dladdr((const void *)value, &info)) return 0;
    return is_host_class(*(const uintptr_t *)value & 0x7ffffffffff8ull);
}

/* With the identity-mapped window, an object that CoreFoundation made in the guest heap has an address below 4 GB, like
   the plain values that travel as ids. */
static int object_in_guest_heap(uintptr_t address)
{
#if defined(__x86_64__)
    if (!gmem_identity() || address < 0x10000 || (address & 15) || !gmem_is_mapped((uint32_t)address, 16)) return 0;
    uintptr_t isa = *(const uintptr_t *)address & 0x7ffffffffff8ull;
    return is_host_class(isa) && !class_isMetaClass((Class)isa);
#else
    return 0;
#endif
}

uint32_t objc_to_guest(id object)
{
    if ((uintptr_t)object < 0x100000000ull && !object_in_guest_heap((uintptr_t)object)) return (uint32_t)(uintptr_t)object;
    uint32_t g = identity_for_host(object);
    if (g || (g = objc_block_to_guest(object))) return g;
    bypass_hooks = 1;
    int created = 0;
    g = handle_for_created(object, &created);
    bypass_hooks = 0;
    if (created && [object isKindOfClass:font_class()]) CFRetain((CFTypeRef)object);
    return g;
}

uint32_t s32_objc_to_guest(const void *object)
{
    return objc_to_guest((id)object);
}

static pthread_mutex_t protocol_lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;

static Protocol *protocol_host_at(uint32_t protocol, int depth)
{
    uint32_t name = protocol && depth < 16 ? gr32(protocol + 4) : 0;
    if (!name || !gmem_is_mapped(name, 1)) return NULL;
    const char *text = g2h(name);
    Protocol *p = objc_getProtocol(text);
    if (p) return p;
    pthread_mutex_lock(&protocol_lock);
    p = objc_getProtocol(text);
    Protocol *made = p ? NULL : objc_allocateProtocol(text);
    if (made) {
        for (uint32_t list = gr32(protocol + 8), n = 0; list && n < 16; list = gr32(list), ++n) {
            uint32_t count = gr32(list + 4);
            for (uint32_t k = 0; k < count; ++k) {
                Protocol *inner = protocol_host_at(gr32(list + 8 + 4 * k), depth + 1);
                if (inner) protocol_addProtocol(made, inner);
            }
        }
        objc_registerProtocol(made);
        p = made;
    }
    pthread_mutex_unlock(&protocol_lock);
    return p;
}

Protocol *objc_protocol_host(uint32_t protocol)
{
    return protocol_host_at(protocol, 0);
}

static Protocol *guest_protocol_host(uint32_t value)
{
    s32_rlock_lock(&objc_lock);
    uint64_t name;
    int known = umap_get(&protocol_names, value, &name);
    s32_rlock_unlock(&objc_lock);
    return known ? objc_protocol_host(value) : NULL;
}

id objc_from_guest(uint32_t value)
{
    if (!value) return nil;
    if (handle_is(value)) return handle_host(value);
    id object = identity_for_guest(value);
    if (object) return object;
    bypass_hooks = 1;
    object = (id)s32_cf_from_guest(value);
    bypass_hooks = 0;
    if (object) return object;
    object = objc_const_string(value);
    if (!object) object = (id)guest_protocol_host(value);
    if (!object) object = objc_host_block(value);
    if (!object && value < 0x10000) object = (id)(uintptr_t)value;
    return object;
}

const void *s32_objc_from_guest(uint32_t value)
{
    return objc_from_guest(value);
}

static struct umap const_strings;

static int in_section(uint32_t value, const char *segment, const char *section, uint32_t size)
{
    struct gimage *image = loader_image_at(value);
    if (!image) return 0;
    const struct gsection *s = loader_section(image, segment, section);
    return s && value >= s->addr && value + size <= s->addr + s->size;
}

id objc_const_string(uint32_t value)
{
    s32_rlock_lock(&objc_lock);
    uint64_t v;
    if (umap_get(&const_strings, value, &v)) {
        s32_rlock_unlock(&objc_lock);
        return (id)(uintptr_t)v;
    }
    s32_rlock_unlock(&objc_lock);
    CFStringRef string = NULL;
    if (in_section(value, "__DATA", "__cfstring", 16)) {
        uint32_t flags = gr32(value + 4), bytes = gr32(value + 8), length = gr32(value + 12);
        if (flags & 0x10) {
            string = CFStringCreateWithBytes(NULL, g2h(bytes), (CFIndex)length * 2, kCFStringEncodingUTF16LE, false);
        } else {
            string = CFStringCreateWithBytes(NULL, g2h(bytes), length, kCFStringEncodingUTF8, false);
            if (!string) string = CFStringCreateWithBytes(NULL, g2h(bytes), length, kCFStringEncodingMacRoman, false);
        }
    } else if (in_section(value, "__OBJC", "__string_object", 12) ||
               in_section(value, "__OBJC", "__cstring_object", 12)) {
        uint32_t bytes = gr32(value + 4), length = gr32(value + 8);
        string = CFStringCreateWithBytes(NULL, g2h(bytes), length, kCFStringEncodingUTF8, false);
    }
    if (!string) return nil;
    s32_rlock_lock(&objc_lock);
    if (umap_get(&const_strings, value, &v)) {
        CFRelease(string);
        string = (CFStringRef)(uintptr_t)v;
    } else {
        umap_put(&const_strings, value, (uintptr_t)string);
    }
    s32_rlock_unlock(&objc_lock);
    return (id)string;
}

@interface S32GuestAllocation : NSObject {
@public
    uint32_t address;
    void *write_back;
    size_t length;
    id owner;
}
@end

@implementation S32GuestAllocation
- (void)dealloc
{
    if (write_back && [owner respondsToSelector:@selector(mutableBytes)] && [owner respondsToSelector:@selector(length)]) {
        size_t now = [(NSMutableData *)owner length];
        write_back = [(NSMutableData *)owner mutableBytes];
        if (write_back) memcpy(write_back, g2h(address), length < now ? length : now);
    }
    [owner release];
    gfree(address);
    [super dealloc];
}
@end

static uint32_t autoreleased_copy(const void *bytes, size_t length, size_t extra, void *write_back, id owner)
{
    uint32_t address = gmalloc(length + extra ? length + extra : 1);
    if (!address) return 0;
    memcpy(g2h(address), bytes, length);
    if (extra) memset((uint8_t *)g2h(address) + length, 0, extra);
    S32GuestAllocation *holder = [[S32GuestAllocation alloc] init];
    holder->address = address;
    holder->write_back = write_back;
    holder->length = length;
    holder->owner = [owner retain];
    [holder autorelease];
    return address;
}

uint32_t objc_guest_cstring(const char *text)
{
    return text ? autoreleased_copy(text, strlen(text), 1, NULL, nil) : 0;
}

uint32_t objc_guest_bytes(const void *bytes, size_t length)
{
    return autoreleased_copy(bytes, length, 0, NULL, nil);
}

uint32_t objc_guest_mutable_bytes(void *bytes, size_t length, id owner)
{
    return autoreleased_copy(bytes, length, 0, bytes, owner);
}

struct gclass *objc_receiver_class(uint32_t self)
{
    if (!self || handle_is(self) || !gmem_is_mapped(self, 4)) return NULL;
    return gclass_at(gr32(self));
}

int objc_host_categories_exist(void)
{
    return __atomic_load_n(&host_category_count, __ATOMIC_RELAXED) != 0;
}

struct gclass *objc_host_category_record(Class cls, int create)
{
    s32_rlock_lock(&objc_lock);
    uint64_t v;
    struct gclass *g = umap_get(&category_by_class, (uintptr_t)cls, &v) ? (struct gclass *)(uintptr_t)v : NULL;
    if (!g && create) {
        g = calloc(1, sizeof(*g));
        g->host_category = 1;
        g->meta = class_isMetaClass(cls);
        g->native = cls;
        g->addr = objc_mirror(cls);
        g->name = class_getName(cls);
        g->resolved = 1;
        umap_put(&category_by_class, (uintptr_t)cls, (uintptr_t)g);
        ++host_category_count;
    }
    s32_rlock_unlock(&objc_lock);
    return g;
}

struct gmethod *objc_host_category_find(id object, uint32_t gsel, int class_method)
{
    if (!object || !objc_host_categories_exist()) return NULL;
    (void)class_method;
    struct gmethod *replacing = NULL;
    for (Class c = object_getClass(object); c; c = class_getSuperclass(c)) {
        struct gclass *g = objc_host_category_record(c, 0);
        struct gmethod *m = g ? gclass_find_own(g, gsel) : NULL;
        if (m && !m->replaces) return m;
        if (!replacing) replacing = m;
    }
    return replacing;
}

/* GCC 4 can write an object as a pointer to its variables, ^{NSDocument=#@@...} */
static uint32_t types_with_objects(uint32_t types)
{
    const char *t = types ? g2h(types) : NULL;
    if (!t || !strstr(t, "=#")) return types;
    char *out = malloc(strlen(t) + 1), *end = out;
    int found = 0;
    while (*t) {
        const char *next = otype_next(t);
        const size_t name = t[0] == '^' && t[1] == '{' ? strcspn(t + 2, "=}") : 0;
        if (name && t[2 + name] == '=' && t[3 + name] == '#' && strncmp(t + 2, "objc_class=", 11)) {
            *end++ = '@';
            found = 1;
        } else {
            memcpy(end, t, (size_t)(next - t));
            end += next - t;
        }
        for (t = next; isdigit((unsigned char)*t) || *t == '-' || *t == '+';) *end++ = *t++;
    }
    *end = 0;
    if (found) types = gstrdup(out);
    free(out);
    return types;
}

static struct gmethod *add_method(struct gclass *cls, uint32_t entry)
{
    uint32_t name = gr32(entry);
    if (!name) return NULL;
    uint32_t gsel = sel_unique_image_string(name);
    gw32(entry, gsel);
    struct gmethod *m = calloc(1, sizeof(*m));
    m->sel = gsel;
    m->types = types_with_objects(gr32(entry + 4));
    m->imp = gr32(entry + 8);
    m->entry = entry;
    m->owner = cls;
    umap_put(&cls->methods, gsel, (uintptr_t)m);
    return m;
}

static void add_method_list(struct gclass *cls, uint32_t list, Class install, Class parent)
{
    if (!list) return;
    uint32_t count = gr32(list + 4);
    for (uint32_t k = 0; k < count; ++k) {
        struct gmethod *m = add_method(cls, list + 8 + 12 * k);
        if (m && install) objc_install_method(install, m, parent, 1);
    }
}

static void unique_method_descriptions(uint32_t list)
{
    if (!list) return;
    uint32_t count = gr32(list);
    for (uint32_t k = 0; k < count; ++k) {
        uint32_t entry = list + 4 + 8 * k;
        if (gr32(entry)) gw32(entry, sel_unique_image_string(gr32(entry)));
    }
}

static struct umap protocol_extensions;

static void register_protocol(uint32_t protocol, uint32_t protocol_isa)
{
    uint64_t seen;
    if (!protocol || umap_get(&protocol_names, protocol, &seen)) return;
    uint32_t name = gr32(protocol + 4);
    umap_put(&protocol_names, protocol, name);
    if (name && !smap_get(&protocol_by_name, g2h(name))) smap_put(&protocol_by_name, g2h(name), (void *)(uintptr_t)protocol);
    unique_method_descriptions(gr32(protocol + 12));
    unique_method_descriptions(gr32(protocol + 16));
    uint32_t ext = gr32(protocol);
    if (ext && gmem_is_mapped(ext, 16) && gr32(ext) >= 12 && gr32(ext) < 256) {
        umap_put(&protocol_extensions, protocol, ext);
        unique_method_descriptions(gr32(ext + 4));
        unique_method_descriptions(gr32(ext + 8));
    }
    if (protocol_isa) gw32(protocol, protocol_isa);
}

static void register_class(struct gimage *image, uint32_t address)
{
    uint32_t name = gr32(address + GC_NAME);
    uint32_t meta = gr32(address + GC_ISA);
    if (!name || !meta) return;
    if (smap_get(&class_by_name, g2h(name))) {
        s32_warn("objc: class %s is defined twice; using the first definition", (const char *)g2h(name));
        return;
    }
    struct gclass *c = calloc(1, sizeof(*c));
    struct gclass *m = calloc(1, sizeof(*m));
    c->addr = address;
    m->addr = meta;
    c->name = m->name = g2h(name);
    m->meta = 1;
    c->peer = m;
    m->peer = c;
    c->image = m->image = image;
    uint32_t super_name = gr32(address + GC_SUPER);
    c->super_name = super_name ? g2h(super_name) : NULL;
    c->instance_size = gr32(address + GC_SIZE);
    c->ivars = gr32(address + GC_IVARS);
    c->protocols = gr32(address + GC_PROTOCOLS);
    m->instance_size = gr32(meta + GC_SIZE);
    add_method_list(c, gr32(address + GC_METHODS), Nil, Nil);
    add_method_list(m, gr32(meta + GC_METHODS), Nil, Nil);
    umap_put(&class_at, address, (uintptr_t)c);
    umap_put(&class_at, meta, (uintptr_t)m);
    fixed_put(&fixed_class_at, address, (uintptr_t)c);
    fixed_put(&fixed_class_at, meta, (uintptr_t)m);
    smap_put(&class_by_name, c->name, c);
    c->next = pending_classes;
    pending_classes = c;
}

static int resolve_class(struct gclass *c)
{
    struct gclass *m = c->peer;
    if (!c->super_name) {
        c->super = NULL;
        c->native = [NSObject class];
        m->super = c;
        m->native = object_getClass([NSObject class]);
        return 1;
    }
    struct gclass *s = smap_get(&class_by_name, c->super_name);
    if (posed.count && (!s || s->resolved)) {
        struct gclass *imposter = gclass_at(objc_guest_class_named(c->super_name));
        if (imposter && imposter != c) s = imposter;
    }
    if (s) {
        if (!s->resolved) return 0;
        c->super = s;
        m->super = s->peer;
        c->native = s->native;
        m->native = s->peer->native;
        return 1;
    }
    Class host = objc_host_class_named(c->super_name);
    if (!host) return 0;
    c->super = NULL;
    m->super = NULL;
    c->native = host;
    m->native = object_getClass(host);
    return 1;
}

const char *objc_missing_superclass(uint32_t address, const char **name)
{
    const char *missing = NULL;
    s32_rlock_lock(&objc_lock);
    for (struct gclass *c = pending_classes; c; c = c->next) {
        if (c->addr != address) continue;
        *name = missing = c->name;
        for (struct gclass *s = c; s && missing == s->name; s = smap_get(&class_by_name, missing)) {
            if (s->super_name) missing = s->super_name;
        }
        break;
    }
    s32_rlock_unlock(&objc_lock);
    return missing;
}

static void fix_class_fields(struct gclass *c)
{
    struct gclass *m = c->peer;
    gw32(c->addr + GC_SUPER, c->super ? c->super->addr : c->super_name ? objc_mirror(c->native) : 0);
    gw32(m->addr + GC_SUPER, m->super ? m->super->addr : objc_mirror(m->native));
    struct gclass *root = c;
    while (root->super) root = root->super;
    uint32_t root_meta = root->super_name ? objc_mirror(object_getClass((id)object_getClass((id)root->native)))
                                          : root->peer->addr;
    gw32(m->addr + GC_ISA, root_meta);
    gw32(c->addr + GC_ISA, m->addr);
}

static uint32_t protocol_class_mirror(void)
{
    Class protocol = objc_getClass("Protocol");
    return protocol ? objc_mirror(protocol) : 0;
}

void objc_adopt_protocol_list(struct gclass *cls, uint32_t list)
{
    if (!list) return;
    if (cls->host_category) {
        objc_adopt_on_host(cls->native, list);
        return;
    }
    uint32_t last = list;
    while (gr32(last)) last = gr32(last);
    gw32(last, cls->protocols);
    cls->protocols = list;
    gw32(cls->addr + GC_PROTOCOLS, list);
    if (cls->shadow) objc_adopt_on_host(cls->shadow, list);
}

static void adopt_category(struct gclass *cls, uint32_t category)
{
    objc_adopt_protocol_list(cls, gr32(category + 16));
    if (gr32(category + 20) < 28 || gr32(category + 20) > 256 || !gr32(category + 24)) return;
    struct gprops *extra = calloc(1, sizeof(*extra));
    extra->list = gr32(category + 24);
    extra->next = cls->properties;
    cls->properties = extra;
}

static void attach_category(struct pending_category *p, int *attached)
{
    uint32_t cat = p->address;
    uint32_t class_name = gr32(cat + 4);
    *attached = 0;
    if (!class_name) {
        *attached = 1;
        return;
    }
    const char *name = g2h(class_name);
    struct gclass *c = smap_get(&class_by_name, name);
    if (c && !c->resolved) return;
    if (c) {
        add_method_list(c, gr32(cat + 8), c->shadow, c->shadow ? class_getSuperclass(c->shadow) : Nil);
        add_method_list(c->peer, gr32(cat + 12), c->peer->shadow,
                        c->peer->shadow ? class_getSuperclass(c->peer->shadow) : Nil);
        adopt_category(c, cat);
        *attached = 1;
        return;
    }
    Class host = objc_host_class_named(name);
    if (!host) return;
    struct gclass *instance = objc_host_category_record(host, 1);
    struct gclass *meta = objc_host_category_record(object_getClass((id)host), 1);
    instance->peer = meta;
    meta->peer = instance;
    add_method_list(instance, gr32(cat + 8), host, host);
    add_method_list(meta, gr32(cat + 12), object_getClass((id)host), object_getClass((id)host));
    adopt_category(instance, cat);
    *attached = 1;
}

static void finish_batch(void)
{
    s32_rlock_lock(&objc_lock);
    int waiting = 0, count = 0;
    for (struct gclass *c = pending_classes; c; c = c->next) ++waiting;
    struct gclass **order = malloc((size_t)(waiting ? waiting : 1) * sizeof(*order));
    int progress = 1;
    while (progress) {
        progress = 0;
        struct gclass **link = &pending_classes;
        while (*link) {
            struct gclass *c = *link;
            if (resolve_class(c)) {
                c->resolved = c->peer->resolved = 1;
                *link = c->next;
                order[count++] = c;
                progress = 1;
            } else {
                link = &c->next;
            }
        }
    }
    for (int k = 0; k < count; ++k) fix_class_fields(order[k]);
    for (int k = 0; k < count; ++k) objc_shadow_install(order[k]);
    struct pending_category **link = &pending_categories;
    struct pending_category *attached_now = NULL;
    while (*link) {
        struct pending_category *p = *link;
        int attached;
        attach_category(p, &attached);
        if (attached) {
            *link = p->next;
            p->next = attached_now;
            attached_now = p;
        } else {
            link = &p->next;
        }
    }
    struct pending_ref **ref = &pending_refs;
    while (*ref) {
        struct pending_ref *r = *ref;
        uint32_t cls = objc_guest_class_named(r->name);
        if (cls) {
            gw32(r->slot, cls);
            *ref = r->next;
            free(r);
        } else {
            ref = &r->next;
        }
    }
    gclass_flush_cache();
    s32_rlock_unlock(&objc_lock);

    uint32_t load = sel_guest_name("load");
    for (int k = 0; k < count; ++k) {
        struct gmethod *m = gclass_find_own(order[k]->peer, load);
        if (m && !order[k]->loaded) {
            order[k]->loaded = 1;
            const uint32_t args[] = {order[k]->addr, load};
            cpu_call(m->imp, args, 2);
        }
    }
    while (attached_now) {
        struct pending_category *p = attached_now;
        attached_now = p->next;
        uint32_t list = gr32(p->address + 12);
        uint32_t n = list ? gr32(list + 4) : 0;
        for (uint32_t k = 0; k < n; ++k) {
            uint32_t entry = list + 8 + 12 * k;
            if (gr32(entry) == load) {
                const uint32_t args[] = {objc_guest_class_named(g2h(gr32(p->address + 4))), load};
                cpu_call(gr32(entry + 8), args, 2);
            }
        }
        free(p);
    }
    free(order);
}

static void process_image(struct gimage *image)
{
    const struct gsection *refs = loader_section(image, "__OBJC", "__message_refs");
    const struct gsection *modules = loader_section(image, "__OBJC", "__module_info");
    if (!refs && !modules) return;
    s32_rlock_lock(&objc_lock);
    if (refs) {
        for (uint32_t a = refs->addr; a + 4 <= refs->addr + refs->size; a += 4) {
            if (gr32(a)) gw32(a, sel_unique_image_string(gr32(a)));
        }
    }
    uint32_t protocol_isa = protocol_class_mirror();
    const struct gsection *protocols = loader_section(image, "__OBJC", "__protocol");
    if (protocols) {
        for (uint32_t a = protocols->addr; a + 20 <= protocols->addr + protocols->size; a += 20) {
            register_protocol(a, protocol_isa);
        }
    }
    if (modules) {
        for (uint32_t m = modules->addr; m + 16 <= modules->addr + modules->size;) {
            uint32_t size = gr32(m + 4);
            uint32_t symtab = gr32(m + 12);
            if (symtab && gmem_is_mapped(symtab, 12)) {
                uint32_t sel_count = gr32(symtab);
                uint32_t sel_refs = gr32(symtab + 4);
                for (uint32_t k = 0; sel_refs && k < sel_count; ++k) {
                    uint32_t slot = sel_refs + 4 * k;
                    if (gr32(slot)) gw32(slot, sel_unique_image_string(gr32(slot)));
                }
                uint32_t classes = gr16(symtab + 8), categories = gr16(symtab + 10);
                for (uint32_t k = 0; k < classes; ++k) register_class(image, gr32(symtab + 12 + 4 * k));
                for (uint32_t k = 0; k < categories; ++k) {
                    struct pending_category *p = calloc(1, sizeof(*p));
                    p->address = gr32(symtab + 12 + 4 * (classes + k));
                    p->image = image;
                    p->next = pending_categories;
                    pending_categories = p;
                }
            }
            m += size >= 16 ? size : 16;
        }
    }
    const struct gsection *class_refs = loader_section(image, "__OBJC", "__cls_refs");
    if (class_refs) {
        for (uint32_t a = class_refs->addr; a + 4 <= class_refs->addr + class_refs->size; a += 4) {
            uint32_t name = gr32(a);
            if (!name || gclass_at(name)) continue;
            struct pending_ref *r = calloc(1, sizeof(*r));
            r->slot = a;
            r->name = g2h(name);
            gw32(a, 0);
            r->next = pending_refs;
            pending_refs = r;
        }
    }
    s32_rlock_unlock(&objc_lock);
}

static int more_images_pending(struct gimage *image)
{
    for (struct gimage *i = image->next; i; i = i->next) {
        if (i->protected_ && !i->observed) return 1;
    }
    return 0;
}

static void observe_image(struct gimage *image)
{
    process_image(image);
    if (!more_images_pending(image)) finish_batch();
}

static const char *guest_string(uint32_t address)
{
    return address ? (const char *)g2h(address) : NULL;
}

static uint32_t nil_name;

static uint32_t class_name_of(uint32_t cls)
{
    if (!cls) {
        if (!nil_name) nil_name = gstrdup("nil");
        return nil_name;
    }
    return gr32(cls + GC_NAME);
}

static uint32_t object_class(uint32_t object)
{
    if (!object) return 0;
    struct gclass *g = objc_receiver_class(object);
    if (g) return gr32(object);
    id host = objc_from_guest(object);
    return host ? objc_mirror(object_getClass(host)) : 0;
}

static struct umap host_method_mirrors, mirrored_methods;

struct mirrored_method {
    Class cls;
    Method method;
};

static uint32_t host_method_mirror(Class cls, Method method, uint32_t gsel);

static uint32_t method_for(uint32_t cls, uint32_t gsel)
{
    if (!cls || !gsel) return 0;
    gsel = sel_canonical(gsel);
    struct gclass *g = gclass_at(cls);
    if (g) {
        struct gmethod *m = gclass_find(g, gsel);
        if (m) return m->entry;
    }
    Class host = objc_class_host(cls);
    if (!host && g) host = g->native;
    if (!host) return 0;
    struct gmethod *m = objc_host_method(host, gsel);
    if (m) return m->entry;
    if (s32_outlet_setter((id)host, host, sel_host(gsel))) return 0;
    return host_method_mirror(host, class_getInstanceMethod(host, sel_host(gsel)), gsel);
}

static uint32_t host_method_mirror(Class cls, Method method, uint32_t gsel)
{
    if (!method) return 0;
    s32_rlock_lock(&objc_lock);
    uint64_t v;
    if (!umap_get(&host_method_mirrors, (uintptr_t)method, &v)) {
        uint32_t entry = gcalloc(1, 12);
        gw32(entry, gsel);
        char *types = objc_guest_method_types(cls, method_getName(method));
        if (!types) types = strdup(method_getTypeEncoding(method));
        gw32(entry + 4, gstrdup(types));
        uint32_t size = otype_size(types, 1, NULL);
        int stret = otype_is_struct(types) && size != 1 && size != 2 && size != 4 && size != 8;
        free(types);
        gw32(entry + 8, objc_forwarder(stret));
        umap_put(&host_method_mirrors, (uintptr_t)method, entry);
        struct mirrored_method *mirrored = malloc(sizeof(*mirrored));
        mirrored->cls = cls;
        mirrored->method = method;
        umap_put(&mirrored_methods, entry, (uintptr_t)mirrored);
        v = entry;
    }
    s32_rlock_unlock(&objc_lock);
    return (uint32_t)v;
}

/* the method of the system behind an entry, and the class that has it */
static Method mirrored_method(uint32_t entry, Class *owner)
{
    uint64_t v = 0;
    s32_rlock_lock(&objc_lock);
    struct mirrored_method *m = umap_get(&mirrored_methods, entry, &v) ? (struct mirrored_method *)(uintptr_t)v : NULL;
    s32_rlock_unlock(&objc_lock);
    if (!m) return NULL;
    Class cls = m->cls;
    for (Class up; (up = class_getSuperclass(cls)) && class_getInstanceMethod(up, method_getName(m->method)) == m->method;) cls = up;
    *owner = cls;
    return m->method;
}

static uint32_t entry_imp(uint32_t entry)
{
    uint32_t imp = gr32(entry + 8), original;
    Class owner = Nil;
    Method method = objc_is_forwarder(imp) ? mirrored_method(entry, &owner) : NULL;
    if (!method || !(original = objc_original_imp(owner, method))) return imp;
    gw32(entry + 8, original);
    return original;
}

static uint32_t take_mirror(Method method)
{
    uint64_t v = 0;
    if (!method || !umap_get(&host_method_mirrors, (uintptr_t)method, &v)) return 0;
    umap_del(&host_method_mirrors, (uintptr_t)method);
    umap_del(&mirrored_methods, (uint32_t)v);
    return (uint32_t)v;
}

static struct gmethod *entry_among(const struct umap *classes, uint32_t entry)
{
    for (uint32_t k = 0; k < classes->capacity; ++k) {
        if (!classes->keys[k]) continue;
        struct gclass *g = (struct gclass *)(uintptr_t)classes->values[k];
        for (uint32_t j = 0; j < g->methods.capacity; ++j) {
            struct gmethod *m = (struct gmethod *)(uintptr_t)g->methods.values[j];
            if (g->methods.keys[j] && m->entry == entry) return m;
        }
    }
    return NULL;
}

static struct gmethod *gmethod_for_entry(uint32_t entry)
{
    s32_rlock_lock(&objc_lock);
    struct gmethod *m = entry_among(&class_at, entry);
    if (!m) m = entry_among(&category_by_class, entry);
    s32_rlock_unlock(&objc_lock);
    return m;
}

uint32_t objc_method_entry(uint32_t cls, uint32_t gsel) { return method_for(cls, gsel); }

static struct umap mirrored_protocols;

int objc_protocol_is_mirror(uint32_t protocol)
{
    s32_rlock_lock(&objc_lock);
    int found = umap_get(&mirrored_protocols, protocol, NULL);
    s32_rlock_unlock(&objc_lock);
    return found;
}

uint32_t objc_protocol_extension(uint32_t protocol)
{
    uint64_t v = 0;
    s32_rlock_lock(&objc_lock);
    umap_get(&protocol_extensions, protocol, &v);
    s32_rlock_unlock(&objc_lock);
    return (uint32_t)v;
}

uint32_t objc_protocol_named(const char *name)
{
    if (!name) return 0;
    s32_rlock_lock(&objc_lock);
    uint32_t p = (uint32_t)(uintptr_t)smap_get(&protocol_by_name, name);
    if (!p && objc_getProtocol(name)) {
        p = gcalloc(1, 20);
        gw32(p + 4, gstrdup(name));
        register_protocol(p, protocol_class_mirror());
        umap_put(&mirrored_protocols, p, 1);
    }
    s32_rlock_unlock(&objc_lock);
    return p;
}

void objc_register_protocol(uint32_t protocol)
{
    s32_rlock_lock(&objc_lock);
    register_protocol(protocol, protocol_class_mirror());
    s32_rlock_unlock(&objc_lock);
}

void objc_each_protocol(void (^use)(uint32_t protocol))
{
    s32_rlock_lock(&objc_lock);
    for (uint32_t k = 0; k < protocol_by_name.capacity; ++k)
        for (struct smap_entry *e = protocol_by_name.buckets[k]; e; e = e->next) use((uint32_t)(uintptr_t)e->value);
    s32_rlock_unlock(&objc_lock);
}

void objc_each_class(void (^use)(struct gclass *cls))
{
    s32_rlock_lock(&objc_lock);
    for (uint32_t k = 0; k < class_by_name.capacity; ++k)
        for (struct smap_entry *e = class_by_name.buckets[k]; e; e = e->next)
            if (e->value) use(e->value);
    s32_rlock_unlock(&objc_lock);
}

void objc_class_begin(uint32_t cls, uint32_t super)
{
    uint32_t meta = gr32(cls + GC_ISA);
    struct gclass *c = calloc(1, sizeof(*c)), *m = calloc(1, sizeof(*m)), *s = super ? gclass_at(super) : NULL;
    c->addr = cls;
    m->addr = meta;
    c->name = m->name = g2h(gr32(cls + GC_NAME));
    m->meta = 1;
    c->peer = m;
    m->peer = c;
    c->super = s;
    m->super = s ? s->peer : super ? NULL : c;
    c->native = s ? s->native : super ? objc_class_host(super) : [NSObject class];
    m->native = object_getClass((id)c->native);
    c->super_name = super ? g2h(gr32(super + GC_NAME)) : NULL;
    c->instance_size = gr32(cls + GC_SIZE);
    m->instance_size = gr32(meta + GC_SIZE);
    c->ivars = gr32(cls + GC_IVARS);
    c->protocols = gr32(cls + GC_PROTOCOLS);
    c->loaded = 1;
    s32_rlock_lock(&objc_lock);
    for (int k = 0; k < 2; ++k) {
        struct gclass *g = k ? m : c;
        for (uint32_t lists = gr32(g->addr + GC_METHODS); lists && gr32(lists) && gr32(lists) != 0xffffffffu; lists += 4)
            add_method_list(g, gr32(lists), Nil, Nil);
        umap_put(&class_at, g->addr, (uintptr_t)g);
        fixed_put(&fixed_class_at, g->addr, (uintptr_t)g);
    }
    s32_rlock_unlock(&objc_lock);
}

void objc_class_finish(struct gclass *cls)
{
    s32_rlock_lock(&objc_lock);
    smap_put(&class_by_name, cls->name, cls);
    cls->next = pending_classes;
    pending_classes = cls;
    s32_rlock_unlock(&objc_lock);
    finish_batch();
}

void objc_class_forget(struct gclass *cls)
{
    s32_rlock_lock(&objc_lock);
    if (smap_get(&class_by_name, cls->name) == cls) smap_put(&class_by_name, cls->name, NULL);
    cls->forgotten = 1;
    cls->resolved = 0;
    s32_rlock_unlock(&objc_lock);
}

uint32_t objc_class_handler;

BRIDGE(b_objc_getClass)
{
    uint32_t cls = objc_guest_class_named(AS(c, 0));
    if (!cls && A(c, 0) && objc_class_handler && (uint32_t)cpu_call(objc_class_handler, c->args, 1)) cls = objc_guest_class_named(AS(c, 0));
    R32(c, cls);
}

BRIDGE(b_objc_lookUpClass)
{
    R32(c, objc_guest_class_named(AS(c, 0)));
}

BRIDGE(b_objc_getRequiredClass)
{
    uint32_t cls = objc_guest_class_named(AS(c, 0));
    if (!cls) s32_fatal("objc_getRequiredClass: no class named %s", AS(c, 0));
    R32(c, cls);
}

BRIDGE(b_objc_getMetaClass)
{
    uint32_t cls = objc_guest_class_named(AS(c, 0));
    R32(c, cls ? gr32(cls + GC_ISA) : 0);
}

BRIDGE(b_objc_getProtocol)
{
    R32(c, objc_protocol_named(AS(c, 0)));
}

BRIDGE(b_objc_getClassList)
{
    uint32_t buffer = A(c, 0), capacity = A(c, 1), count = 0;
    s32_rlock_lock(&objc_lock);
    for (uint32_t k = 0; k < class_at.capacity; ++k) {
        if (!class_at.keys[k]) continue;
        struct gclass *g = (struct gclass *)(uintptr_t)class_at.values[k];
        if (g->meta || !g->resolved) continue;
        if (buffer && count < capacity) gw32(buffer + 4 * count, g->addr);
        ++count;
    }
    s32_rlock_unlock(&objc_lock);
    R32(c, count);
}

BRIDGE(b_class_getName)
{
    R32(c, class_name_of(A(c, 0)));
}

BRIDGE(b_class_getSuperclass)
{
    R32(c, A(c, 0) ? gr32(A(c, 0) + GC_SUPER) : 0);
}

BRIDGE(b_class_isMetaClass)
{
    R32(c, A(c, 0) && (gr32(A(c, 0) + GC_INFO) & GCLS_META) ? 1 : 0);
}

BRIDGE(b_class_getInstanceSize)
{
    R32(c, A(c, 0) ? gr32(A(c, 0) + GC_SIZE) : 0);
}

BRIDGE(b_class_getVersion)
{
    R32(c, A(c, 0) ? gr32(A(c, 0) + GC_VERSION) : 0);
}

BRIDGE(b_class_setVersion)
{
    if (A(c, 0)) gw32(A(c, 0) + GC_VERSION, A(c, 1));
}

BRIDGE(b_object_getClass)
{
    R32(c, object_class(A(c, 0)));
}

BRIDGE(b_object_getClassName)
{
    R32(c, class_name_of(object_class(A(c, 0))));
}

BRIDGE(b_object_setClass)
{
    uint32_t object = A(c, 0), cls = A(c, 1);
    uint32_t old = object_class(object);
    if (!object || !cls) {
        R32(c, old);
        return;
    }
    if (objc_receiver_class(object)) {
        gw32(object, cls);
        struct gclass *g = gclass_at(cls);
        id twin = twin_is_block(object) ? twin_host(object) : nil;
        if (twin && g && g->shadow) object_setClass(twin, g->shadow);
    } else {
        id host = objc_from_guest(object);
        Class target = objc_class_host(cls);
        if (host && target) object_setClass(host, target);
    }
    R32(c, old);
}

BRIDGE(b_class_getInstanceMethod)
{
    R32(c, method_for(A(c, 0), A(c, 1)));
}

BRIDGE(b_class_copyMethodList)
{
    uint32_t cls = A(c, 0), out = A(c, 1);
    uint32_t *entries = NULL;
    unsigned count = 0, capacity = 0;
    struct gclass *g = cls ? gclass_at(cls) : NULL;
    if (g) {
        s32_rlock_lock(&objc_lock);
        capacity = g->methods.capacity;
        entries = calloc(capacity + 1, sizeof(uint32_t));
        for (uint32_t k = 0; k < g->methods.capacity; ++k) {
            if (g->methods.keys[k]) entries[count++] = ((struct gmethod *)(uintptr_t)g->methods.values[k])->entry;
        }
        s32_rlock_unlock(&objc_lock);
    } else if (cls) {
        Class host = objc_class_host(cls);
        unsigned n = 0;
        Method *list = host ? class_copyMethodList(host, &n) : NULL;
        struct gclass *cat = host ? objc_host_category_record(host, 0) : NULL;
        capacity = n + (cat ? cat->methods.capacity : 0);
        entries = calloc(capacity + 1, sizeof(uint32_t));
        for (unsigned k = 0; k < n; ++k) {
            uint32_t gsel = sel_guest(method_getName(list[k]));
            struct gmethod *m = cat ? gclass_find_own(cat, gsel) : NULL;
            uint32_t entry = m ? m->entry : host_method_mirror(host, list[k], gsel);
            if (entry) entries[count++] = entry;
        }
        free(list);
        if (cat) {
            s32_rlock_lock(&objc_lock);
            for (uint32_t k = 0; k < cat->methods.capacity; ++k) {
                if (!cat->methods.keys[k]) continue;
                uint32_t entry = ((struct gmethod *)(uintptr_t)cat->methods.values[k])->entry;
                int seen = 0;
                for (unsigned j = 0; j < count && !seen; ++j) seen = entries[j] == entry;
                if (!seen && count < capacity) entries[count++] = entry;
            }
            s32_rlock_unlock(&objc_lock);
        }
    }
    uint32_t result = count ? gcalloc(count + 1, 4) : 0;
    if (!result) count = 0;
    for (unsigned k = 0; k < count; ++k) gw32(result + 4 * k, entries[k]);
    free(entries);
    if (out) gw32(out, count);
    R32(c, result);
}

BRIDGE(b_class_getClassMethod)
{
    R32(c, A(c, 0) ? method_for(gr32(A(c, 0) + GC_ISA), A(c, 1)) : 0);
}

BRIDGE(b_class_getMethodImplementation)
{
    uint32_t m = method_for(A(c, 0), A(c, 1));
    R32(c, m ? entry_imp(m) : objc_forwarder(0));
}

BRIDGE(b_class_getMethodImplementation_stret)
{
    uint32_t m = method_for(A(c, 0), A(c, 1));
    R32(c, m ? entry_imp(m) : objc_forwarder(1));
}

BRIDGE(b_class_respondsToSelector)
{
    R32(c, method_for(A(c, 0), A(c, 1)) ? 1 : 0);
}

int objc_add_method(uint32_t cls, uint32_t gsel, uint32_t imp, uint32_t types, int replace, uint32_t *old)
{
    gsel = sel_canonical(gsel);
    struct gclass *g = gclass_at(cls);
    Class host = Nil;
    if (!g) {
        host = objc_class_host(cls);
        if (!host) return 0;
        g = objc_host_category_record(host, 1);
    }
    s32_rlock_lock(&objc_lock);
    struct gmethod *existing = gclass_find_own(g, gsel);
    if (existing) {
        const uint32_t before = existing->imp;
        if (old) *old = before;
        if (replace) {
            existing->imp = imp;
            gw32(existing->entry + 8, imp);
        }
        s32_rlock_unlock(&objc_lock);
        if (replace) objc_implementation_changed(existing, before);
        gclass_flush_cache();
        return replace;
    }
    Method replaced = NULL;
    int replaces = 0;
    if (host) {
        SEL sel = sel_host(gsel);
        Class parent = class_getSuperclass(host);
        replaced = class_getInstanceMethod(host, sel);
        replaces = replaced != NULL;
        if (parent && replaced == class_getInstanceMethod(parent, sel)) replaced = NULL;
    }
    if (replaced && !replace) {
        s32_rlock_unlock(&objc_lock);
        return 0;
    }
    if (old) {
        uint32_t found = replaced ? method_for(cls, gsel) : 0;
        *old = found ? entry_imp(found) : 0;
    }
    /* the system passes what its method takes, whatever types the program gives */
    uint32_t passed = types;
    Method known = replaces ? class_getInstanceMethod(host, sel_host(gsel)) : NULL;
    if (known && !(types && types_compatible(method_getTypeEncoding(known), g2h(types))))
        passed = gr32(host_method_mirror(host, known, gsel) + 4);
    if (replaced) types = passed;
    uint32_t entry = take_mirror(replaced);
    if (!entry) entry = gcalloc(1, 12);
    gw32(entry, gsel);
    gw32(entry + 4, types);
    gw32(entry + 8, imp);
    struct gmethod *m = calloc(1, sizeof(*m));
    m->sel = gsel;
    m->types = passed;
    m->imp = imp;
    m->entry = entry;
    m->owner = g;
    m->replaces = replaces;
    umap_put(&g->methods, gsel, (uintptr_t)m);
    s32_rlock_unlock(&objc_lock);
    Class target = host ? host : g->shadow;
    if (target) objc_install_method(target, m, host ? host : class_getSuperclass(target), 1);
    if (!host) objc_implementation_changed(m, 0);
    gclass_flush_cache();
    return 1;
}

BRIDGE(b_class_addMethod)
{
    R32(c, objc_add_method(A(c, 0), A(c, 1), A(c, 2), A(c, 3), 0, NULL));
}

BRIDGE(b_class_replaceMethod)
{
    uint32_t old = 0;
    objc_add_method(A(c, 0), A(c, 1), A(c, 2), A(c, 3), 1, &old);
    R32(c, old);
}

BRIDGE(b_method_getName)
{
    R32(c, A(c, 0) ? gr32(A(c, 0)) : 0);
}

BRIDGE(b_method_getTypeEncoding)
{
    R32(c, A(c, 0) ? gr32(A(c, 0) + 4) : 0);
}

BRIDGE(b_method_getImplementation)
{
    R32(c, A(c, 0) ? entry_imp(A(c, 0)) : 0);
}

static uint32_t set_imp(uint32_t entry, uint32_t imp)
{
    if (!entry) return 0;
    uint32_t old = entry_imp(entry);
    Class owner = Nil;
    if (mirrored_method(entry, &owner)) {
        objc_add_method(objc_mirror(owner), gr32(entry), imp, gr32(entry + 4), 1, NULL);
        return old;
    }
    gw32(entry + 8, imp);
    struct gmethod *m = gmethod_for_entry(entry);
    if (m) {
        m->imp = imp;
        objc_implementation_changed(m, old);
    }
    gclass_flush_cache();
    return old;
}

BRIDGE(b_method_setImplementation)
{
    R32(c, set_imp(A(c, 0), A(c, 1)));
}

BRIDGE(b_method_exchangeImplementations)
{
    uint32_t a = A(c, 0), b = A(c, 1);
    if (!a || !b) return;
    uint32_t ia = entry_imp(a), ib = entry_imp(b);
    set_imp(a, ib);
    set_imp(b, ia);
}

BRIDGE(b_method_getNumberOfArguments)
{
    const char *types = A(c, 0) ? guest_string(gr32(A(c, 0) + 4)) : NULL;
    const char *args[64];
    int n = types ? otype_method_args(types, args, 64) : 0;
    R32(c, n > 0 ? (uint32_t)(n - 1) : 0);
}

BRIDGE(b_class_getInstanceVariable)
{
    struct gclass *g = gclass_at(A(c, 0));
    R32(c, g && AS(c, 1) ? gclass_find_ivar(g, AS(c, 1), NULL) : 0);
}

BRIDGE(b_ivar_getName)
{
    R32(c, A(c, 0) ? gr32(A(c, 0)) : 0);
}

BRIDGE(b_ivar_getTypeEncoding)
{
    R32(c, A(c, 0) ? gr32(A(c, 0) + 4) : 0);
}

BRIDGE(b_ivar_getOffset)
{
    R32(c, A(c, 0) ? gr32(A(c, 0) + 8) : 0);
}

BRIDGE(b_object_getInstanceVariable)
{
    uint32_t object = A(c, 0);
    struct gclass *g = objc_receiver_class(object);
    uint32_t ivar = g && AS(c, 1) ? gclass_find_ivar(g, AS(c, 1), NULL) : 0;
    if (A(c, 2)) gw32(A(c, 2), ivar ? gr32(object + gr32(ivar + 8)) : 0);
    R32(c, ivar);
}

BRIDGE(b_object_setInstanceVariable)
{
    uint32_t object = A(c, 0);
    struct gclass *g = objc_receiver_class(object);
    uint32_t ivar = g && AS(c, 1) ? gclass_find_ivar(g, AS(c, 1), NULL) : 0;
    if (ivar) gw32(object + gr32(ivar + 8), A(c, 2));
    R32(c, ivar);
}

BRIDGE(b_object_getIndexedIvars)
{
    struct gclass *g = objc_receiver_class(A(c, 0));
    R32(c, g ? A(c, 0) + g->instance_size : 0);
}

BRIDGE(b_sel_registerName)
{
    R32(c, sel_guest_name(AS(c, 0)));
}

BRIDGE(b_sel_getName)
{
    R32(c, A(c, 0));
}

BRIDGE(b_sel_isEqual)
{
    R32(c, sel_canonical(A(c, 0)) == sel_canonical(A(c, 1)));
}

BRIDGE(b_sel_isMapped)
{
    R32(c, A(c, 0) != 0);
}

BRIDGE(b_objc_flush_caches)
{
    gclass_flush_cache();
}

static BOOL (*try_enter)(id object); /* from libobjc, macOS 10.15 */

__attribute__((constructor)) static void find_try_enter(void) { try_enter = (BOOL (*)(id))dlsym(RTLD_DEFAULT, "objc_sync_try_enter"); }

static int entered(void *object) { return try_enter(object); }

BRIDGE(b_objc_sync_enter)
{
    id object = objc_from_guest(A(c, 0));
    if (object && try_enter && pthread_main_np()) {
        if (!try_enter(object)) {
            if (s32_main_locks_plainly()) objc_sync_enter(object);
            else s32_main_until(object, 1, entered, object);
        }
        R32(c, OBJC_SYNC_SUCCESS);
        return;
    }
    R32(c, object ? (uint32_t)objc_sync_enter(object) : 0);
}

BRIDGE(b_objc_sync_exit)
{
    id object = objc_from_guest(A(c, 0));
    R32(c, object ? (uint32_t)objc_sync_exit(object) : 0);
    if (object && __atomic_load_n(&s32_main_wants, __ATOMIC_SEQ_CST) == object) s32_main_unlocked();
}

/* the calls that made @synchronized a monitor: a waiter gives the object's lock up however often it holds it */
struct monitor_wait {
    id object;
    int woken;
    struct monitor_wait *next;
};
static struct monitor_wait *monitor_waits;
static pthread_mutex_t monitor_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t monitor_change = PTHREAD_COND_INITIALIZER;
enum { SYNC_TIMED_OUT = -2 };

BRIDGE(b_objc_sync_wait)
{
    id object = objc_from_guest(A(c, 0));
    long long limit = (long long)AQ(c, 1);
    struct monitor_wait self = {object, 0, NULL}, **link;
    int held = 0, late = 0;
    pthread_mutex_lock(&monitor_lock);
    while (object && objc_sync_exit(object) == OBJC_SYNC_SUCCESS) ++held;
    if (!held) {
        pthread_mutex_unlock(&monitor_lock);
        R32(c, (uint32_t)OBJC_SYNC_NOT_OWNING_THREAD_ERROR);
        return;
    }
    for (link = &monitor_waits; *link;) link = &(*link)->next;
    *link = &self;
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += limit / 1000;
    until.tv_nsec += limit % 1000 * 1000000;
    if (until.tv_nsec >= 1000000000) until.tv_nsec -= 1000000000, ++until.tv_sec;
    while (!self.woken && !late)
        late = (limit > 0 ? pthread_cond_timedwait(&monitor_change, &monitor_lock, &until) : pthread_cond_wait(&monitor_change, &monitor_lock)) == ETIMEDOUT;
    for (link = &monitor_waits; *link != &self;) link = &(*link)->next;
    *link = self.next;
    pthread_mutex_unlock(&monitor_lock);
    while (held--) objc_sync_enter(object);
    R32(c, self.woken ? 0 : (uint32_t)SYNC_TIMED_OUT);
}

static void monitor_wake(struct gcall *c, int all)
{
    id object = objc_from_guest(A(c, 0));
    if (!object || objc_sync_exit(object) != OBJC_SYNC_SUCCESS) {
        R32(c, (uint32_t)OBJC_SYNC_NOT_OWNING_THREAD_ERROR);
        return;
    }
    objc_sync_enter(object);
    pthread_mutex_lock(&monitor_lock);
    for (struct monitor_wait *w = monitor_waits; w; w = w->next) {
        if (w->object != object || w->woken) continue;
        w->woken = 1;
        if (!all) break;
    }
    pthread_cond_broadcast(&monitor_change);
    pthread_mutex_unlock(&monitor_lock);
    R32(c, 0);
}
BRIDGE(b_objc_sync_notify) { monitor_wake(c, 0); }
BRIDGE(b_objc_sync_notifyAll) { monitor_wake(c, 1); }

BRIDGE(b_objc_setAssociatedObject)
{
    id object = objc_from_guest(A(c, 0));
    if (object) objc_setAssociatedObject(object, (const void *)(uintptr_t)A(c, 1), objc_from_guest(A(c, 2)), A(c, 3));
}

BRIDGE(b_objc_getAssociatedObject)
{
    id object = objc_from_guest(A(c, 0));
    R32(c, object ? objc_to_guest(objc_getAssociatedObject(object, (const void *)(uintptr_t)A(c, 1))) : 0);
}

BRIDGE(b_objc_removeAssociatedObjects)
{
    id object = objc_from_guest(A(c, 0));
    if (object) objc_removeAssociatedObjects(object);
}

BRIDGE(b_protocol_getName)
{
    R32(c, A(c, 0) ? gr32(A(c, 0) + 4) : 0);
}

static int guest_conforms(uint32_t list, const char *name, int depth)
{
    for (; list && depth < 16; list = gr32(list)) {
        uint32_t count = gr32(list + 4);
        for (uint32_t k = 0; k < count; ++k) {
            uint32_t p = gr32(list + 8 + 4 * k);
            if (!p) continue;
            const char *pname = guest_string(gr32(p + 4));
            if (pname && !strcmp(pname, name)) return 1;
            if (guest_conforms(gr32(p + 8), name, depth + 1)) return 1;
        }
    }
    return 0;
}

BRIDGE(b_class_conformsToProtocol)
{
    uint32_t cls = A(c, 0), protocol = A(c, 1);
    const char *name = protocol ? guest_string(gr32(protocol + 4)) : NULL;
    if (!cls || !name) {
        R32(c, 0);
        return;
    }
    struct gclass *g = gclass_at(cls);
    if (g) {
        R32(c, (uint32_t)guest_conforms(g->protocols, name, 0));
        return;
    }
    Class host = objc_class_host(cls);
    Protocol *p = objc_getProtocol(name);
    R32(c, host && p && class_conformsToProtocol(host, p));
}

static uint32_t mutation_handler;

void objc_set_mutation_handler(uint32_t handler) { mutation_handler = handler; }

BRIDGE(b_objc_enumerationMutation)
{
    if (mutation_handler) {
        cpu_call(mutation_handler, c->args, 1);
        return;
    }
    id object = objc_from_guest(A(c, 0));
    @try {
        objc_enumerationMutation(object);
    } @catch (id exception) {
        objc_throw_to_guest(c, exception);
    }
}

static const struct bridge_def objc_runtime_bridges[] = {
    BFN("_objc_getClass", b_objc_getClass),
    BFN("_objc_lookUpClass", b_objc_lookUpClass),
    BFN("_objc_getRequiredClass", b_objc_getRequiredClass),
    BFN("_objc_getMetaClass", b_objc_getMetaClass),
    BFN("_objc_getProtocol", b_objc_getProtocol),
    BFN("_objc_getClassList", b_objc_getClassList),
    BFN("_class_getName", b_class_getName),
    BFN("_class_getSuperclass", b_class_getSuperclass),
    BFN("_class_isMetaClass", b_class_isMetaClass),
    BFN("_class_getInstanceSize", b_class_getInstanceSize),
    BFN("_class_getVersion", b_class_getVersion),
    BFN("_class_setVersion", b_class_setVersion),
    BFN("_object_getClass", b_object_getClass),
    BFN("_object_getClassName", b_object_getClassName),
    BFN("_object_setClass", b_object_setClass),
    BFN("_class_getInstanceMethod", b_class_getInstanceMethod),
    BFN("_class_copyMethodList", b_class_copyMethodList),
    BFN("_class_getClassMethod", b_class_getClassMethod),
    BFN("_class_getMethodImplementation", b_class_getMethodImplementation),
    BFN("_class_getMethodImplementation_stret", b_class_getMethodImplementation_stret),
    BFN("_class_lookupMethod", b_class_getMethodImplementation),
    BFN("_class_respondsToSelector", b_class_respondsToSelector),
    BFN("_class_addMethod", b_class_addMethod),
    BFN("_class_replaceMethod", b_class_replaceMethod),
    BFN("_class_getInstanceVariable", b_class_getInstanceVariable),
    BFN("_class_conformsToProtocol", b_class_conformsToProtocol),
    BFN("_method_getName", b_method_getName),
    BFN("_method_getTypeEncoding", b_method_getTypeEncoding),
    BFN("_method_getImplementation", b_method_getImplementation),
    BFN("_method_setImplementation", b_method_setImplementation),
    BFN("_method_exchangeImplementations", b_method_exchangeImplementations),
    BFN("_method_getNumberOfArguments", b_method_getNumberOfArguments),
    BFN("_ivar_getName", b_ivar_getName),
    BFN("_ivar_getTypeEncoding", b_ivar_getTypeEncoding),
    BFN("_ivar_getOffset", b_ivar_getOffset),
    BFN("_object_getInstanceVariable", b_object_getInstanceVariable),
    BFN("_object_setInstanceVariable", b_object_setInstanceVariable),
    BFN("_object_getIndexedIvars", b_object_getIndexedIvars),
    BFN("_sel_registerName", b_sel_registerName),
    BFN("_sel_getUid", b_sel_registerName),
    BFN("_sel_getName", b_sel_getName),
    BFN("_sel_isEqual", b_sel_isEqual),
    BFN("_sel_isMapped", b_sel_isMapped),
    BFN("__objc_flush_caches", b_objc_flush_caches),
    BFN("_objc_sync_enter", b_objc_sync_enter),
    BFN("_objc_sync_wait", b_objc_sync_wait),
    BFN("_objc_sync_notify", b_objc_sync_notify),
    BFN("_objc_sync_notifyAll", b_objc_sync_notifyAll),
    BFN("_objc_sync_exit", b_objc_sync_exit),
    BFN("_objc_setAssociatedObject", b_objc_setAssociatedObject),
    BFN("_objc_getAssociatedObject", b_objc_getAssociatedObject),
    BFN("_objc_removeAssociatedObjects", b_objc_removeAssociatedObjects),
    BFN("_protocol_getName", b_protocol_getName),
    BFN("_objc_enumerationMutation", b_objc_enumerationMutation),
};

void objc_register_shadow(struct gclass *cls, Class shadow)
{
    s32_rlock_lock(&objc_lock);
    cls->shadow = shadow;
    cls->peer->shadow = object_getClass((id)shadow);
    umap_put(&class_by_shadow, (uintptr_t)shadow, (uintptr_t)cls);
    umap_put(&class_by_shadow, (uintptr_t)cls->peer->shadow, (uintptr_t)cls->peer);
    s32_rlock_unlock(&objc_lock);
}

/* an exception the host throws where no guest code can catch it ends the program without passing b_report_uncaught */
static NSUncaughtExceptionHandler *next_uncaught;

static void host_uncaught(NSException *exception)
{
    char what[400];
    snprintf(what, sizeof(what), "uncaught exception '%s', reason: '%s'", [[exception name] UTF8String],
             [[exception reason] UTF8String]);
    s32_record_crash(what, "macOS");
    if (next_uncaught) next_uncaught(exception);
}

void bridge_objc_register(void)
{
    next_uncaught = NSGetUncaughtExceptionHandler();
    NSSetUncaughtExceptionHandler(host_uncaught);
    objc_runtime_register();
    objc_msg_register();
    objc_foundation_register();
    objc_runtime_more_register();
}

void objc_runtime_register(void)
{
    bridge_register(objc_runtime_bridges, sizeof(objc_runtime_bridges) / sizeof(objc_runtime_bridges[0]));
    handle_set_isa_provider(objc_isa_and_size);
    handle_set_object_hooks(identity_for_host, identity_for_guest);
    loader_add_image_observer(observe_image);
}
