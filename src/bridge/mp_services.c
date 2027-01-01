#include "bridge.h"
#include "cfm.h"
#include "handles.h"
#include "../cpu/cpu.h"
#include "../log.h"

#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <time.h>

#define FAIL(c, v)                      \
    do {                                \
        R32(c, (uint32_t)(int32_t)(v)); \
        return;                         \
    } while (0)

enum {
    noErr = 0,
    paramErr = -50,
    kMPIterationEndErr = -29275,
    kMPTaskBlockedErr = -29291,
    kMPDeletedErr = -29295,
    kMPTimeoutErr = -29296,
    kMPTaskAbortedErr = -29297,
    kMPInsufficientResourcesErr = -29298,
    kMPInvalidIDErr = -29299,
    kDurationImmediate = 0,
    kDurationForever = 0x7fffffff,
    kMPAllocateVMPageAligned = 254,
    kMPAllocateInterlockAligned = 255,
    kMPAllocateClearMask = 1,
    OBJECT_MAGIC = 0x4d504f42,
    TASK_MAGIC = 0x4d505441,
    RETIRED = 1024,
};

struct message {
    uint32_t p[3];
};

struct object {
    uint32_t magic, handle;
    int kind;
    pthread_mutex_t mutex;
    pthread_cond_t cond;
    _Atomic(int) deleted;
    union {
        struct {
            uint32_t count, maximum;
        } semaphore;
        struct {
            uint32_t flags;
        } event;
        struct {
            struct message *items;
            uint32_t count, cap, head;
        } queue;
        struct {
            _Atomic(uintptr_t) owner;
            _Atomic(int) waiters;
            uint32_t depth;
        } region;
    };
};

/* A deleted object can still be in use by a task that is just leaving it. Its ID stays taken as long: BASS starts a
   thread that waits for a semaphore to be deleted, and when that thread is late the ID must not be the next one's. */
static void retire(struct object *o)
{
    static struct object *retired[RETIRED];
    static unsigned next;
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&lock);
    struct object *old = retired[next];
    retired[next] = o;
    next = (next + 1) % RETIRED;
    pthread_mutex_unlock(&lock);
    if (!old) return;
    handle_drop(old->handle);
    if (old->kind == S32_MP_QUEUE) free(old->queue.items);
    pthread_cond_destroy(&old->cond);
    pthread_mutex_destroy(&old->mutex);
    free(old);
}

static struct object *object_of(uint32_t id, int kind)
{
    struct object *o = id && handle_is(id) ? handle_host(id) : NULL;
    return o && o->magic == OBJECT_MAGIC && (!kind || o->kind == kind) && !atomic_load(&o->deleted) ? o : NULL;
}

int s32_mp_kind(uint32_t id)
{
    struct object *o = object_of(id, 0);
    return o ? o->kind : 0;
}

static struct object *create(int kind, uint32_t out)
{
    struct object *o = calloc(1, sizeof(*o));
    o->magic = OBJECT_MAGIC;
    o->kind = kind;
    pthread_mutex_init(&o->mutex, NULL);
    pthread_cond_init(&o->cond, NULL);
    o->handle = handle_for_opaque(o);
    gw32(out, o->handle);
    return o;
}

static int32_t delete_object(uint32_t id, int kind)
{
    struct object *o = object_of(id, kind);
    if (!o) return kMPInvalidIDErr;
    pthread_mutex_lock(&o->mutex);
    int first = !o->deleted;
    o->deleted = 1;
    pthread_cond_broadcast(&o->cond);
    pthread_mutex_unlock(&o->mutex);
    if (!first) return kMPInvalidIDErr;
    retire(o);
    return noErr;
}

static uint64_t now_ns(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }

static uint64_t deadline(int32_t duration)
{
    if (duration == kDurationForever) return UINT64_MAX;
    return now_ns() + (duration >= 0 ? (uint64_t)duration * 1000000u : (uint64_t)(-(int64_t)duration) * 1000u);
}

