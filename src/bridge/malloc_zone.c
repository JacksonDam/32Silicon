#include "bridge.h"
#include "format.h"
#include "../loader/loader.h"
#include "../log.h"

#include <errno.h>
#include <os/lock.h>
#include <pthread.h>
#include <stdlib.h>
#include <unistd.h>

enum {
    Z_SIZE = 8,
    Z_MALLOC = 12,
    Z_CALLOC = 16,
    Z_VALLOC = 20,
    Z_FREE = 24,
    Z_REALLOC = 28,
    Z_DESTROY = 32,
    Z_NAME = 36,
    Z_BATCH_MALLOC = 40,
    Z_BATCH_FREE = 44,
    Z_INTROSPECT = 48,
    Z_VERSION = 52,
    Z_MEMALIGN = 56,
    Z_FREE_DEFINITE = 60,
    Z_PRESSURE = 64,
    Z_BYTES = 68,
    Z_SLOTS = Z_BYTES / 4,
    ZONE_VERSION = 6,
    I_ENUMERATOR = 0,
    I_GOOD_SIZE = 4,
    I_CHECK = 8,
    I_PRINT = 12,
    I_LOG = 16,
    I_FORCE_LOCK = 20,
    I_FORCE_UNLOCK = 24,
    I_STATISTICS = 28,
    I_ZONE_LOCKED = 32,
    I_BYTES = 36,
    I_SLOTS = I_BYTES / 4,
    PAGE_PURGEABLE = 0x50,
    PAGE_INTROSPECT = 0xa0,
    PAGE_NAMES = 0x100,
    MAX_ZONES = 256,
    KERN_FAILURE_VALUE = 5,
};

static uint32_t own[Z_SLOTS];
static uint32_t own_intro[I_SLOTS];
static uint32_t default_zone, purgeable_zone, introspection;

static os_unfair_lock registry_lock = OS_UNFAIR_LOCK_INIT;
static uint32_t registry[MAX_ZONES];
static unsigned registry_count;
static uint32_t registry_list, registry_list_capacity;
static uint32_t created[MAX_ZONES];
static unsigned created_count;

static pthread_mutex_t owner_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t *owner_keys, *owner_values;
static unsigned owner_bits;
static uint32_t owner_used, owner_live;
static unsigned owner_any;

enum { OWNER_EMPTY = 0, OWNER_GONE = 1 };

static uint32_t owner_slot(uint32_t key) { return ((key >> 4) * 2654435761u) >> (32 - owner_bits); }

static long owner_find_locked(uint32_t key)
{
    if (!owner_keys || key <= OWNER_GONE) return -1;
    uint32_t mask = (1u << owner_bits) - 1;
    for (uint32_t i = owner_slot(key);; i = (i + 1) & mask) {
        if (owner_keys[i] == key) return (long)i;
        if (owner_keys[i] == OWNER_EMPTY) return -1;
    }
}

static void owner_insert_locked(uint32_t key, uint32_t value)
{
    uint32_t mask = (1u << owner_bits) - 1, i = owner_slot(key);
    while (owner_keys[i] > OWNER_GONE) i = (i + 1) & mask;
    if (owner_keys[i] == OWNER_EMPTY) ++owner_used;
    owner_keys[i] = key;
    owner_values[i] = value;
    ++owner_live;
}

static void owner_rehash_locked(void)
{
    unsigned bits = 10;
    while ((owner_live + 1) * 2 >= (1u << bits)) ++bits;
    uint32_t *keys = owner_keys, *values = owner_values, old = keys ? 1u << owner_bits : 0;
    owner_bits = bits;
    owner_keys = calloc(1u << bits, sizeof(uint32_t));
    owner_values = calloc(1u << bits, sizeof(uint32_t));
    if (!owner_keys || !owner_values) s32_fatal("out of memory for the malloc zone tables");
    owner_used = owner_live = 0;
    for (uint32_t k = 0; k < old; ++k) {
        if (keys[k] > OWNER_GONE) owner_insert_locked(keys[k], values[k]);
    }
    free(keys);
    free(values);
}

static void owner_set(uint32_t block, uint32_t zone)
{
    pthread_mutex_lock(&owner_lock);
    long found = owner_find_locked(block);
    if (found >= 0) {
        owner_values[found] = zone;
    } else {
        if (!owner_keys || (owner_used + 1) * 4 >= (3u << owner_bits)) owner_rehash_locked();
        owner_insert_locked(block, zone);
    }
    __atomic_store_n(&owner_any, 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&owner_lock);
}

