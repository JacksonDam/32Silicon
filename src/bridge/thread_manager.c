#include "bridge.h"
#include "cfm.h"
#include "handles.h"
#include "../log.h"

#include <CoreFoundation/CoreFoundation.h>
#include <dispatch/dispatch.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdlib.h>
#include <time.h>

extern void _MPLibraryVersion(const char **, uint32_t *, uint32_t *, uint32_t *, uint32_t *);
extern unsigned char _MPLibraryIsCompatible(const char *, uint32_t, uint32_t, uint32_t, uint32_t);

enum {
    noErr_ = 0,
    paramErr_ = -50,
    memFullErr_ = -108,
    threadNotFoundErr = -618,
    threadProtocolErr = -619,
    kReadyThreadState = 0,
    kStoppedThreadState = 1,
    kRunningThreadState = 2,
    kCooperativeThread = 1,
    kPreemptiveThread = 2,
    kNoThreadID = 0,
    kCurrentThreadID = 1,
    kApplicationThreadID = 2,
    kNewSuspend = 1,
    kUsePremadeThread = 2,
    kCreateIfNeeded = 4,
    DEFAULT_STACK = 512 * 1024,
    MIN_STACK = 64 * 1024,
    HOST_STACK = 1 << 20,
    TASK_REF = 0x54534b31,
};

#define FAIL(c, v)                      \
    do {                                \
        R32(c, (uint32_t)(int32_t)(v)); \
        return;                         \
    } while (0)

struct tm_thread {
    uint32_t id;
    uint32_t entry, param, result;
    uint32_t stack;
    int state;
    int disposed;
    uint32_t switch_in, switch_in_param, switch_out, switch_out_param;
    uint32_t terminator, terminator_param;
    struct gthread *g;
    struct tm_thread *next;
};

static pthread_mutex_t tm_lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
static pthread_cond_t tm_cond = PTHREAD_COND_INITIALIZER;
static struct tm_thread main_thread = {kApplicationThreadID, 0, 0, 0, 0, kReadyThreadState, 0, 0, 0, 0, 0, 0, 0, NULL, NULL};
static struct tm_thread *threads = &main_thread;
static struct tm_thread *running = &main_thread;
static uint32_t next_id = 0x10000;
static uint32_t scheduler, debug_new, debug_dispose, debug_schedule;
static int critical;
static int pool[3];
/* The threads form a ring in order of creation. A yield goes to the first ready thread from here on;
   a thread that was asked for by its ID runs without moving this. */
static struct tm_thread *turn = &main_thread;
static __thread struct tm_thread *self_record;

static struct tm_thread *self(void)
{
    if (self_record) return self_record;
    if (pthread_main_np()) return self_record = &main_thread;
    return NULL;
}

int s32_cooperative_thread(void) { return self_record != NULL; }

static struct tm_thread *find_locked(uint32_t id)
{
    struct tm_thread *me = self();
    if (id == kCurrentThreadID) return me;
    if (id == kApplicationThreadID) return &main_thread;
    for (struct tm_thread *t = threads; t; t = t->next)
        if (t->id == id && !t->disposed) return t;
    return NULL;
}

static int state_of(struct tm_thread *t)
{
    return t == running ? kRunningThreadState : t->state;
}

static uint32_t ask(uint32_t proc, struct tm_thread *current, uint32_t suggested)
{
    uint32_t info = gcalloc(1, 16);
    gw32(info, 16);
    gw32(info + 4, current->id);
    gw32(info + 8, suggested);
    gw32(info + 12, kNoThreadID);
    pthread_mutex_unlock(&tm_lock);
    uint32_t chosen = (uint32_t)cpu_call(proc, &info, 1);
    pthread_mutex_lock(&tm_lock);
    gfree(info);
    return chosen;
}

static int runnable(struct tm_thread *t, struct tm_thread *me)
{
    return t && !t->disposed && (t == me ? me->state != kStoppedThreadState : t->state == kReadyThreadState);
}

static struct tm_thread *after(struct tm_thread *t) { return t->next ? t->next : threads; }

