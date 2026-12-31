#include "bridge.h"
#include "cfm.h"
#include "format.h"
#include "gabi.h"
#include "handles.h"
#include "../host.h"
#include "../loader/loader.h"
#include "../log.h"

#include <Block.h>
#include <dispatch/dispatch.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

enum { WORKER_STACK = 512 * 1024, ONCE_DONE = 0xffffffffu, RECORDS = 1024 };

enum {
    T_DATA_ADD,
    T_DATA_OR,
    T_MACH_SEND,
    T_MACH_RECV,
    T_PROC,
    T_READ,
    T_SIGNAL,
    T_TIMER,
    T_VNODE,
    T_WRITE,
    T_MEMORY,
    T_REPLACE,
    T_COUNT,
};

struct gobj {
    void *host;
    uint32_t guest;
    uint32_t context;
    uint32_t finalizer;
    uint32_t label;
    uint32_t event_block;
    uint32_t event_function;
    uint32_t cancel_block;
    uint32_t cancel_function;
    uint32_t start_block;
    uint32_t start_function;
    int owned;
    struct gobj *next;
};

struct work {
    uint32_t function;
    uint32_t context;
    uint32_t block;
    int by_main; /* the main thread waits for it, so it runs right there */
};

static struct gobj *records[RECORDS];
static pthread_mutex_t records_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t main_queue_guest;
static uint32_t concurrent_attr_guest;
static uint32_t source_type_guest[T_COUNT];
static uint32_t block_copy_fn, block_release_fn;

static void *host_source_type(int kind)
{
    static const char *const names[T_COUNT] = {
        [T_DATA_ADD] = "data_add", [T_DATA_OR] = "data_or", [T_MACH_SEND] = "mach_send", [T_MACH_RECV] = "mach_recv",
        [T_PROC] = "proc", [T_READ] = "read", [T_SIGNAL] = "signal", [T_TIMER] = "timer", [T_VNODE] = "vnode", [T_WRITE] = "write",
        [T_MEMORY] = "memorypressure", [T_REPLACE] = "data_replace",
    };
    char name[64];
    if (kind < 0 || kind >= T_COUNT || !names[kind]) return NULL;
    snprintf(name, sizeof(name), "_dispatch_source_type_%s", names[kind]);
    return s32_symbol(name);
}

static void ensure_guest_thread(void)
{
    if (!gthread_current()) gthread_attach_sized(WORKER_STACK);
}

static void resolve_blocks(void)
{
    if (block_copy_fn) return;
    block_release_fn = loader_lookup_global("__Block_release");
    block_copy_fn = loader_lookup_global("__Block_copy");
    if (!block_copy_fn) s32_warn("dispatch: the guest has no _Block_copy; blocks are used without copying");
}

static uint32_t block_copy(uint32_t block)
{
    if (!block) return 0;
    resolve_blocks();
    return block_copy_fn ? (uint32_t)cpu_call(block_copy_fn, &block, 1) : block;
}

static void block_release(uint32_t block)
{
    if (!block) return;
    resolve_blocks();
    if (block_release_fn) cpu_call(block_release_fn, &block, 1);
}

static void call_block(uint32_t block)
{
    cpu_call(gr32(block + 12), &block, 1);
}

static unsigned record_slot(const void *host)
{
    uintptr_t p = (uintptr_t)host;
    return (unsigned)((p >> 4) ^ (p >> 14)) & (RECORDS - 1);
}

static struct gobj *find_locked(const void *host)
{
    for (struct gobj *r = records[record_slot(host)]; r; r = r->next)
        if (r->host == host) return r;
    return NULL;
}

static uint32_t main_guest(void)
{
    if (!main_queue_guest) bridge_lookup("__dispatch_main_q");
    return main_queue_guest;
}

static struct gobj *record_for(void *host)
{
    if (!host) return NULL;
    uint32_t guest = host == (void *)dispatch_get_main_queue() ? main_guest() : 0;
    pthread_mutex_lock(&records_lock);
    struct gobj *r = find_locked(host);
    if (!r) {
        r = calloc(1, sizeof(*r));
        r->host = host;
        r->guest = guest ? guest : handle_for_opaque(host);
        unsigned slot = record_slot(host);
        r->next = records[slot];
        records[slot] = r;
    }
    pthread_mutex_unlock(&records_lock);
    return r;
}

static void unlink_locked(struct gobj *r)
{
    for (struct gobj **link = &records[record_slot(r->host)]; *link; link = &(*link)->next) {
        if (*link == r) {
            *link = r->next;
            break;
        }
    }
}

static void host_finalizer(void *opaque)
{
    struct gobj *r = opaque;
    ensure_guest_thread();
    if (r->finalizer) cpu_call(r->finalizer, &r->context, 1);
    block_release(r->event_block);
    block_release(r->cancel_block);
    block_release(r->start_block);
    pthread_mutex_lock(&records_lock);
    if (r->host) {
        unlink_locked(r);
        if (handle_is(r->guest)) handle_drop(r->guest);
    }
    pthread_mutex_unlock(&records_lock);
    if (r->label) gfree(r->label);
    free(r);
}

static uint32_t adopt(void *host)
{
    if (!host) return 0;
    struct gobj *r = calloc(1, sizeof(*r));
    r->host = host;
    r->owned = 1;
    pthread_mutex_lock(&records_lock);
    struct gobj *stale = find_locked(host);
    if (stale) {
        unlink_locked(stale);
        r->guest = stale->guest;
        stale->guest = 0;
        stale->host = NULL;
        if (!stale->owned) free(stale);
    }
    if (!r->guest) r->guest = handle_for_opaque(host);
    unsigned slot = record_slot(host);
    r->next = records[slot];
    records[slot] = r;
    pthread_mutex_unlock(&records_lock);
    dispatch_set_context(host, r);
    dispatch_set_finalizer_f(host, host_finalizer);
    return r->guest;
}

static uint32_t to_guest(void *host)
{
    struct gobj *r = record_for(host);
    return r ? r->guest : 0;
}

static uint32_t empty_data_guest;

static void *from_guest(uint32_t guest)
{
    if (!guest) return NULL;
    s32_host_before_threads();
    if (guest == main_queue_guest) return dispatch_get_main_queue();
    if (guest == empty_data_guest) return (void *)dispatch_data_empty;
    return handle_host(guest);
}

static struct gobj *guest_record(uint32_t guest)
{
    return record_for(from_guest(guest));
}

static void run_work(void *opaque)
{
    struct work *w = opaque;
    ensure_guest_thread();
    int inside = s32_main_queue_enter();
    if (w->block) {
        call_block(w->block);
        block_release(w->block);
    } else {
        cpu_call(w->function, &w->context, 1);
    }
    s32_main_queue_leave(inside);
    free(w);
}

