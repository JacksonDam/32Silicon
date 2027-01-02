#include "bridge.h"
#include "carbon_files.h"
#include "handles.h"
#include "../loader/loader.h"
#include "../log.h"

#include <CoreFoundation/CoreFoundation.h>
#include <errno.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <sched.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <time.h>
#include <unistd.h>

enum {
    paramErr = -50,
    memFullErr = -108,
    nilHandleErr = -109,
    memWZErr = -111,
    memPurErr = -112,
    memAdrErr = -113,
    memBCErr = -115,
    memSCErr = -116,
};

static uint64_t host_nanoseconds(void)
{
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
}

static void store_wide(uint32_t address, uint64_t value)
{
    gw32(address, (uint32_t)value);
    gw32(address + 4, (uint32_t)(value >> 32));
}

BRIDGE(b_Microseconds)
{
    s32_picture_due(0);
    if (A(c, 0)) store_wide(A(c, 0), host_nanoseconds() / 1000);
}

BRIDGE(b_UpTime)
{
    s32_picture_due(0);
    R64(c, host_nanoseconds());
}

static uint64_t subtract(uint64_t a, uint64_t b) { return a > b ? a - b : 0; }

static uint64_t from_duration(int32_t duration)
{
    if (duration >= 0) return (uint64_t)duration * 1000000u;
    return duration == INT32_MIN ? 0 : (uint64_t)-duration * 1000u;
}

static int32_t to_duration(uint64_t ns)
{
    if (ns / 1000 <= INT32_MAX) return -(int32_t)(ns / 1000);
    return ns / 1000000 < INT32_MAX ? (int32_t)(ns / 1000000) : INT32_MAX;
}

BRIDGE(b_SameTime) { R64(c, (uint64_t)AQ(c, 0)); }
BRIDGE(b_AddTimes) { R64(c, (uint64_t)AQ(c, 0) + (uint64_t)AQ(c, 2)); }
BRIDGE(b_SubTimes) { R64(c, subtract((uint64_t)AQ(c, 0), (uint64_t)AQ(c, 2))); }
BRIDGE(b_SubNanosecondsFromAbsolute) { R64(c, subtract((uint64_t)AQ(c, 2), (uint64_t)AQ(c, 0))); }
BRIDGE(b_AddDurationToAbsolute) { R64(c, (uint64_t)AQ(c, 1) + from_duration((int32_t)A(c, 0))); }
BRIDGE(b_SubDurationFromAbsolute) { R64(c, subtract((uint64_t)AQ(c, 1), from_duration((int32_t)A(c, 0)))); }
BRIDGE(b_DurationToTime) { R64(c, from_duration((int32_t)A(c, 0))); }
BRIDGE(b_TimeToDuration) { R32(c, (uint32_t)to_duration((uint64_t)AQ(c, 0))); }
BRIDGE(b_AbsoluteDeltaToDuration) { R32(c, (uint32_t)to_duration(subtract((uint64_t)AQ(c, 0), (uint64_t)AQ(c, 2)))); }

BRIDGE(b_TickCount)
{
    s32_picture_due(0);
    R32(c, (uint32_t)(host_nanoseconds() * 60 / 1000000000u));
}

BRIDGE(b_Delay)
{
    uint32_t ticks = A(c, 0);
    s32_sleep((uint64_t)ticks * 1000000000 / 60, NULL);
    if (A(c, 1)) gw32(A(c, 1), (uint32_t)(host_nanoseconds() * 60 / 1000000000u));
}

BRIDGE(b_GetDblTime) { R32(c, 30); }
BRIDGE(b_GetCaretTime) { R32(c, 34); }

BRIDGE(b_BlockMove) { if (A(c, 2)) memmove(AP(c, 1), AP(c, 0), A(c, 2)); }
BRIDGE(b_BlockZero) { if (A(c, 1)) memset(AP(c, 0), 0, A(c, 1)); }

enum {
    STATE_LOCKED = 0x80,
    STATE_RESOURCE = 0x20,
    STATE_BITS = 0xa0,
    STATE_GONE = 0x100,
    SLOT_EMPTY = 0,
    SLOT_GONE = 1,
};

static const uint32_t large_value = 20 * 1024 * 1024;
enum { LARGEST_BLOCK = 0x3fffffff };

struct address_table {
    uint32_t *keys, *values;
    unsigned bits;
    uint32_t used, live;
};

static pthread_mutex_t table_lock = PTHREAD_MUTEX_INITIALIZER;
static struct address_table handle_table, pointer_table;

static uint32_t table_slot(const struct address_table *t, uint32_t key)
{
    return ((key >> 4) * 2654435761u) >> (32 - t->bits);
}

static long table_find(const struct address_table *t, uint32_t key)
{
    if (!t->keys || key <= SLOT_GONE) return -1;
    uint32_t mask = (1u << t->bits) - 1;
    for (uint32_t i = table_slot(t, key);; i = (i + 1) & mask) {
        if (t->keys[i] == key) return (long)i;
        if (t->keys[i] == SLOT_EMPTY) return -1;
    }
}

static void table_insert(struct address_table *t, uint32_t key, uint32_t value)
{
    uint32_t mask = (1u << t->bits) - 1, i = table_slot(t, key);
    while (t->keys[i] > SLOT_GONE) i = (i + 1) & mask;
    if (t->keys[i] == SLOT_EMPTY) ++t->used;
    t->keys[i] = key;
    t->values[i] = value;
    ++t->live;
}

static void table_rehash(struct address_table *t)
{
    unsigned bits = 10;
    while ((t->live + 1) * 2 >= (1u << bits)) ++bits;
    uint32_t *keys = t->keys, *values = t->values, old = keys ? 1u << t->bits : 0;
    t->bits = bits;
    t->keys = calloc(1u << bits, sizeof(uint32_t));
    t->values = calloc(1u << bits, sizeof(uint32_t));
    if (!t->keys || !t->values) s32_fatal("out of memory for the Memory Manager tables");
    t->used = t->live = 0;
    for (uint32_t k = 0; k < old; ++k) {
        if (keys[k] > SLOT_GONE) table_insert(t, keys[k], values[k]);
    }
    free(keys);
    free(values);
}