static struct tm_thread *pick_locked(struct tm_thread *me, uint32_t suggested)
{
    uint32_t procs[2] = {scheduler, debug_schedule};
    if (turn == me) turn = after(me);
    for (int k = 0; k < 2; ++k) {
        if (!procs[k]) continue;
        uint32_t chosen = ask(procs[k], me, suggested);
        struct tm_thread *t = chosen ? find_locked(chosen) : NULL;
        if (runnable(t, me)) return t;
    }
    struct tm_thread *s = suggested ? find_locked(suggested) : NULL;
    if (runnable(s, me)) return s;
    struct tm_thread *t = turn;
    do {
        if (runnable(t, me)) return turn = t;
        t = after(t);
    } while (t != turn);
    main_thread.state = kReadyThreadState;
    return &main_thread;
}

static void call_switcher(uint32_t proc, uint32_t id, uint32_t param)
{
    if (!proc) return;
    const uint32_t args[] = {id, param};
    cpu_call(proc, args, 2);
}

static void wait_for_baton_locked(struct tm_thread *me)
{
    while (running != me && !me->disposed) pthread_cond_wait(&tm_cond, &tm_lock);
}

static __attribute__((noreturn)) void exit_disposed(struct tm_thread *me)
{
    pthread_mutex_unlock(&tm_lock);
    self_record = NULL;
    gthread_detach();
    free(me);
    pthread_exit(NULL);
}

static void switch_to_locked(struct tm_thread *me, struct tm_thread *to)
{
    if (to == me) return;
    uint32_t out = me->switch_out, out_param = me->switch_out_param;
    pthread_mutex_unlock(&tm_lock);
    call_switcher(out, me->id, out_param);
    pthread_mutex_lock(&tm_lock);
    running = to;
    pthread_cond_broadcast(&tm_cond);
    wait_for_baton_locked(me);
    if (me->disposed && running != me && me != &main_thread) exit_disposed(me);
    uint32_t in = me->switch_in, in_param = me->switch_in_param;
    pthread_mutex_unlock(&tm_lock);
    call_switcher(in, me->id, in_param);
    pthread_mutex_lock(&tm_lock);
}

static int yield_locked(struct tm_thread *me, uint32_t suggested)
{
    if (running != me || critical) return threadProtocolErr;
    struct tm_thread *next = pick_locked(me, suggested);
    if (next == me) {
        pthread_mutex_unlock(&tm_lock);
        sched_yield();
        pthread_mutex_lock(&tm_lock);
        return noErr_;
    }
    switch_to_locked(me, next);
    return noErr_;
}

static void unlink_locked(struct tm_thread *dead)
{
    if (turn == dead) turn = after(dead);
    for (struct tm_thread **link = &threads; *link; link = &(*link)->next)
        if (*link == dead) {
            *link = dead->next;
            break;
        }
}

static void notify_dispose(struct tm_thread *t)
{
    if (t->terminator) {
        const uint32_t args[] = {t->id, t->terminator_param};
        cpu_call(t->terminator, args, 2);
    }
    if (debug_dispose) cpu_call(debug_dispose, &t->id, 1);
}

static __attribute__((noreturn)) void finish(struct tm_thread *me, uint32_t value, int store)
{
    if (store && me->result) gw32(me->result, value);
    notify_dispose(me);
    pthread_mutex_lock(&tm_lock);
    me->disposed = 1;
    struct tm_thread *next = after(&main_thread);
    while (next != &main_thread && (scheduler || !runnable(next, me))) next = after(next);
    next = pick_locked(me, next->id);
    unlink_locked(me);
    running = next;
    pthread_cond_broadcast(&tm_cond);
    pthread_mutex_unlock(&tm_lock);
    self_record = NULL;
    gthread_detach();
    free(me);
    pthread_exit(NULL);
}

static void *thread_main(void *opaque)
{
    struct tm_thread *me = opaque;
    self_record = me;
    me->g = gthread_attach_sized(me->stack);
    pthread_mutex_lock(&tm_lock);
    wait_for_baton_locked(me);
    if (me->disposed) exit_disposed(me);
    uint32_t in = me->switch_in, in_param = me->switch_in_param;
    pthread_mutex_unlock(&tm_lock);
    call_switcher(in, me->id, in_param);
    uint32_t value = (uint32_t)cpu_call(me->entry, &me->param, 1);
    finish(me, value, 1);
}