static uint32_t owner_take(uint32_t block)
{
    if (!__atomic_load_n(&owner_any, __ATOMIC_ACQUIRE)) return 0;
    pthread_mutex_lock(&owner_lock);
    long found = owner_find_locked(block);
    uint32_t zone = 0;
    if (found >= 0) {
        zone = owner_values[found];
        owner_keys[found] = OWNER_GONE;
        --owner_live;
    }
    pthread_mutex_unlock(&owner_lock);
    return zone;
}

static uint32_t owner_of(uint32_t block)
{
    if (!__atomic_load_n(&owner_any, __ATOMIC_ACQUIRE)) return 0;
    pthread_mutex_lock(&owner_lock);
    long found = owner_find_locked(block);
    uint32_t zone = found >= 0 ? owner_values[found] : 0;
    pthread_mutex_unlock(&owner_lock);
    return zone;
}

static void owner_free_all_of(uint32_t zone)
{
    pthread_mutex_lock(&owner_lock);
    uint32_t size = owner_keys ? 1u << owner_bits : 0, count = 0;
    uint32_t *blocks = size ? malloc(owner_live * sizeof(uint32_t) + 4) : NULL;
    for (uint32_t k = 0; blocks && k < size; ++k) {
        if (owner_keys[k] > OWNER_GONE && owner_values[k] == zone) {
            blocks[count++] = owner_keys[k];
            owner_keys[k] = OWNER_GONE;
            --owner_live;
        }
    }
    pthread_mutex_unlock(&owner_lock);
    for (uint32_t k = 0; k < count; ++k) gfree(blocks[k]);
    free(blocks);
}

/* Freed large blocks went back to the system up to 10.5, so they always came back empty. From 10.6 on (libSystem 123)
   macOS kept some and handed them out as they were. */
enum { LARGE_UNKNOWN, LARGE_EMPTY, LARGE_AS_IS };
static int large_blocks;

static __attribute__((noinline, cold)) int find_large_blocks(void)
{
    if (!loader_main) return LARGE_EMPTY;
    uint32_t version = s32_linked_version(loader_main, "System");
    int rule = version != UINT32_MAX && version >= 123u << 16 && !getenv("S32_EMPTY_BLOCKS") ? LARGE_AS_IS : LARGE_EMPTY;
    __atomic_store_n(&large_blocks, rule, __ATOMIC_RELAXED);
    return rule;
}

static inline int large_blocks_as_is(void)
{
    int rule = __atomic_load_n(&large_blocks, __ATOMIC_RELAXED);
    return __builtin_expect(rule ? rule == LARGE_AS_IS : find_large_blocks() == LARGE_AS_IS, 1);
}

uint32_t s32_program_malloc(uint32_t size) { return large_blocks_as_is() ? gmalloc_as_is(size) : gmalloc(size); }

static uint32_t program_memalign(uint32_t alignment, uint32_t size)
{
    return large_blocks_as_is() ? gmemalign_as_is(alignment, size) : gmemalign(alignment, size);
}

static uint32_t program_realloc(uint32_t p, uint32_t size)
{
    return large_blocks_as_is() ? grealloc_as_is(p, size) : grealloc(p, size);
}

static uint32_t current_default(void) { return __atomic_load_n(&default_zone, __ATOMIC_ACQUIRE); }

static uint32_t own_block(uint32_t zone, uint32_t block)
{
    if (block && zone != current_default() && zone != purgeable_zone) owner_set(block, zone);
    return block;
}

static uint32_t own_size(uint32_t zone, uint32_t p)
{
    if (!p) return 0;
    uint32_t owner = owner_of(p);
    if (owner ? owner != zone : zone != current_default() && zone != purgeable_zone) return 0;
    return (uint32_t)gmalloc_size(p);
}

static uint32_t own_malloc(uint32_t zone, uint32_t size) { return own_block(zone, s32_program_malloc(size)); }
static uint32_t own_calloc(uint32_t zone, uint32_t count, uint32_t size) { return own_block(zone, gcalloc(count, size)); }
static uint32_t own_valloc(uint32_t zone, uint32_t size) { return own_block(zone, program_memalign(GMEM_PAGE, size)); }

static uint32_t own_memalign(uint32_t zone, uint32_t alignment, uint32_t size)
{
    if (alignment < 4 || (alignment & (alignment - 1))) return 0;
    return own_block(zone, program_memalign(alignment, size));
}

static void own_free(uint32_t zone, uint32_t p)
{
    if (!p) return;
    owner_take(p);
    gfree(p);
}