static int wait_until(struct object *o, uint64_t until)
{
    if (until == UINT64_MAX) return pthread_cond_wait(&o->cond, &o->mutex);
    uint64_t now = now_ns(), left = until > now ? until - now : 0;
    if (!left) return ETIMEDOUT;
    struct timespec t = {(time_t)(left / 1000000000u), (long)(left % 1000000000u)};
    return pthread_cond_timedwait_relative_np(&o->cond, &o->mutex, &t);
}

static void unlock_object(void *opaque)
{
    struct object *o = opaque;
    pthread_mutex_unlock(&o->mutex);
}

static int ready(struct object *o)
{
    switch (o->kind) {
    case S32_MP_SEMAPHORE: return o->semaphore.count != 0;
    case S32_MP_EVENT: return o->event.flags != 0;
    default: return o->queue.count != 0;
    }
}

/* What the main thread does for others before it waits again, the object's mutex held */
static int main_worked(struct object *o)
{
    if (!s32_main_has_work()) return 0;
    pthread_mutex_unlock(&o->mutex);
    s32_main_waits(NULL, NULL);
    s32_main_work();
    s32_main_waits(&o->mutex, &o->cond);
    pthread_mutex_lock(&o->mutex);
    return 1;
}

static int32_t wait_for(uint32_t id, int kind, int32_t duration, struct message *out)
{
    struct object *o = object_of(id, kind);
    if (!o) return kMPInvalidIDErr;
    uint64_t until = duration == kDurationImmediate ? 0 : deadline(duration);
    int32_t err = noErr;
    int point = bridge_cancel_point_begin(), serves = until && pthread_main_np();
    if (serves) s32_main_waits(&o->mutex, &o->cond);
    pthread_mutex_lock(&o->mutex);
    pthread_cleanup_push(unlock_object, o);
    while (!o->deleted && !ready(o) && !err) {
        if (serves && main_worked(o)) continue;
        if (!until || (wait_until(o, until) == ETIMEDOUT && !ready(o))) err = kMPTimeoutErr;
    }
    if (o->deleted) err = kMPDeletedErr;
    if (!err && kind == S32_MP_SEMAPHORE) {
        --o->semaphore.count;
    } else if (!err && kind == S32_MP_EVENT) {
        out->p[0] = o->event.flags;
        o->event.flags = 0;
    } else if (!err) {
        *out = o->queue.items[o->queue.head];
        o->queue.head = (o->queue.head + 1) % o->queue.cap;
        --o->queue.count;
    }
    pthread_cleanup_pop(1);
    if (serves) s32_main_waits(NULL, NULL);
    bridge_cancel_point_end(point);
    return err;
}

BRIDGE(b_MPCreateSemaphore)
{
    if (!A(c, 2) || A(c, 1) > A(c, 0)) FAIL(c, paramErr);
    struct object *o = create(S32_MP_SEMAPHORE, A(c, 2));
    o->semaphore.maximum = A(c, 0);
    o->semaphore.count = A(c, 1);
    R32(c, noErr);
}

BRIDGE(b_MPDeleteSemaphore) { R32(c, (uint32_t)delete_object(A(c, 0), S32_MP_SEMAPHORE)); }

int32_t s32_mp_signal(uint32_t id)
{
    struct object *o = object_of(id, S32_MP_SEMAPHORE);
    if (!o) return kMPInvalidIDErr;
    int32_t err = noErr;
    pthread_mutex_lock(&o->mutex);
    if (o->semaphore.count < o->semaphore.maximum) {
        ++o->semaphore.count;
        pthread_cond_signal(&o->cond);
    } else {
        err = kMPInsufficientResourcesErr;
    }
    pthread_mutex_unlock(&o->mutex);
    return err;
}

BRIDGE(b_MPSignalSemaphore) { R32(c, (uint32_t)s32_mp_signal(A(c, 0))); }
BRIDGE(b_MPWaitOnSemaphore) { R32(c, (uint32_t)wait_for(A(c, 0), S32_MP_SEMAPHORE, (int32_t)A(c, 1), NULL)); }

BRIDGE(b_MPCreateEvent)
{
    if (!A(c, 0)) FAIL(c, paramErr);
    create(S32_MP_EVENT, A(c, 0));
    R32(c, noErr);
}

BRIDGE(b_MPDeleteEvent) { R32(c, (uint32_t)delete_object(A(c, 0), S32_MP_EVENT)); }