BRIDGE(b_NewThread)
{
    uint32_t style = A(c, 0), entry = A(c, 1), stack = A(c, 3), options = A(c, 4);
    if (A(c, 6)) gw32(A(c, 6), kNoThreadID);
    if (style != kCooperativeThread && style != kPreemptiveThread) FAIL(c, paramErr_);
    if (style == kPreemptiveThread) FAIL(c, paramErr_);
    if (!entry) FAIL(c, paramErr_);
    pthread_mutex_lock(&tm_lock);
    if ((options & kUsePremadeThread) && pool[style] > 0) --pool[style];
    struct tm_thread *t = calloc(1, sizeof(*t));
    t->id = next_id++;
    t->entry = entry;
    t->param = A(c, 2);
    t->result = A(c, 5);
    t->stack = stack ? (stack < MIN_STACK ? MIN_STACK : stack) : DEFAULT_STACK;
    t->state = options & kNewSuspend ? kStoppedThreadState : kReadyThreadState;
    struct tm_thread **link = &threads;
    while (*link) link = &(*link)->next;
    *link = t;
    pthread_mutex_unlock(&tm_lock);
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&attr, HOST_STACK);
    pthread_t host;
    int r = pthread_create(&host, &attr, thread_main, t);
    pthread_attr_destroy(&attr);
    if (r) {
        pthread_mutex_lock(&tm_lock);
        unlink_locked(t);
        pthread_mutex_unlock(&tm_lock);
        free(t);
        FAIL(c, memFullErr_);
    }
    if (A(c, 6)) gw32(A(c, 6), t->id);
    if (debug_new) cpu_call(debug_new, &t->id, 1);
    R32(c, noErr_);
}

BRIDGE(b_DisposeThread)
{
    pthread_mutex_lock(&tm_lock);
    struct tm_thread *me = self(), *t = find_locked(A(c, 0));
    if (!t) {
        pthread_mutex_unlock(&tm_lock);
        FAIL(c, threadNotFoundErr);
    }
    if (t == &main_thread) {
        pthread_mutex_unlock(&tm_lock);
        FAIL(c, threadProtocolErr);
    }
    if (A(c, 2) & 0xff) ++pool[kCooperativeThread];
    if (t == me) {
        pthread_mutex_unlock(&tm_lock);
        finish(me, A(c, 1), 1);
    }
    struct tm_thread was = *t; /* the thread frees its own record once it wakes */
    t->disposed = 1;
    unlink_locked(t);
    pthread_cond_broadcast(&tm_cond);
    pthread_mutex_unlock(&tm_lock);
    if (was.result) gw32(was.result, A(c, 1));
    notify_dispose(&was);
    R32(c, noErr_);
}

BRIDGE(b_YieldToAnyThread)
{
    struct tm_thread *me = self();
    if (!me) {
        sched_yield();
        R32(c, noErr_);
        return;
    }
    pthread_mutex_lock(&tm_lock);
    int r = yield_locked(me, kNoThreadID);
    pthread_mutex_unlock(&tm_lock);
    R32(c, (uint32_t)r);
}

BRIDGE(b_YieldToThread)
{
    struct tm_thread *me = self();
    pthread_mutex_lock(&tm_lock);
    struct tm_thread *t = find_locked(A(c, 0));
    int r = !t ? threadNotFoundErr : !me ? threadProtocolErr : yield_locked(me, t->id);
    pthread_mutex_unlock(&tm_lock);
    R32(c, (uint32_t)r);
}

BRIDGE(b_GetCurrentThread)
{
    struct tm_thread *me = self();
    if (A(c, 0)) gw32(A(c, 0), me ? me->id : kNoThreadID);
    R32(c, me ? noErr_ : (uint32_t)threadNotFoundErr);
}

BRIDGE(b_GetThreadState)
{
    pthread_mutex_lock(&tm_lock);
    struct tm_thread *t = find_locked(A(c, 0));
    int state = t ? state_of(t) : 0;
    pthread_mutex_unlock(&tm_lock);
    if (!t) FAIL(c, threadNotFoundErr);
    if (A(c, 1)) gw16(A(c, 1), (uint16_t)state);
    R32(c, noErr_);
}