static void table_put(struct address_table *t, uint32_t key, uint32_t value)
{
    long found = table_find(t, key);
    if (found >= 0) {
        t->values[found] = value;
        return;
    }
    if (!t->keys || (t->used + 1) * 4 >= 3u << t->bits) table_rehash(t);
    table_insert(t, key, value);
}

static void table_remove(struct address_table *t, uint32_t key)
{
    long found = table_find(t, key);
    if (found < 0) return;
    t->keys[found] = SLOT_GONE;
    --t->live;
}

static _Thread_local int32_t memory_error;

static void handle_track(uint32_t master)
{
    pthread_mutex_lock(&table_lock);
    table_put(&handle_table, master, 0);
    pthread_mutex_unlock(&table_lock);
}

static int32_t handle_state(uint32_t master)
{
    pthread_mutex_lock(&table_lock);
    long found = table_find(&handle_table, master);
    int32_t state = found >= 0 ? (int32_t)handle_table.values[found] : -1;
    pthread_mutex_unlock(&table_lock);
    return state;
}

static int handle_known(uint32_t h)
{
    int32_t state = handle_state(h);
    return state >= 0 && !(state & STATE_GONE);
}

static void handle_change_state(uint32_t master, uint8_t clear, uint8_t set)
{
    pthread_mutex_lock(&table_lock);
    long found = table_find(&handle_table, master);
    uint32_t state = found >= 0 ? handle_table.values[found] : 0;
    table_put(&handle_table, master, (state & ~(uint32_t)clear) | set);
    pthread_mutex_unlock(&table_lock);
}

void s32_handle_set_resource_bit(uint32_t h, int on)
{
    if (h) handle_change_state(h, on ? 0 : STATE_RESOURCE, on ? STATE_RESOURCE : 0);
}

void s32_handle_set_state(uint32_t h, uint8_t set)
{
    if (h) handle_change_state(h, 0, set);
}

static uint32_t handle_create(uint32_t size, int clear, int with_block)
{
    if (size > LARGEST_BLOCK) {
        memory_error = memSCErr;
        return 0;
    }
    uint32_t master = gcalloc(1, 8), block = 0;
    if (master && with_block) block = clear ? gcalloc(1, size ? size : 1) : gmalloc(size ? size : 1);
    if (!master || (with_block && !block)) {
        gfree(master);
        gfree(block);
        memory_error = memFullErr;
        return 0;
    }
    gw32(master, block);
    gw32(master + 4, with_block ? size : 0);
    handle_track(master);
    memory_error = noErr;
    return master;
}

uint32_t s32_handle_new(uint32_t size, int clear) { return handle_create(size, clear, 1); }
uint32_t s32_handle_new_empty(void) { return handle_create(0, 0, 0); }

void s32_handle_dispose(uint32_t h)
{
    if (!h) return;
    pthread_mutex_lock(&table_lock);
    table_put(&handle_table, h, STATE_GONE);
    pthread_mutex_unlock(&table_lock);
    if (gr32(h)) gfree(gr32(h));
    gfree(h);
}

uint32_t s32_handle_size(uint32_t h) { return h && gr32(h) ? gr32(h + 4) : 0; }

int32_t s32_handle_resize(uint32_t h, uint32_t size)
{
    if (!h) return memory_error = nilHandleErr;
    if (size > LARGEST_BLOCK) return memory_error = memSCErr;
    uint32_t block = grealloc(gr32(h), size ? size : 1);
    if (!block) return memory_error = memFullErr;
    gw32(h, block);
    gw32(h + 4, size);
    return memory_error = noErr;
}

static uint32_t new_pointer(uint32_t size, int clear)
{
    uint32_t p = size > LARGEST_BLOCK ? 0 : clear ? gcalloc(1, size ? size : 1) : gmalloc(size ? size : 1);
    if (p) {
        pthread_mutex_lock(&table_lock);
        table_put(&pointer_table, p, size);
        pthread_mutex_unlock(&table_lock);
    }
    memory_error = p ? noErr : size > LARGEST_BLOCK ? memSCErr : memFullErr;
    return p;
}

BRIDGE(b_NewPtr) { R32(c, new_pointer(A(c, 0), 0)); }
BRIDGE(b_NewPtrClear) { R32(c, new_pointer(A(c, 0), 1)); }

BRIDGE(b_DisposePtr)
{
    uint32_t p = A(c, 0);
    if (p) {
        pthread_mutex_lock(&table_lock);
        table_remove(&pointer_table, p);
        pthread_mutex_unlock(&table_lock);
        gfree(p);
    }
    memory_error = noErr;
}

BRIDGE(b_GetPtrSize)
{
    uint32_t p = A(c, 0);
    pthread_mutex_lock(&table_lock);
    long found = table_find(&pointer_table, p);
    uint32_t size = found >= 0 ? pointer_table.values[found] : (uint32_t)gmalloc_size(p);
    pthread_mutex_unlock(&table_lock);
    memory_error = p ? noErr : memAdrErr;
    R32(c, size);
}

BRIDGE(b_SetPtrSize)
{
    uint32_t p = A(c, 0), size = A(c, 1);
    if (!p || size > 0x7fffffffu || (size ? size : 1) > gmalloc_size(p) || grealloc(p, size ? size : 1) != p) {
        memory_error = memFullErr;
        return;
    }
    pthread_mutex_lock(&table_lock);
    table_put(&pointer_table, p, size);
    pthread_mutex_unlock(&table_lock);
    memory_error = noErr;
}

BRIDGE(b_IsPointerValid)
{
    pthread_mutex_lock(&table_lock);
    int valid = table_find(&pointer_table, A(c, 0)) >= 0 || gmalloc_size(A(c, 0));
    pthread_mutex_unlock(&table_lock);
    R32(c, (uint32_t)valid);
}

static int32_t handle_error(uint32_t h)
{
    if (!h) return nilHandleErr;
    int32_t state = handle_state(h);
    return state < 0 ? memWZErr : state & STATE_GONE ? memBCErr : noErr;
}

static int handle_ok(uint32_t h)
{
    memory_error = handle_error(h);
    if (!memory_error && !gr32(h)) memory_error = nilHandleErr;
    return memory_error == noErr;
}

