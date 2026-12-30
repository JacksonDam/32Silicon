#include "bridge.h"
#include "format.h"
#include "gabi.h"
#include "handles.h"
#include "../host.h"
#include "../loader/loader.h"
#include "../log.h"

#include <dispatch/dispatch.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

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
    int owned;
    int on_main;           /* a source or queue whose target is the main queue */
    int late;              /* its event came while the program was busy in the main queue */
    unsigned long late_data;
    struct gobj *next;
};

struct work {
    uint32_t function;
    uint32_t context;
    uint32_t block;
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

static void *from_guest(uint32_t guest)
{
    if (!guest) return NULL;
    s32_host_before_threads();
    if (guest == main_queue_guest) return dispatch_get_main_queue();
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
    if (w->block) {
        call_block(w->block);
        block_release(w->block);
    } else {
        cpu_call(w->function, &w->context, 1);
    }
    free(w);
}

static void run_work_sync(void *opaque)
{
    struct work *w = opaque;
    ensure_guest_thread();
    if (w->block) call_block(w->block);
    else cpu_call(w->function, &w->context, 1);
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

/* The program's work for the main queue. The host's queue only hands it over to the run loop: a program may run its whole main
   loop in there, and today's AppKit and this runtime need the host's queue to go on meanwhile. The program's other work for
   the queue waits until then, as on a Mac. */
struct main_work {
    dispatch_queue_t queue;
    dispatch_function_t function;
    void *context;
    dispatch_semaphore_t done;
    dispatch_group_t group;
    struct main_work *next;
};

static struct main_work *main_first, **main_last = &main_first;
static int main_busy;
static dispatch_queue_t main_now; /* the queue whose work is in hand: the main queue, or one that hands its work on to it */
static int queues_on_main;

static void run_main_work(void)
{
    if (main_busy) return;
    main_busy = 1;
    while (main_first) {
        struct main_work *m = main_first;
        if (!(main_first = m->next)) main_last = &main_first;
        main_now = m->queue;
        m->function(m->context);
        main_now = NULL;
        if (m->done) dispatch_semaphore_signal(m->done);
        if (m->group) {
            dispatch_group_leave(m->group);
            dispatch_release(m->group);
        }
        dispatch_release(m->queue);
        free(m);
    }
    main_busy = 0;
}

static void hand_over(void *opaque)
{
    struct main_work *m = opaque;
    *main_last = m;
    main_last = &m->next;
    if (main_busy) return;
    const struct s32_host *host = __atomic_load_n(&s32_host, __ATOMIC_ACQUIRE);
    if (!host || !pthread_main_np() || !host->main_run_loop(run_main_work)) run_main_work(); /* dispatch_main has no run loop */
}

static struct main_work *main_work(dispatch_queue_t queue, void *context, dispatch_function_t function)
{
    struct main_work *m = calloc(1, sizeof(*m));
    dispatch_retain(m->queue = queue);
    m->context = context;
    m->function = function;
    return m;
}

static int is_main(void *queue)
{
    if (queue == (void *)dispatch_get_main_queue()) return 1;
    if (!__atomic_load_n(&queues_on_main, __ATOMIC_RELAXED)) return 0;
    struct gobj *r = record_for(queue);
    return r && r->on_main;
}

static void submit(dispatch_queue_t queue, struct work *w)
{
    if (is_main(queue)) dispatch_async_f(queue, main_work(queue, w, run_work), hand_over);
    else dispatch_async_f(queue, w, run_work);
}

static void submit_barrier(dispatch_queue_t queue, struct work *w)
{
    if (is_main(queue)) submit(queue, w);
    else dispatch_barrier_async_f(queue, w, run_work);
}

static void submit_later(dispatch_time_t when, dispatch_queue_t queue, struct work *w)
{
    if (is_main(queue)) dispatch_after_f(when, queue, main_work(queue, w, run_work), hand_over);
    else dispatch_after_f(when, queue, w, run_work);
}

static void submit_in_group(dispatch_group_t group, dispatch_queue_t queue, struct work *w)
{
    if (!is_main(queue)) {
        dispatch_group_async_f(group, queue, w, run_work);
        return;
    }
    struct main_work *m = main_work(queue, w, run_work);
    dispatch_retain(m->group = group);
    dispatch_group_enter(group);
    dispatch_async_f(queue, m, hand_over);
}

static void submit_after_group(dispatch_group_t group, dispatch_queue_t queue, struct work *w)
{
    if (is_main(queue)) dispatch_group_notify_f(group, queue, main_work(queue, w, run_work), hand_over);
    else dispatch_group_notify_f(group, queue, w, run_work);
}

static void submit_and_wait(dispatch_queue_t queue, struct work *w, int barrier)
{
    if (!is_main(queue) || pthread_main_np()) {
        if (barrier) dispatch_barrier_sync_f(queue, w, run_work_sync);
        else dispatch_sync_f(queue, w, run_work_sync);
        return;
    }
    struct main_work *m = main_work(queue, w, run_work_sync);
    dispatch_semaphore_t done = m->done = dispatch_semaphore_create(0);
    dispatch_async_f(queue, m, hand_over);
    dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
    dispatch_release(done);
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
SOURCE_TYPE(T_WRITE)

BRIDGE(b_dispatch_async) { submit(from_guest(A(c, 0)), async_block(A(c, 1))); }
BRIDGE(b_dispatch_async_f) { submit(from_guest(A(c, 0)), async_function(A(c, 1), A(c, 2))); }
BRIDGE(b_dispatch_barrier_async)
{
    submit_barrier(from_guest(A(c, 0)), async_block(A(c, 1)));
}
BRIDGE(b_dispatch_barrier_async_f)
{
    submit_barrier(from_guest(A(c, 0)), async_function(A(c, 1), A(c, 2)));
}

BRIDGE(b_dispatch_sync)
{
    struct work w = {0, 0, A(c, 1)};
    submit_and_wait(from_guest(A(c, 0)), &w, 0);
}
BRIDGE(b_dispatch_sync_f)
{
    struct work w = {A(c, 2), A(c, 1), 0};
    submit_and_wait(from_guest(A(c, 0)), &w, 0);
}
BRIDGE(b_dispatch_barrier_sync)
{
    struct work w = {0, 0, A(c, 1)};
    submit_and_wait(from_guest(A(c, 0)), &w, 1);
}
BRIDGE(b_dispatch_barrier_sync_f)
{
    struct work w = {A(c, 2), A(c, 1), 0};
    submit_and_wait(from_guest(A(c, 0)), &w, 1);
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
    struct work w = {0, 0, A(c, 2)};
    dispatch_apply_f(A(c, 0), from_guest(A(c, 1)), &w, run_apply);
}
BRIDGE(b_dispatch_apply_f)
{
    struct work w = {A(c, 3), A(c, 2), 0};
    dispatch_apply_f(A(c, 0), from_guest(A(c, 1)), &w, run_apply);
}

BRIDGE(b_dispatch_after)
{
    submit_later((dispatch_time_t)AQ(c, 0), from_guest(A(c, 2)), async_block(A(c, 3)));
}
BRIDGE(b_dispatch_after_f)
{
    submit_later((dispatch_time_t)AQ(c, 0), from_guest(A(c, 2)), async_function(A(c, 3), A(c, 4)));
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
/* what the host takes for the main queue */
static dispatch_queue_t current_queue(void)
{
    dispatch_queue_t q = dispatch_get_current_queue();
    return q == dispatch_get_main_queue() && pthread_main_np() && main_now ? main_now : q;
}

BRIDGE(b_dispatch_get_current_queue) { R32(c, to_guest(current_queue())); }

BRIDGE(b_dispatch_queue_create)
{
    dispatch_queue_attr_t attr = A(c, 1) && A(c, 1) == concurrent_attr_guest ? s32_symbol("_dispatch_queue_attr_concurrent") : NULL;
    R32(c, adopt(dispatch_queue_create(AS(c, 0), attr)));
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

BRIDGE(b_dispatch_set_target_queue)
{
    void *target = from_guest(A(c, 1));
    struct gobj *r = guest_record(A(c, 0));
    if (r && target && is_main(target)) {
        r->on_main = 1;
        __atomic_store_n(&queues_on_main, 1, __ATOMIC_RELAXED);
    } else if (r) {
        r->on_main = 0;
    }
    dispatch_set_target_queue(from_guest(A(c, 0)), target);
}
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
    void *key = (void *)(uintptr_t)A(c, 0);
    struct specific *s = pthread_main_np() && main_now ? dispatch_queue_get_specific(current_queue(), key) : NULL;
    if (!s) s = dispatch_get_specific(key);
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
BRIDGE(b_dispatch_group_wait)
{
    R32(c, (uint32_t)dispatch_group_wait(from_guest(A(c, 0)), (dispatch_time_t)AQ(c, 1)));
}
BRIDGE(b_dispatch_group_async)
{
    submit_in_group(from_guest(A(c, 0)), from_guest(A(c, 1)), async_block(A(c, 2)));
}
BRIDGE(b_dispatch_group_async_f)
{
    submit_in_group(from_guest(A(c, 0)), from_guest(A(c, 1)), async_function(A(c, 2), A(c, 3)));
}
BRIDGE(b_dispatch_group_notify)
{
    submit_after_group(from_guest(A(c, 0)), from_guest(A(c, 1)), async_block(A(c, 2)));
}
BRIDGE(b_dispatch_group_notify_f)
{
    submit_after_group(from_guest(A(c, 0)), from_guest(A(c, 1)), async_function(A(c, 2), A(c, 3)));
}

BRIDGE(b_dispatch_semaphore_create)
{
    R32(c, adopt(dispatch_semaphore_create((long)(int32_t)A(c, 0))));
}
BRIDGE(b_dispatch_semaphore_wait)
{
    R32(c, (uint32_t)dispatch_semaphore_wait(from_guest(A(c, 0)), (dispatch_time_t)AQ(c, 1)));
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
    void *queue = from_guest(A(c, 3));
    dispatch_source_t s = dispatch_source_create(host_source_type(kind), A(c, 1), A(c, 2), queue);
    R32(c, adopt(s));
    if (s && queue && is_main(queue)) record_for(s)->on_main = 1;
}

static void run_source_event(struct gobj *r)
{
    ensure_guest_thread();
    if (r->event_block) call_block(r->event_block);
    else if (r->event_function) cpu_call(r->event_function, &r->context, 1);
}

static void late_source_event(void *opaque)
{
    struct gobj *r = opaque;
    void *host = r->host;
    if (!dispatch_source_testcancel(host)) run_source_event(r);
    r->late = 0;
    dispatch_resume(host);
    dispatch_release(host);
}

static void source_event(void *opaque)
{
    struct gobj *r = opaque;
    if (!r->on_main || !main_busy) {
        run_source_event(r);
        return;
    }
    dispatch_retain(r->host);
    dispatch_suspend(r->host);
    r->late_data = dispatch_source_get_data(r->host);
    r->late = 1;
    hand_over(main_work(dispatch_get_main_queue(), r, late_source_event));
}

static void run_source_cancel(struct gobj *r)
{
    ensure_guest_thread();
    if (r->cancel_block) call_block(r->cancel_block);
    else if (r->cancel_function) cpu_call(r->cancel_function, &r->context, 1);
}

static void late_source_cancel(void *opaque)
{
    struct gobj *r = opaque;
    void *host = r->host;
    run_source_cancel(r);
    dispatch_release(host);
}

static void source_cancel(void *opaque)
{
    struct gobj *r = opaque;
    if (!r->on_main || !main_busy) {
        run_source_cancel(r);
        return;
    }
    dispatch_retain(r->host);
    hand_over(main_work(dispatch_get_main_queue(), r, late_source_cancel));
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

BRIDGE(b_dispatch_source_cancel) { dispatch_source_cancel(from_guest(A(c, 0))); }
BRIDGE(b_dispatch_source_testcancel) { R32(c, (uint32_t)dispatch_source_testcancel(from_guest(A(c, 0)))); }
BRIDGE(b_dispatch_source_get_data)
{
    struct gobj *r = guest_record(A(c, 0));
    R32(c, (uint32_t)(r && r->late ? r->late_data : dispatch_source_get_data(from_guest(A(c, 0)))));
}
BRIDGE(b_dispatch_source_get_handle) { R32(c, (uint32_t)dispatch_source_get_handle(from_guest(A(c, 0)))); }
BRIDGE(b_dispatch_source_get_mask) { R32(c, (uint32_t)dispatch_source_get_mask(from_guest(A(c, 0)))); }
BRIDGE(b_dispatch_source_merge_data) { dispatch_source_merge_data(from_guest(A(c, 0)), A(c, 1)); }
BRIDGE(b_dispatch_source_set_timer)
{
    dispatch_source_set_timer(from_guest(A(c, 0)), (dispatch_time_t)AQ(c, 1), (uint64_t)AQ(c, 3), (uint64_t)AQ(c, 5));
}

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
};

void *s32_dispatch_queue_host(uint32_t guest) { return from_guest(guest); }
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