static int set_state(uint32_t id, uint32_t state, uint32_t suggested)
{
    struct tm_thread *me = self();
    pthread_mutex_lock(&tm_lock);
    struct tm_thread *t = find_locked(id);
    int r = noErr_;
    state &= 0xffff;
    if (!t) r = threadNotFoundErr;
    else if (suggested && !find_locked(suggested)) r = threadNotFoundErr;
    else if (state > kRunningThreadState || (t != me && state == kRunningThreadState) || (t == me && critical))
        r = threadProtocolErr;
    else if (t == me && t == running) {
        if (state == kStoppedThreadState) {
            t->state = kStoppedThreadState;
            struct tm_thread *next = pick_locked(me, suggested);
            if (next != me) switch_to_locked(me, next);
            else r = threadProtocolErr;
            me->state = kReadyThreadState;
        } else if (state == kReadyThreadState && suggested) {
            r = yield_locked(me, suggested);
        }
    } else if (state != kRunningThreadState) {
        t->state = (int)state;
    }
    pthread_mutex_unlock(&tm_lock);
    return r;
}

BRIDGE(b_SetThreadState) { R32(c, (uint32_t)set_state(A(c, 0), A(c, 1), A(c, 2))); }

static int end_critical(void)
{
    pthread_mutex_lock(&tm_lock);
    int r = critical > 0 ? noErr_ : threadProtocolErr;
    if (critical > 0) --critical;
    pthread_mutex_unlock(&tm_lock);
    return r;
}

BRIDGE(b_SetThreadStateEndCritical)
{
    int r = end_critical();
    R32(c, (uint32_t)(r ? r : set_state(A(c, 0), A(c, 1), A(c, 2))));
}

BRIDGE(b_ThreadBeginCritical)
{
    pthread_mutex_lock(&tm_lock);
    ++critical;
    pthread_mutex_unlock(&tm_lock);
    R32(c, noErr_);
}

BRIDGE(b_ThreadEndCritical) { R32(c, (uint32_t)end_critical()); }

BRIDGE(b_CreateThreadPool)
{
    uint32_t style = A(c, 0);
    if (style != kCooperativeThread) FAIL(c, paramErr_);
    pthread_mutex_lock(&tm_lock);
    pool[style] += (int)(int16_t)A(c, 1) > 0 ? (int16_t)A(c, 1) : 0;
    pthread_mutex_unlock(&tm_lock);
    R32(c, noErr_);
}

static void free_count(struct gcall *c, uint32_t out)
{
    uint32_t style = A(c, 0);
    if (style != kCooperativeThread && style != kPreemptiveThread) FAIL(c, paramErr_);
    if (out) gw16(out, (uint16_t)(style == kCooperativeThread ? pool[style] : 0));
    R32(c, noErr_);
}

BRIDGE(b_GetFreeThreadCount) { free_count(c, A(c, 1)); }
BRIDGE(b_GetSpecificFreeThreadCount) { free_count(c, A(c, 2)); }

BRIDGE(b_GetDefaultThreadStackSize)
{
    uint32_t style = A(c, 0);
    if (style != kCooperativeThread && style != kPreemptiveThread) FAIL(c, paramErr_);
    if (A(c, 1)) gw32(A(c, 1), DEFAULT_STACK);
    R32(c, noErr_);
}

BRIDGE(b_ThreadCurrentStackSpace)
{
    pthread_mutex_lock(&tm_lock);
    struct tm_thread *t = find_locked(A(c, 0)), *me = self();
    struct gthread *g = t == me ? gthread_current() : t ? t->g : NULL;
    uint32_t sp = t == me ? c->sp : g && g->depth ? g->sp : g ? g->stack_high : 0;
    uint32_t unused = t && !g ? t->stack : 0;
    pthread_mutex_unlock(&tm_lock);
    if (!t) FAIL(c, threadNotFoundErr);
    if (A(c, 1)) gw32(A(c, 1), g && sp > g->stack_low ? sp - g->stack_low : unused);
    R32(c, noErr_);
}

BRIDGE(b_SetThreadScheduler)
{
    pthread_mutex_lock(&tm_lock);
    scheduler = A(c, 0);
    pthread_mutex_unlock(&tm_lock);
    R32(c, noErr_);
}