static uint32_t own_realloc(uint32_t zone, uint32_t p, uint32_t size)
{
    if (!p) return own_malloc(zone, size);
    uint32_t owner = owner_of(p);
    uint32_t moved = program_realloc(p, size);
    if (moved && moved != p && owner) {
        owner_take(p);
        owner_set(moved, owner);
    }
    return moved;
}

static int is_builtin_zone(uint32_t zone)
{
    return zone && (zone == current_default() || zone == purgeable_zone);
}

static int registry_remove(uint32_t zone);

static int forget_created(uint32_t zone)
{
    os_unfair_lock_lock(&registry_lock);
    int found = 0;
    for (unsigned k = 0; k < created_count && !found; ++k) {
        if (created[k] != zone) continue;
        created[k] = created[--created_count];
        found = 1;
    }
    os_unfair_lock_unlock(&registry_lock);
    return found;
}

static void own_destroy(uint32_t zone)
{
    if (!zone || is_builtin_zone(zone)) return;
    registry_remove(zone);
    owner_free_all_of(zone);
    if (forget_created(zone)) gmem_unmap(zone, GMEM_PAGE);
}

static uint64_t call_guest(uint32_t function, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3, unsigned count)
{
    uint32_t args[4] = {a0, a1, a2, a3};
    return cpu_call(function, args, count);
}

static uint32_t zone_size(uint32_t zone, uint32_t p)
{
    uint32_t f = gr32(zone + Z_SIZE);
    if (f == own[Z_SIZE / 4]) return own_size(zone, p);
    return f ? (uint32_t)call_guest(f, zone, p, 0, 0, 2) : 0;
}

static uint32_t zone_malloc(uint32_t zone, uint32_t size)
{
    uint32_t f = gr32(zone + Z_MALLOC);
    if (f == own[Z_MALLOC / 4]) return own_malloc(zone, size);
    return f ? (uint32_t)call_guest(f, zone, size, 0, 0, 2) : 0;
}

static uint32_t zone_calloc(uint32_t zone, uint32_t count, uint32_t size)
{
    uint32_t f = gr32(zone + Z_CALLOC);
    if (f == own[Z_CALLOC / 4]) return own_calloc(zone, count, size);
    return f ? (uint32_t)call_guest(f, zone, count, size, 0, 3) : 0;
}

static uint32_t zone_valloc(uint32_t zone, uint32_t size)
{
    uint32_t f = gr32(zone + Z_VALLOC);
    if (f == own[Z_VALLOC / 4]) return own_valloc(zone, size);
    return f ? (uint32_t)call_guest(f, zone, size, 0, 0, 2) : 0;
}

static void zone_free(uint32_t zone, uint32_t p)
{
    uint32_t f = gr32(zone + Z_FREE);
    if (f == own[Z_FREE / 4]) own_free(zone, p);
    else if (f) call_guest(f, zone, p, 0, 0, 2);
}

static uint32_t zone_realloc(uint32_t zone, uint32_t p, uint32_t size)
{
    uint32_t f = gr32(zone + Z_REALLOC);
    if (f == own[Z_REALLOC / 4]) return own_realloc(zone, p, size);
    return f ? (uint32_t)call_guest(f, zone, p, size, 0, 3) : 0;
}

static uint32_t zone_memalign(uint32_t zone, uint32_t alignment, uint32_t size)
{
    if (alignment < 4 || (alignment & (alignment - 1))) return 0;
    uint32_t f = gr32(zone + Z_VERSION) >= 5 ? gr32(zone + Z_MEMALIGN) : 0;
    if (f == own[Z_MEMALIGN / 4]) return own_memalign(zone, alignment, size);
    return f ? (uint32_t)call_guest(f, zone, alignment, size, 0, 3) : 0;
}

static void zone_destroy(uint32_t zone)
{
    uint32_t f = gr32(zone + Z_DESTROY);
    if (f == own[Z_DESTROY / 4]) own_destroy(zone);
    else if (f) call_guest(f, zone, 0, 0, 0, 1);
}

static unsigned registry_snapshot(uint32_t *zones)
{
    os_unfair_lock_lock(&registry_lock);
    unsigned count = registry_count;
    memcpy(zones, registry, count * sizeof(uint32_t));
    os_unfair_lock_unlock(&registry_lock);
    return count;
}