BRIDGE(b_IsHandleValid)
{
    uint32_t h = A(c, 0);
    int valid = handle_known(h);
    if (h) memory_error = valid ? noErr : memBCErr;
    R32(c, (uint32_t)valid);
}

BRIDGE(b_RecoverHandle)
{
    uint32_t p = A(c, 0), found = 0;
    if (p) {
        pthread_mutex_lock(&table_lock);
        uint32_t room = handle_table.keys ? 1u << handle_table.bits : 0;
        for (uint32_t k = 0; k < room && !found; ++k) {
            uint32_t master = handle_table.keys[k];
            if (master > SLOT_GONE && !(handle_table.values[k] & STATE_GONE) && gr32(master) == p) found = master;
        }
        pthread_mutex_unlock(&table_lock);
    }
    memory_error = found ? noErr : p ? memBCErr : memAdrErr;
    R32(c, found);
}

BRIDGE(b_LMGetMemErr) { R32(c, (uint32_t)memory_error); }
BRIDGE(b_LMSetMemErr) { memory_error = (int16_t)A(c, 0); }

BRIDGE(b_NewHandle) { R32(c, s32_handle_new(A(c, 0), 0)); }
BRIDGE(b_NewHandleClear) { R32(c, s32_handle_new(A(c, 0), 1)); }
BRIDGE(b_NewEmptyHandle) { R32(c, s32_handle_new_empty()); }

static void dispose_handle(uint32_t h)
{
    memory_error = handle_error(h);
    if (memory_error) return;
    if (handle_state(h) & STATE_RESOURCE) s32_resource_handle_gone(h);
    s32_handle_dispose(h);
}

BRIDGE(b_DisposeHandle) { dispose_handle(A(c, 0)); }

BRIDGE(b_GetHandleSize)
{
    uint32_t h = A(c, 0);
    R32(c, handle_ok(h) ? gr32(h + 4) : 0);
}

static int32_t resize_handle(uint32_t h, uint32_t size)
{
    if (!handle_ok(h)) return memory_error;
    if (size <= LARGEST_BLOCK && (handle_state(h) & STATE_LOCKED) && size > gmalloc_size(gr32(h))) return memory_error = memFullErr;
    return s32_handle_resize(h, size);
}

BRIDGE(b_SetHandleSize) { resize_handle(A(c, 0), A(c, 1)); }

static void change_state(struct gcall *c, uint8_t clear, uint8_t set)
{
    uint32_t h = A(c, 0);
    memory_error = handle_error(h);
    if (memory_error == noErr) handle_change_state(h, clear, set);
}

BRIDGE(b_HLock) { change_state(c, 0, STATE_LOCKED); }
BRIDGE(b_HUnlock) { change_state(c, STATE_LOCKED, 0); }
BRIDGE(b_HPurge) { change_state(c, 0, 0); }
BRIDGE(b_HNoPurge) { change_state(c, 0, 0); }
BRIDGE(b_MoveHHi) { change_state(c, 0, 0); }
BRIDGE(b_HSetRBit) { change_state(c, 0, STATE_RESOURCE); }
BRIDGE(b_HClrRBit) { change_state(c, STATE_RESOURCE, 0); }
BRIDGE(b_HSetState) { change_state(c, STATE_BITS, (uint8_t)A(c, 1) & STATE_BITS); }

BRIDGE(b_HGetState)
{
    change_state(c, 0, 0);
    R32(c, (uint32_t)(int32_t)(memory_error ? 0 : (int8_t)handle_state(A(c, 0))));
}

static void store_result(uint32_t address)
{
    if (address) gw16(address, (uint16_t)memory_error);
}

BRIDGE(b_TempHLock)
{
    change_state(c, 0, STATE_LOCKED);
    store_result(A(c, 1));
}

BRIDGE(b_TempHUnlock)
{
    change_state(c, STATE_LOCKED, 0);
    store_result(A(c, 1));
}

BRIDGE(b_TempDisposeHandle)
{
    dispose_handle(A(c, 0));
    store_result(A(c, 1));
}

BRIDGE(b_TempNewHandle)
{
    uint32_t h = s32_handle_new(A(c, 0), 0);
    store_result(A(c, 1));
    R32(c, h);
}

static int32_t append_bytes(uint32_t h, const void *bytes, uint32_t size)
{
    uint32_t old = s32_handle_size(h);
    int32_t err = resize_handle(h, old + size);
    if (!err && size) memmove((uint8_t *)g2h(gr32(h)) + old, bytes, size);
    return err;
}

BRIDGE(b_PtrToHand)
{
    uint32_t h = s32_handle_new(A(c, 2), 0);
    if (h && A(c, 2)) memmove(g2h(gr32(h)), AP(c, 0), A(c, 2));
    if (A(c, 1)) gw32(A(c, 1), h);
    R32(c, (uint32_t)memory_error);
}

BRIDGE(b_PtrToXHand)
{
    int32_t err = resize_handle(A(c, 1), A(c, 2));
    if (!err && A(c, 2)) memmove(g2h(gr32(A(c, 1))), AP(c, 0), A(c, 2));
    R32(c, (uint32_t)err);
}

BRIDGE(b_HandToHand)
{
    uint32_t source = A(c, 0) ? gr32(A(c, 0)) : 0;
    if (!source || !gr32(source)) {
        memory_error = nilHandleErr;
        R32(c, (uint32_t)nilHandleErr);
        return;
    }
    uint32_t size = s32_handle_size(source);
    uint32_t h = s32_handle_new(size, 0);
    if (h && size) memmove(g2h(gr32(h)), g2h(gr32(source)), size);
    if (h) gw32(A(c, 0), h);
    R32(c, (uint32_t)memory_error);
}

BRIDGE(b_HandAndHand)
{
    uint32_t from = A(c, 0), to = A(c, 1);
    if (!from || !to || !gr32(from)) {
        R32(c, (uint32_t)nilHandleErr);
        return;
    }
    uint32_t size = s32_handle_size(from);
    uint8_t *copy = malloc(size ? size : 1);
    memcpy(copy, g2h(gr32(from)), size);
    int32_t err = append_bytes(to, copy, size);
    free(copy);
    R32(c, (uint32_t)err);
}