BRIDGE(b_SetThreadSwitcher)
{
    pthread_mutex_lock(&tm_lock);
    struct tm_thread *t = find_locked(A(c, 0));
    if (t) {
        if (A(c, 3) & 0xff) {
            t->switch_in = A(c, 1);
            t->switch_in_param = A(c, 2);
        } else {
            t->switch_out = A(c, 1);
            t->switch_out_param = A(c, 2);
        }
    }
    pthread_mutex_unlock(&tm_lock);
    R32(c, t ? noErr_ : (uint32_t)threadNotFoundErr);
}

BRIDGE(b_SetThreadTerminator)
{
    pthread_mutex_lock(&tm_lock);
    struct tm_thread *t = find_locked(A(c, 0));
    if (t) {
        t->terminator = A(c, 1);
        t->terminator_param = A(c, 2);
    }
    pthread_mutex_unlock(&tm_lock);
    R32(c, t ? noErr_ : (uint32_t)threadNotFoundErr);
}

BRIDGE(b_SetDebuggerNotificationProcs)
{
    pthread_mutex_lock(&tm_lock);
    debug_new = A(c, 0);
    debug_dispose = A(c, 1);
    debug_schedule = A(c, 2);
    pthread_mutex_unlock(&tm_lock);
    R32(c, noErr_);
}

BRIDGE(b_GetThreadCurrentTaskRef)
{
    if (A(c, 0)) gw32(A(c, 0), TASK_REF);
    R32(c, noErr_);
}

BRIDGE(b_GetThreadStateGivenTaskRef)
{
    if (A(c, 0) != TASK_REF) FAIL(c, threadProtocolErr);
    pthread_mutex_lock(&tm_lock);
    struct tm_thread *t = A(c, 1) == kCurrentThreadID ? NULL : find_locked(A(c, 1));
    int state = t ? state_of(t) : 0;
    pthread_mutex_unlock(&tm_lock);
    if (!t) FAIL(c, threadNotFoundErr);
    if (A(c, 2)) gw16(A(c, 2), (uint16_t)state);
    R32(c, noErr_);
}

BRIDGE(b_SetThreadReadyGivenTaskRef)
{
    if (A(c, 0) != TASK_REF) FAIL(c, threadProtocolErr);
    pthread_mutex_lock(&tm_lock);
    struct tm_thread *t = A(c, 1) == kCurrentThreadID ? NULL : find_locked(A(c, 1));
    int r = t ? noErr_ : threadNotFoundErr;
    if (t) t->state = kReadyThreadState;
    pthread_mutex_unlock(&tm_lock);
    R32(c, (uint32_t)r);
}

enum {
    kMPTimeoutErr = -29296,
    kMPInsufficientResourcesErr = -29298,
    kMPInvalidIDErr = -29299,
    kMPPreserveTimerIDMask = 1,
    kMPTimeIsDeltaMask = 2,
    kMPTimeIsDurationMask = 4,
};

static pthread_mutex_t mp_lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;

enum { TARGET_QUEUE, TARGET_SEMAPHORE, TARGET_EVENT, TARGET_NOTIFICATION, TARGETS };

struct target {
    uint32_t id;
    uint32_t params[3];
};

enum { NOTIFICATION_MAGIC = 0x53334e54u, TIMER_MAGIC = 0x53335452u };

struct notification {
    uint32_t magic;
    struct target targets[TARGETS];
};

static int slot_for(int kind)
{
    return kind == S32_MP_QUEUE ? TARGET_QUEUE : kind == S32_MP_SEMAPHORE ? TARGET_SEMAPHORE
           : kind == S32_MP_EVENT ? TARGET_EVENT : -1;
}

static struct notification *notification_of(uint32_t id)
{
    struct notification *n = id && handle_is(id) ? handle_host(id) : NULL;
    return n && n->magic == NOTIFICATION_MAGIC ? n : NULL;
}

static int target_slot(uint32_t id) { return notification_of(id) ? TARGET_NOTIFICATION : slot_for(s32_mp_kind(id)); }

static int32_t deliver_all(const struct target *targets);

static int32_t deliver(uint32_t id, const uint32_t *params)
{
    struct notification *n = notification_of(id);
    if (n) {
        struct target copy[TARGETS];
        pthread_mutex_lock(&mp_lock);
        memcpy(copy, n->targets, sizeof(copy));
        pthread_mutex_unlock(&mp_lock);
        return deliver_all(copy);
    }
    switch (s32_mp_kind(id)) {
    case S32_MP_QUEUE: return s32_mp_notify_queue(id, params[0], params[1], params[2]);
    case S32_MP_SEMAPHORE: return s32_mp_signal(id);
    case S32_MP_EVENT: return s32_mp_set_event(id, params[0]);
    }
    return kMPInvalidIDErr;
}

