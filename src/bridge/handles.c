#include "handles.h"
#include "../gmem.h"
#include "../log.h"

#include <dlfcn.h>
#include <malloc/malloc.h>
#include <objc/runtime.h>
#include <pthread.h>
#include <stdlib.h>

struct slot {
    const void *host;
    const void *isa;
    uint32_t handle;
    uint32_t opaque;
    const struct handle_class *cls;
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct slot *table;
static uint32_t table_capacity;
static uint32_t table_count;
static uint32_t next_handle = HANDLE_BASE;
static uint32_t mapped_end = HANDLE_BASE;
static uint32_t free_list;
static uint32_t live;
enum { CHUNK_SLOTS = 4096, CHUNKS = HANDLE_SIZE / HANDLE_STRIDE / CHUNK_SLOTS };
static const void **host_chunks[CHUNKS];
static uint32_t (*isa_provider)(const void *host);
static void (*layout_provider)(const void *host, uint32_t handle);
static uint32_t (*object_to_guest)(const void *host);
static void *(*object_to_host)(uint32_t guest);

static uint32_t hash_pointer(const void *host)
{
    uint64_t v = (uint64_t)(uintptr_t)host;
    v ^= v >> 33;
    v *= 0xff51afd7ed558ccdull;
    v ^= v >> 33;
    return (uint32_t)v;
}

static void grow_locked(void)
{
    uint32_t capacity = table_capacity ? table_capacity * 2 : 4096;
    struct slot *bigger = calloc(capacity, sizeof(*bigger));
    if (!bigger) s32_fatal("out of memory for host object handles");
    for (uint32_t k = 0; k < table_capacity; ++k) {
        if (!table[k].host) continue;
        uint32_t h = hash_pointer(table[k].host) & (capacity - 1);
        while (bigger[h].host) h = (h + 1) & (capacity - 1);
        bigger[h] = table[k];
    }
    free(table);
    table = bigger;
    table_capacity = capacity;
}

static struct slot *find_locked(const void *host)
{
    if (!table_capacity) return NULL;
    uint32_t h = hash_pointer(host) & (table_capacity - 1);
    while (table[h].host) {
        if (table[h].host == host) return &table[h];
        h = (h + 1) & (table_capacity - 1);
    }
    return NULL;
}

static void remove_locked(const void *host)
{
    if (!table_capacity) return;
    uint32_t h = hash_pointer(host) & (table_capacity - 1);
    while (table[h].host && table[h].host != host) h = (h + 1) & (table_capacity - 1);
    if (!table[h].host) return;
    table[h].host = NULL;
    --table_count;
    uint32_t next = (h + 1) & (table_capacity - 1);
    while (table[next].host) {
        struct slot moved = table[next];
        table[next].host = NULL;
        --table_count;
        uint32_t target = hash_pointer(moved.host) & (table_capacity - 1);
        while (table[target].host) target = (target + 1) & (table_capacity - 1);
        table[target] = moved;
        ++table_count;
        next = (next + 1) & (table_capacity - 1);
    }
}

void handles_init(void)
{
    if (!gmem_map(HANDLE_BASE, HANDLE_SIZE, GPROT_RW, 1)) s32_fatal("could not reserve the handle region");
    mapped_end = HANDLE_BASE + HANDLE_SIZE;
}

static const void **host_cell(uint32_t handle, int create)
{
    uint32_t index = (handle - HANDLE_BASE) / HANDLE_STRIDE;
    const void **chunk = __atomic_load_n(&host_chunks[index / CHUNK_SLOTS], __ATOMIC_ACQUIRE);
    if (!chunk && create) {
        chunk = calloc(CHUNK_SLOTS, sizeof(*chunk));
        if (!chunk) s32_fatal("out of memory for host object handles");
        __atomic_store_n(&host_chunks[index / CHUNK_SLOTS], chunk, __ATOMIC_RELEASE);
    }
    return chunk ? &chunk[index % CHUNK_SLOTS] : NULL;
}

static uint32_t allocate_locked(void)
{
    if (free_list) {
        uint32_t handle = free_list;
        free_list = gr32(handle + 8);
        return handle;
    }
    if (next_handle + HANDLE_STRIDE > mapped_end) s32_fatal("out of guest handles for host objects");
    uint32_t handle = next_handle;
    next_handle += HANDLE_STRIDE;
    return handle;
}

uint32_t handle_existing(const void *host)
{
    if (!host) return 0;
    pthread_mutex_lock(&lock);
    struct slot *s = find_locked(host);
    uint32_t handle = s ? s->handle : 0;
    pthread_mutex_unlock(&lock);
    return handle;
}

static uint32_t make_handle(const void *host, int object, int *created);

uint32_t handle_for(const void *host)
{
    if (host && object_to_guest) {
        uint32_t guest = object_to_guest(host);
        if (guest) return guest;
    }
    return make_handle(host, 1, NULL);
}

uint32_t handle_for_created(const void *host, int *created)
{
    *created = 0;
    if (host && object_to_guest) {
        uint32_t guest = object_to_guest(host);
        if (guest) return guest;
    }
    return make_handle(host, 1, created);
}

uint32_t handle_for_opaque(const void *host)
{
    return make_handle(host, 0, NULL);
}

static Class class_of(const void *host)
{
    return object_getClass((id)(uintptr_t)host);
}

static int related(Class a, Class b)
{
    return a == b || class_getSuperclass(a) == b || class_getSuperclass(b) == a;
}

static uint32_t make_handle(const void *host, int object, int *created)
{
    if (!host) return 0;
    pthread_mutex_lock(&lock);
    struct slot *s = find_locked(host);
    if (s && !(object && s->opaque)) {
        uint32_t handle = s->handle;
        Class now = object && !s->opaque && s->isa ? class_of(host) : NULL;
        if (now && now != (Class)s->isa) {
            /* another object lives there now */
            if (!related(now, (Class)s->isa) && isa_provider) gw32(handle, isa_provider(host));
            s->isa = now;
        }
        pthread_mutex_unlock(&lock);
        return handle;
    }
    /* An object at the address of freed memory whose handle was never dropped is not that memory. */
    if (s) remove_locked(host);
    if (created) *created = 1;
    if ((table_count + 1) * 2 > table_capacity) grow_locked();
    uint32_t handle = allocate_locked();
    __atomic_store_n(host_cell(handle, 1), host, __ATOMIC_RELEASE);
    struct guest_proxy proxy = {object && isa_provider ? isa_provider(host) : 0, HANDLE_MAGIC, {0, 0}};
    memcpy(g2h(handle), &proxy, sizeof(proxy));
    uint32_t h = hash_pointer(host) & (table_capacity - 1);
    while (table[h].host) h = (h + 1) & (table_capacity - 1);
    table[h].host = host;
    table[h].isa = object && isa_provider ? class_of(host) : NULL;
    table[h].handle = handle;
    table[h].opaque = !object;
    table[h].cls = NULL;
    ++table_count;
    ++live;
    pthread_mutex_unlock(&lock);
    if (object && layout_provider) layout_provider(host, handle);
    return handle;
}

int handle_is(uint32_t guest)
{
    if (guest < HANDLE_BASE || guest >= next_handle || (guest - HANDLE_BASE) % HANDLE_STRIDE) return 0;
    return gr32(guest + 4) == HANDLE_MAGIC;
}

void *handle_host(uint32_t handle)
{
    if (!handle_is(handle)) return handle && object_to_host ? object_to_host(handle) : NULL;
    const void **cell = host_cell(handle, 0);
    return cell ? (void *)__atomic_load_n(cell, __ATOMIC_ACQUIRE) : NULL;
}

static int is_tagged(const void *p)
{
#if defined(__arm64__) || defined(__aarch64__)
    return (intptr_t)p < 0;
#else
    return ((uintptr_t)p & 1) != 0;
#endif
}

static int mapped_by_an_image(const void *p)
{
    Dl_info info;
    return dladdr(p, &info) != 0;
}

/* The object behind a handle was freed, or its memory holds something else by now. */
int handle_object_gone(uint32_t handle)
{
    if (!handle_is(handle)) return 0;
    pthread_mutex_lock(&lock);
    const void **cell = host_cell(handle, 0);
    const void *host = cell ? *cell : NULL;
    struct slot *s = host ? find_locked(host) : NULL;
    const void *isa = s && s->handle == handle && !s->opaque ? s->isa : NULL;
    pthread_mutex_unlock(&lock);
    if (!isa || is_tagged(host) || h_in_guest(host) || mapped_by_an_image(host)) return 0;
    if (!malloc_size(host)) return 1;
    const void *now = class_of(host);
    if (now == isa) return 0;
    return !now || (!malloc_size(now) && !mapped_by_an_image(now)) || !related((Class)now, (Class)isa);
}

int handle_is_opaque(uint32_t handle)
{
    if (!handle_is(handle)) return 0;
    pthread_mutex_lock(&lock);
    const void **cell = host_cell(handle, 0);
    struct slot *s = cell && *cell ? find_locked(*cell) : NULL;
    int opaque = cell && *cell && (!s || s->handle != handle || s->opaque);
    pthread_mutex_unlock(&lock);
    return opaque;
}

void handle_set_class(uint32_t handle, const struct handle_class *cls)
{
    if (!handle_is(handle)) return;
    pthread_mutex_lock(&lock);
    const void **cell = host_cell(handle, 0);
    struct slot *s = cell && *cell ? find_locked(*cell) : NULL;
    if (s) s->cls = cls;
    pthread_mutex_unlock(&lock);
}

const struct handle_class *handle_class_of(uint32_t handle)
{
    if (!handle_is(handle)) return NULL;
    pthread_mutex_lock(&lock);
    const void **cell = host_cell(handle, 0);
    struct slot *s = cell && *cell ? find_locked(*cell) : NULL;
    const struct handle_class *cls = s ? s->cls : NULL;
    pthread_mutex_unlock(&lock);
    return cls;
}

/* For the moment before the host frees something: another thread may be given the same address at once, and needs a new
   handle for it. This one still leads to the host. */
void handle_detach(uint32_t handle)
{
    if (!handle_is(handle)) return;
    pthread_mutex_lock(&lock);
    const void **cell = host_cell(handle, 0);
    struct slot *s = cell && *cell ? find_locked(*cell) : NULL;
    if (s && s->handle == handle) remove_locked(*cell);
    pthread_mutex_unlock(&lock);
}

void handle_drop(uint32_t handle)
{
    if (!handle_is(handle)) return;
    pthread_mutex_lock(&lock);
    const void **cell = host_cell(handle, 0);
    const void *host = cell ? *cell : NULL;
    struct slot *s = host ? find_locked(host) : NULL;
    if (s && s->handle == handle) remove_locked(host);
    if (cell) __atomic_store_n(cell, NULL, __ATOMIC_RELEASE);
    gw32(handle, 0);
    gw32(handle + 4, 0);
    gw32(handle + 8, free_list);
    gw32(handle + 12, 0);
    free_list = handle;
    --live;
    pthread_mutex_unlock(&lock);
}

void handle_set_isa_provider(uint32_t (*provider)(const void *host))
{
    isa_provider = provider;
}

void handle_set_layout_provider(void (*provider)(const void *host, uint32_t handle))
{
    layout_provider = provider;
}

void handle_set_object_hooks(uint32_t (*to_guest)(const void *host), void *(*to_host)(uint32_t guest))
{
    object_to_guest = to_guest;
    object_to_host = to_host;
}

uint32_t handle_count(void)
{
    return live;
}

__attribute__((weak)) const void *s32_cf_from_guest(uint32_t value)
{
    return handle_host(value);
}

__attribute__((weak)) uint32_t s32_cf_to_guest(const void *object)
{
    return handle_for(object);
}