static void registry_publish_locked(void)
{
    if (registry_count > registry_list_capacity) {
        uint32_t capacity = registry_count + 16;
        uint32_t list = gcalloc(capacity, 4);
        if (!list) return;
        registry_list = list;
        registry_list_capacity = capacity;
    }
    for (unsigned k = 0; k < registry_count; ++k) gw32(registry_list + 4 * k, registry[k]);
}

static void registry_add(uint32_t zone)
{
    if (!zone) return;
    os_unfair_lock_lock(&registry_lock);
    int present = 0;
    for (unsigned k = 0; k < registry_count; ++k) present |= registry[k] == zone;
    if (!present && registry_count < MAX_ZONES) {
        registry[registry_count++] = zone;
        registry_publish_locked();
    } else if (!present) {
        s32_warn("too many malloc zones registered; 0x%08x is not", zone);
    }
    os_unfair_lock_unlock(&registry_lock);
}

static int registry_remove(uint32_t zone)
{
    os_unfair_lock_lock(&registry_lock);
    int removed = 0;
    for (unsigned k = 0; k < registry_count; ++k) {
        if (registry[k] != zone) continue;
        memmove(registry + k, registry + k + 1, (registry_count - k - 1) * sizeof(uint32_t));
        --registry_count;
        removed = 1;
        break;
    }
    if (removed) registry_publish_locked();
    os_unfair_lock_unlock(&registry_lock);
    return removed;
}

static uint32_t zone_of(uint32_t p, uint32_t *size)
{
    *size = 0;
    if (!p) return 0;
    uint32_t owner = owner_of(p);
    if (owner) {
        *size = zone_size(owner, p);
        return owner;
    }
    uint32_t zones[MAX_ZONES];
    unsigned count = registry_snapshot(zones);
    for (unsigned k = 0; k < count; ++k) {
        uint32_t found = zone_size(zones[k], p);
        if (found) {
            *size = found;
            return zones[k];
        }
    }
    return 0;
}

static void fill_zone(uint32_t zone, uint32_t name)
{
    for (unsigned k = 0; k < Z_SLOTS; ++k) gw32(zone + 4 * k, own[k]);
    gw32(zone + 0, 0);
    gw32(zone + 4, 0);
    gw32(zone + Z_NAME, name);
    gw32(zone + Z_INTROSPECT, introspection);
    gw32(zone + Z_VERSION, ZONE_VERSION);
    gw32(zone + Z_PRESSURE, 0);
}

static pthread_once_t zones_once = PTHREAD_ONCE_INIT;

static void create_zones(void)
{
    uint32_t page = gmem_map(0, GMEM_PAGE, GPROT_RW, 0);
    if (!page) s32_fatal("cannot map the default malloc zone");
    introspection = page + PAGE_INTROSPECT;
    for (unsigned k = 0; k < I_SLOTS; ++k) gw32(introspection + 4 * k, own_intro[k]);
    static const char names[] = "DefaultMallocZone\0DefaultPurgeableMallocZone";
    memcpy(g2h(page + PAGE_NAMES), names, sizeof(names));
    fill_zone(page, page + PAGE_NAMES);
    fill_zone(page + PAGE_PURGEABLE, page + PAGE_NAMES + 18);
    purgeable_zone = page + PAGE_PURGEABLE;
    registry_add(page);
    __atomic_store_n(&default_zone, page, __ATOMIC_RELEASE);
}

static uint32_t ensure_zones(void)
{
    pthread_once(&zones_once, create_zones);
    return current_default();
}

static uint32_t s32_heap_malloc(uint32_t size)
{
    uint32_t zone = current_default();
    return zone ? zone_malloc(zone, size) : s32_program_malloc(size);
}

static uint32_t s32_heap_calloc(uint32_t count, uint32_t size)
{
    uint32_t zone = current_default();
    return zone ? zone_calloc(zone, count, size) : gcalloc(count, size);
}

static uint32_t s32_heap_valloc(uint32_t size)
{
    uint32_t zone = current_default();
    return zone ? zone_valloc(zone, size) : program_memalign(GMEM_PAGE, size);
}

static uint32_t s32_heap_memalign(uint32_t alignment, uint32_t size)
{
    uint32_t zone = current_default();
    return zone ? zone_memalign(zone, alignment, size) : program_memalign(alignment, size);
}

static void s32_heap_free(uint32_t p)
{
    if (!p) return;
    if (!current_default()) {
        gfree(p);
        return;
    }
    uint32_t size, zone = zone_of(p, &size);
    if (zone) zone_free(zone, p);
    else gfree(p);
}