static int32_t deliver_all(const struct target *targets)
{
    int32_t err = noErr_;
    for (int k = 0; k < TARGETS; ++k)
        if (targets[k].id) {
            int32_t e = deliver(targets[k].id, targets[k].params);
            if (e && !err) err = e;
        }
    return err;
}

BRIDGE(b_MPCreateNotification)
{
    if (!A(c, 0)) FAIL(c, paramErr_);
    struct notification *n = calloc(1, sizeof(*n));
    n->magic = NOTIFICATION_MAGIC;
    gw32(A(c, 0), handle_for_opaque(n));
    R32(c, noErr_);
}

BRIDGE(b_MPDeleteNotification)
{
    struct notification *n = notification_of(A(c, 0));
    if (!n) FAIL(c, kMPInvalidIDErr);
    n->magic = 0;
    handle_drop(A(c, 0));
    free(n);
    R32(c, noErr_);
}

BRIDGE(b_MPModifyNotification)
{
    struct notification *n = notification_of(A(c, 0));
    if (!n) FAIL(c, kMPInvalidIDErr);
    int slot = slot_for(s32_mp_kind(A(c, 1)));
    if (slot < 0) FAIL(c, kMPInvalidIDErr);
    pthread_mutex_lock(&mp_lock);
    n->targets[slot] = (struct target){A(c, 1), {A(c, 2), A(c, 3), A(c, 4)}};
    pthread_mutex_unlock(&mp_lock);
    R32(c, noErr_);
}

BRIDGE(b_MPModifyNotificationParameters)
{
    struct notification *n = notification_of(A(c, 0));
    if (!n) FAIL(c, kMPInvalidIDErr);
    int slot = slot_for((int)A(c, 1));
    if (slot < 0) FAIL(c, paramErr_);
    pthread_mutex_lock(&mp_lock);
    int found = n->targets[slot].id != 0;
    if (found) memcpy(n->targets[slot].params, (uint32_t[]){A(c, 2), A(c, 3), A(c, 4)}, 12);
    pthread_mutex_unlock(&mp_lock);
    R32(c, found ? noErr_ : (uint32_t)kMPInvalidIDErr);
}

BRIDGE(b_MPCauseNotification)
{
    struct notification *n = notification_of(A(c, 0));
    if (!n) FAIL(c, kMPInvalidIDErr);
    R32(c, (uint32_t)deliver(A(c, 0), NULL));
}

struct timer {
    uint32_t magic;
    uint32_t handle;
    struct target targets[TARGETS];
    dispatch_source_t source;
    uint64_t deadline;
    int preserve;
    int armed;
};

static dispatch_queue_t timer_queue;

static struct timer *timer_of(uint32_t id)
{
    struct timer *t = id && handle_is(id) ? handle_host(id) : NULL;
    return t && t->magic == TIMER_MAGIC ? t : NULL;
}

static uint64_t now_ns(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }

static void timer_disarm_locked(struct timer *t)
{
    if (t->source) {
        dispatch_source_cancel(t->source);
        dispatch_release(t->source);
        t->source = NULL;
    }
    t->armed = 0;
}

static void timer_destroy_locked(struct timer *t)
{
    timer_disarm_locked(t);
    t->magic = 0;
    handle_drop(t->handle);
    free(t);
}

static void timer_fired(void *opaque)
{
    struct timer *t = opaque;
    pthread_mutex_lock(&mp_lock);
    if (t->magic != TIMER_MAGIC || !t->armed) {
        pthread_mutex_unlock(&mp_lock);
        return;
    }
    struct target targets[TARGETS];
    memcpy(targets, t->targets, sizeof(targets));
    timer_disarm_locked(t);
    int destroy = !t->preserve;
    if (destroy) timer_destroy_locked(t);
    pthread_mutex_unlock(&mp_lock);
    deliver_all(targets);
}

BRIDGE(b_MPCreateTimer)
{
    if (!A(c, 0)) FAIL(c, paramErr_);
    struct timer *t = calloc(1, sizeof(*t));
    t->magic = TIMER_MAGIC;
    t->handle = handle_for_opaque(t);
    gw32(A(c, 0), t->handle);
    R32(c, noErr_);
}