static void run_work_sync(void *opaque)
{
    struct work *w = opaque;
    ensure_guest_thread();
    int inside = !w->by_main && s32_main_queue_enter();
    if (w->block) call_block(w->block);
    else cpu_call(w->function, &w->context, 1);
    s32_main_queue_leave(inside);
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

static void host_block_copy(struct host_block *to, const struct host_block *from)
{
    to->holder = from->holder;
    __atomic_add_fetch(&to->holder->references, 1, __ATOMIC_RELAXED);
}

static void host_block_dispose(const struct host_block *block)
{
    struct block_holder *holder = block->holder;
    if (__atomic_sub_fetch(&holder->references, 1, __ATOMIC_ACQ_REL)) return;
    ensure_guest_thread();
    block_release(holder->guest);
    free(holder);
}

static const struct host_block_layout block_layout = {0, sizeof(struct host_block), host_block_copy, host_block_dispose};

void *s32_host_block(uint32_t guest, void *invoke)
{
    if (!guest || !invoke) return NULL;
    struct block_holder *holder = calloc(1, sizeof(*holder));
    if (!holder) return NULL;
    holder->guest = block_copy(guest);
    const struct host_block block = {_NSConcreteStackBlock, 1 << 25, 0, invoke, &block_layout, holder};
    return _Block_copy(&block);
}

uint32_t s32_host_block_guest(const void *block) { return ((const struct host_block *)block)->holder->guest; }

static void run_host_block(const void *block)
{
    ensure_guest_thread();
    int inside = s32_main_queue_enter();
    call_block(s32_host_block_guest(block));
    s32_main_queue_leave(inside);
}

static struct work *async_block(uint32_t block)
{
    struct work *w = calloc(1, sizeof(*w));
    w->block = block_copy(block);
    return w;
}

static struct work *async_function(uint32_t context, uint32_t function)
{
    struct work *w = calloc(1, sizeof(*w));
    w->context = context;
    w->function = function;
    return w;
}

static void init_main_queue(uint32_t address)
{
    main_queue_guest = address;
}

static void init_concurrent_attr(uint32_t address)
{
    concurrent_attr_guest = address;
}

#define SOURCE_TYPE(kind) \
    static void init_type_##kind(uint32_t address) { source_type_guest[kind] = address; }
SOURCE_TYPE(T_DATA_ADD) SOURCE_TYPE(T_DATA_OR) SOURCE_TYPE(T_MACH_SEND) SOURCE_TYPE(T_MACH_RECV)
SOURCE_TYPE(T_PROC) SOURCE_TYPE(T_READ) SOURCE_TYPE(T_SIGNAL) SOURCE_TYPE(T_TIMER) SOURCE_TYPE(T_VNODE)
SOURCE_TYPE(T_WRITE) SOURCE_TYPE(T_MEMORY) SOURCE_TYPE(T_REPLACE)

/* A work item goes to a queue as the block that the system made, which carries what it was made with: a barrier, a class. */
static dispatch_block_t item_host(uint32_t guest);

BRIDGE(b_dispatch_async)
{
    dispatch_block_t item = item_host(A(c, 1));
    if (item) dispatch_async(from_guest(A(c, 0)), item);
    else dispatch_async_f(from_guest(A(c, 0)), async_block(A(c, 1)), run_work);
}
BRIDGE(b_dispatch_async_f) { dispatch_async_f(from_guest(A(c, 0)), async_function(A(c, 1), A(c, 2)), run_work); }
BRIDGE(b_dispatch_barrier_async)
{
    dispatch_block_t item = item_host(A(c, 1));
    if (item) dispatch_barrier_async(from_guest(A(c, 0)), item);
    else dispatch_barrier_async_f(from_guest(A(c, 0)), async_block(A(c, 1)), run_work);
}
BRIDGE(b_dispatch_barrier_async_f)
{
    dispatch_barrier_async_f(from_guest(A(c, 0)), async_function(A(c, 1), A(c, 2)), run_work);
}

BRIDGE(b_dispatch_sync)
{
    dispatch_block_t item = item_host(A(c, 1));
    struct work w = {0, 0, A(c, 1), pthread_main_np()};
    if (item) dispatch_sync(from_guest(A(c, 0)), item);
    else dispatch_sync_f(from_guest(A(c, 0)), &w, run_work_sync);
}
BRIDGE(b_dispatch_sync_f)
{
    struct work w = {A(c, 2), A(c, 1), 0, pthread_main_np()};
    dispatch_sync_f(from_guest(A(c, 0)), &w, run_work_sync);
}
BRIDGE(b_dispatch_barrier_sync)
{
    dispatch_block_t item = item_host(A(c, 1));
    struct work w = {0, 0, A(c, 1), pthread_main_np()};
    if (item) dispatch_barrier_sync(from_guest(A(c, 0)), item);
    else dispatch_barrier_sync_f(from_guest(A(c, 0)), &w, run_work_sync);
}
BRIDGE(b_dispatch_barrier_sync_f)
{
    struct work w = {A(c, 2), A(c, 1), 0, pthread_main_np()};
    dispatch_barrier_sync_f(from_guest(A(c, 0)), &w, run_work_sync);
}

static void run_apply(void *opaque, size_t index)
{
    struct work *w = opaque;
    ensure_guest_thread();
    if (w->block) {
        uint32_t args[2] = {w->block, (uint32_t)index};
        cpu_call(gr32(w->block + 12), args, 2);
    } else {
        uint32_t args[2] = {w->context, (uint32_t)index};
        cpu_call(w->function, args, 2);
    }
}

BRIDGE(b_dispatch_apply)
{
    struct work w = {.block = A(c, 2)};
    dispatch_apply_f(A(c, 0), from_guest(A(c, 1)), &w, run_apply);
}
BRIDGE(b_dispatch_apply_f)
{
    struct work w = {.function = A(c, 3), .context = A(c, 2)};
    dispatch_apply_f(A(c, 0), from_guest(A(c, 1)), &w, run_apply);
}

BRIDGE(b_dispatch_after)
{
    dispatch_block_t item = item_host(A(c, 3));
    if (item) dispatch_after((dispatch_time_t)AQ(c, 0), from_guest(A(c, 2)), item);
    else dispatch_after_f((dispatch_time_t)AQ(c, 0), from_guest(A(c, 2)), async_block(A(c, 3)), run_work);
}
BRIDGE(b_dispatch_after_f)
{
    dispatch_after_f((dispatch_time_t)AQ(c, 0), from_guest(A(c, 2)), async_function(A(c, 3), A(c, 4)), run_work);
}

static pthread_mutex_t once_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t once_done = PTHREAD_COND_INITIALIZER;

static void run_once(uint32_t predicate, uint32_t function, uint32_t context, uint32_t block)
{
    uint32_t *cell = g2h(predicate);
    if (__atomic_load_n(cell, __ATOMIC_ACQUIRE) == ONCE_DONE) return;
    uint32_t token = gthread_attach()->tsd;
    pthread_mutex_lock(&once_lock);
    while (*cell != 0 && *cell != ONCE_DONE) pthread_cond_wait(&once_done, &once_lock);
    if (*cell == ONCE_DONE) {
        pthread_mutex_unlock(&once_lock);
        return;
    }
    __atomic_store_n(cell, token, __ATOMIC_RELAXED);
    pthread_mutex_unlock(&once_lock);
    if (block) call_block(block);
    else cpu_call(function, &context, 1);
    pthread_mutex_lock(&once_lock);
    __atomic_store_n(cell, ONCE_DONE, __ATOMIC_RELEASE);
    pthread_cond_broadcast(&once_done);
    pthread_mutex_unlock(&once_lock);
}

BRIDGE(b_dispatch_once) { run_once(A(c, 0), 0, 0, A(c, 1)); }
BRIDGE(b_dispatch_once_f) { run_once(A(c, 0), A(c, 2), A(c, 1), 0); }

BRIDGE(b_dispatch_get_global_queue) { R32(c, to_guest(dispatch_get_global_queue((long)(int32_t)A(c, 0), A(c, 1)))); }
BRIDGE(b_dispatch_get_current_queue) { R32(c, to_guest(dispatch_get_current_queue())); }

static dispatch_queue_attr_t queue_attributes(uint32_t guest)
{
    if (guest && guest == concurrent_attr_guest) return s32_symbol("_dispatch_queue_attr_concurrent");
    return handle_host(guest);
}

BRIDGE(b_dispatch_queue_create) { R32(c, adopt(dispatch_queue_create(AS(c, 0), queue_attributes(A(c, 1))))); }
BRIDGE(b_dispatch_queue_create_with_target)
{
    R32(c, adopt(dispatch_queue_create_with_target(AS(c, 0), queue_attributes(A(c, 1)), from_guest(A(c, 2)))));
}
BRIDGE(b_dispatch_queue_attr_make_with_qos_class)
{
    R32(c, handle_for_opaque(dispatch_queue_attr_make_with_qos_class(queue_attributes(A(c, 0)), A(c, 1), (int)A(c, 2))));
}
BRIDGE(b_dispatch_queue_attr_make_initially_inactive)
{
    R32(c, handle_for_opaque(dispatch_queue_attr_make_initially_inactive(queue_attributes(A(c, 0)))));
}
BRIDGE(b_dispatch_queue_attr_make_with_autorelease_frequency)
{
    R32(c, handle_for_opaque(dispatch_queue_attr_make_with_autorelease_frequency(queue_attributes(A(c, 0)), A(c, 1))));
}
BRIDGE(b_dispatch_queue_get_qos_class) { R32(c, dispatch_queue_get_qos_class(from_guest(A(c, 0)), AP(c, 1))); }
BRIDGE(b_dispatch_workloop_create) { R32(c, adopt(dispatch_workloop_create(AS(c, 0)))); }
BRIDGE(b_dispatch_workloop_create_inactive) { R32(c, adopt(dispatch_workloop_create_inactive(AS(c, 0)))); }
BRIDGE(b_dispatch_workloop_set_autorelease_frequency)
{
    dispatch_workloop_set_autorelease_frequency(from_guest(A(c, 0)), A(c, 1));
}
BRIDGE(b_dispatch_activate)
{
    void *host = from_guest(A(c, 0));
    if (host) dispatch_activate(host);
}
BRIDGE(b_dispatch_set_qos_class_floor)
{
    void *host = from_guest(A(c, 0));
    if (host) dispatch_set_qos_class_floor(host, A(c, 1), (int)A(c, 2));
}

BRIDGE(b_dispatch_queue_get_label)
{
    struct gobj *r = guest_record(A(c, 0));
    if (!r) {
        R32(c, 0);
        return;
    }
    if (!r->label) {
        const char *label = dispatch_queue_get_label(r->host);
        r->label = gstrdup(label ? label : "");
    }
    R32(c, r->label);
}

BRIDGE(b_dispatch_set_target_queue) { dispatch_set_target_queue(from_guest(A(c, 0)), from_guest(A(c, 1))); }
BRIDGE(b_dispatch_main) { dispatch_main(); }

BRIDGE(b_dispatch_retain)
{
    void *host = from_guest(A(c, 0));
    if (host) dispatch_retain(host);
}
BRIDGE(b_dispatch_release)
{
    void *host = from_guest(A(c, 0));
    if (host) dispatch_release(host);
}
BRIDGE(b_dispatch_suspend)
{
    void *host = from_guest(A(c, 0));
    if (host) dispatch_suspend(host);
}
BRIDGE(b_dispatch_resume)
{
    void *host = from_guest(A(c, 0));
    if (host) dispatch_resume(host);
}

BRIDGE(b_dispatch_get_context)
{
    struct gobj *r = guest_record(A(c, 0));
    R32(c, r ? r->context : 0);
}
BRIDGE(b_dispatch_set_context)
{
    struct gobj *r = guest_record(A(c, 0));
    if (r) r->context = A(c, 1);
}
struct specific {
    uint32_t context;
    uint32_t destructor;
};

static void drop_specific(void *opaque)
{
    struct specific *s = opaque;
    if (s->destructor) {
        ensure_guest_thread();
        cpu_call(s->destructor, &s->context, 1);
    }
    free(s);
}

BRIDGE(b_dispatch_queue_set_specific)
{
    void *host = from_guest(A(c, 0));
    if (!host || !A(c, 1)) return;
    struct specific *s = A(c, 2) ? malloc(sizeof(*s)) : NULL;
    if (s) *s = (struct specific){A(c, 2), A(c, 3)};
    dispatch_queue_set_specific(host, (void *)(uintptr_t)A(c, 1), s, s ? drop_specific : NULL);
}
BRIDGE(b_dispatch_queue_get_specific)
{
    void *host = from_guest(A(c, 0));
    struct specific *s = host ? dispatch_queue_get_specific(host, (void *)(uintptr_t)A(c, 1)) : NULL;
    R32(c, s ? s->context : 0);
}
BRIDGE(b_dispatch_get_specific)
{
    struct specific *s = dispatch_get_specific((void *)(uintptr_t)A(c, 0));
    R32(c, s ? s->context : 0);
}

BRIDGE(b_dispatch_set_finalizer_f)
{
    struct gobj *r = guest_record(A(c, 0));
    if (r) r->finalizer = A(c, 1);
}

static void debug_text(struct gcall *c, uint32_t va_address)
{
    struct s32_buffer text;
    s32_buffer_init(&text);
    struct gva va = {va_address};
    s32_format(&text, AS(c, 1), &va);
    void *host = from_guest(A(c, 0));
    if (host) dispatch_debug(host, "%s", text.data);
    else fprintf(stderr, "%s\n", text.data);
    s32_buffer_free(&text);
}

BRIDGE(b_dispatch_debug) { debug_text(c, c->sp + 12); }
BRIDGE(b_dispatch_debugv) { debug_text(c, A(c, 2)); }

BRIDGE(b_dispatch_group_create) { R32(c, adopt(dispatch_group_create())); }
BRIDGE(b_dispatch_group_enter) { dispatch_group_enter(from_guest(A(c, 0))); }
BRIDGE(b_dispatch_group_leave) { dispatch_group_leave(from_guest(A(c, 0))); }

/* How many nanoseconds are left until then; 0 for a time that has come, and for one of the wall clock */
static uint64_t time_left(dispatch_time_t when)
{
    static mach_timebase_info_data_t base;
    if (when == DISPATCH_TIME_FOREVER) return UINT64_MAX;
    dispatch_time_t now = dispatch_time(DISPATCH_TIME_NOW, 0);
    if (when >> 62 || when <= now) return 0;
    if (!base.denom) mach_timebase_info(&base);
    return (uint64_t)((double)(when - now) * base.numer / base.denom);
}

static int wait_for_group(void *group, uint64_t limit)
{
    return !dispatch_group_wait(group, dispatch_time(DISPATCH_TIME_NOW, (int64_t)limit));
}
static int wait_for_semaphore(void *semaphore, uint64_t limit)
{
    return !dispatch_semaphore_wait(semaphore, dispatch_time(DISPATCH_TIME_NOW, (int64_t)limit));
}

BRIDGE(b_dispatch_group_wait)
{
    dispatch_group_t group = from_guest(A(c, 0));
    dispatch_time_t when = (dispatch_time_t)AQ(c, 1);
    uint64_t left = pthread_main_np() ? time_left(when) : 0;
    long late = left ? !s32_main_slices(wait_for_group, group, left) : dispatch_group_wait(group, when);
    R32(c, (uint32_t)late);
}
BRIDGE(b_dispatch_group_async)
{
    dispatch_block_t item = item_host(A(c, 2));
    if (item) dispatch_group_async(from_guest(A(c, 0)), from_guest(A(c, 1)), item);
    else dispatch_group_async_f(from_guest(A(c, 0)), from_guest(A(c, 1)), async_block(A(c, 2)), run_work);
}
BRIDGE(b_dispatch_group_async_f)
{
    dispatch_group_async_f(from_guest(A(c, 0)), from_guest(A(c, 1)), async_function(A(c, 2), A(c, 3)), run_work);
}
BRIDGE(b_dispatch_group_notify)
{
    dispatch_block_t item = item_host(A(c, 2));
    if (item) dispatch_group_notify(from_guest(A(c, 0)), from_guest(A(c, 1)), item);
    else dispatch_group_notify_f(from_guest(A(c, 0)), from_guest(A(c, 1)), async_block(A(c, 2)), run_work);
}
BRIDGE(b_dispatch_group_notify_f)
{
    dispatch_group_notify_f(from_guest(A(c, 0)), from_guest(A(c, 1)), async_function(A(c, 2), A(c, 3)), run_work);
}

BRIDGE(b_dispatch_semaphore_create)
{
    R32(c, adopt(dispatch_semaphore_create((long)(int32_t)A(c, 0))));
}
/* Activities only group what a program writes to the system's log. The code that they take has to run all the same. */
BRIDGE(b_os_activity_create) { R32(c, adopt(dispatch_semaphore_create(0))); }
BRIDGE(b_os_activity_initiate) { call_block(A(c, 3)); }
BRIDGE(b_os_activity_initiate_f) { cpu_call(A(c, 4), &c->args[3], 1); }
BRIDGE(b_os_activity_apply) { call_block(A(c, 1)); }
BRIDGE(b_os_activity_apply_f) { cpu_call(A(c, 2), &c->args[1], 1); }
BRIDGE(b_os_activity_nothing) { R32(c, 0); }
BRIDGE(b_os_activity_get_identifier)
{
    if (A(c, 1)) gw64(A(c, 1), 0);
    R64(c, 0);
}
BRIDGE(b_os_retain)
{
    b_dispatch_retain(c);
    R32(c, A(c, 0));
}

BRIDGE(b_dispatch_semaphore_wait)
{
    dispatch_semaphore_t semaphore = from_guest(A(c, 0));
    dispatch_time_t when = (dispatch_time_t)AQ(c, 1);
    uint64_t left = pthread_main_np() ? time_left(when) : 0;
    long late = left ? !s32_main_slices(wait_for_semaphore, semaphore, left) : dispatch_semaphore_wait(semaphore, when);
    R32(c, (uint32_t)late);
}
BRIDGE(b_dispatch_semaphore_signal) { R32(c, (uint32_t)dispatch_semaphore_signal(from_guest(A(c, 0)))); }

BRIDGE(b_dispatch_time) { R64(c, dispatch_time((dispatch_time_t)AQ(c, 0), AQ(c, 2))); }
BRIDGE(b_dispatch_walltime)
{
    if (!A(c, 0)) {
        R64(c, dispatch_walltime(NULL, AQ(c, 1)));
        return;
    }
    struct g_timespec g;
    memcpy(&g, AP(c, 0), sizeof(g));
    struct timespec t = {g.tv_sec, g.tv_nsec};
    R64(c, dispatch_walltime(&t, AQ(c, 1)));
}

BRIDGE(b_dispatch_source_create)
{
    int kind = -1;
    for (int k = 0; k < T_COUNT; ++k)
        if (A(c, 0) && A(c, 0) == source_type_guest[k]) kind = k;
    if (kind < 0) {
        R32(c, 0);
        return;
    }
    dispatch_source_t s = dispatch_source_create(host_source_type(kind), A(c, 1), A(c, 2), from_guest(A(c, 3)));
    R32(c, adopt(s));
}

static void source_event(void *opaque)
{
    struct gobj *r = opaque;
    ensure_guest_thread();
    int inside = s32_main_queue_enter();
    if (r->event_block) call_block(r->event_block);
    else if (r->event_function) cpu_call(r->event_function, &r->context, 1);
    s32_main_queue_leave(inside);
}

static void source_cancel(void *opaque)
{
    struct gobj *r = opaque;
    ensure_guest_thread();
    int inside = s32_main_queue_enter();
    if (r->cancel_block) call_block(r->cancel_block);
    else if (r->cancel_function) cpu_call(r->cancel_function, &r->context, 1);
    s32_main_queue_leave(inside);
}

static void set_handler(struct gcall *c, int cancel, int is_block)
{
    struct gobj *r = guest_record(A(c, 0));
    if (!r) return;
    uint32_t *block = cancel ? &r->cancel_block : &r->event_block;
    uint32_t *function = cancel ? &r->cancel_function : &r->event_function;
    uint32_t old = *block;
    *block = is_block ? block_copy(A(c, 1)) : 0;
    *function = is_block ? 0 : A(c, 1);
    block_release(old);
    int any = *block || *function;
    if (cancel) dispatch_source_set_cancel_handler_f(r->host, any ? source_cancel : NULL);
    else dispatch_source_set_event_handler_f(r->host, any ? source_event : NULL);
}

BRIDGE(b_dispatch_source_set_event_handler) { set_handler(c, 0, 1); }
BRIDGE(b_dispatch_source_set_event_handler_f) { set_handler(c, 0, 0); }
BRIDGE(b_dispatch_source_set_cancel_handler) { set_handler(c, 1, 1); }
BRIDGE(b_dispatch_source_set_cancel_handler_f) { set_handler(c, 1, 0); }

static void source_start(void *opaque)
{
    struct gobj *r = opaque;
    ensure_guest_thread();
    if (r->start_block) call_block(r->start_block);
    else if (r->start_function) cpu_call(r->start_function, &r->context, 1);
}

static void set_registration(struct gcall *c, int is_block)
{
    struct gobj *r = guest_record(A(c, 0));
    if (!r) return;
    uint32_t old = r->start_block;
    r->start_block = is_block ? block_copy(A(c, 1)) : 0;
    r->start_function = is_block ? 0 : A(c, 1);
    block_release(old);
    dispatch_source_set_registration_handler_f(r->host, A(c, 1) ? source_start : NULL);
}
BRIDGE(b_dispatch_source_set_registration_handler) { set_registration(c, 1); }
BRIDGE(b_dispatch_source_set_registration_handler_f) { set_registration(c, 0); }

BRIDGE(b_dispatch_source_cancel) { dispatch_source_cancel(from_guest(A(c, 0))); }
BRIDGE(b_dispatch_source_testcancel) { R32(c, (uint32_t)dispatch_source_testcancel(from_guest(A(c, 0)))); }
BRIDGE(b_dispatch_source_get_data) { R32(c, (uint32_t)dispatch_source_get_data(from_guest(A(c, 0)))); }
BRIDGE(b_dispatch_source_get_handle) { R32(c, (uint32_t)dispatch_source_get_handle(from_guest(A(c, 0)))); }
BRIDGE(b_dispatch_source_get_mask) { R32(c, (uint32_t)dispatch_source_get_mask(from_guest(A(c, 0)))); }
BRIDGE(b_dispatch_source_merge_data) { dispatch_source_merge_data(from_guest(A(c, 0)), A(c, 1)); }
BRIDGE(b_dispatch_source_set_timer)
{
    dispatch_source_set_timer(from_guest(A(c, 0)), (dispatch_time_t)AQ(c, 1), (uint64_t)AQ(c, 3), (uint64_t)AQ(c, 5));
}

BRIDGE(b_dispatch_async_and_wait)
{
    dispatch_block_t item = item_host(A(c, 1));
    struct work w = {0, 0, A(c, 1), pthread_main_np()};
    if (item) dispatch_async_and_wait(from_guest(A(c, 0)), item);
    else dispatch_async_and_wait_f(from_guest(A(c, 0)), &w, run_work_sync);
}
BRIDGE(b_dispatch_async_and_wait_f)
{
    struct work w = {A(c, 2), A(c, 1), 0, pthread_main_np()};
    dispatch_async_and_wait_f(from_guest(A(c, 0)), &w, run_work_sync);
}
BRIDGE(b_dispatch_barrier_async_and_wait)
{
    dispatch_block_t item = item_host(A(c, 1));
    struct work w = {0, 0, A(c, 1), pthread_main_np()};
    if (item) dispatch_barrier_async_and_wait(from_guest(A(c, 0)), item);
    else dispatch_barrier_async_and_wait_f(from_guest(A(c, 0)), &w, run_work_sync);
}
BRIDGE(b_dispatch_barrier_async_and_wait_f)
{
    struct work w = {A(c, 2), A(c, 1), 0, pthread_main_np()};
    dispatch_barrier_async_and_wait_f(from_guest(A(c, 0)), &w, run_work_sync);
}

/* Work items. The program gets a block that stands for the host's, found again by its address. Wherever
   that block is called, it runs the host's, which knows whether it was cancelled and who waits for it. */
struct work_item {
    uint32_t guest;
    dispatch_block_t host;
    struct work_item *next;
};

static struct work_item *items;
static pthread_mutex_t items_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t item_invoke;

static dispatch_block_t item_host(uint32_t guest)
{
    if (!guest || !__atomic_load_n(&items, __ATOMIC_ACQUIRE) || gr32(guest + 12) != item_invoke) return NULL;
    pthread_mutex_lock(&items_lock);
    struct work_item *i = items;
    while (i && i->guest != guest) i = i->next;
    dispatch_block_t host = i ? i->host : NULL;
    pthread_mutex_unlock(&items_lock);
    return host;
}

BRIDGE(b_item_invoke)
{
    dispatch_block_t host = item_host(A(c, 0));
    if (host) host();
}

BRIDGE(b_item_copy) { (void)c; }

BRIDGE(b_item_dispose)
{
    pthread_mutex_lock(&items_lock);
    struct work_item **link = &items;
    while (*link && (*link)->guest != A(c, 0)) link = &(*link)->next;
    struct work_item *i = *link;
    if (i) *link = i->next;
    pthread_mutex_unlock(&items_lock);
    if (i) Block_release(i->host);
    free(i);
}

/* consumes the host block */
static uint32_t item_guest(dispatch_block_t host)
{
    static uint32_t descriptor, isa;
    if (!host) return 0;
    pthread_mutex_lock(&items_lock);
    if (!descriptor) {
        isa = loader_lookup_global("__NSConcreteStackBlock");
        item_invoke = bridge_callback(b_item_invoke, "dispatch_block invoke");
        const uint32_t layout[4] = {0, 20, bridge_callback(b_item_copy, "dispatch_block copy"),
                                    bridge_callback(b_item_dispose, "dispatch_block dispose")};
        descriptor = gmemdup(layout, sizeof(layout));
    }
    pthread_mutex_unlock(&items_lock);
    const uint32_t block[5] = {isa, 1u << 25, 0, item_invoke, descriptor};
    const uint32_t made = gmemdup(block, sizeof(block));
    struct work_item *i = calloc(1, sizeof(*i));
    i->host = host;
    i->guest = block_copy(made);
    gfree(made);
    pthread_mutex_lock(&items_lock);
    i->next = items;
    __atomic_store_n(&items, i, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&items_lock);
    return i->guest;
}

static dispatch_block_t inner_block(uint32_t block)
{
    dispatch_block_t host = item_host(block);
    if (host) return Block_copy(host);
    return s32_host_block(block, run_host_block);
}

BRIDGE(b_dispatch_block_create)
{
    dispatch_block_t inner = inner_block(A(c, 1));
    R32(c, item_guest(dispatch_block_create(A(c, 0), inner)));
    Block_release(inner);
}
BRIDGE(b_dispatch_block_create_with_qos_class)
{
    dispatch_block_t inner = inner_block(A(c, 3));
    R32(c, item_guest(dispatch_block_create_with_qos_class(A(c, 0), A(c, 1), (int)A(c, 2), inner)));
    Block_release(inner);
}
BRIDGE(b_dispatch_block_perform)
{
    dispatch_block_t inner = inner_block(A(c, 1));
    dispatch_block_perform(A(c, 0), inner);
    Block_release(inner);
}
BRIDGE(b_dispatch_block_cancel)
{
    dispatch_block_t host = item_host(A(c, 0));
    if (host) dispatch_block_cancel(host);
}
BRIDGE(b_dispatch_block_testcancel)
{
    dispatch_block_t host = item_host(A(c, 0));
    R32(c, host ? (uint32_t)dispatch_block_testcancel(host) : 0);
}
BRIDGE(b_dispatch_block_wait)
{
    dispatch_block_t host = item_host(A(c, 0));
    R32(c, host ? (uint32_t)dispatch_block_wait(host, (dispatch_time_t)AQ(c, 1)) : 0);
}
BRIDGE(b_dispatch_block_notify)
{
    dispatch_block_t host = item_host(A(c, 0)), then = host ? inner_block(A(c, 2)) : NULL;
    if (!host) return;
    dispatch_block_notify(host, from_guest(A(c, 1)), then);
    Block_release(then);
}

/* Data objects. The program reads the bytes itself, so what it is handed lies in its memory. */
enum { FREE_WITH_FREE = 16, FREE_WITH_MUNMAP = 20 };
static uint32_t free_data_guest, munmap_data_guest;

static void init_empty_data(uint32_t address) { empty_data_guest = address; }
static void init_free_data(uint32_t address)
{
    free_data_guest = address + FREE_WITH_FREE;
    gw32(address, free_data_guest);
}
static void init_munmap_data(uint32_t address)
{
    munmap_data_guest = address + FREE_WITH_MUNMAP;
    gw32(address, munmap_data_guest);
}

static dispatch_data_t data_in_guest_memory(uint32_t bytes, size_t size)
{
    return dispatch_data_create(g2h(bytes), size, dispatch_get_global_queue(0, 0), ^{ gfree(bytes); });
}

static dispatch_data_t gathered(dispatch_data_t data, size_t size)
{
    const uint32_t bytes = gmalloc((uint32_t)size);
    if (!bytes) return NULL;
    dispatch_data_apply(data, ^bool(dispatch_data_t region, size_t offset, const void *from, size_t length) {
      (void)region;
      memcpy((uint8_t *)g2h(bytes) + offset, from, length);
      return true;
    });
    return data_in_guest_memory(bytes, size);
}

/* consumes the object */
static uint32_t data_to_guest(dispatch_data_t data)
{
    __block int elsewhere = 0;
    const size_t size = data ? dispatch_data_get_size(data) : 0;
    if (!data) return 0;
    if (!size) return empty_data_guest ? empty_data_guest : (bridge_lookup("__dispatch_data_empty"), empty_data_guest);
    dispatch_data_apply(data, ^bool(dispatch_data_t region, size_t offset, const void *from, size_t length) {
      (void)region, (void)offset, (void)length;
      elsewhere |= !h_in_guest(from);
      return !elsewhere;
    });
    if (elsewhere) {
        dispatch_data_t inside = gathered(data, size);
        dispatch_release(data);
        data = inside;
    }
    return handle_for_opaque(data);
}

BRIDGE(b_dispatch_data_create)
{
    const uint32_t bytes = A(c, 0), size = A(c, 1), destructor = A(c, 3);
    if (!size || !bytes) {
        R32(c, data_to_guest(dispatch_data_empty));
        return;
    }
    if (!destructor) {
        R32(c, handle_for_opaque(data_in_guest_memory(gmemdup(g2h(bytes), size), size)));
        return;
    }
    if (destructor == free_data_guest) {
        R32(c, handle_for_opaque(data_in_guest_memory(bytes, size)));
        return;
    }
    dispatch_queue_t queue = from_guest(A(c, 2));
    if (!queue) queue = dispatch_get_global_queue(0, 0);
    if (destructor == munmap_data_guest) {
        R32(c, handle_for_opaque(dispatch_data_create(g2h(bytes), size, queue, ^{ gmem_unmap(bytes, size); })));
        return;
    }
    dispatch_block_t done = s32_host_block(destructor, run_host_block);
    R32(c, handle_for_opaque(dispatch_data_create(g2h(bytes), size, queue, done)));
    Block_release(done);
}
BRIDGE(b_dispatch_data_get_size)
{
    dispatch_data_t data = from_guest(A(c, 0));
    R32(c, data ? (uint32_t)dispatch_data_get_size(data) : 0);
}
BRIDGE(b_dispatch_data_create_map)
{
    dispatch_data_t data = from_guest(A(c, 0));
    __block unsigned regions = 0;
    __block const void *first = NULL;
    const size_t size = data ? dispatch_data_get_size(data) : 0;
    if (size) dispatch_data_apply(data, ^bool(dispatch_data_t region, size_t offset, const void *from, size_t length) {
        (void)region, (void)offset, (void)length;
        if (!regions++) first = from;
        return regions < 2;
    });
    if (regions == 1 && h_in_guest(first)) dispatch_retain(data);
    else if (size) {
        data = gathered(data, size);
        dispatch_data_apply(data, ^bool(dispatch_data_t region, size_t offset, const void *from, size_t length) {
          (void)region, (void)offset, (void)length;
          first = from;
          return false;
        });
    }
    if (A(c, 1)) gw32(A(c, 1), size ? h2g(first) : 0);
    if (A(c, 2)) gw32(A(c, 2), (uint32_t)size);
    R32(c, size ? handle_for_opaque(data) : data_to_guest(dispatch_data_empty));
}
BRIDGE(b_dispatch_data_create_concat)
{
    R32(c, data_to_guest(dispatch_data_create_concat(from_guest(A(c, 0)), from_guest(A(c, 1)))));
}
BRIDGE(b_dispatch_data_create_subrange)
{
    R32(c, data_to_guest(dispatch_data_create_subrange(from_guest(A(c, 0)), A(c, 1), A(c, 2))));
}
BRIDGE(b_dispatch_data_copy_region)
{
    size_t offset = 0;
    dispatch_data_t region = dispatch_data_copy_region(from_guest(A(c, 0)), A(c, 1), &offset);
    if (A(c, 2)) gw32(A(c, 2), (uint32_t)offset);
    R32(c, data_to_guest(region));
}
BRIDGE(b_dispatch_data_apply)
{
    dispatch_data_t data = from_guest(A(c, 0));
    const uint32_t block = A(c, 1);
    if (!data) return;
    R32(c, dispatch_data_apply(data, ^bool(dispatch_data_t region, size_t offset, const void *from, size_t length) {
          const uint32_t copy = h_in_guest(from) ? 0 : gmemdup(from, (uint32_t)length);
          const uint32_t args[5] = {block, handle_for_opaque(region), (uint32_t)offset, copy ? copy : h2g(from), (uint32_t)length};
          const int more = (cpu_call(gr32(block + 12), args, 5) & 0xff) != 0;
          if (copy) gfree(copy);
          return more;
        }));
}

/* Reading and writing in the background. */
static void run_io(const void *block, bool done, dispatch_data_t data, int error)
{
    ensure_guest_thread();
    if (data) dispatch_retain(data);
    const uint32_t guest = s32_host_block_guest(block), object = data_to_guest(data);
    const uint32_t args[4] = {guest, done, object, (uint32_t)error};
    cpu_call(gr32(guest + 12), args, 4);
    if (object && object != empty_data_guest) dispatch_release((dispatch_data_t)handle_host(object));
}

static void run_transfer(const void *block, dispatch_data_t data, int error)
{
    ensure_guest_thread();
    if (data) dispatch_retain(data);
    const uint32_t guest = s32_host_block_guest(block), object = data_to_guest(data);
    const uint32_t args[3] = {guest, object, (uint32_t)error};
    cpu_call(gr32(guest + 12), args, 3);
    if (object && object != empty_data_guest) dispatch_release((dispatch_data_t)handle_host(object));
}

static void run_closed(const void *block, int error)
{
    ensure_guest_thread();
    const uint32_t guest = s32_host_block_guest(block), args[2] = {guest, (uint32_t)error};
    cpu_call(gr32(guest + 12), args, 2);
}

typedef void (^closed_block)(int error);
typedef void (^transfer_block)(dispatch_data_t data, int error);

static void drop_block(const void *block)
{
    if (block) _Block_release(block);
}

BRIDGE(b_dispatch_read)
{
    transfer_block done = s32_host_block(A(c, 3), run_transfer);
    dispatch_read((int)A(c, 0), A(c, 1), from_guest(A(c, 2)), done);
    drop_block(done);
}
BRIDGE(b_dispatch_write)
{
    transfer_block done = s32_host_block(A(c, 3), run_transfer);
    dispatch_write((int)A(c, 0), from_guest(A(c, 1)), from_guest(A(c, 2)), done);
    drop_block(done);
}
BRIDGE(b_dispatch_io_create)
{
    closed_block closed = s32_host_block(A(c, 3), run_closed);
    R32(c, adopt(dispatch_io_create(A(c, 0), (int)A(c, 1), from_guest(A(c, 2)), closed)));
    drop_block(closed);
}
BRIDGE(b_dispatch_io_create_with_path)
{
    closed_block closed = s32_host_block(A(c, 5), run_closed);
    R32(c, adopt(dispatch_io_create_with_path(A(c, 0), AS(c, 1), (int)A(c, 2), (mode_t)A(c, 3), from_guest(A(c, 4)), closed)));
    drop_block(closed);
}
BRIDGE(b_dispatch_io_create_with_io)
{
    closed_block closed = s32_host_block(A(c, 3), run_closed);
    R32(c, adopt(dispatch_io_create_with_io(A(c, 0), from_guest(A(c, 1)), from_guest(A(c, 2)), closed)));
    drop_block(closed);
}
BRIDGE(b_dispatch_io_read)
{
    dispatch_io_handler_t handler = s32_host_block(A(c, 5), run_io);
    dispatch_io_read(from_guest(A(c, 0)), (off_t)AQ(c, 1), A(c, 3) == UINT32_MAX ? SIZE_MAX : A(c, 3), from_guest(A(c, 4)), handler);
    drop_block(handler);
}
BRIDGE(b_dispatch_io_write)
{
    dispatch_io_handler_t handler = s32_host_block(A(c, 5), run_io);
    dispatch_io_write(from_guest(A(c, 0)), (off_t)AQ(c, 1), from_guest(A(c, 3)), from_guest(A(c, 4)), handler);
    drop_block(handler);
}
BRIDGE(b_dispatch_io_close) { dispatch_io_close(from_guest(A(c, 0)), A(c, 1)); }
BRIDGE(b_dispatch_io_barrier)
{
    dispatch_block_t block = s32_host_block(A(c, 1), run_host_block);
    dispatch_io_barrier(from_guest(A(c, 0)), block);
    drop_block(block);
}
BRIDGE(b_dispatch_io_get_descriptor) { R32(c, (uint32_t)dispatch_io_get_descriptor(from_guest(A(c, 0)))); }
BRIDGE(b_dispatch_io_set_high_water) { dispatch_io_set_high_water(from_guest(A(c, 0)), A(c, 1) == UINT32_MAX ? SIZE_MAX : A(c, 1)); }
BRIDGE(b_dispatch_io_set_low_water) { dispatch_io_set_low_water(from_guest(A(c, 0)), A(c, 1) == UINT32_MAX ? SIZE_MAX : A(c, 1)); }
BRIDGE(b_dispatch_io_set_interval) { dispatch_io_set_interval(from_guest(A(c, 0)), (uint64_t)AQ(c, 1), A(c, 3)); }

BRIDGE(b_dispatch_assert_queue) { dispatch_assert_queue(from_guest(A(c, 0))); }
BRIDGE(b_dispatch_assert_queue_barrier) { dispatch_assert_queue_barrier(from_guest(A(c, 0))); }
BRIDGE(b_dispatch_assert_queue_not) { dispatch_assert_queue_not(from_guest(A(c, 0))); }

static const struct bridge_def defs[] = {
    BDATA("__dispatch_main_q", 128, init_main_queue),
    BDATA("__dispatch_queue_attr_concurrent", 32, init_concurrent_attr),
    BDATA("__dispatch_source_type_data_add", 32, init_type_T_DATA_ADD),
    BDATA("__dispatch_source_type_data_or", 32, init_type_T_DATA_OR),
    BDATA("__dispatch_source_type_mach_send", 32, init_type_T_MACH_SEND),
    BDATA("__dispatch_source_type_mach_recv", 32, init_type_T_MACH_RECV),
    BDATA("__dispatch_source_type_proc", 32, init_type_T_PROC),
    BDATA("__dispatch_source_type_read", 32, init_type_T_READ),
    BDATA("__dispatch_source_type_signal", 32, init_type_T_SIGNAL),
    BDATA("__dispatch_source_type_timer", 32, init_type_T_TIMER),
    BDATA("__dispatch_source_type_vnode", 32, init_type_T_VNODE),
    BDATA("__dispatch_source_type_write", 32, init_type_T_WRITE),
    BDATA("__dispatch_source_type_memorypressure", 32, init_type_T_MEMORY),
    BDATA("__dispatch_source_type_data_replace", 32, init_type_T_REPLACE),
    BFN("_dispatch_async", b_dispatch_async),
    BFN("_dispatch_async_f", b_dispatch_async_f),
    BFN("_dispatch_barrier_async", b_dispatch_barrier_async),
    BFN("_dispatch_barrier_async_f", b_dispatch_barrier_async_f),
    BFN("_dispatch_sync", b_dispatch_sync),
    BFN("_dispatch_sync_f", b_dispatch_sync_f),
    BFN("_dispatch_barrier_sync", b_dispatch_barrier_sync),
    BFN("_dispatch_barrier_sync_f", b_dispatch_barrier_sync_f),
    BFN("_dispatch_apply", b_dispatch_apply),
    BFN("_dispatch_apply_f", b_dispatch_apply_f),
    BFN("_dispatch_after", b_dispatch_after),
    BFN("_dispatch_after_f", b_dispatch_after_f),
    BFN("_dispatch_once", b_dispatch_once),
    BFN("_dispatch_once_f", b_dispatch_once_f),
    BFN("_dispatch_get_global_queue", b_dispatch_get_global_queue),
    BFN("_dispatch_get_current_queue", b_dispatch_get_current_queue),
    BFN("_dispatch_queue_create", b_dispatch_queue_create),
    BFN("_dispatch_queue_get_label", b_dispatch_queue_get_label),
    BFN("_dispatch_set_target_queue", b_dispatch_set_target_queue),
    BFN("_dispatch_main", b_dispatch_main),
    BFN("_dispatch_retain", b_dispatch_retain),
    BFN("_dispatch_release", b_dispatch_release),
    BFN("_dispatch_suspend", b_dispatch_suspend),
    BFN("_dispatch_resume", b_dispatch_resume),
    BFN("_dispatch_get_context", b_dispatch_get_context),
    BFN("_dispatch_set_context", b_dispatch_set_context),
    BFN("_dispatch_set_finalizer_f", b_dispatch_set_finalizer_f),
    BFN("_dispatch_queue_set_specific", b_dispatch_queue_set_specific),
    BFN("_dispatch_queue_get_specific", b_dispatch_queue_get_specific),
    BFN("_dispatch_get_specific", b_dispatch_get_specific),
    BFN("_dispatch_debug", b_dispatch_debug),
    BFN("_dispatch_debugv", b_dispatch_debugv),
    BFN("_dispatch_group_create", b_dispatch_group_create),
    BFN("_dispatch_group_enter", b_dispatch_group_enter),
    BFN("_dispatch_group_leave", b_dispatch_group_leave),
    BFN("_dispatch_group_wait", b_dispatch_group_wait),
    BFN("_dispatch_group_async", b_dispatch_group_async),
    BFN("_dispatch_group_async_f", b_dispatch_group_async_f),
    BFN("_dispatch_group_notify", b_dispatch_group_notify),
    BFN("_dispatch_group_notify_f", b_dispatch_group_notify_f),
    BFN("_dispatch_semaphore_create", b_dispatch_semaphore_create),
    BFN("_dispatch_semaphore_wait", b_dispatch_semaphore_wait),
    BFN("_dispatch_semaphore_signal", b_dispatch_semaphore_signal),
    BFN("_dispatch_time", b_dispatch_time),
    BFN("_dispatch_walltime", b_dispatch_walltime),
    BFN("_dispatch_source_create", b_dispatch_source_create),
    BFN("_dispatch_source_set_event_handler", b_dispatch_source_set_event_handler),
    BFN("_dispatch_source_set_event_handler_f", b_dispatch_source_set_event_handler_f),
    BFN("_dispatch_source_set_cancel_handler", b_dispatch_source_set_cancel_handler),
    BFN("_dispatch_source_set_cancel_handler_f", b_dispatch_source_set_cancel_handler_f),
    BFN("_dispatch_source_cancel", b_dispatch_source_cancel),
    BFN("_dispatch_source_testcancel", b_dispatch_source_testcancel),
    BFN("_dispatch_source_get_data", b_dispatch_source_get_data),
    BFN("_dispatch_source_get_handle", b_dispatch_source_get_handle),
    BFN("_dispatch_source_get_mask", b_dispatch_source_get_mask),
    BFN("_dispatch_source_merge_data", b_dispatch_source_merge_data),
    BFN("_dispatch_source_set_timer", b_dispatch_source_set_timer),
    BDATA("__dispatch_data_empty", 64, init_empty_data),
    BDATA("__dispatch_data_destructor_free", 32, init_free_data),
    BDATA("__dispatch_data_destructor_munmap", 32, init_munmap_data),
    BFN("_dispatch_block_create", b_dispatch_block_create),
    BFN("_dispatch_block_create_with_qos_class", b_dispatch_block_create_with_qos_class),
    BFN("_dispatch_block_perform", b_dispatch_block_perform),
    BFN("_dispatch_block_cancel", b_dispatch_block_cancel),
    BFN("_dispatch_block_testcancel", b_dispatch_block_testcancel),
    BFN("_dispatch_block_wait", b_dispatch_block_wait),
    BFN("_dispatch_block_notify", b_dispatch_block_notify),
    BFN("_dispatch_async_and_wait", b_dispatch_async_and_wait),
    BFN("_dispatch_async_and_wait_f", b_dispatch_async_and_wait_f),
    BFN("_dispatch_barrier_async_and_wait", b_dispatch_barrier_async_and_wait),
    BFN("_dispatch_barrier_async_and_wait_f", b_dispatch_barrier_async_and_wait_f),
    BFN("_dispatch_queue_create_with_target", b_dispatch_queue_create_with_target),
    BFN("_dispatch_queue_attr_make_with_qos_class", b_dispatch_queue_attr_make_with_qos_class),
    BFN("_dispatch_queue_attr_make_initially_inactive", b_dispatch_queue_attr_make_initially_inactive),
    BFN("_dispatch_queue_attr_make_with_autorelease_frequency", b_dispatch_queue_attr_make_with_autorelease_frequency),
    BFN("_dispatch_queue_get_qos_class", b_dispatch_queue_get_qos_class),
    BFN("_dispatch_workloop_create", b_dispatch_workloop_create),
    BFN("_dispatch_workloop_create_inactive", b_dispatch_workloop_create_inactive),
    BFN("_dispatch_workloop_set_autorelease_frequency", b_dispatch_workloop_set_autorelease_frequency),
    BFN("_dispatch_activate", b_dispatch_activate),
    BFN("_dispatch_set_qos_class_floor", b_dispatch_set_qos_class_floor),
    BFN("_dispatch_source_set_registration_handler", b_dispatch_source_set_registration_handler),
    BFN("_dispatch_source_set_registration_handler_f", b_dispatch_source_set_registration_handler_f),
    BFN("_dispatch_data_create", b_dispatch_data_create),
    BFN("_dispatch_data_get_size", b_dispatch_data_get_size),
    BFN("_dispatch_data_create_map", b_dispatch_data_create_map),
    BFN("_dispatch_data_create_concat", b_dispatch_data_create_concat),
    BFN("_dispatch_data_create_subrange", b_dispatch_data_create_subrange),
    BFN("_dispatch_data_copy_region", b_dispatch_data_copy_region),
    BFN("_dispatch_data_apply", b_dispatch_data_apply),
    BFN("_dispatch_read", b_dispatch_read),
    BFN("_dispatch_write", b_dispatch_write),
    BFN("_dispatch_io_create", b_dispatch_io_create),
    BFN("_dispatch_io_create_with_path", b_dispatch_io_create_with_path),
    BFN("_dispatch_io_create_with_io", b_dispatch_io_create_with_io),
    BFN("_dispatch_io_read", b_dispatch_io_read),
    BFN("_dispatch_io_write", b_dispatch_io_write),
    BFN("_dispatch_io_close", b_dispatch_io_close),
    BFN("_dispatch_io_barrier", b_dispatch_io_barrier),
    BFN("_dispatch_io_get_descriptor", b_dispatch_io_get_descriptor),
    BFN("_dispatch_io_set_high_water", b_dispatch_io_set_high_water),
    BFN("_dispatch_io_set_low_water", b_dispatch_io_set_low_water),
    BFN("_dispatch_io_set_interval", b_dispatch_io_set_interval),
    BFN("_dispatch_assert_queue", b_dispatch_assert_queue),
    BFN("_dispatch_assert_queue_barrier", b_dispatch_assert_queue_barrier),
    BFN("_dispatch_assert_queue_not", b_dispatch_assert_queue_not),
    BFN("_os_retain", b_os_retain),
    BFN("_os_release", b_dispatch_release),
    BFN("__os_activity_create", b_os_activity_create),
    BFN("__os_activity_start", b_os_activity_create),
    BFN("_os_activity_end", b_dispatch_release),
    BFN("__os_activity_initiate", b_os_activity_initiate),
    BFN("__os_activity_initiate_f", b_os_activity_initiate_f),
    BFN("_os_activity_apply", b_os_activity_apply),
    BFN("_os_activity_apply_f", b_os_activity_apply_f),
    BFN("_os_activity_scope_enter", b_os_activity_nothing),
    BFN("_os_activity_scope_leave", b_os_activity_nothing),
    BFN("__os_activity_label_useraction", b_os_activity_nothing),
    BFN("__os_activity_set_breadcrumb", b_os_activity_nothing),
    BFN("_os_activity_get_identifier", b_os_activity_get_identifier),
    BDATA("__os_activity_none", 16, NULL),
    BDATA("__os_activity_current", 16, NULL),
};

void *s32_dispatch_queue_host(uint32_t guest) { return from_guest(guest); }
uint32_t s32_dispatch_queue_guest(void *host) { return to_guest(host); }
uint32_t s32_block_copy(uint32_t block) { return block_copy(block); }
void s32_block_release(uint32_t block) { block_release(block); }
void s32_block_invoke(uint32_t block)
{
    ensure_guest_thread();
    call_block(block);
}

void bridge_gcd_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