static uint32_t s32_heap_realloc(uint32_t p, uint32_t size)
{
    uint32_t zone = current_default();
    if (!zone) return program_realloc(p, size);
    if (!p) return zone_malloc(zone, size);
    uint32_t found, owner = zone_of(p, &found);
    return owner ? zone_realloc(owner, p, size) : program_realloc(p, size);
}

static uint32_t s32_heap_size(uint32_t p)
{
    if (!current_default()) return (uint32_t)gmalloc_size(p);
    uint32_t size;
    zone_of(p, &size);
    return size;
}

BRIDGE(z_size) { R32(c, own_size(A(c, 0), A(c, 1))); }
BRIDGE(z_malloc) { R32(c, own_malloc(A(c, 0), A(c, 1))); }
BRIDGE(z_calloc) { R32(c, own_calloc(A(c, 0), A(c, 1), A(c, 2))); }
BRIDGE(z_valloc) { R32(c, own_valloc(A(c, 0), A(c, 1))); }
BRIDGE(z_free) { own_free(A(c, 0), A(c, 1)); }
BRIDGE(z_realloc) { R32(c, own_realloc(A(c, 0), A(c, 1), A(c, 2))); }
BRIDGE(z_destroy) { own_destroy(A(c, 0)); }
BRIDGE(z_memalign) { R32(c, own_memalign(A(c, 0), A(c, 1), A(c, 2))); }
BRIDGE(z_free_definite_size) { own_free(A(c, 0), A(c, 1)); }

BRIDGE(z_batch_malloc)
{
    uint32_t done = 0;
    for (; done < A(c, 3); ++done) {
        uint32_t p = own_malloc(A(c, 0), A(c, 1));
        if (!p) break;
        gw32(A(c, 2) + 4 * done, p);
    }
    R32(c, done);
}

BRIDGE(z_batch_free)
{
    for (uint32_t k = 0; k < A(c, 2); ++k) own_free(A(c, 0), gr32(A(c, 1) + 4 * k));
}

BRIDGE(z_enumerator) { R32(c, KERN_FAILURE_VALUE); }
BRIDGE(z_good_size) { R32(c, gmalloc_good_size(A(c, 1))); }
static int whole(void)
{
    char what[600];
    int fine = gheap_check(what, sizeof(what));
    if (!fine) s32_warn("%s", what);
    return fine;
}
BRIDGE(z_check) { R32(c, (uint32_t)whole()); }
BRIDGE(z_nothing) { R32(c, 0); }

BRIDGE(z_statistics)
{
    if (!A(c, 1)) return;
    memset(AP(c, 1), 0, 16);
    if (A(c, 0) == __atomic_load_n(&default_zone, __ATOMIC_ACQUIRE)) gheap_statistics(AP(c, 1));
}

BRIDGE(b_malloc_default_zone) { R32(c, ensure_zones()); }

BRIDGE(b_malloc_default_purgeable_zone)
{
    ensure_zones();
    registry_add(purgeable_zone);
    R32(c, purgeable_zone);
}

BRIDGE(b_malloc_create_zone)
{
    ensure_zones();
    uint32_t zone = gmem_map(0, GMEM_PAGE, GPROT_RW, 0);
    if (zone) {
        fill_zone(zone, 0);
        os_unfair_lock_lock(&registry_lock);
        if (created_count < MAX_ZONES) created[created_count++] = zone;
        os_unfair_lock_unlock(&registry_lock);
        registry_add(zone);
    }
    R32(c, zone);
}

BRIDGE(b_malloc_destroy_zone)
{
    if (!A(c, 0)) return;
    registry_remove(A(c, 0));
    zone_destroy(A(c, 0));
}

BRIDGE(b_malloc_zone_register)
{
    ensure_zones();
    registry_add(A(c, 0));
}

BRIDGE(b_malloc_zone_unregister)
{
    if (A(c, 0)) registry_remove(A(c, 0));
}

BRIDGE(b_malloc_zone_malloc) { R32(c, A(c, 0) ? zone_malloc(A(c, 0), A(c, 1)) : 0); }
BRIDGE(b_malloc_zone_calloc) { R32(c, A(c, 0) ? zone_calloc(A(c, 0), A(c, 1), A(c, 2)) : 0); }
BRIDGE(b_malloc_zone_valloc) { R32(c, A(c, 0) ? zone_valloc(A(c, 0), A(c, 1)) : 0); }
BRIDGE(b_malloc_zone_realloc) { R32(c, A(c, 0) ? zone_realloc(A(c, 0), A(c, 1), A(c, 2)) : 0); }
BRIDGE(b_malloc_zone_memalign) { R32(c, A(c, 0) ? zone_memalign(A(c, 0), A(c, 1), A(c, 2)) : 0); }