int32_t s32_mp_set_event(uint32_t id, uint32_t flags)
{
    struct object *o = object_of(id, S32_MP_EVENT);
    if (!o) return kMPInvalidIDErr;
    pthread_mutex_lock(&o->mutex);
    o->event.flags |= flags;
    if (o->event.flags) pthread_cond_signal(&o->cond);
    pthread_mutex_unlock(&o->mutex);
    return noErr;
}

BRIDGE(b_MPSetEvent) { R32(c, (uint32_t)s32_mp_set_event(A(c, 0), A(c, 1))); }

BRIDGE(b_MPWaitForEvent)
{
    struct message flags;
    int32_t err = wait_for(A(c, 0), S32_MP_EVENT, (int32_t)A(c, 2), &flags);
    if (!err && A(c, 1)) gw32(A(c, 1), flags.p[0]);
    R32(c, (uint32_t)err);
}

BRIDGE(b_MPCreateQueue)
{
    if (!A(c, 0)) FAIL(c, paramErr);
    create(S32_MP_QUEUE, A(c, 0));
    R32(c, noErr);
}

BRIDGE(b_MPDeleteQueue) { R32(c, (uint32_t)delete_object(A(c, 0), S32_MP_QUEUE)); }

int32_t s32_mp_notify_queue(uint32_t id, uint32_t p1, uint32_t p2, uint32_t p3)
{
    struct object *o = object_of(id, S32_MP_QUEUE);
    if (!o) return kMPInvalidIDErr;
    pthread_mutex_lock(&o->mutex);
    if (o->queue.count == o->queue.cap) {
        uint32_t cap = o->queue.cap ? o->queue.cap * 2 : 16;
        struct message *items = calloc(cap, sizeof(*items));
        for (uint32_t k = 0; k < o->queue.count; ++k) items[k] = o->queue.items[(o->queue.head + k) % o->queue.cap];
        free(o->queue.items);
        o->queue.items = items;
        o->queue.cap = cap;
        o->queue.head = 0;
    }
    o->queue.items[(o->queue.head + o->queue.count++) % o->queue.cap] = (struct message){{p1, p2, p3}};
    pthread_cond_signal(&o->cond);
    pthread_mutex_unlock(&o->mutex);
    return noErr;
}

BRIDGE(b_MPNotifyQueue) { R32(c, (uint32_t)s32_mp_notify_queue(A(c, 0), A(c, 1), A(c, 2), A(c, 3))); }
BRIDGE(b_MPQueueNoErr) { R32(c, object_of(A(c, 0), S32_MP_QUEUE) ? noErr : (uint32_t)kMPInvalidIDErr); }

BRIDGE(b_MPWaitOnQueue)
{
    struct message m;
    int32_t err = wait_for(A(c, 0), S32_MP_QUEUE, (int32_t)A(c, 4), &m);
    for (unsigned k = 0; !err && k < 3; ++k)
        if (A(c, 1 + k)) gw32(A(c, 1 + k), m.p[k]);
    R32(c, (uint32_t)err);
}

BRIDGE(b_MPCreateCriticalRegion)
{
    if (!A(c, 0)) FAIL(c, paramErr);
    create(S32_MP_REGION, A(c, 0));
    R32(c, noErr);
}

BRIDGE(b_MPDeleteCriticalRegion) { R32(c, (uint32_t)delete_object(A(c, 0), S32_MP_REGION)); }

static int region_take(struct object *o, uintptr_t self)
{
    uintptr_t none = 0;
    if (atomic_load_explicit(&o->region.owner, memory_order_relaxed) != self &&
        !atomic_compare_exchange_strong(&o->region.owner, &none, self))
        return 0;
    ++o->region.depth;
    return 1;
}

static void region_leave_wait(void *opaque)
{
    struct object *o = opaque;
    atomic_fetch_sub(&o->region.waiters, 1);
    pthread_mutex_unlock(&o->mutex);
}