BRIDGE(b_PtrAndHand) { R32(c, (uint32_t)append_bytes(A(c, 1), AP(c, 0), A(c, 2))); }

BRIDGE(b_Munger)
{
    uint32_t h = A(c, 0);
    int32_t offset = (int32_t)A(c, 1), len1 = (int32_t)A(c, 3), len2 = (int32_t)A(c, 5);
    uint32_t ptr1 = A(c, 2), ptr2 = A(c, 4);
    if (!h || !gr32(h)) {
        memory_error = nilHandleErr;
        R32(c, (uint32_t)-1);
        return;
    }
    memory_error = noErr;
    int32_t size = (int32_t)s32_handle_size(h);
    if (offset < 0 || offset > size) {
        if (offset < 0) memory_error = paramErr;
        R32(c, (uint32_t)-1);
        return;
    }
    int32_t at = offset;
    if (ptr1 && len1 > 0) {
        const uint8_t *data = g2h(gr32(h)), *target = g2h(ptr1);
        at = -1;
        for (int32_t k = offset; k + len1 <= size; ++k) {
            if (!memcmp(data + k, target, (size_t)len1)) {
                at = k;
                break;
            }
        }
        if (at < 0) {
            R32(c, (uint32_t)-1);
            return;
        }
    }
    if (len1 < 0 || at + len1 > size) len1 = size - at;
    if (!ptr2) {
        R32(c, (uint32_t)at);
        return;
    }
    if (len2 < 0) len2 = 0;
    uint8_t *replacement = malloc((size_t)len2 + 1);
    memcpy(replacement, g2h(ptr2), (size_t)len2);
    int32_t total = size - len1 + len2;
    if (len2 > len1 && s32_handle_resize(h, (uint32_t)total)) {
        free(replacement);
        R32(c, (uint32_t)-1);
        return;
    }
    uint8_t *data = g2h(gr32(h));
    memmove(data + at + len2, data + at + len1, (size_t)(size - at - len1));
    memcpy(data + at, replacement, (size_t)len2);
    free(replacement);
    if (len2 < len1) s32_handle_resize(h, (uint32_t)total);
    memory_error = noErr;
    R32(c, (uint32_t)(at + len2));
}

BRIDGE(b_EmptyHandle)
{
    uint32_t h = A(c, 0);
    if (!handle_ok(h)) return;
    if (handle_state(h) & STATE_LOCKED) {
        memory_error = memPurErr;
        return;
    }
    gfree(gr32(h));
    gw32(h, 0);
    gw32(h + 4, 0);
}

BRIDGE(b_ReallocateHandle)
{
    uint32_t h = A(c, 0), size = A(c, 1);
    if (!h) {
        memory_error = nilHandleErr;
        return;
    }
    if (gr32(h)) gfree(gr32(h));
    uint32_t block = size > LARGEST_BLOCK ? 0 : gmalloc(size ? size : 1);
    gw32(h, block);
    gw32(h + 4, block ? size : 0);
    memory_error = block ? noErr : size > LARGEST_BLOCK ? memSCErr : memFullErr;
}

static uint32_t grow_zone;
static uint32_t zone_record, application_zone, system_zone;
static pthread_once_t zone_once = PTHREAD_ONCE_INIT;

static void zones_init(void)
{
    zone_record = bridge_data_alloc(52);
    application_zone = system_zone = zone_record;
}

BRIDGE(b_CompactMem)
{
    memory_error = noErr;
    R32(c, A(c, 0));
}

BRIDGE(b_LargeValue)
{
    memory_error = noErr;
    R32(c, large_value);
}

BRIDGE(b_MaxMem)
{
    if (A(c, 0)) gw32(A(c, 0), 0);
    memory_error = noErr;
    R32(c, large_value);
}

BRIDGE(b_PurgeSpace)
{
    if (A(c, 0)) gw32(A(c, 0), large_value);
    if (A(c, 1)) gw32(A(c, 1), large_value);
    memory_error = noErr;
}

BRIDGE(b_MemoryNoOp) { memory_error = noErr; }
BRIDGE(b_NullResult) { R32(c, 0); }
BRIDGE(b_TrueResult) { R32(c, 1); }
BRIDGE(b_NoErrResult) { R32(c, noErr); }
BRIDGE(b_SetGrowZone) { grow_zone = A(c, 0); }
BRIDGE(b_GetGrowZone) { R32(c, grow_zone); }

BRIDGE(b_LMGetApplZone)
{
    pthread_once(&zone_once, zones_init);
    R32(c, application_zone);
}

BRIDGE(b_LMGetSysZone)
{
    pthread_once(&zone_once, zones_init);
    R32(c, system_zone);
}

BRIDGE(b_LMSetApplZone)
{
    pthread_once(&zone_once, zones_init);
    application_zone = A(c, 0);
}

BRIDGE(b_LMSetSysZone)
{
    pthread_once(&zone_once, zones_init);
    system_zone = A(c, 0);
}

BRIDGE(b_StackSpace)
{
    struct gthread *t = gthread_attach();
    R32(c, c->sp > t->stack_low ? c->sp - t->stack_low : 0);
}

/* Low memory nobody has set reads as all ones. */
enum { UNSET = -1 };