BRIDGE(b_malloc_zone_free)
{
    if (A(c, 0) && A(c, 1)) zone_free(A(c, 0), A(c, 1));
}

BRIDGE(b_malloc_zone_batch_malloc)
{
    uint32_t zone = A(c, 0), f = zone ? gr32(zone + Z_BATCH_MALLOC) : 0;
    if (!f) R32(c, 0);
    else if (f == own[Z_BATCH_MALLOC / 4]) z_batch_malloc(c);
    else R32(c, (uint32_t)call_guest(f, zone, A(c, 1), A(c, 2), A(c, 3), 4));
}

BRIDGE(b_malloc_zone_batch_free)
{
    uint32_t zone = A(c, 0), f = zone ? gr32(zone + Z_BATCH_FREE) : 0;
    if (!zone) return;
    if (f == own[Z_BATCH_FREE / 4]) z_batch_free(c);
    else if (f) call_guest(f, zone, A(c, 1), A(c, 2), 0, 3);
    else
        for (uint32_t k = 0; k < A(c, 2); ++k) {
            uint32_t p = gr32(A(c, 1) + 4 * k);
            if (p) zone_free(zone, p);
        }
}

BRIDGE(b_malloc_zone_pressure_relief)
{
    uint32_t zone = A(c, 0), f = zone && gr32(zone + Z_VERSION) >= 8 ? gr32(zone + Z_PRESSURE) : 0;
    R32(c, f && f != own[Z_PRESSURE / 4] ? (uint32_t)call_guest(f, zone, A(c, 1), 0, 0, 2) : 0);
}

BRIDGE(b_malloc_zone_from_ptr)
{
    uint32_t size;
    R32(c, current_default() ? zone_of(A(c, 0), &size) : (gmalloc_size(A(c, 0)) ? ensure_zones() : 0));
}

BRIDGE(b_malloc_get_zone_name) { R32(c, A(c, 0) ? gr32(A(c, 0) + Z_NAME) : 0); }

BRIDGE(b_malloc_set_zone_name)
{
    uint32_t zone = A(c, 0);
    if (!zone) return;
    uint32_t name = A(c, 1) ? gstrdup(AS(c, 1)) : 0;
    uint32_t page = (zone + Z_NAME) & ~(uint32_t)(GMEM_PAGE - 1);
    int prot = gmem_page_prot(page);
    if (prot >= 0 && !(prot & GPROT_W)) gmem_protect(page, GMEM_PAGE, prot | GPROT_W);
    gw32(zone + Z_NAME, name);
    if (prot >= 0 && !(prot & GPROT_W)) gmem_protect(page, GMEM_PAGE, prot);
}

BRIDGE(b_malloc_get_all_zones)
{
    ensure_zones();
    os_unfair_lock_lock(&registry_lock);
    uint32_t list = registry_list, count = registry_count;
    os_unfair_lock_unlock(&registry_lock);
    if (A(c, 2)) gw32(A(c, 2), list);
    if (A(c, 3)) gw32(A(c, 3), count);
    R32(c, 0);
}

static uint64_t intro_call(uint32_t zone, unsigned offset, uint32_t a1, unsigned count)
{
    uint32_t intro = gr32(zone + Z_INTROSPECT);
    if (!intro) return 0;
    uint32_t f = gr32(intro + offset);
    if (!f || f == own_intro[offset / 4]) return offset == I_CHECK && whole();
    return call_guest(f, zone, a1, 0, 0, count);
}

static unsigned zones_for(uint32_t zone, uint32_t *zones)
{
    if (zone) {
        zones[0] = zone;
        return 1;
    }
    ensure_zones();
    return registry_snapshot(zones);
}

BRIDGE(b_malloc_zone_check)
{
    uint32_t zones[MAX_ZONES], ok = 1;
    for (unsigned k = 0, n = zones_for(A(c, 0), zones); k < n; ++k) ok &= intro_call(zones[k], I_CHECK, 0, 1) != 0;
    R32(c, ok);
}

BRIDGE(b_malloc_zone_print)
{
    uint32_t zones[MAX_ZONES];
    for (unsigned k = 0, n = zones_for(A(c, 0), zones); k < n; ++k) intro_call(zones[k], I_PRINT, A(c, 1), 2);
}