BRIDGE(b_MPEnterCriticalRegion)
{
    uintptr_t self = (uintptr_t)pthread_self();
    int32_t duration = (int32_t)A(c, 1), err = noErr;
    if (!A(c, 0)) FAIL(c, noErr);
    struct object *o = object_of(A(c, 0), S32_MP_REGION);
    if (!o) FAIL(c, kMPInvalidIDErr);
    if (region_take(o, self)) FAIL(c, noErr);
    if (duration == kDurationImmediate) FAIL(c, kMPTimeoutErr);
    uint64_t until = deadline(duration);
    int point = bridge_cancel_point_begin(), serves = pthread_main_np();
    if (serves) s32_main_waits(&o->mutex, &o->cond);
    pthread_mutex_lock(&o->mutex);
    atomic_fetch_add(&o->region.waiters, 1);
    pthread_cleanup_push(region_leave_wait, o);
    int taken = 0;
    while (!o->deleted && !(taken = region_take(o, self)) && !err) {
        if (serves && main_worked(o)) continue;
        if (wait_until(o, until) == ETIMEDOUT) err = kMPTimeoutErr;
    }
    if (taken) err = noErr;
    else if (o->deleted) err = kMPTaskAbortedErr;
    pthread_cleanup_pop(1);
    if (serves) s32_main_waits(NULL, NULL);
    bridge_cancel_point_end(point);
    R32(c, (uint32_t)err);
}

BRIDGE(b_MPExitCriticalRegion)
{
    struct object *o = object_of(A(c, 0), S32_MP_REGION);
    if (!o) FAIL(c, kMPInvalidIDErr);
    if (atomic_load_explicit(&o->region.owner, memory_order_relaxed) != (uintptr_t)pthread_self())
        FAIL(c, kMPInsufficientResourcesErr);
    if (--o->region.depth == 0) {
        atomic_store(&o->region.owner, 0);
        if (atomic_load(&o->region.waiters)) {
            pthread_mutex_lock(&o->mutex);
            pthread_cond_signal(&o->cond);
            pthread_mutex_unlock(&o->mutex);
        }
    }
    R32(c, noErr);
}

struct task {
    uint32_t magic, handle, entry, parameter, queue, p1, p2, result;
    int alive;
    pthread_t thread;
    struct task *next;
};

static struct task *tasks;
static pthread_mutex_t task_lock = PTHREAD_MUTEX_INITIALIZER;
static __thread struct task *current_task;

static uint32_t task_run(void *opaque)
{
    struct task *t = opaque;
    current_task = t;
    t->result = (uint32_t)cpu_call(t->entry, &t->parameter, 1);
    return t->result;
}

static void task_finished(void *opaque)
{
    struct task *t = opaque;
    pthread_mutex_lock(&task_lock);
    struct task **link = &tasks;
    while (*link && *link != t) link = &(*link)->next;
    if (*link) *link = t->next;
    pthread_mutex_unlock(&task_lock);
    handle_drop(t->handle);
    if (t->queue) s32_mp_notify_queue(t->queue, t->p1, t->p2, t->result);
    free(t);
}

static struct task *task_locked(uint32_t id)
{
    struct task *t = tasks;
    while (t && (!id || t->handle != id)) t = t->next;
    return t;
}

static int task_known(uint32_t id)
{
    pthread_mutex_lock(&task_lock);
    int known = id == gthread_attach()->tsd || task_locked(id) != NULL;
    pthread_mutex_unlock(&task_lock);
    return known;
}

BRIDGE(b_MPCreateTask)
{
    struct task *t = calloc(1, sizeof(*t));
    t->magic = TASK_MAGIC;
    t->entry = A(c, 0);
    t->parameter = A(c, 1);
    t->queue = A(c, 3);
    t->p1 = A(c, 4);
    t->p2 = A(c, 5);
    uint32_t id = t->handle = handle_for_opaque(t);
    if (A(c, 7)) gw32(A(c, 7), id);
    uint32_t stack = A(c, 2) > (1u << 20) ? A(c, 2) : 1u << 20;
    pthread_mutex_lock(&task_lock);
    t->next = tasks;
    tasks = t;
    void *begins;
    int failed = s32_thread_start(task_run, task_finished, t, t->parameter, stack, &t->thread, &begins);
    if (failed) tasks = t->next;
    pthread_mutex_unlock(&task_lock);
    s32_thread_let_begin(begins);
    if (failed) {
        handle_drop(id);
        free(t);
    }
    R32(c, failed ? (uint32_t)kMPInsufficientResourcesErr : noErr);
}