BRIDGE(b_MPDeleteTimer)
{
    pthread_mutex_lock(&mp_lock);
    struct timer *t = timer_of(A(c, 0));
    if (t) timer_destroy_locked(t);
    pthread_mutex_unlock(&mp_lock);
    R32(c, t ? noErr_ : (uint32_t)kMPInvalidIDErr);
}

BRIDGE(b_MPSetTimerNotify)
{
    int slot = target_slot(A(c, 1));
    if (slot < 0) FAIL(c, kMPInvalidIDErr);
    pthread_mutex_lock(&mp_lock);
    struct timer *t = timer_of(A(c, 0));
    if (t) t->targets[slot] = (struct target){A(c, 1), {A(c, 2), A(c, 3), A(c, 4)}};
    pthread_mutex_unlock(&mp_lock);
    R32(c, t ? noErr_ : (uint32_t)kMPInvalidIDErr);
}

static uint64_t duration_ns(int32_t duration)
{
    return duration >= 0 ? (uint64_t)duration * 1000000u : (uint64_t)(-(int64_t)duration) * 1000u;
}

BRIDGE(b_MPArmTimer)
{
    if (!A(c, 1)) FAIL(c, paramErr_);
    uint32_t options = A(c, 2);
    uint64_t when = gr64(A(c, 1)), now = now_ns();
    if (options & kMPTimeIsDurationMask) when = duration_ns((int32_t)gr32(A(c, 1)));
    pthread_mutex_lock(&mp_lock);
    struct timer *t = timer_of(A(c, 0));
    if (!t) {
        pthread_mutex_unlock(&mp_lock);
        FAIL(c, kMPInvalidIDErr);
    }
    if (options & kMPTimeIsDeltaMask) when += t->deadline ? t->deadline : now;
    timer_disarm_locked(t);
    if (!timer_queue) timer_queue = dispatch_queue_create("32silicon.mptimers", DISPATCH_QUEUE_SERIAL);
    t->preserve = (options & kMPPreserveTimerIDMask) != 0;
    t->deadline = when;
    t->armed = 1;
    t->source = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, timer_queue);
    dispatch_set_context(t->source, t);
    dispatch_source_set_event_handler_f(t->source, timer_fired);
    int64_t delay = when > now ? (int64_t)(when - now) : 0;
    dispatch_source_set_timer(t->source, dispatch_time(DISPATCH_TIME_NOW, delay), DISPATCH_TIME_FOREVER, 0);
    dispatch_resume(t->source);
    pthread_mutex_unlock(&mp_lock);
    R32(c, noErr_);
}

BRIDGE(b_MPCancelTimer)
{
    pthread_mutex_lock(&mp_lock);
    struct timer *t = timer_of(A(c, 0));
    if (!t) {
        pthread_mutex_unlock(&mp_lock);
        FAIL(c, kMPInvalidIDErr);
    }
    uint64_t now = now_ns(), left = t->deadline > now ? t->deadline - now : 0;
    timer_disarm_locked(t);
    pthread_mutex_unlock(&mp_lock);
    if (A(c, 1)) gw64(A(c, 1), left);
    R32(c, noErr_);
}

static int main_stalled;

int s32_try_on_main(void (^block)(void))
{
    if (pthread_main_np()) {
        block();
        return 1;
    }
    if (__atomic_load_n(&main_stalled, __ATOMIC_ACQUIRE)) return 0;
    __block int state = 0;
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    dispatch_retain(done);
    s32_main_later(^{
        __atomic_store_n(&main_stalled, 0, __ATOMIC_RELEASE);
        int pending = 0;
        if (__atomic_compare_exchange_n(&state, &pending, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            block();
            dispatch_semaphore_signal(done);
        }
        dispatch_release(done);
    });
    int ran = 1;
    if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 500 * NSEC_PER_MSEC))) {
        int pending = 0;
        if (__atomic_compare_exchange_n(&state, &pending, 2, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            __atomic_store_n(&main_stalled, 1, __ATOMIC_RELEASE);
            ran = 0;
        } else {
            dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
        }
    }
    dispatch_release(done);
    return ran;
}