#define LM_VALUE(name, type, initial)                                                                                  \
    static type lm_##name = initial;                                                                                   \
    BRIDGE(b_LMGet##name) { R32(c, (uint32_t)lm_##name); }                                                             \
    BRIDGE(b_LMSet##name) { lm_##name = (type)A(c, 0); }
#define LM_DEFS(name) BFN("_LMGet" #name, b_LMGet##name), BFN("_LMSet" #name, b_LMSet##name)

LM_VALUE(BufPtr, uint32_t, UNSET)
LM_VALUE(HeapEnd, uint32_t, UNSET)
LM_VALUE(HighHeapMark, uint32_t, UNSET)
LM_VALUE(StackLowPoint, uint32_t, UNSET)
LM_VALUE(SoundBase, uint32_t, UNSET)
LM_VALUE(SoundPtr, uint32_t, UNSET)
LM_VALUE(GZMoveHnd, uint32_t, UNSET)
LM_VALUE(GZRootHnd, uint32_t, UNSET)
LM_VALUE(JStash, uint32_t, UNSET)
LM_VALUE(ToExtFS, uint32_t, UNSET)
LM_VALUE(MemTop, uint32_t, UNSET)
LM_VALUE(IntlSpec, uint32_t, 0)
LM_VALUE(BufTgFNum, int32_t, -1)
LM_VALUE(BufTgDate, int32_t, -1)
LM_VALUE(MinStack, int32_t, -1)
LM_VALUE(DefltStack, int32_t, -1)
LM_VALUE(OneOne, int32_t, -1)
LM_VALUE(MinusOne, int32_t, -1)
LM_VALUE(BufTgFFlg, int16_t, -1)
LM_VALUE(BufTgFBkNum, int16_t, -1)
LM_VALUE(CurPitch, int16_t, -1)
LM_VALUE(CurPageOption, int16_t, -1)
LM_VALUE(PrintErr, int16_t, -1)
LM_VALUE(SysMap, int16_t, -1)
LM_VALUE(BootDrive, int16_t, -100)
LM_VALUE(CPUFlag, uint8_t, 0xff)
LM_VALUE(SEvtEnb, uint8_t, 0xff)
LM_VALUE(ScrDmpEnb, uint8_t, 0xff)
LM_VALUE(SoundLevel, uint8_t, 0xff)
LM_VALUE(SdVolume, uint8_t, 0xff)
LM_VALUE(TmpResLoad, uint8_t, 0xff)

struct low_memory {
    uint32_t cur_ap_name, sys_res_name, finder_name, tool_scratch, rnd_seed;
    uint32_t level2[8];
    int cur_ap_refnum_set, stack_base_set;
    int16_t cur_ap_refnum;
    uint32_t stack_base;
};

static struct low_memory lm;
static pthread_once_t lm_once = PTHREAD_ONCE_INIT;

void s32_process_mac_name(uint8_t out[32]) { s32_program_mac_name(loader_process.executable_path, out); }

void s32_program_mac_name(const char *exe, uint8_t out[32])
{
    const char *base = exe ? strrchr(exe, '/') : NULL;
    base = base ? base + 1 : exe ? exe : "";
    out[0] = 0;
    CFMutableStringRef name = CFStringCreateMutableCopy(NULL, 0, CFSTR(""));
    CFStringAppendCString(name, base, kCFStringEncodingUTF8);
    CFStringNormalize(name, kCFStringNormalizationFormC);
    CFIndex used = 0;
    CFStringGetBytes(name, CFRangeMake(0, CFStringGetLength(name)), kCFStringEncodingMacRoman, '?', false, out + 1, 31,
                     &used);
    out[0] = (uint8_t)used;
    CFRelease(name);
}

static void pascal_store(uint32_t buffer, const uint8_t *source, unsigned limit)
{
    unsigned length = source ? source[0] : 0;
    if (length > limit) length = limit;
    if (length) memmove(g2h(buffer + 1), source + 1, length);
    gw8(buffer, (uint8_t)length);
}

static void lm_init(void)
{
    uint8_t name[32];
    s32_process_mac_name(name);
    lm.cur_ap_name = bridge_data_alloc(32);
    pascal_store(lm.cur_ap_name, name, 31);
    lm.sys_res_name = bridge_data_alloc(16);
    lm.finder_name = bridge_data_alloc(16);
    lm.tool_scratch = bridge_data_alloc(8);
    lm.rnd_seed = bridge_data_alloc(4);
    gw32(lm.rnd_seed, 0xffffffff);
}

static struct low_memory *lowmem(void)
{
    pthread_once(&lm_once, lm_init);
    return &lm;
}

uint32_t s32_rnd_seed_cell(void) { return lowmem()->rnd_seed; }

BRIDGE(b_LMGetCurApName) { R32(c, lowmem()->cur_ap_name); }
BRIDGE(b_LMSetCurApName) { (void)c; }
BRIDGE(b_LMGetDiskFormatingHFSDefaults) { R32(c, 0); }
BRIDGE(b_LMSetDiskFormatingHFSDefaults) { (void)c; }
BRIDGE(b_LMGetSysResName) { R32(c, lowmem()->sys_res_name); }
BRIDGE(b_LMSetSysResName) { pascal_store(lowmem()->sys_res_name, AP(c, 0), 15); }
BRIDGE(b_LMGetFinderName) { R32(c, lowmem()->finder_name); }
BRIDGE(b_LMSetFinderName) { pascal_store(lowmem()->finder_name, AP(c, 0), 15); }
BRIDGE(b_LMGetToolScratch) { R32(c, lowmem()->tool_scratch); }

BRIDGE(b_LMSetToolScratch)
{
    if (A(c, 0)) memmove(g2h(lowmem()->tool_scratch), AP(c, 0), 8);
}

BRIDGE(b_LMGetRndSeed) { R32(c, gr32(lowmem()->rnd_seed)); }
BRIDGE(b_LMSetRndSeed) { gw32(lowmem()->rnd_seed, A(c, 0)); }

BRIDGE(b_LMGetLvl2DT)
{
    int16_t vector = (int16_t)A(c, 0);
    R32(c, vector >= 0 && vector < 8 ? lowmem()->level2[vector] : 0);
}

BRIDGE(b_LMSetLvl2DT)
{
    int16_t vector = (int16_t)A(c, 1);
    if (vector >= 0 && vector < 8) lowmem()->level2[vector] = A(c, 0);
}

BRIDGE(b_LMGetCurApRefNum)
{
    struct low_memory *m = lowmem();
    R32(c, (uint32_t)(int32_t)(m->cur_ap_refnum_set ? m->cur_ap_refnum : s32_application_resource_file()));
}

BRIDGE(b_LMSetCurApRefNum)
{
    struct low_memory *m = lowmem();
    m->cur_ap_refnum = (int16_t)A(c, 0);
    m->cur_ap_refnum_set = 1;
}

BRIDGE(b_LMGetCurStackBase)
{
    struct low_memory *m = lowmem();
    R32(c, m->stack_base_set ? m->stack_base : gthread_attach()->stack_high);
}

BRIDGE(b_LMSetCurStackBase)
{
    struct low_memory *m = lowmem();
    m->stack_base = A(c, 0);
    m->stack_base_set = 1;
}

BRIDGE(b_IncrementAtomic)
{
    R32(c, __atomic_fetch_add((uint32_t *)g2h(A(c, 0)), 1, __ATOMIC_SEQ_CST));
}
BRIDGE(b_DecrementAtomic)
{
    R32(c, __atomic_fetch_sub((uint32_t *)g2h(A(c, 0)), 1, __ATOMIC_SEQ_CST));
}
BRIDGE(b_AddAtomic)
{
    R32(c, __atomic_fetch_add((uint32_t *)g2h(A(c, 1)), A(c, 0), __ATOMIC_SEQ_CST));
}

BRIDGE(b_BitTst)
{
    uint32_t n = A(c, 1);
    R32(c, (gr8(A(c, 0) + (n >> 3)) & (0x80u >> (n & 7))) != 0);
}
BRIDGE(b_BitSet)
{
    uint32_t n = A(c, 1);
    uint32_t a = A(c, 0) + (n >> 3);
    gw8(a, (uint8_t)(gr8(a) | (0x80u >> (n & 7))));
}
BRIDGE(b_BitClr)
{
    uint32_t n = A(c, 1);
    uint32_t a = A(c, 0) + (n >> 3);
    gw8(a, (uint8_t)(gr8(a) & ~(0x80u >> (n & 7))));
}
BRIDGE(b_Fix2Long)
{
    int64_t v = (int32_t)A(c, 0);
    R32(c, (uint32_t)(int32_t)((v + 0x8000) >> 16));
}
BRIDGE(b_Long2Fix)
{
    int32_t v = (int32_t)A(c, 0);
    R32(c, v > 0x7fff ? 0x7fffffffu : v < -0x8000 ? 0x80000000u : (uint32_t)v << 16);
}

struct qhdr_guest {
    uint16_t flags;
    uint32_t head;
    uint32_t tail;
} __attribute__((packed));

static pthread_mutex_t queue_lock = PTHREAD_MUTEX_INITIALIZER;

BRIDGE(b_Enqueue)
{
    uint32_t element = A(c, 0), header = A(c, 1);
    pthread_mutex_lock(&queue_lock);
    gw32(element, 0);
    uint32_t tail = gr32(header + 6);
    if (tail) gw32(tail, element);
    else gw32(header + 2, element);
    gw32(header + 6, element);
    pthread_mutex_unlock(&queue_lock);
}

BRIDGE(b_Dequeue)
{
    uint32_t element = A(c, 0), header = A(c, 1);
    pthread_mutex_lock(&queue_lock);
    uint32_t previous = 0, current = gr32(header + 2);
    while (current && current != element) {
        previous = current;
        current = gr32(current);
    }
    if (!current) {
        pthread_mutex_unlock(&queue_lock);
        R32(c, (uint32_t)-1);
        return;
    }
    uint32_t next = gr32(current);
    if (previous) gw32(previous, next);
    else gw32(header + 2, next);
    if (gr32(header + 6) == current) gw32(header + 6, previous);
    pthread_mutex_unlock(&queue_lock);
    R32(c, noErr);
}

BRIDGE(b_Debugger) { s32_warn("guest called Debugger()"); }
BRIDGE(b_DebugStr)
{
    const uint8_t *p = AP(c, 0);
    if (p) s32_warn("guest DebugStr: %.*s", p[0], (const char *)p + 1);
}
BRIDGE(b_SetCurrentA5) { R32(c, 0); }
BRIDGE(b_SetA5) { R32(c, 0); }
BRIDGE(b_FontToScript) { R32(c, 0); }
static int in_ranges(const uint8_t *ranges, uint8_t b)
{
    for (; ranges[0]; ranges += 2)
        if (b >= ranges[0] && b <= ranges[1]) return 1;
    return 0;
}

BRIDGE(b_CharacterByteType)
{
    static const struct {
        int script;
        uint8_t lead[5], trail[5];
    } two_byte[] = {{1, {0x81, 0x9F, 0xE0, 0xFC}, {0x40, 0x7E, 0x80, 0xFC}},
                    {2, {0xA1, 0xFC}, {0x40, 0x7E, 0xA1, 0xFE}},
                    {3, {0xA1, 0xFE}, {0x41, 0x7D, 0x81, 0xFE}},
                    {25, {0xA1, 0xFC}, {0xA1, 0xFE}}};
    const uint8_t *text = AP(c, 0);
    int offset = (int16_t)A(c, 1), script = (int16_t)A(c, 2), type = 0;
    for (unsigned k = 0; text && k < 4; ++k) {
        if (two_byte[k].script != script) continue;
        for (int at = 0; at <= offset; ++at) {
            if (!in_ranges(two_byte[k].lead, text[at])) continue;
            if (at == offset) type = -1;
            else if (in_ranges(two_byte[k].trail, text[at + 1]) && ++at == offset) type = 1;
        }
    }
    R32(c, (uint32_t)type);
}
BRIDGE(b_GetApplicationTextEncoding) { R32(c, 0); }

BRIDGE(b_CopyCStringToPascal)
{
    const char *source = AS(c, 0);
    uint8_t *destination = AP(c, 1);
    size_t length = source ? strlen(source) : 0;
    if (length > 255) length = 255;
    memmove(destination + 1, source, length);
    destination[0] = (uint8_t)length;
}

BRIDGE(b_CopyPascalStringToC)
{
    const uint8_t *source = AP(c, 0);
    char *destination = AP(c, 1);
    size_t length = source[0];
    memmove(destination, source + 1, length);
    destination[length] = '\0';
}

BRIDGE(b_c2pstr)
{
    char *s = AP(c, 0);
    size_t length = strlen(s);
    if (length > 255) length = 255;
    memmove(s + 1, s, length);
    s[0] = (char)length;
    R32(c, A(c, 0));
}

BRIDGE(b_p2cstr)
{
    uint8_t *s = AP(c, 0);
    uint8_t length = s[0];
    memmove(s, s + 1, length);
    s[length] = 0;
    R32(c, A(c, 0));
}

BRIDGE(b_c2pstrcpy)
{
    const char *source = AS(c, 1);
    uint8_t *destination = AP(c, 0);
    size_t length = source ? strlen(source) : 0;
    if (length > 255) length = 255;
    memmove(destination + 1, source, length);
    destination[0] = (uint8_t)length;
}

BRIDGE(b_p2cstrcpy)
{
    const uint8_t *source = AP(c, 1);
    char *destination = AP(c, 0);
    size_t length = source[0];
    memmove(destination, source + 1, length);
    destination[length] = '\0';
}

static int long_double_integer(const struct gcall *c, uint64_t *magnitude, int *negative)
{
    uint8_t bytes[10];
    memcpy(bytes, c->args, sizeof(bytes));
    uint64_t mantissa;
    memcpy(&mantissa, bytes, 8);
    int exponent = (bytes[8] | bytes[9] << 8) & 0x7fff;
    *negative = bytes[9] >> 7;
    *magnitude = 0;
    if (exponent == 0x7fff) return (mantissa << 1) ? -1 : 1;
    int shift = exponent - 16383 - 63;
    if (!mantissa || shift <= -64) return 0;
    if (shift > 0) return 1;
    *magnitude = shift ? mantissa >> -shift : mantissa;
    return 0;
}

BRIDGE(b_LongDoubleToSInt64)
{
    uint64_t magnitude;
    int negative, special = long_double_integer(c, &magnitude, &negative);
    uint64_t limit = negative ? 0x8000000000000000ull : 0x7fffffffffffffffull;
    if (special || magnitude > limit) R64(c, 0x8000000000000000ull);
    else R64(c, negative ? (uint64_t)0 - magnitude : magnitude);
}

BRIDGE(b_LongDoubleToUInt64)
{
    uint64_t magnitude;
    int negative, special = long_double_integer(c, &magnitude, &negative);
    if (special < 0) R64(c, ~0ull);
    else if (negative) R64(c, 0);
    else R64(c, special ? ~0ull : magnitude);
}

BRIDGE(b_SInt64ToLongDouble) { RD(c, (double)AQ(c, 0)); }
BRIDGE(b_UInt64ToLongDouble) { RD(c, (double)(uint64_t)AQ(c, 0)); }

static const struct bridge_def defs[] = {
    BFN("_Microseconds", b_Microseconds),
    BFN("_UpTime", b_UpTime),
    BFN("_AbsoluteToNanoseconds", b_SameTime),
    BFN("_NanosecondsToAbsolute", b_SameTime),
    BFN("_AddNanosecondsToAbsolute", b_AddTimes),
    BFN("_AddAbsoluteToAbsolute", b_AddTimes),
    BFN("_SubAbsoluteFromAbsolute", b_SubTimes),
    BFN("_AbsoluteDeltaToNanoseconds", b_SubTimes),
    BFN("_SubNanosecondsFromAbsolute", b_SubNanosecondsFromAbsolute),
    BFN("_AddDurationToAbsolute", b_AddDurationToAbsolute),
    BFN("_SubDurationFromAbsolute", b_SubDurationFromAbsolute),
    BFN("_DurationToAbsolute", b_DurationToTime),
    BFN("_DurationToNanoseconds", b_DurationToTime),
    BFN("_AbsoluteToDuration", b_TimeToDuration),
    BFN("_NanosecondsToDuration", b_TimeToDuration),
    BFN("_AbsoluteDeltaToDuration", b_AbsoluteDeltaToDuration),
    BFN("_TickCount", b_TickCount),
    BFN("_Delay", b_Delay),
    BFN("_GetDblTime", b_GetDblTime),
    BFN("_GetCaretTime", b_GetCaretTime),
    BFN("_BlockMove", b_BlockMove),
    BFN("_BlockMoveData", b_BlockMove),
    BFN("_BlockZero", b_BlockZero),
    BFN("_NewPtr", b_NewPtr),
    BFN("_NewPtrSys", b_NewPtr),
    BFN("_NewPtrClear", b_NewPtrClear),
    BFN("_NewPtrSysClear", b_NewPtrClear),
    BFN("_DisposePtr", b_DisposePtr),
    BFN("_GetPtrSize", b_GetPtrSize),
    BFN("_SetPtrSize", b_SetPtrSize),
    BFN("_IsPointerValid", b_IsPointerValid),
    BFN("_IsHandleValid", b_IsHandleValid),
    BFN("_IsHeapValid", b_TrueResult),
    BFN("_CheckAllHeaps", b_TrueResult),
    BFN("_RecoverHandle", b_RecoverHandle),
    BFN("_MemError", b_LMGetMemErr),
    BFN("_LMGetMemErr", b_LMGetMemErr),
    BFN("_LMSetMemErr", b_LMSetMemErr),
    BFN("_NewHandle", b_NewHandle),
    BFN("_NewHandleClear", b_NewHandleClear),
    BFN("_DisposeHandle", b_DisposeHandle),
    BFN("_GetHandleSize", b_GetHandleSize),
    BFN("_SetHandleSize", b_SetHandleSize),
    BFN("_HLock", b_HLock),
    BFN("_HUnlock", b_HUnlock),
    BFN("_PtrToHand", b_PtrToHand),
    BFN("_PtrToXHand", b_PtrToXHand),
    BFN("_HandToHand", b_HandToHand),
    BFN("_HandAndHand", b_HandAndHand),
    BFN("_PtrAndHand", b_PtrAndHand),
    BFN("_Munger", b_Munger),
    BFN("_HGetState", b_HGetState),
    BFN("_HSetState", b_HSetState),
    BFN("_HNoPurge", b_HNoPurge),
    BFN("_HPurge", b_HPurge),
    BFN("_MoveHHi", b_MoveHHi),
    BFN("_HLockHi", b_HLock),
    BFN("_HSetRBit", b_HSetRBit),
    BFN("_HClrRBit", b_HClrRBit),
    BFN("_TempHLock", b_TempHLock),
    BFN("_TempHUnlock", b_TempHUnlock),
    BFN("_TempDisposeHandle", b_TempDisposeHandle),
    BFN("_EmptyHandle", b_EmptyHandle),
    BFN("_ReallocateHandle", b_ReallocateHandle),
    BFN("_NewEmptyHandle", b_NewEmptyHandle),
    BFN("_TempNewHandle", b_TempNewHandle),
    BFN("_FreeMem", b_LargeValue),
    BFN("_MaxBlock", b_LargeValue),
    BFN("_CompactMem", b_CompactMem),
    BFN("_PurgeSpaceTotal", b_LargeValue),
    BFN("_PurgeSpaceContiguous", b_LargeValue),
    BFN("_TempFreeMem", b_LargeValue),
    BFN("_MaxMem", b_MaxMem),
    BFN("_TempMaxMem", b_MaxMem),
    BFN("_PurgeSpace", b_PurgeSpace),
    BFN("_TopMem", b_NullResult),
    BFN("_TempTopMem", b_NullResult),
    BFN("_GZSaveHnd", b_NullResult),
    BFN("_PurgeMem", b_MemoryNoOp),
    BFN("_ReserveMem", b_MemoryNoOp),
    BFN("_MoreMasters", b_MemoryNoOp),
    BFN("_MoreMasterPointers", b_MemoryNoOp),
    BFN("_SetGrowZone", b_SetGrowZone),
    BFN("_GetGrowZone", b_GetGrowZone),
    BFN("_HoldMemory", b_NoErrResult),
    BFN("_UnholdMemory", b_NoErrResult),
    BFN("_MakeMemoryResident", b_NoErrResult),
    BFN("_MakeMemoryNonResident", b_NoErrResult),
    BFN("_ReleaseMemoryData", b_NoErrResult),
    BFN("_FlushMemory", b_NoErrResult),
    BFN("_StackSpace", b_StackSpace),
    BFN("_LMGetApplZone", b_LMGetApplZone),
    BFN("_LMSetApplZone", b_LMSetApplZone),
    BFN("_LMGetSysZone", b_LMGetSysZone),
    BFN("_LMSetSysZone", b_LMSetSysZone),
    BFN("_NewGrowZoneUPP", bridge_upp_new),
    BFN("_NewPurgeUPP", bridge_upp_new),
    BFN("_NewUserFnUPP", bridge_upp_new),
    BFN("_DisposeGrowZoneUPP", bridge_upp_dispose),
    BFN("_DisposePurgeUPP", bridge_upp_dispose),
    BFN("_DisposeUserFnUPP", bridge_upp_dispose),
    BFN("_InvokeGrowZoneUPP", bridge_upp_invoke1),
    BFN("_InvokePurgeUPP", bridge_upp_invoke1),
    BFN("_InvokeUserFnUPP", bridge_upp_invoke1),
    LM_DEFS(BufPtr),
    LM_DEFS(HeapEnd),
    LM_DEFS(HighHeapMark),
    LM_DEFS(StackLowPoint),
    LM_DEFS(SoundBase),
    LM_DEFS(SoundPtr),
    LM_DEFS(DiskFormatingHFSDefaults),
    LM_DEFS(GZMoveHnd),
    LM_DEFS(GZRootHnd),
    LM_DEFS(JStash),
    LM_DEFS(ToExtFS),
    LM_DEFS(MemTop),
    LM_DEFS(IntlSpec),
    LM_DEFS(BufTgFNum),
    LM_DEFS(BufTgDate),
    LM_DEFS(MinStack),
    LM_DEFS(DefltStack),
    LM_DEFS(OneOne),
    LM_DEFS(MinusOne),
    LM_DEFS(BufTgFFlg),
    LM_DEFS(BufTgFBkNum),
    LM_DEFS(CurPitch),
    LM_DEFS(CurPageOption),
    LM_DEFS(PrintErr),
    LM_DEFS(SysMap),
    LM_DEFS(BootDrive),
    LM_DEFS(CPUFlag),
    LM_DEFS(SEvtEnb),
    LM_DEFS(ScrDmpEnb),
    LM_DEFS(SoundLevel),
    LM_DEFS(SdVolume),
    LM_DEFS(TmpResLoad),
    LM_DEFS(CurApName),
    LM_DEFS(SysResName),
    LM_DEFS(FinderName),
    LM_DEFS(ToolScratch),
    LM_DEFS(RndSeed),
    LM_DEFS(Lvl2DT),
    LM_DEFS(CurApRefNum),
    LM_DEFS(CurStackBase),
    BFN("_IncrementAtomic", b_IncrementAtomic),
    BFN("_DecrementAtomic", b_DecrementAtomic),
    BFN("_AddAtomic", b_AddAtomic),
    BFN("_BitTst", b_BitTst),
    BFN("_BitSet", b_BitSet),
    BFN("_BitClr", b_BitClr),
    BFN("_Fix2Long", b_Fix2Long),
    BFN("_Long2Fix", b_Long2Fix),
    BFN("_Enqueue", b_Enqueue),
    BFN("_Dequeue", b_Dequeue),
    BFN("_Debugger", b_Debugger),
    BFN("_DebugStr", b_DebugStr),
    BFN("_SetCurrentA5", b_SetCurrentA5),
    BFN("_SetA5", b_SetA5),
    BFN("_FontToScript", b_FontToScript),
    BFN("_CharacterByteType", b_CharacterByteType),
    BFN("_GetApplicationTextEncoding", b_GetApplicationTextEncoding),
    BFN("_CopyCStringToPascal", b_CopyCStringToPascal),
    BFN("_CopyPascalStringToC", b_CopyPascalStringToC),
    BFN("_c2pstr", b_c2pstr),
    BFN("_C2PStr", b_c2pstr),
    BFN("_p2cstr", b_p2cstr),
    BFN("_P2CStr", b_p2cstr),
    BFN("_c2pstrcpy", b_c2pstrcpy),
    BFN("_LongDoubleToSInt64", b_LongDoubleToSInt64),
    BFN("_LongDoubleToUInt64", b_LongDoubleToUInt64),
    BFN("_SInt64ToLongDouble", b_SInt64ToLongDouble),
    BFN("_UInt64ToLongDouble", b_UInt64ToLongDouble),
    BFN("_p2cstrcpy", b_p2cstrcpy),
};

void bridge_carbon_core_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