static void exit_task(uint32_t status)
{
    current_task->result = status;
    pthread_exit(NULL);
}

BRIDGE(b_MPExit)
{
    if (current_task) exit_task(A(c, 0));
    if (pthread_main_np()) {
        s32_warn("MPExit(%d) on the application task: the application task cannot exit this way", (int32_t)A(c, 0));
        return;
    }
    gthread_detach();
    pthread_exit((void *)(uintptr_t)A(c, 0));
}

BRIDGE(b_MPTerminateTask)
{
    if (current_task && A(c, 0) == current_task->handle) exit_task(A(c, 1));
    pthread_mutex_lock(&task_lock);
    struct task *t = task_locked(A(c, 0));
    if (t) pthread_cancel(t->thread);
    pthread_mutex_unlock(&task_lock);
    R32(c, t ? noErr : (uint32_t)kMPInvalidIDErr);
}

BRIDGE(b_MPGetNextTaskID)
{
    if (!A(c, 1)) FAIL(c, paramErr);
    uint32_t current = gr32(A(c, 1));
    pthread_mutex_lock(&task_lock);
    struct task *t = current ? task_locked(current) : tasks;
    if (current && t) t = t->next;
    uint32_t next = t ? t->handle : 0;
    pthread_mutex_unlock(&task_lock);
    if (!next) FAIL(c, kMPIterationEndErr);
    gw32(A(c, 1), next);
    R32(c, noErr);
}

BRIDGE(b_MPCurrentTaskID) { R32(c, current_task ? current_task->handle : gthread_attach()->tsd); }
BRIDGE(b_MPTaskKnown) { R32(c, task_known(A(c, 0)) ? noErr : (uint32_t)kMPInvalidIDErr); }
BRIDGE(b_MPTaskNotStopped) { R32(c, task_known(A(c, 0)) ? (uint32_t)kMPInsufficientResourcesErr : (uint32_t)kMPInvalidIDErr); }
BRIDGE(b_MPNotImplemented) { R32(c, (uint32_t)-4); }
BRIDGE(b_MPNoErr) { R32(c, noErr); }

BRIDGE(b_MPTaskIsPreemptive)
{
    pthread_mutex_lock(&task_lock);
    int preemptive = A(c, 0) && A(c, 0) != gthread_attach()->tsd ? 1 : current_task != NULL;
    pthread_mutex_unlock(&task_lock);
    R32(c, (uint32_t)preemptive);
}

BRIDGE(b_MPSetExceptionHandler)
{
    int ok = task_known(A(c, 0)) && (!A(c, 1) || object_of(A(c, 1), S32_MP_QUEUE));
    R32(c, ok ? noErr : (uint32_t)kMPInvalidIDErr);
}

BRIDGE(b_MPYield)
{
    int point = bridge_cancel_point_begin();
    pthread_testcancel();
    bridge_cancel_point_end(point);
    sched_yield();
}

BRIDGE(b_MPDelayUntil)
{
    uint64_t target = gr64(A(c, 0)), now = now_ns();
    int point = bridge_cancel_point_begin();
    if (target > now) s32_sleep(target - now, NULL);
    bridge_cancel_point_end(point);
    R32(c, noErr);
}

BRIDGE(b_MPProcessors)
{
    int count = 1;
    size_t size = sizeof(count);
    sysctlbyname("hw.activecpu", &count, &size, NULL, 0);
    R32(c, (uint32_t)count);
}

BRIDGE(b_MPIsFullyInitialized) { R32(c, 1); }

BRIDGE(b_MPAllocateAligned)
{
    uint32_t size = A(c, 0), kind = A(c, 1) & 0xff, alignment = 16;
    if (kind == kMPAllocateVMPageAligned) alignment = GMEM_PAGE;
    else if (kind == kMPAllocateInterlockAligned) alignment = 64;
    else if (kind > 4 && kind <= 16) alignment = 1u << kind;
    uint32_t p = gmemalign(alignment, size);
    if (p && (A(c, 2) & kMPAllocateClearMask)) memset(g2h(p), 0, size);
    R32(c, p);
}