BRIDGE(b_malloc_zone_log)
{
    uint32_t zones[MAX_ZONES];
    for (unsigned k = 0, n = zones_for(A(c, 0), zones); k < n; ++k) intro_call(zones[k], I_LOG, A(c, 1), 2);
}

BRIDGE(b_malloc_zone_statistics)
{
    uint32_t out = A(c, 1);
    if (!out) return;
    memset(g2h(out), 0, 16);
    uint32_t zones[MAX_ZONES];
    unsigned n = zones_for(A(c, 0), zones);
    uint32_t scratch = n > 1 ? gcalloc(1, 16) : out;
    if (!scratch) return;
    uint32_t total[4] = {0};
    for (unsigned k = 0; k < n; ++k) {
        memset(g2h(scratch), 0, 16);
        uint32_t intro = gr32(zones[k] + Z_INTROSPECT);
        if (intro && gr32(intro + I_STATISTICS) == own_intro[I_STATISTICS / 4]) {
            if (zones[k] == __atomic_load_n(&default_zone, __ATOMIC_ACQUIRE)) gheap_statistics(g2h(scratch));
        } else intro_call(zones[k], I_STATISTICS, scratch, 2);
        for (unsigned f = 0; f < 4; ++f) total[f] += gr32(scratch + 4 * f);
    }
    if (scratch != out) gfree(scratch);
    for (unsigned f = 0; f < 4; ++f) gw32(out + 4 * f, total[f]);
}

BRIDGE(b_malloc_zone_print_ptr_info) {}
BRIDGE(b_malloc_make_purgeable) {}
BRIDGE(b_malloc_make_nonpurgeable) { R32(c, 0); }

BRIDGE(b_mstats)
{
    uint32_t now[4];
    gheap_statistics(now);
    uint32_t values[5] = {now[3], now[0], now[1], 0, now[3] - now[1]};
    memcpy(AP(c, 0), values, sizeof(values));
    c->pop = 4;
    R32(c, A(c, 0));
}

BRIDGE(b_malloc_printf)
{
    struct gva va = {c->sp + 8};
    struct s32_buffer text;
    s32_buffer_init(&text);
    char prefix[128];
    uint32_t name = bridge_lookup("___progname");
    snprintf(prefix, sizeof(prefix), "%.60s(%d,0x%x) malloc: ", name && gr32(name) ? (const char *)g2h(gr32(name)) : "", (int)getpid(), (uint32_t)cpu_call(bridge_lookup("_pthread_self"), NULL, 0));
    s32_buffer_append(&text, prefix, strlen(prefix));
    s32_format(&text, AS(c, 0), &va);
    if (write(2, text.data, text.length) < 0) {}
    s32_buffer_free(&text);
}

BRIDGE(b_malloc)
{
    R32(c, s32_heap_malloc(A(c, 0)));
    if (!c->eax) guest_set_errno(ENOMEM);
}

BRIDGE(b_calloc)
{
    uint32_t count = A(c, 0), size = A(c, 1);
    R32(c, size && count > UINT32_MAX / size ? 0 : s32_heap_calloc(count, size));
    if (!c->eax) guest_set_errno(ENOMEM);
}

BRIDGE(b_realloc) { R32(c, s32_heap_realloc(A(c, 0), A(c, 1))); }

BRIDGE(b_reallocf)
{
    uint32_t p = s32_heap_realloc(A(c, 0), A(c, 1));
    if (!p && A(c, 1)) s32_heap_free(A(c, 0));
    R32(c, p);
}

BRIDGE(b_free) { s32_heap_free(A(c, 0)); }
BRIDGE(b_valloc) { R32(c, s32_heap_valloc(A(c, 0))); }
BRIDGE(b_malloc_size) { R32(c, s32_heap_size(A(c, 0))); }
BRIDGE(b_malloc_good_size) { R32(c, gmalloc_good_size(A(c, 0))); }

BRIDGE(b_posix_memalign)
{
    uint32_t alignment = A(c, 1);
    if (alignment < 4 || (alignment & (alignment - 1))) {
        R32(c, EINVAL);
        return;
    }
    uint32_t p = s32_heap_memalign(alignment, A(c, 2));
    if (!p) {
        R32(c, ENOMEM);
        return;
    }
    gw32(A(c, 0), p);
    R32(c, 0);
}