void s32_bridge_on_main(struct gcall *c, bridge_fn fn)
{
    if (pthread_main_np()) fn(c);
    else s32_main_now(^{ fn(c); });
}

static uint32_t remote_call(uint32_t proc, uint32_t parameter)
{
    if (pthread_main_np()) return (uint32_t)cpu_call(proc, &parameter, 1);
    __block uint32_t result = 0;
    s32_main_now(^{ result = (uint32_t)cpu_call(proc, &parameter, 1); });
    return result;
}

BRIDGE(b_MPRemoteCall)
{
    R32(c, A(c, 0) ? remote_call(A(c, 0), A(c, 1)) : 0);
}

BRIDGE(b__MPLibraryVersion)
{
    static uint32_t text;
    const char *version = NULL;
    uint32_t major = 0, minor = 0, release = 0, revision = 0;
    _MPLibraryVersion(&version, &major, &minor, &release, &revision);
    if (!text && version) text = gstrdup(version);
    if (A(c, 0)) gw32(A(c, 0), text);
    if (A(c, 1)) gw32(A(c, 1), major);
    if (A(c, 2)) gw32(A(c, 2), minor);
    if (A(c, 3)) gw32(A(c, 3), release);
    if (A(c, 4)) gw32(A(c, 4), revision);
}

BRIDGE(b__MPLibraryIsCompatible)
{
    R32(c, _MPLibraryIsCompatible(AS(c, 0), A(c, 1), A(c, 2), A(c, 3), A(c, 4)) ? 1 : 0);
}

static struct bridge_def defs[] = {
    BFN("_NewThread", b_NewThread),
    BFN("_DisposeThread", b_DisposeThread),
    BFN("_YieldToAnyThread", b_YieldToAnyThread),
    BFN("_YieldToThread", b_YieldToThread),
    BFN("_GetCurrentThread", b_GetCurrentThread),
    BFN("_GetThreadState", b_GetThreadState),
    BFN("_SetThreadState", b_SetThreadState),
    BFN("_SetThreadStateEndCritical", b_SetThreadStateEndCritical),
    BFN("_ThreadBeginCritical", b_ThreadBeginCritical),
    BFN("_ThreadEndCritical", b_ThreadEndCritical),
    BFN("_CreateThreadPool", b_CreateThreadPool),
    BFN("_GetFreeThreadCount", b_GetFreeThreadCount),
    BFN("_GetSpecificFreeThreadCount", b_GetSpecificFreeThreadCount),
    BFN("_GetDefaultThreadStackSize", b_GetDefaultThreadStackSize),
    BFN("_ThreadCurrentStackSpace", b_ThreadCurrentStackSpace),
    BFN("_SetThreadScheduler", b_SetThreadScheduler),
    BFN("_SetThreadSwitcher", b_SetThreadSwitcher),
    BFN("_SetThreadTerminator", b_SetThreadTerminator),
    BFN("_SetDebuggerNotificationProcs", b_SetDebuggerNotificationProcs),
    BFN("_GetThreadCurrentTaskRef", b_GetThreadCurrentTaskRef),
    BFN("_GetThreadStateGivenTaskRef", b_GetThreadStateGivenTaskRef),
    BFN("_SetThreadReadyGivenTaskRef", b_SetThreadReadyGivenTaskRef),
    BFN("_MPCreateNotification", b_MPCreateNotification),
    BFN("_MPDeleteNotification", b_MPDeleteNotification),
    BFN("_MPModifyNotification", b_MPModifyNotification),
    BFN("_MPModifyNotificationParameters", b_MPModifyNotificationParameters),
    BFN("_MPCauseNotification", b_MPCauseNotification),
    BFN("_MPCreateTimer", b_MPCreateTimer),
    BFN("_MPDeleteTimer", b_MPDeleteTimer),
    BFN("_MPSetTimerNotify", b_MPSetTimerNotify),
    BFN("_MPArmTimer", b_MPArmTimer),
    BFN("_MPCancelTimer", b_MPCancelTimer),
    BFN("_MPRemoteCall", b_MPRemoteCall),
    BFN("_MPRemoteCallCFM", b_MPRemoteCall),
    BFN("__MPLibraryVersion", b__MPLibraryVersion),
    BFN("__MPLibraryIsCompatible", b__MPLibraryIsCompatible),
};

void thread_manager_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
