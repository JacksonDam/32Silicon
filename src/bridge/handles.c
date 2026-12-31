#include "handles.h"
#include "../gmem.h"
#include "../log.h"
#include "../fork_locks.h"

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
static uint32_t live;

/* A handle has as much memory as the object had on Mac OS X, because a program's categories may write to its instance
   variables: more[] is how many places of 16 bytes it takes after the first. */
enum { PLACES = 64 };
static uint8_t more[HANDLE_SIZE / HANDLE_STRIDE];
static uint32_t free_lists[PLACES];

enum { CHUNK_SLOTS = 4096, CHUNKS = HANDLE_SIZE / HANDLE_STRIDE / CHUNK_SLOTS };
static const void **host_chunks[CHUNKS];
static uint32_t (*isa_provider)(const void *host, uint32_t *size);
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
    s32_fork_lock(&lock, 0);
    if (!gmem_map(HANDLE_BASE, HANDLE_SIZE, GPROT_RW, 1)) s32_fatal("could not reserve the handle region");
    mapped_end = HANDLE_BASE + HANDLE_SIZE;
}

static uint32_t index_of(uint32_t handle) { return (handle - HANDLE_BASE) / HANDLE_STRIDE; }

static const void **host_cell(uint32_t handle, int create)
{
    uint32_t index = index_of(handle);
    const void **chunk = __atomic_load_n(&host_chunks[index / CHUNK_SLOTS], __ATOMIC_ACQUIRE);
    if (!chunk && create) {
        chunk = calloc(CHUNK_SLOTS, sizeof(*chunk));
        if (!chunk) s32_fatal("out of memory for host object handles");
        __atomic_store_n(&host_chunks[index / CHUNK_SLOTS], chunk, __ATOMIC_RELEASE);
    }
    return chunk ? &chunk[index % CHUNK_SLOTS] : NULL;
}

static uint32_t places_for(uint32_t size)
{
    uint32_t places = (size + HANDLE_STRIDE - 1) / HANDLE_STRIDE;
    return places < 1 ? 1 : places > PLACES ? PLACES : places;
}

static uint32_t allocate_locked(uint32_t places)
{
    uint32_t handle = free_lists[places - 1], size = places * HANDLE_STRIDE;
    if (handle) {
        free_lists[places - 1] = gr32(handle + 8);
    } else {
        if (size > mapped_end - next_handle) s32_fatal("out of guest handles for host objects");
        handle = next_handle;
        next_handle += size;
        more[index_of(handle)] = (uint8_t)(places - 1);
    }
    memset(g2h(handle), 0, size);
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

static int is_tagged(const void *p)
{
#if defined(__arm64__) || defined(__aarch64__)
    return (intptr_t)p < 0;
#else
    return ((uintptr_t)p & 1) != 0;
#endif
}

static int related(Class a, Class b)
{
    return a == b || class_getSuperclass(a) == b || class_getSuperclass(b) == a;
}

static int mapped_by_an_image(const void *p)
{
    Dl_info info;
    return dladdr(p, &info) != 0;
}

/* Where a class pointer leads that memory holds, in an object or in a class. The other bits are flags and a signature, and the
   functions of libobjc stop the program when that is wrong, as it is in memory that holds something else by now. */
static const void *pointer_there(const void *p, int k)
{
    uintptr_t words[2];
    memcpy(words, p, (size_t)(k + 1) * sizeof(words[0]));
    return (const void *)(words[k] & 0x7ffffffffff8ull);
}

/* The memory holds something else than the object the handle was made for. */
static int changed(const void *host, const void *isa)
{
    const void *now = is_tagged(host) ? class_of(host) : pointer_there(host, 0);
    if (now == isa) return 0;
    /* no class lies in the program's 4 GB, which on Intel count as part of our image */
    if ((uintptr_t)now < 0x100000000ull) return 1;
    if (malloc_size(now) < 2 * sizeof(void *) && !mapped_by_an_image(now)) return 1;
    return pointer_there(now, 1) != isa && class_getSuperclass((Class)isa) != (Class)now;
}

static int object_was_there(const void *host, const struct slot *s)
{
    return !s->opaque && s->isa && changed(host, s->isa);
}

static uint32_t make_handle(const void *host, int object, int *created)
{
    if (!host) return 0;
    pthread_mutex_lock(&lock);
    struct slot *s = find_locked(host);
    uint32_t isa = 0, size = 0;
    if (s && !(object ? (int)s->opaque : object_was_there(host, s))) {
        uint32_t handle = s->handle;
        Class now = object && !s->opaque && s->isa ? class_of(host) : NULL;
        int other = now && now != (Class)s->isa && !related(now, (Class)s->isa) && isa_provider;
        if (other) isa = isa_provider(host, &size);
        if (!other || places_for(size) <= 1u + more[index_of(handle)]) {
            /* another object lives there now */
            if (other) gw32(handle, isa);
            if (now) s->isa = now;
            pthread_mutex_unlock(&lock);
            return handle;
        }
    }
    /* An object at the address of freed memory whose handle was never dropped is not that memory. */
    if (s) remove_locked(host);
    if (created) *created = 1;
    if ((table_count + 1) * 2 > table_capacity) grow_locked();
    if (object && isa_provider) isa = isa_provider(host, &size);
    uint32_t handle = allocate_locked(places_for(size));
    __atomic_store_n(host_cell(handle, 1), host, __ATOMIC_RELEASE);
    gw32(handle, isa);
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

static void *host_of(uint32_t guest)
{
    if (guest < HANDLE_BASE || guest >= next_handle || (guest - HANDLE_BASE) % HANDLE_STRIDE) return NULL;
    const void **cell = host_cell(guest, 0);
    return cell ? (void *)__atomic_load_n(cell, __ATOMIC_ACQUIRE) : NULL;
}

int handle_is(uint32_t guest)
{
    return host_of(guest) != NULL;
}

void *handle_host(uint32_t handle)
{
    void *host = host_of(handle);
    return host || !handle || !object_to_host ? host : object_to_host(handle);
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
    return !malloc_size(host) || changed(host, isa);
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
    if (!host) {
        pthread_mutex_unlock(&lock);
        return;
    }
    struct slot *s = find_locked(host);
    if (s && s->handle == handle) remove_locked(host);
    __atomic_store_n(cell, NULL, __ATOMIC_RELEASE);
    gw32(handle, 0);
    gw32(handle + 8, free_lists[more[index_of(handle)]]);
    free_lists[more[index_of(handle)]] = handle;
    --live;
    pthread_mutex_unlock(&lock);
}

void handle_set_isa_provider(uint32_t (*provider)(const void *host, uint32_t *size))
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