static const struct bridge_def defs[] = {
    BFN("_malloc", b_malloc),
    BFN("_calloc", b_calloc),
    BFN("_realloc", b_realloc),
    BFN("_reallocf", b_reallocf),
    BFN("_free", b_free),
    BFN("_valloc", b_valloc),
    BFN("_malloc_size", b_malloc_size),
    BFN("_malloc_good_size", b_malloc_good_size),
    BFN("_posix_memalign", b_posix_memalign),
    BFN("_malloc_default_zone", b_malloc_default_zone),
    BFN("_malloc_default_purgeable_zone", b_malloc_default_purgeable_zone),
    BFN("_malloc_create_zone", b_malloc_create_zone),
    BFN("_malloc_destroy_zone", b_malloc_destroy_zone),
    BFN("_malloc_zone_register", b_malloc_zone_register),
    BFN("_malloc_zone_unregister", b_malloc_zone_unregister),
    BFN("_malloc_zone_malloc", b_malloc_zone_malloc),
    BFN("_malloc_zone_calloc", b_malloc_zone_calloc),
    BFN("_malloc_zone_valloc", b_malloc_zone_valloc),
    BFN("_malloc_zone_realloc", b_malloc_zone_realloc),
    BFN("_malloc_zone_memalign", b_malloc_zone_memalign),
    BFN("_malloc_zone_free", b_malloc_zone_free),
    BFN("_malloc_zone_batch_malloc", b_malloc_zone_batch_malloc),
    BFN("_malloc_zone_batch_free", b_malloc_zone_batch_free),
    BFN("_malloc_zone_pressure_relief", b_malloc_zone_pressure_relief),
    BFN("_malloc_zone_from_ptr", b_malloc_zone_from_ptr),
    BFN("_malloc_get_zone_name", b_malloc_get_zone_name),
    BFN("_malloc_set_zone_name", b_malloc_set_zone_name),
    BFN("_malloc_get_all_zones", b_malloc_get_all_zones),
    BFN("_malloc_zone_check", b_malloc_zone_check),
    BFN("_malloc_zone_print", b_malloc_zone_print),
    BFN("_malloc_zone_log", b_malloc_zone_log),
    BFN("_malloc_zone_statistics", b_malloc_zone_statistics),
    BFN("_malloc_zone_print_ptr_info", b_malloc_zone_print_ptr_info),
    BFN("_malloc_make_purgeable", b_malloc_make_purgeable),
    BFN("_malloc_make_nonpurgeable", b_malloc_make_nonpurgeable),
    BFN("_mstats", b_mstats),
    BFN("_malloc_printf", b_malloc_printf),
};

void bridge_malloc_register(void)
{
    own[Z_SIZE / 4] = bridge_callback(z_size, "malloc zone size");
    own[Z_MALLOC / 4] = bridge_callback(z_malloc, "malloc zone malloc");
    own[Z_CALLOC / 4] = bridge_callback(z_calloc, "malloc zone calloc");
    own[Z_VALLOC / 4] = bridge_callback(z_valloc, "malloc zone valloc");
    own[Z_FREE / 4] = bridge_callback(z_free, "malloc zone free");
    own[Z_REALLOC / 4] = bridge_callback(z_realloc, "malloc zone realloc");
    own[Z_DESTROY / 4] = bridge_callback(z_destroy, "malloc zone destroy");
    own[Z_BATCH_MALLOC / 4] = bridge_callback(z_batch_malloc, "malloc zone batch_malloc");
    own[Z_BATCH_FREE / 4] = bridge_callback(z_batch_free, "malloc zone batch_free");
    own[Z_MEMALIGN / 4] = bridge_callback(z_memalign, "malloc zone memalign");
    own[Z_FREE_DEFINITE / 4] = bridge_callback(z_free_definite_size, "malloc zone free_definite_size");
    own_intro[I_ENUMERATOR / 4] = bridge_callback(z_enumerator, "malloc zone enumerator");
    own_intro[I_GOOD_SIZE / 4] = bridge_callback(z_good_size, "malloc zone good_size");
    own_intro[I_CHECK / 4] = bridge_callback(z_check, "malloc zone check");
    own_intro[I_PRINT / 4] = bridge_callback(z_nothing, "malloc zone print");
    own_intro[I_LOG / 4] = bridge_callback(z_nothing, "malloc zone log");
    own_intro[I_FORCE_LOCK / 4] = bridge_callback(z_nothing, "malloc zone force_lock");
    own_intro[I_FORCE_UNLOCK / 4] = bridge_callback(z_nothing, "malloc zone force_unlock");
    own_intro[I_STATISTICS / 4] = bridge_callback(z_statistics, "malloc zone statistics");
    own_intro[I_ZONE_LOCKED / 4] = bridge_callback(z_nothing, "malloc zone zone_locked");
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