BRIDGE(b_MPAllocate)
{
    uint32_t size = A(c, 0);
    R32(c, size <= 1024u * 1024 * 1024 ? gmemalign(16, size ? size : 1) : 0);
}

BRIDGE(b_MPFree) { gfree(A(c, 0)); }
BRIDGE(b_MPGetAllocatedBlockSize) { R32(c, (uint32_t)gmalloc_size(A(c, 0))); }
BRIDGE(b_MPBlockCopy) { if (A(c, 2)) memmove(AP(c, 1), AP(c, 0), A(c, 2)); }
BRIDGE(b_MPBlockClear) { if (A(c, 0) && A(c, 1)) memset(AP(c, 0), 0, A(c, 1)); }

static const struct bridge_def defs[] = {
    BFN("_MPCreateSemaphore", b_MPCreateSemaphore),
    BFN("_MPDeleteSemaphore", b_MPDeleteSemaphore),
    BFN("_MPSignalSemaphore", b_MPSignalSemaphore),
    BFN("_MPWaitOnSemaphore", b_MPWaitOnSemaphore),
    BFN("_MPCreateEvent", b_MPCreateEvent),
    BFN("_MPDeleteEvent", b_MPDeleteEvent),
    BFN("_MPSetEvent", b_MPSetEvent),
    BFN("_MPWaitForEvent", b_MPWaitForEvent),
    BFN("_MPCreateQueue", b_MPCreateQueue),
    BFN("_MPDeleteQueue", b_MPDeleteQueue),
    BFN("_MPNotifyQueue", b_MPNotifyQueue),
    BFN("_MPWaitOnQueue", b_MPWaitOnQueue),
    BFN("_MPSetQueueReserve", b_MPQueueNoErr),
    BFN("_MPRegisterDebugger", b_MPNotImplemented),
    BFN("_MPUnregisterDebugger", b_MPNotImplemented),
    BFN("_MPCreateCriticalRegion", b_MPCreateCriticalRegion),
    BFN("_MPDeleteCriticalRegion", b_MPDeleteCriticalRegion),
    BFN("_MPEnterCriticalRegion", b_MPEnterCriticalRegion),
    BFN("_MPExitCriticalRegion", b_MPExitCriticalRegion),
    BFN("_MPCreateTask", b_MPCreateTask),
    BFN("_MPTerminateTask", b_MPTerminateTask),
    BFN("_MPExit", b_MPExit),
    BFN("_MPGetNextTaskID", b_MPGetNextTaskID),
    BFN("_MPCurrentTaskID", b_MPCurrentTaskID),
    BFN("_MPSetTaskWeight", b_MPTaskKnown),
    BFN("_MPSetTaskType", b_MPNoErr),
    BFN("_MPTaskIsPreemptive", b_MPTaskIsPreemptive),
    BFN("_MPThrowException", b_MPNotImplemented),
    BFN("_MPExtractTaskState", b_MPTaskNotStopped),
    BFN("_MPSetTaskState", b_MPTaskNotStopped),
    BFN("_MPDisposeTaskException", b_MPTaskNotStopped),
    BFN("_MPSetExceptionHandler", b_MPSetExceptionHandler),
    BFN("_MPYield", b_MPYield),
    BFN("_MPDelayUntil", b_MPDelayUntil),
    BFN("_MPProcessors", b_MPProcessors),
    BFN("_MPProcessorsScheduled", b_MPProcessors),
    BFN("__MPIsFullyInitialized", b_MPIsFullyInitialized),
    BFN("_MPAllocateAligned", b_MPAllocateAligned),
    BFN("_MPAllocate", b_MPAllocate),
    BFN("_MPFree", b_MPFree),
    BFN("_MPGetAllocatedBlockSize", b_MPGetAllocatedBlockSize),
    BFN("_MPBlockCopy", b_MPBlockCopy),
    BFN("_MPBlockClear", b_MPBlockClear),
};

void mp_services_register(void) { bridge_register(defs, sizeof(defs) / sizeof(defs[0])); }
