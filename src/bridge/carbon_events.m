#import "carbon_ui.h"
#include "ae_desc.h"
#include "carbon_controls.h"
#include "cf.h"
#include "cgdisplay.h"
#include "cocoa_display.h"

#include "../log.h"

#include <math.h>
#include <objc/runtime.h>
#include <pthread.h>
#include <time.h>

struct cparam {
    uint32_t name;
    uint32_t type;
    uint32_t size;
    uint8_t *bytes;
};

enum { EVENT_MAGIC = 0x45564e54, TARGET_MAGIC = 0x54524754 };

struct cevent {
    uint32_t magic;
    uint32_t handle;
    uint32_t cls;
    uint32_t kind;
    double when;
    int refs;
    uint32_t attributes;
    int priority;
    int queued;
    int masked_out;
    NSEvent *native;
    struct cparam *params;
    int nparams;
    int cparams;
};

struct chandler {
    uint32_t ref;
    uint32_t target;
    uint32_t proc;
    uint32_t user;
    uint32_t nspecs;
    uint32_t *specs;
    int removed;
    int class_handler;
    struct chandler *next;
};

struct ctarget {
    uint32_t magic;
    uint32_t ref;
    uint32_t object;
    uint32_t parent;
    struct chandler *handlers;
    int32_t (*builtin)(uint32_t target, uint32_t event, void *data);
    void *builtin_data;
    int freed;
    struct ctarget *next;
};

struct step {
    struct chandler *h;
    uint32_t target;
    uint32_t object;
};

struct chain {
    struct step *steps;
    int n;
    int capacity;
    uint32_t target;
    uint32_t options;
    int32_t best;
};

struct ccall {
    struct chain *chain;
    int index;
    int went_on;
};

struct ctimer {
    uint32_t ref;
    uint32_t proc;
    uint32_t user;
    int idle, idling, interrupted, refs;
    double delay, interval;
    CFRunLoopTimerRef timer;
    struct ctimer *next;
};

static struct ctimer *timers;
static int idle_timers;
static pthread_mutex_t timers_lock = PTHREAD_MUTEX_INITIALIZER;
static struct ctarget *targets;
static uint32_t app_target, dispatcher_target, focus_target_ref;
struct evloop {
    uint32_t loop_ref, queue_ref;
    uint32_t *events;
    int count, capacity;
    int quit, depth, unused;
    int app_loops, app_quit;
    int wait_level, stopped_level, event_wait;
    CFRunLoopRef run_loop;
    CFRunLoopSourceRef wake;
    struct evloop *next;
};

struct modal_loop {
    uint32_t window;
    int quit;
    struct evloop *loop;
    struct modal_loop *next;
};

static struct evloop main_events;
static __thread struct evloop *thread_events;
static pthread_mutex_t events_lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
static struct modal_loop *modal_loops;
static int coalescing = 1;
static uint32_t current_user_event;
static struct carbon_input input;
static int input_ready;
static int app_standard;
static uint32_t builtin_options;

int carbon_trace(void)
{
    static int cached = -1;
    if (cached < 0) cached = getenv("S32_CARBON_TRACE") != NULL;
    return cached;
}

static const char *fourcc(uint32_t v, char out[5])
{
    for (int k = 0; k < 4; ++k) {
        char ch = (char)(v >> (24 - 8 * k));
        out[k] = ch >= 32 && ch < 127 ? ch : '?';
    }
    out[4] = 0;
    return out;
}

static double now_seconds(void)
{
    return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9;
}

static struct cevent *event_for(uint32_t handle)
{
    struct cevent *e = handle_is(handle) ? handle_host(handle) : NULL;
    return e && !cf_is_tagged(e) && e->magic == EVENT_MAGIC ? e : NULL;
}

uint32_t carbon_event_create(uint32_t cls, uint32_t kind, NSEvent *native)
{
    struct cevent *e = calloc(1, sizeof(*e));
    e->magic = EVENT_MAGIC;
    e->cls = cls;
    e->kind = kind;
    e->when = native ? [native timestamp] : now_seconds();
    e->refs = 1;
    e->priority = kEventPriorityStandard;
    e->native = [native retain];
    if (native) e->attributes = kEventAttributeUserEvent;
    e->handle = handle_for_opaque(e);
    return e->handle;
}

static struct cparam *find_param(struct cevent *e, uint32_t name)
{
    for (int k = 0; k < e->nparams; ++k) {
        if (e->params[k].name == name) return &e->params[k];
    }
    return NULL;
}

void carbon_event_set_param(uint32_t event, uint32_t name, uint32_t type, uint32_t size, const void *bytes)
{
    struct cevent *e = event_for(event);
    if (!e) return;
    struct cparam *p = find_param(e, name);
    if (!p) {
        if (e->nparams == e->cparams) {
            e->cparams = e->cparams ? e->cparams * 2 : 8;
            e->params = realloc(e->params, (size_t)e->cparams * sizeof(*e->params));
        }
        p = &e->params[e->nparams++];
        memset(p, 0, sizeof(*p));
    }
    uint8_t *copy = malloc(size ? size : 1);
    if (size && bytes) memcpy(copy, bytes, size);
    else if (size) memset(copy, 0, size);
    free(p->bytes);
    p->name = name;
    p->type = type;
    p->size = size;
    p->bytes = copy;
}

static int is_number(uint32_t type)
{
    static const uint32_t numbers[] = {typeBoolean, typeSInt16, typeUInt16, typeSInt32, typeUInt32, typeSInt64, typeUInt64,
                                       typeIEEE32BitFloatingPoint, typeIEEE64BitFloatingPoint};
    for (size_t k = 0; k < sizeof(numbers) / sizeof(numbers[0]); ++k)
        if (numbers[k] == type) return 1;
    return 0;
}

/* The size of the parameter as the type wanted, 0 when it stays as it is */
static size_t coerced_param(uint32_t from, uint32_t size, const uint8_t *bytes, uint32_t to, uint8_t out[16])
{
    int16_t q[4];
    float f[4];
    if (from == typeQDRectangle && to == typeHIRect && size == 8) {
        memcpy(q, bytes, 8);
        f[0] = q[1];
        f[1] = q[0];
        f[2] = q[3] - q[1];
        f[3] = q[2] - q[0];
        memcpy(out, f, 16);
        return 16;
    }
    if (from == typeHIRect && to == typeQDRectangle && size == 16) {
        memcpy(f, bytes, 16);
        ctl_rect_to_qd(CGRectMake(f[0], f[1], f[2], f[3]), q);
        memcpy(out, q, 8);
        return 8;
    }
    if (from == typeQDPoint && to == typeHIPoint && size == 4) {
        memcpy(q, bytes, 4);
        f[0] = q[1];
        f[1] = q[0];
        memcpy(out, f, 8);
        return 8;
    }
    if (from == typeHIPoint && to == typeQDPoint && size == 8) {
        memcpy(f, bytes, 8);
        q[0] = (int16_t)f[1];
        q[1] = (int16_t)f[0];
        memcpy(out, q, 4);
        return 4;
    }
    if (from == to || !is_number(from) || !is_number(to)) return 0;
    AEDesc number;
    if (AECoercePtr(from, bytes, (Size)size, to, &number) != noErr) return 0;
    Size length = AEGetDescDataSize(&number);
    if (length > 16 || AEGetDescData(&number, out, 16) != noErr) length = 0;
    AEDisposeDesc(&number);
    return (size_t)length;
}

static int synthesized_param(struct cevent *e, uint32_t name, uint32_t desired, uint8_t *out, size_t *length,
                             uint32_t *type);

int carbon_event_get_param(uint32_t event, uint32_t name, uint32_t type, uint32_t size, void *out)
{
    struct cevent *e = event_for(event);
    struct cparam *p = e ? find_param(e, name) : NULL;
    uint8_t made[64], other[16];
    const uint8_t *bytes = p ? p->bytes : made;
    size_t length = p ? p->size : 0;
    uint32_t from = p ? p->type : type;
    if (!p && (!e || !e->native || !synthesized_param(e, name, type, made, &length, &from))) return 0;
    size_t changed = coerced_param(from, (uint32_t)length, bytes, type, other);
    if (changed) {
        bytes = other;
        length = changed;
    } else if (type != typeWildCard && from != type && length != size) {
        return 0;
    }
    memcpy(out, bytes, length < size ? length : size);
    return 1;
}

uint32_t carbon_event_class(uint32_t event)
{
    struct cevent *e = event_for(event);
    return e ? e->cls : 0;
}

uint32_t carbon_event_kind(uint32_t event)
{
    struct cevent *e = event_for(event);
    return e ? e->kind : 0;
}

double carbon_event_time(uint32_t event)
{
    struct cevent *e = event_for(event);
    return e ? e->when : 0;
}

void carbon_event_release(uint32_t event)
{
    struct cevent *e = event_for(event);
    if (!e || __atomic_sub_fetch(&e->refs, 1, __ATOMIC_ACQ_REL) > 0) return;
    for (int k = 0; k < e->nparams; ++k) free(e->params[k].bytes);
    free(e->params);
    [e->native release];
    e->magic = 0;
    handle_drop(event);
    free(e);
}

static void event_retain(struct cevent *e) { __atomic_add_fetch(&e->refs, 1, __ATOMIC_RELAXED); }

static __thread int posting_quietly;

/* for what the runtime posts itself: it doesn't end RunCurrentEventLoop */
void carbon_post_quietly(id event, int at_start)
{
    ++posting_quietly;
    [NSApp postEvent:event atStart:at_start != 0];
    --posting_quietly;
}

void carbon_wake_main(void)
{
    s32_event_poll_reset();
    if (!NSApp) return;
    NSEvent *wake = [NSEvent otherEventWithType:NSEventTypeApplicationDefined location:NSZeroPoint modifierFlags:0
                                      timestamp:0 windowNumber:0 context:nil subtype:0x5332 data1:0 data2:0];
    carbon_post_quietly(wake, 0);
}


static void wake_if_waiting(CFRunLoopTimerRef timer, void *info)
{
    if (carbon_cocoa_waits() && (main_events.count || carbon_update_waits())) carbon_wake_main();
}

/* AppKit does not run the run loop while it has an event, and every wakeup is one. A Cocoa program whose handlers ask for the next
   update or post the next event would never get to its timers, so the wakeup comes with the timers of the run loop's next pass. */
static void wake_with_timers(void)
{
    static CFRunLoopTimerRef timer;
    if (!timer) {
        timer = CFRunLoopTimerCreate(NULL, CFAbsoluteTimeGetCurrent() + 1e9, 1e9, 0, 0, wake_if_waiting, NULL);
        CFRunLoopAddTimer(CFRunLoopGetMain(), timer, kCFRunLoopCommonModes);
    }
    CFRunLoopTimerSetNextFireDate(timer, CFAbsoluteTimeGetCurrent());
}

static int is_coalescable(struct cevent *e)
{
    return e->cls == kEventClassMouse && (e->kind == kEventMouseMoved || e->kind == kEventMouseDragged);
}

static void nothing_to_do(void *info) { (void)info; }

static void end_evloop(void *opaque);
static pthread_key_t evloop_key;
static void make_evloop_key(void) { pthread_key_create(&evloop_key, end_evloop); }

static struct evloop *known_evloop(void)
{
    if (thread_events) return thread_events;
    return pthread_main_np() || s32_cooperative_thread() ? &main_events : NULL;
}

static struct evloop *this_evloop(void)
{
    struct evloop *known = known_evloop();
    if (known) return known;
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, make_evloop_key);
    pthread_mutex_lock(&events_lock);
    struct evloop *l = main_events.next;
    while (l && !l->unused) l = l->next;
    if (!l) {
        l = calloc(1, sizeof(*l));
        l->loop_ref = bridge_data_alloc(16);
        l->queue_ref = bridge_data_alloc(16);
        l->next = main_events.next;
        main_events.next = l;
    }
    l->unused = l->quit = l->depth = l->app_loops = 0;
    l->wait_level = l->stopped_level = l->event_wait = 0;
    l->run_loop = (CFRunLoopRef)CFRetain(CFRunLoopGetCurrent());
    CFRunLoopSourceContext context = {.perform = nothing_to_do};
    l->wake = CFRunLoopSourceCreate(NULL, 0, &context);
    pthread_mutex_unlock(&events_lock);
    pthread_setspecific(evloop_key, l);
    return thread_events = l;
}

static struct evloop *evloop_for(uint32_t ref)
{
    if (!ref) return &main_events;
    pthread_mutex_lock(&events_lock);
    struct evloop *l = main_events.next;
    while (l && (l->unused || (l->loop_ref != ref && l->queue_ref != ref))) l = l->next;
    pthread_mutex_unlock(&events_lock);
    return l ? l : &main_events;
}

static void evloop_wake(struct evloop *l)
{
    if (l == &main_events) {
        carbon_wake_main();
        return;
    }
    pthread_mutex_lock(&events_lock);
    if (!l->unused) {
        CFRunLoopSourceSignal(l->wake);
        CFRunLoopWakeUp(l->run_loop);
    }
    pthread_mutex_unlock(&events_lock);
}

/* A movement that takes the place of an earlier one covers the way of both. */
static void add_mouse_delta(uint32_t event, uint32_t earlier)
{
    float sum[2] = {0, 0};
    for (int k = 0; k < 2; ++k) {
        float part[2];
        NSEvent *native = event_for(k ? earlier : event)->native;
        if (carbon_event_get_param(k ? earlier : event, kEventParamMouseDelta, typeHIPoint, 8, part)) {
            sum[0] += part[0];
            sum[1] += part[1];
        } else if (native) {
            sum[0] += (float)[native deltaX];
            sum[1] += (float)[native deltaY];
        } else {
            return;
        }
    }
    carbon_event_set_param(event, kEventParamMouseDelta, typeHIPoint, 8, sum);
}

static void queue_insert(struct evloop *l, uint32_t event)
{
    struct cevent *e = event_for(event);
    pthread_mutex_lock(&events_lock);
    if (l->count == l->capacity) {
        l->capacity = l->capacity ? l->capacity * 2 : 64;
        l->events = realloc(l->events, (size_t)l->capacity * sizeof(*l->events));
    }
    int at = l->count;
    while (at > 0) {
        struct cevent *prev = event_for(l->events[at - 1]);
        if (!prev || prev->priority >= e->priority) break;
        --at;
    }
    e->queued = 1;
    event_retain(e);
    struct cevent *prev = coalescing && is_coalescable(e) && at > 0 ? event_for(l->events[at - 1]) : NULL;
    if (prev && prev->cls == e->cls && prev->kind == e->kind && prev->priority == e->priority) {
        uint32_t old = l->events[at - 1];
        add_mouse_delta(event, old);
        prev->queued = 0;
        l->events[at - 1] = event;
        carbon_event_release(old);
    } else {
        memmove(l->events + at + 1, l->events + at, (size_t)(l->count - at) * sizeof(*l->events));
        l->events[at] = event;
        ++l->count;
    }
    pthread_mutex_unlock(&events_lock);
}

static uint32_t queue_at(struct evloop *l, int index)
{
    pthread_mutex_lock(&events_lock);
    uint32_t event = index < l->count ? l->events[index] : 0;
    pthread_mutex_unlock(&events_lock);
    return event;
}

static int queue_index(struct evloop *l, uint32_t event)
{
    pthread_mutex_lock(&events_lock);
    int k = l->count - 1;
    while (k >= 0 && l->events[k] != event) --k;
    pthread_mutex_unlock(&events_lock);
    return k;
}

static int queue_take(struct evloop *l, uint32_t event)
{
    pthread_mutex_lock(&events_lock);
    int index = queue_index(l, event);
    if (index >= 0) {
        memmove(l->events + index, l->events + index + 1, (size_t)(l->count - index - 1) * sizeof(*l->events));
        --l->count;
        struct cevent *e = event_for(event);
        if (e) e->queued = 0;
    }
    pthread_mutex_unlock(&events_lock);
    return index >= 0;
}

static void queue_drop(struct evloop *l, uint32_t event)
{
    if (queue_take(l, event)) carbon_event_release(event);
}

static void queue_put_back(struct evloop *l, uint32_t event, int index)
{
    pthread_mutex_lock(&events_lock);
    struct cevent *e = event_for(event);
    if (e && !e->queued) {
        queue_insert(l, event);
        int at = queue_index(l, event);
        if (at > index) {
            memmove(l->events + index + 1, l->events + index, (size_t)(at - index) * sizeof(*l->events));
            l->events[index] = event;
        }
    }
    pthread_mutex_unlock(&events_lock);
}

static void end_evloop(void *opaque)
{
    struct evloop *l = opaque;
    pthread_mutex_lock(&events_lock);
    while (l->count) queue_drop(l, l->events[l->count - 1]);
    l->unused = 1;
    CFRelease(l->wake);
    CFRelease(l->run_loop);
    l->wake = NULL;
    l->run_loop = NULL;
    pthread_mutex_unlock(&events_lock);
    thread_events = NULL;
}

static int post_to(struct evloop *l, uint32_t event, int priority)
{
    pthread_mutex_lock(&events_lock);
    struct cevent *e = event_for(event);
    int free_to_post = e && !e->queued;
    if (free_to_post) {
        e->priority = priority;
        e->masked_out = 0;
        queue_insert(l, event);
    }
    pthread_mutex_unlock(&events_lock);
    if (free_to_post && l == &main_events && pthread_main_np() && carbon_cocoa_waits()) wake_with_timers();
    else if (free_to_post) evloop_wake(l);
    return free_to_post;
}

void carbon_event_post_priority(uint32_t event, int priority) { post_to(&main_events, event, priority); }

void carbon_queue_forget_window(uint32_t window, int only_activation)
{
    for (int k = main_events.count - 1; k >= 0; --k) {
        uint32_t event = queue_at(&main_events, k);
        struct cevent *e = event_for(event);
        uint32_t about = 0;
        if (!e || e->cls != kEventClassWindow) continue;
        if (only_activation && e->kind != kEventWindowActivated && e->kind != kEventWindowDeactivated) continue;
        carbon_event_get_param(event, kEventParamDirectObject, typeWindowRef, 4, &about);
        if (about == window) queue_drop(&main_events, event);
    }
}

void carbon_event_post(uint32_t event)
{
    struct cevent *e = event_for(event);
    if (e) carbon_event_post_priority(event, e->priority ? e->priority : kEventPriorityStandard);
}

/* What macOS queues when the program is hidden or shown. Dispatching one sends kEventAppHidden or kEventAppShown to the
   handlers, so a program that reads the queue itself and also has a handler is told once. */
enum { kEventAppWasHidden = 102, kEventAppWasShown = 103 };

static struct ctarget *target_for(uint32_t ref)
{
    struct ctarget *t = handle_is(ref) ? handle_host(ref) : NULL;
    return t && !cf_is_tagged(t) && t->magic == TARGET_MAGIC && !t->freed ? t : NULL;
}

int carbon_target_valid(uint32_t target) { return target_for(target) != NULL; }

uint32_t carbon_target_new(uint32_t object, uint32_t parent)
{
    struct ctarget *t = calloc(1, sizeof(*t));
    t->magic = TARGET_MAGIC;
    t->object = object;
    t->parent = parent;
    t->ref = handle_for_opaque(t);
    t->next = targets;
    targets = t;
    return t->ref;
}

void carbon_target_free(uint32_t ref)
{
    struct ctarget *t = target_for(ref);
    if (!t) return;
    t->freed = 1;
    t->builtin = NULL;
    for (struct chandler *h = t->handlers; h; h = h->next) h->removed = 1;
    for (struct ctarget *k = targets; k; k = k->next) {
        if (k->parent == ref) k->parent = 0;
    }
}

void carbon_target_set_parent(uint32_t ref, uint32_t parent)
{
    struct ctarget *t = target_for(ref);
    if (t) t->parent = parent;
}

uint32_t carbon_target_parent(uint32_t ref)
{
    struct ctarget *t = target_for(ref);
    return t ? t->parent : 0;
}

uint32_t carbon_target_object(uint32_t ref)
{
    struct ctarget *t = target_for(ref);
    return t ? t->object : 0;
}

void carbon_target_set_object(uint32_t ref, uint32_t object)
{
    struct ctarget *t = target_for(ref);
    if (t) t->object = object;
}

void carbon_target_set_builtin(uint32_t ref, int32_t (*fn)(uint32_t target, uint32_t event, void *data), void *data)
{
    struct ctarget *t = target_for(ref);
    if (!t) return;
    t->builtin = fn;
    t->builtin_data = data;
}

static int32_t application_builtin(uint32_t target, uint32_t event, void *data);
static int32_t dispatcher_builtin(uint32_t target, uint32_t event, void *data);
static int32_t focus_builtin(uint32_t target, uint32_t event, void *data);

uint32_t carbon_application_target(void)
{
    if (!app_target) {
        app_target = carbon_target_new(0, 0);
        carbon_target_set_builtin(app_target, application_builtin, NULL);
        carbon_target_set_object(app_target, hiobject_application());
    }
    return app_target;
}

static uint32_t ensure_dispatcher(void)
{
    if (!dispatcher_target) {
        dispatcher_target = carbon_target_new(0, 0);
        carbon_target_set_builtin(dispatcher_target, dispatcher_builtin, NULL);
    }
    return dispatcher_target;
}

static uint32_t ensure_focus_target(void)
{
    if (!focus_target_ref) {
        focus_target_ref = carbon_target_new(0, 0);
        carbon_target_set_builtin(focus_target_ref, focus_builtin, NULL);
    }
    return focus_target_ref;
}

uint32_t carbon_target_for_object(uint32_t object)
{
    struct hiobject *o = hiobject_live(object);
    if (o) return o->target;
    for (struct ctarget *t = targets; t; t = t->next) {
        if (!t->freed && t->object == object && object) return t->ref;
    }
    uint32_t window = carbon_control_window(object);
    uint32_t parent = window ? carbon_window_target(window) : carbon_application_target();
    return carbon_target_new(object, parent);
}

uint32_t carbon_focus_view_target(uint32_t window);

static uint32_t focus_destination(void)
{
    uint32_t window = carbon_focus_window();
    if (window) {
        uint32_t view = carbon_focus_view_target(window);
        return view ? view : carbon_window_target(window);
    }
    return carbon_application_target();
}

uint32_t carbon_modifiers(NSEventModifierFlags flags)
{
    uint32_t m = 0;
    if (flags & NSEventModifierFlagCommand) m |= cmdKey;
    if (flags & NSEventModifierFlagShift) m |= shiftKey;
    if (flags & NSEventModifierFlagCapsLock) m |= alphaLock;
    if (flags & NSEventModifierFlagOption) m |= optionKey;
    if (flags & NSEventModifierFlagControl) m |= controlKey;
    if (flags & NSEventModifierFlagNumericPad) m |= kEventKeyModifierNumLockMask;
    if (flags & NSEventModifierFlagFunction) m |= kEventKeyModifierFnMask;
    return m;
}

static int matches(const struct chandler *h, uint32_t cls, uint32_t kind)
{
    for (uint32_t k = 0; k < h->nspecs; ++k) {
        if (h->specs[2 * k] == cls && h->specs[2 * k + 1] == kind) return 1;
    }
    return 0;
}

static void chain_add(struct chain *ch, struct chandler *h, uint32_t target, uint32_t object)
{
    if (ch->n == ch->capacity) {
        ch->capacity = ch->capacity ? ch->capacity * 2 : 16;
        ch->steps = realloc(ch->steps, (size_t)ch->capacity * sizeof(*ch->steps));
    }
    ch->steps[ch->n++] = (struct step){h, target, object};
}

static void chain_handlers(struct chain *ch, struct ctarget *t, uint32_t object, struct cevent *e)
{
    for (struct chandler *h = t->handlers; h; h = h->next) {
        if (!h->removed && matches(h, e->cls, e->kind)) chain_add(ch, h, t->ref, object);
    }
}

static void chain_delegates(struct chain *ch, struct hiobject *o, int side, struct cevent *e)
{
    if (!o) return;
    for (int k = 0; k < o->ndelegates[side]; ++k) {
        struct hiobject *d = o->delegates[side][k];
        struct ctarget *dt = d && !d->destroyed ? target_for(d->target) : NULL;
        if (dt) chain_handlers(ch, dt, o->ref, e);
    }
}

static void chain_build(struct chain *ch, struct ctarget *t, struct cevent *e, uint32_t options)
{
    memset(ch, 0, sizeof(*ch));
    ch->target = t->ref;
    ch->options = options;
    ch->best = eventNotHandledErr;
    struct hiobject *o = hiobject_for_target(t->ref);
    chain_delegates(ch, o, 0, e);
    chain_handlers(ch, t, t->object, e);
    chain_delegates(ch, o, 1, e);
    if (t->builtin) chain_add(ch, NULL, t->ref, t->object);
}

static void note_result(struct chain *ch, int32_t status)
{
    if (ch->best == userCanceledErr) return;
    if (status == userCanceledErr) ch->best = userCanceledErr;
    else if (status == noErr) ch->best = noErr;
    else if (status != eventNotHandledErr && ch->best == eventNotHandledErr) ch->best = status;
}

static int32_t run_target(struct ctarget *t, uint32_t event, uint32_t options);

static int control_notification(uint32_t kind)
{
    switch (kind) {
    case kEventControlHit:
    case kEventControlActivate:
    case kEventControlDeactivate:
    case kEventControlValueFieldChanged:
    case kEventControlAddedSubControl:
    case kEventControlRemovingSubControl:
    case kEventControlBoundsChanged:
    case kEventControlVisibilityChanged:
    case kEventControlTitleChanged:
    case kEventControlOwningWindowChanged:
    case kEventControlHiliteChanged:
    case kEventControlEnabledStateChanged:
    case kEventControlLayoutInfoChanged:
    case kEventControlOptimalBoundsChanged:
        return 1;
    default:
        return 0;
    }
}

static int stops_at_view(struct cevent *e, struct ctarget *t)
{
    if (e->cls != kEventClassControl || control_notification(e->kind)) return 0;
    struct hiobject *o = hiobject_for_target(t->ref);
    return o && o->kind == HI_VIEW;
}

static int32_t run_chain(struct chain *ch, int from, uint32_t event)
{
    struct cevent *e = event_for(event);
    if (!e) return paramErr;
    int all = (ch->options & kEventTargetSendToAllHandlers) != 0;
    for (int k = from; k < ch->n; ++k) {
        struct step s = ch->steps[k];
        struct ctarget *t = target_for(s.target);
        if (!t) return all ? ch->best : eventNotHandledErr;
        int32_t status, best = ch->best;
        if (!s.h) {
            uint32_t outer = builtin_options;
            builtin_options = ch->options;
            status = t->builtin ? t->builtin(t->ref, event, t->builtin_data) : eventNotHandledErr;
            builtin_options = outer;
        } else {
            if (s.h->removed || !matches(s.h, e->cls, e->kind)) continue;
            struct ccall *call = calloc(1, sizeof(*call));
            call->chain = ch;
            call->index = k;
            uint32_t call_ref = handle_for_opaque(call);
            uint32_t args[3] = {call_ref, event, s.h->user};
            status = (int32_t)(uint32_t)cpu_call(s.h->proc, args, 3);
            handle_drop(call_ref);
            int went_on = call->went_on;
            free(call);
            if (went_on) {
                if (!all) return status;
                ch->best = best;
                note_result(ch, status);
                return ch->best;
            }
        }
        if (all) {
            note_result(ch, status);
            continue;
        }
        if (status != eventNotHandledErr) return status;
    }
    struct ctarget *t = target_for(ch->target);
    if (!(ch->options & kEventTargetDontPropagate) && t && t->parent && !stops_at_view(e, t)) {
        struct ctarget *parent = target_for(t->parent);
        if (parent) {
            int32_t status = run_target(parent, event, ch->options);
            if (!all) return status;
            note_result(ch, status);
        }
    }
    return all ? ch->best : eventNotHandledErr;
}

static int32_t run_target(struct ctarget *t, uint32_t event, uint32_t options)
{
    struct cevent *e = event_for(event);
    if (!e) return paramErr;
    struct chain ch;
    chain_build(&ch, t, e, options);
    int32_t status = run_chain(&ch, 0, event);
    free(ch.steps);
    return status;
}

static int trace_enabled;
static uint32_t (*traced)[2];
static int ntraced;
static char **traced_names;
static int ntraced_names;

static int traced_event(struct cevent *e)
{
    if (!trace_enabled) return 0;
    for (int k = 0; k < ntraced; ++k) {
        if (traced[k][0] == e->cls && traced[k][1] == e->kind) return 1;
    }
    if (!ntraced_names) return 0;
    char cls[5], name[32];
    snprintf(name, sizeof(name), "%s/%u", fourcc(e->cls, cls), e->kind);
    for (int k = 0; k < ntraced_names; ++k) {
        if (!strcmp(traced_names[k], name)) return 1;
    }
    return 0;
}

int32_t carbon_send(uint32_t event, uint32_t target, uint32_t options)
{
    struct cevent *e = event_for(event);
    if (!e) return paramErr;
    struct ctarget *t = target_for(target);
    if (!t) return paramErr;
    if ((carbon_trace() && !(e->cls == kEventClassMouse && e->kind == kEventMouseMoved)) || traced_event(e)) {
        char cls[5];
        s32_warn("carbon: dispatch %s/%u to target %08x", fourcc(e->cls, cls), e->kind, target);
    }
    uint32_t outer_user = current_user_event;
    if (e->attributes & kEventAttributeUserEvent) current_user_event = event;
    int32_t status = run_target(t, event, options);
    current_user_event = outer_user;
    return status;
}

int32_t carbon_dispatch(uint32_t event, uint32_t target)
{
    return carbon_send(event, target, 0);
}

int carbon_target_handles(uint32_t target, uint32_t cls, uint32_t kind)
{
    struct ctarget *t = target_for(target);
    for (struct chandler *h = t ? t->handlers : NULL; h; h = h->next) {
        if (!h->removed && matches(h, cls, kind)) return 1;
    }
    return 0;
}

uint32_t carbon_handler_object(uint32_t call_ref)
{
    struct ccall *call = handle_is(call_ref) ? handle_host(call_ref) : NULL;
    if (!call || !call->chain || call->index < 0 || call->index >= call->chain->n) return 0;
    return call->chain->steps[call->index].object;
}

uint32_t carbon_current_event(void) { return current_user_event; }

int32_t carbon_send_window_event(uint32_t window, uint32_t kind)
{
    uint32_t event = carbon_event_create(kEventClassWindow, kind, nil);
    carbon_event_set_param(event, kEventParamDirectObject, typeWindowRef, 4, &window);
    int32_t status = carbon_send(event, carbon_window_target(window), 0);
    carbon_event_release(event);
    return status;
}

int32_t carbon_install_handler(uint32_t target, uint32_t proc, uint32_t count, const uint32_t *specs, uint32_t user,
                               int class_handler, uint32_t *out)
{
    struct ctarget *t = target_for(target);
    if (!t) return paramErr;
    struct chandler *h = calloc(1, sizeof(*h));
    h->target = target;
    h->proc = proc;
    h->nspecs = count;
    h->specs = calloc(count ? count * 2 : 1, 4);
    if (count && specs) memcpy(h->specs, specs, (size_t)count * 8);
    h->user = user;
    h->class_handler = class_handler;
    h->ref = handle_for_opaque(h);
    h->next = t->handlers;
    t->handlers = h;
    if (carbon_trace()) {
        for (uint32_t k = 0; k < h->nspecs; ++k) {
            char cls[5];
            s32_warn("carbon: handler %08x on target %08x for %s/%u", h->proc, target, fourcc(h->specs[2 * k], cls),
                     h->specs[2 * k + 1]);
        }
    }
    if (out) *out = h->ref;
    return noErr;
}

static int param_window(struct cevent *e, uint32_t *window)
{
    struct cparam *p = find_param(e, kEventParamWindowRef);
    if (!p || p->type != typeWindowRef) p = NULL;
    if (!p && e->cls == kEventClassWindow) {
        p = find_param(e, kEventParamDirectObject);
        if (p && p->type != typeWindowRef) p = NULL;
    }
    if (p && p->size >= 4) {
        memcpy(window, p->bytes, 4);
        return carbon_window(*window) != NULL;
    }
    if (e->native && [e->native window]) {
        struct cwindow *w = carbon_window_for_ns([e->native window]);
        if (w) {
            *window = w->ref;
            return 1;
        }
    }
    return 0;
}

static NSPoint native_screen_point(NSEvent *ns)
{
    if (!ns) return [NSEvent mouseLocation];
    NSEventType type = [ns type];
    if (type == NSEventTypeKeyDown || type == NSEventTypeKeyUp || type == NSEventTypeFlagsChanged) {
        return [NSEvent mouseLocation];
    }
    NSWindow *window = [ns window];
    NSPoint p = [ns locationInWindow];
    return window ? [window convertPointToScreen:p] : p;
}

static int is_mouse_type(NSEventType type)
{
    switch (type) {
    case NSEventTypeLeftMouseDown: case NSEventTypeLeftMouseUp: case NSEventTypeRightMouseDown:
    case NSEventTypeRightMouseUp: case NSEventTypeOtherMouseDown: case NSEventTypeOtherMouseUp:
    case NSEventTypeMouseMoved: case NSEventTypeLeftMouseDragged: case NSEventTypeRightMouseDragged:
    case NSEventTypeOtherMouseDragged: case NSEventTypeScrollWheel:
        return 1;
    default:
        return 0;
    }
}

static int event_location(struct cevent *e, double *h, double *v)
{
    struct cparam *p = find_param(e, kEventParamMouseLocation);
    if (p && p->type == typeHIPoint && p->size >= 8) {
        float f[2];
        memcpy(f, p->bytes, 8);
        *h = f[0];
        *v = f[1];
        return 1;
    }
    if (p && p->type == typeQDPoint && p->size >= 4) {
        int16_t q[2];
        memcpy(q, p->bytes, 4);
        *h = q[1];
        *v = q[0];
        return 1;
    }
    if (e->native && is_mouse_type([e->native type])) {
        carbon_pointer_to_global(native_screen_point(e->native), h, v);
        return 1;
    }
    return 0;
}

int carbon_event_get_point(uint32_t event, uint32_t name, double *h, double *v)
{
    struct cevent *e = event_for(event);
    if (!e) return 0;
    if (name == kEventParamMouseLocation) return event_location(e, h, v);
    struct cparam *p = find_param(e, name);
    if (p && p->type == typeHIPoint && p->size >= 8) {
        float f[2];
        memcpy(f, p->bytes, 8);
        *h = f[0];
        *v = f[1];
        return 1;
    }
    if (p && p->type == typeQDPoint && p->size >= 4) {
        int16_t q[2];
        memcpy(q, p->bytes, 4);
        *h = q[1];
        *v = q[0];
        return 1;
    }
    return 0;
}

static uint32_t event_modifiers(struct cevent *e, int *found)
{
    struct cparam *p = find_param(e, kEventParamKeyModifiers);
    uint32_t m = 0;
    if (p && p->size >= 4) {
        memcpy(&m, p->bytes, 4);
        if (found) *found = 1;
        return m;
    }
    if (e->native) {
        if (found) *found = 1;
        return carbon_modifiers([e->native modifierFlags]);
    }
    if (found) *found = 0;
    return input.modifiers;
}

/* An event made with mouseEventWithType: has button number 0, whatever its type. */
static uint16_t native_button(NSEvent *native)
{
    NSEventType type = [native type];
    if (type == NSEventTypeRightMouseDown || type == NSEventTypeRightMouseUp || type == NSEventTypeRightMouseDragged)
        return kEventMouseButtonSecondary;
    return (uint16_t)([native buttonNumber] + 1);
}

static uint32_t event_button(struct cevent *e)
{
    struct cparam *p = find_param(e, kEventParamMouseButton);
    if (p && p->size >= 2) {
        uint16_t b;
        memcpy(&b, p->bytes, 2);
        return b ? b : 1;
    }
    if (e->native && is_mouse_type([e->native type])) return native_button(e->native);
    return 1;
}

static void ensure_input(void)
{
    if (input_ready) return;
    input_ready = 1;
    NSScreen *screen = [[NSScreen screens] firstObject];
    NSRect frame = screen ? [screen frame] : NSMakeRect(0, 0, 1280, 800);
    if (s32_headless()) {
        uint32_t width = 0, height = 0;
        s32_display_mode(&width, &height, NULL);
        if (!width || !height) {
            width = (uint32_t)frame.size.width;
            height = (uint32_t)frame.size.height;
        }
        input.h = width / 2.0;
        input.v = height / 2.0;
    } else {
        carbon_pointer_to_global([NSEvent mouseLocation], &input.h, &input.v);
    }
}

struct carbon_input *carbon_input_state(void)
{
    ensure_input();
    return &input;
}

int carbon_is_input_event(uint32_t event)
{
    struct cevent *e = event_for(event);
    if (!e) return 0;
    if (e->cls == kEventClassMouse) return 1;
    return e->cls == kEventClassKeyboard &&
           (e->kind == kEventRawKeyDown || e->kind == kEventRawKeyRepeat || e->kind == kEventRawKeyUp ||
            e->kind == kEventRawKeyModifiersChanged);
}

static double asked_h, asked_v;
static uint64_t asked_at;

void carbon_live_mouse_moved(void) { asked_at = 0; }

void carbon_live_mouse(double *h, double *v)
{
    ensure_input();
    struct live_input now;
    if (s32_input_held(&now)) {
        *h = now.h;
        *v = now.v;
    } else if (pthread_main_np()) {
        s32_settle_pointer();
        uint64_t time = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        if (!asked_at || time - asked_at > 2000000) {
            carbon_pointer_to_global([NSEvent mouseLocation], &asked_h, &asked_v);
            asked_at = time;
        }
        *h = asked_h;
        *v = asked_v;
    } else if (!s32_pointer_now(h, v)) {
        *h = input.h;
        *v = input.v;
    }
}

uint32_t carbon_live_buttons(void)
{
    struct live_input now;
    return s32_input_held(&now) ? now.buttons : (uint32_t)[NSEvent pressedMouseButtons];
}

uint32_t carbon_live_modifiers(void)
{
    struct live_input now;
    return s32_input_held(&now) ? now.modifiers : carbon_modifiers([NSEvent modifierFlags]);
}

static void set_key(uint32_t code, int down)
{
    if (code >= 128) return;
    if (down) input.keys[code >> 3] |= (uint8_t)(1u << (code & 7));
    else input.keys[code >> 3] &= (uint8_t)~(1u << (code & 7));
}

static void set_modifier_keys(uint32_t m)
{
    set_key(55, (m & cmdKey) != 0);
    set_key(56, (m & shiftKey) != 0);
    set_key(57, (m & alphaLock) != 0);
    set_key(58, (m & optionKey) != 0);
    set_key(59, (m & controlKey) != 0);
}

void carbon_menu_note_input(uint32_t event);

void carbon_input_note_event(uint32_t event)
{
    struct cevent *e = event_for(event);
    if (!e || !carbon_is_input_event(event)) return;
    ensure_input();
    int found = 0;
    uint32_t m = event_modifiers(e, &found);
    if (found) {
        input.modifiers = m & 0xFFFF;
        set_modifier_keys(input.modifiers);
    }
    input.last_user_event = e->when > 0 ? e->when : now_seconds();
    if (__atomic_load_n(&idle_timers, __ATOMIC_RELAXED)) {
        pthread_mutex_lock(&timers_lock);
        for (struct ctimer *t = timers; t; t = t->next) {
            if (!t->idling || t->interrupted) continue;
            t->interrupted = 1;
            CFRunLoopTimerSetNextFireDate(t->timer, CFAbsoluteTimeGetCurrent());
        }
        pthread_mutex_unlock(&timers_lock);
    }
    carbon_menu_note_input(event);
    if (e->cls == kEventClassMouse) {
        double h, v;
        if (event_location(e, &h, &v)) {
            input.h = h;
            input.v = v;
        }
        uint32_t button = event_button(e);
        uint32_t bit = button >= 1 && button <= 32 ? 1u << (button - 1) : 1;
        if (e->kind == kEventMouseDown) {
            input.buttons |= bit;
            uint32_t clicks = 0;
            struct cparam *p = find_param(e, kEventParamClickCount);
            if (p && p->size >= 4) memcpy(&clicks, p->bytes, 4);
            else if (e->native) clicks = (uint32_t)[e->native clickCount];
            input.click_time = input.last_user_event;
            input.click_h = input.h;
            input.click_v = input.v;
            input.click_count = clicks ? clicks : 1;
        } else if (e->kind == kEventMouseUp) {
            input.buttons &= ~bit;
        }
        return;
    }
    if (e->kind == kEventRawKeyModifiersChanged) return;
    uint32_t code = 0;
    struct cparam *p = find_param(e, kEventParamKeyCode);
    if (p && p->size >= 4) memcpy(&code, p->bytes, 4);
    else if (e->native) code = [e->native keyCode];
    set_key(code, e->kind != kEventRawKeyUp);
}

static unichar carbon_function_character(unichar c)
{
    switch (c) {
    case NSDeleteCharacter: return kBackspaceCharCode;
    case NSUpArrowFunctionKey: return kUpArrowCharCode;
    case NSDownArrowFunctionKey: return kDownArrowCharCode;
    case NSLeftArrowFunctionKey: return kLeftArrowCharCode;
    case NSRightArrowFunctionKey: return kRightArrowCharCode;
    case NSHomeFunctionKey: return kHomeCharCode;
    case NSEndFunctionKey: return kEndCharCode;
    case NSPageUpFunctionKey: return kPageUpCharCode;
    case NSPageDownFunctionKey: return kPageDownCharCode;
    case NSDeleteFunctionKey: return kDeleteCharCode;
    case NSInsertFunctionKey:
    case NSHelpFunctionKey: return kHelpCharCode;
    case NSClearLineFunctionKey: return kClearCharCode;
    default: return c >= NSF1FunctionKey && c <= NSF35FunctionKey ? kFunctionKeyCharCode : 0;
    }
}

static NSString *event_characters(NSEvent *native)
{
    if (!native) return nil;
    NSEventType type = [native type];
    if (type != NSEventTypeKeyDown && type != NSEventTypeKeyUp) return nil;
    NSString *characters = [native characters];
    if ([characters length] != 1) return characters;
    unichar c = carbon_function_character([characters characterAtIndex:0]);
    return c ? [NSString stringWithCharacters:&c length:1] : characters;
}

static int event_unicodes(struct cevent *e, unichar *units, int max)
{
    NSString *characters = event_characters(e->native);
    if ([characters length]) {
        int count = (int)([characters length] < (NSUInteger)max ? [characters length] : (NSUInteger)max);
        [characters getCharacters:units range:NSMakeRange(0, (NSUInteger)count)];
        return count;
    }
    struct cparam *p = find_param(e, kEventParamKeyUnicodes);
    if (p && p->size >= 2) {
        int count = (int)(p->size / 2) < max ? (int)(p->size / 2) : max;
        memcpy(units, p->bytes, (size_t)count * 2);
        return count;
    }
    p = find_param(e, kEventParamKeyMacCharCodes);
    if (p && p->size >= 1) {
        uint8_t ch = p->bytes[0];
        if (ch < 0x80) {
            units[0] = ch;
            return 1;
        }
        CFStringRef s = CFStringCreateWithBytes(NULL, &ch, 1, kCFStringEncodingMacRoman, false);
        int count = 0;
        if (s && CFStringGetLength(s) > 0) {
            units[0] = CFStringGetCharacterAtIndex(s, 0);
            count = 1;
        }
        if (s) CFRelease(s);
        return count;
    }
    return 0;
}

static int32_t dispatch_text_input(uint32_t key_event)
{
    struct cevent *raw = event_for(key_event);
    unichar units[32];
    int count = raw ? event_unicodes(raw, units, 32) : 0;
    if (!count) return eventNotHandledErr;
    uint32_t text = carbon_event_create(kEventClassTextInput, kEventTextInputUnicodeForKeyEvent, raw->native);
    struct cevent *te = event_for(text);
    te->attributes = raw->attributes;
    carbon_event_set_param(text, kEventParamTextInputSendKeyboardEvent, typeEventRef, 4, &key_event);
    carbon_event_set_param(text, kEventParamTextInputSendText, typeUnicodeText, (uint32_t)(count * 2), units);
    int32_t status = carbon_send(text, ensure_focus_target(), 0);
    carbon_event_release(text);
    return status;
}

struct ae_handler {
    uint32_t event_class;
    uint32_t event_id;
    uint32_t proc;
    uint32_t refcon;
};
static struct ae_handler ae_handlers[64];
static int ae_handler_count;

enum { AE_WILD = 0x2a2a2a2a, AE_USE_STANDARD_DISPATCH = 0xFFFFFFFFu };

static int8_t ae_level = kAEInteractWithAll;
static uint32_t ae_current[2] = {typeNull, 0};

static struct ae_record *ae_record_for_handle(uint32_t h)
{
    struct ae_record *r = s32_ae_record_for_handle(h);
    return r && r->kind == AE_EVENT ? r : NULL;
}

static struct ae_record *ae_record_of(uint32_t desc)
{
    if (!desc || gr32(desc) != typeAppleEvent) return NULL;
    return ae_record_for_handle(gr32(desc + 4));
}

static void ae_new(uint32_t desc, uint32_t cls, uint32_t id, int reply) { s32_ae_event_new(desc, cls, id, reply); }

void carbon_ae_forget(uint32_t handle)
{
    if (!handle || ae_current[1] != handle) return;
    ae_current[0] = typeNull;
    ae_current[1] = 0;
}

static void ae_free(struct ae_record *r)
{
    carbon_ae_forget(r->handle);
    s32_ae_record_free(r);
}

static struct ae_handler *ae_find(uint32_t cls, uint32_t id)
{
    const uint32_t tries[4][2] = {{cls, id}, {cls, AE_WILD}, {AE_WILD, id}, {AE_WILD, AE_WILD}};
    for (int t = 0; t < 4; ++t) {
        for (int k = 0; k < ae_handler_count; ++k) {
            if (ae_handlers[k].event_class == tries[t][0] && ae_handlers[k].event_id == tries[t][1]) return &ae_handlers[k];
        }
    }
    return NULL;
}

static int32_t ae_call(uint32_t proc, uint32_t refcon, uint32_t event, uint32_t reply)
{
    uint32_t saved[2] = {ae_current[0], ae_current[1]};
    ae_current[0] = gr32(event);
    ae_current[1] = gr32(event + 4);
    uint32_t args[3] = {event, reply, refcon};
    int32_t status = (int16_t)cpu_call(proc, args, 3);
    struct ae_record *was = ae_record_for_handle(saved[1]);
    ae_current[0] = saved[1] && !was ? typeNull : saved[0];
    ae_current[1] = saved[1] && !was ? 0 : saved[1];
    return status;
}

static int32_t ae_dispatch(uint32_t event, uint32_t reply)
{
    struct ae_record *r = ae_record_of(event);
    uint32_t pre = r ? s32_ae_special(keyPreDispatch) : 0;
    int32_t status = pre ? ae_call(pre, 0, event, reply) : errAEEventNotHandled;
    if (status == errAEEventNotHandled) {
        struct ae_handler *h = r ? ae_find(r->cls, r->id) : NULL;
        if (!h) return errAEEventNotHandled;
        status = ae_call(h->proc, h->refcon, event, reply);
    }
    struct ae_record *answer = ae_record_of(reply);
    if (answer) answer->status = status;
    return status;
}

int32_t carbon_ae_dispatch(uint32_t event, uint32_t reply) { return ae_dispatch(event, reply); }

int carbon_ae_handler(uint32_t cls, uint32_t id, uint32_t *proc, uint32_t *refcon)
{
    for (int k = 0; k < ae_handler_count; ++k) {
        if (ae_handlers[k].event_class != cls || ae_handlers[k].event_id != id) continue;
        *proc = ae_handlers[k].proc;
        *refcon = ae_handlers[k].refcon;
        return 1;
    }
    return 0;
}

static int32_t ae_process(uint32_t cls, uint32_t id, int16_t source)
{
    uint32_t event = gcalloc(1, 8), reply = gcalloc(1, 8);
    ae_new(event, cls, id, 0);
    struct ae_record *made = ae_record_of(event);
    if (made) made->source = source;
    gw32(reply, typeNull);
    int32_t status = ae_dispatch(event, reply);
    struct ae_record *r = ae_record_of(event);
    if (r && r->suspended) {
        r->dispatcher_owned = 1;
    } else {
        if (r) ae_free(r);
        gfree(event);
    }
    gfree(reply);
    return status;
}

static void send_app_quit(void)
{
    uint32_t event = carbon_event_create(kEventClassApplication, kEventAppQuit, nil);
    if (carbon_send(event, carbon_application_target(), 0) == eventNotHandledErr) {
        main_events.quit = 1;
        carbon_wake_main();
    }
    carbon_event_release(event);
}

static void quit_app_loops(void)
{
    pthread_mutex_lock(&events_lock);
    for (struct evloop *l = main_events.next; l; l = l->next) {
        if (l->unused || !l->app_loops) continue;
        l->app_quit = 1;
        evloop_wake(l);
    }
    pthread_mutex_unlock(&events_lock);
    main_events.app_quit = 1;
    evloop_wake(&main_events);
}

void carbon_request_quit(void)
{
    if (ae_find(kCoreEventClass, kAEQuitApplication)) ae_process(kCoreEventClass, kAEQuitApplication, kAEDirectCall);
    else send_app_quit();
}

static int command_of(struct cevent *e, uint32_t command[4])
{
    memset(command, 0, 16);
    struct cparam *p = find_param(e, kEventParamDirectObject);
    if (!p || p->size < 8) return 0;
    memcpy(command, p->bytes, p->size < 16 ? p->size : 16);
    return 1;
}

int32_t carbon_click_modality(uint32_t event);
int32_t carbon_select_window_command(uint32_t window);
int32_t carbon_window_menu_command(uint32_t command);
void carbon_menu_bar_group(void);
uint32_t carbon_menu_item_window(uint32_t menu, uint16_t index);
int carbon_menu_bar_hit(double h, double v);
void carbon_menu_select_at(double h, double v);
void carbon_about_box(void);

static int32_t ae_process_carbon(struct cevent *e)
{
    uint32_t cls = 0, id = 0;
    struct cparam *p = find_param(e, kEventParamAEEventClass);
    if (p && p->size >= 4) memcpy(&cls, p->bytes, 4);
    p = find_param(e, kEventParamAEEventID);
    if (p && p->size >= 4) memcpy(&id, p->bytes, 4);
    return ae_process(cls, id, kAELocalProcess);
}

static int32_t application_builtin(uint32_t target, uint32_t event, void *data)
{
    (void)target;
    (void)data;
    struct cevent *e = event_for(event);
    if (!e) return eventNotHandledErr;
    if (e->cls == kEventClassKeyboard && (e->kind == kEventRawKeyDown || e->kind == kEventRawKeyRepeat))
        return dispatch_text_input(event);
    if (e->cls == kEventClassCommand && e->kind == kEventCommandProcess) {
        uint32_t command[4];
        command_of(e, command);
        switch (command[1]) {
        case kHICommandQuit:
            carbon_request_quit();
            return noErr;
        case kHICommandClose: {
            uint32_t window = 0;
            if (command[0] & kHICommandFromControl) {
                window = carbon_control_window(command[2]);
                if (!window) return eventNotHandledErr;
            } else if (command[0] & kHICommandFromWindow) {
                window = command[2];
            }
            if (!window || !carbon_window(window)) window = carbon_focus_window();
            if (!window) return eventNotHandledErr;
            s32_debug("carbon: close command closes window %08x", window);
            carbon_send_window_event(window, kEventWindowClose);
            return noErr;
        }
        case kHICommandSelectWindow: {
            uint32_t window = 0;
            if ((command[0] & kHICommandFromWindow) && carbon_window(command[2])) window = command[2];
            else if (command[0] & kHICommandFromMenu) window = carbon_menu_item_window(command[2], (uint16_t)command[3]);
            return window ? carbon_select_window_command(window) : eventNotHandledErr;
        }
        case kHICommandPreferences:
            if (ae_find(kCoreEventClass, kAEShowPreferences) &&
                ae_process(kCoreEventClass, kAEShowPreferences, kAEDirectCall) != errAEEventNotHandled)
                return noErr;
            return eventNotHandledErr;
        case kHICommandAbout:
            if (!app_standard) return eventNotHandledErr;
            carbon_about_box();
            return noErr;
        case 'hide':
            carbon_show_application(0);
            return noErr;
        case 'hido':
            if (!s32_headless()) [NSApp hideOtherApplications:nil];
            return noErr;
        case 'shal':
            if (!s32_headless()) [NSApp unhideAllApplications:nil];
            return noErr;
        default:
            return carbon_window_menu_command(command[1]);
        }
    }
    if (e->cls == kEventClassApplication && (e->kind == kEventAppWasHidden || e->kind == kEventAppWasShown)) {
        uint32_t told = carbon_event_create(kEventClassApplication, e->kind == kEventAppWasHidden ? kEventAppHidden : kEventAppShown, nil);
        carbon_send(told, carbon_application_target(), 0);
        carbon_event_release(told);
        return noErr;
    }
    if (app_standard && e->cls == kEventClassApplication && e->kind == kEventAppQuit) {
        quit_app_loops();
        return noErr;
    }
    if (app_standard && e->cls == kEventClassAppleEvent && e->kind == kEventAppleEvent)
        return ae_process_carbon(e) == errAEEventNotHandled ? eventNotHandledErr : noErr;
    if (e->cls == kEventClassWindow && e->kind == kEventWindowGetClickModality) return carbon_click_modality(event);
    if (app_standard && e->cls == kEventClassMouse && e->kind == kEventMouseDown) {
        double h = input.h, v = input.v;
        event_location(e, &h, &v);
        if (carbon_menu_bar_hit(h, v)) {
            carbon_menu_select_at(h, v);
            return noErr;
        }
    }
    return eventNotHandledErr;
}

int carbon_route_click(uint32_t window, uint32_t event);
void carbon_menu_note_dispatch(uint32_t event);
int32_t carbon_menu_dispatch_key(uint32_t event);
void carbon_menu_command_unhandled(uint32_t event);
void carbon_cursor_change(uint32_t window, uint32_t event);
void ctl_areas_motion(double h, double vv, uint32_t modifiers);

static uint32_t route(struct cevent *e, uint32_t event)
{
    struct cparam *p = find_param(e, kEventParamPostTarget);
    if (p && p->size >= 4) {
        uint32_t target;
        memcpy(&target, p->bytes, 4);
        if (target_for(target)) return target;
    }
    uint32_t window = 0;
    switch (e->cls) {
    case kEventClassMouse: {
        double h = input.h, v = input.v;
        int located = event_location(e, &h, &v);
        if (!param_window(e, &window) && located) {
            int part = 0;
            window = carbon_window_at(h, v, &part);
        }
        if (e->kind == kEventMouseMoved || e->kind == kEventMouseDragged) {
            carbon_track_regions(h, v);
            ctl_areas_motion(h, v, event_modifiers(e, NULL));
            if (window && e->kind == kEventMouseMoved) carbon_cursor_change(window, event);
        }
        if (window && (e->kind == kEventMouseDown || e->kind == kEventMouseUp) && !carbon_route_click(window, event))
            return 0;
        return window ? carbon_window_target(window) : carbon_application_target();
    }
    case kEventClassKeyboard:
    case kEventClassTextInput:
    case kEventClassCommand:
        return ensure_focus_target();
    case kEventClassWindow:
        if (param_window(e, &window)) return carbon_window_target(window);
        return carbon_application_target();
    default:
        return carbon_application_target();
    }
}

static int32_t dispatcher_builtin(uint32_t target, uint32_t event, void *data)
{
    (void)target;
    (void)data;
    struct cevent *e = event_for(event);
    if (!e) return paramErr;
    carbon_menu_note_dispatch(event);
    if (e->cls == kEventClassKeyboard && (e->kind == kEventRawKeyDown || e->kind == kEventRawKeyRepeat) &&
        carbon_menu_dispatch_key(event) != eventNotHandledErr)
        return noErr;
    uint32_t destination = route(e, event);
    if (carbon_trace() && !(e->cls == kEventClassMouse && e->kind == kEventMouseMoved))
        s32_warn("carbon:   routed to target %08x", destination);
    if (!destination) return noErr;
    int32_t status = carbon_send(event, destination, 0);
    if (status == eventNotHandledErr && e->cls == kEventClassCommand && e->kind == kEventCommandProcess)
        carbon_menu_command_unhandled(event);
    return status;
}

static int32_t focus_builtin(uint32_t target, uint32_t event, void *data)
{
    (void)target;
    (void)data;
    return carbon_send(event, focus_destination(), builtin_options & kEventTargetSendToAllHandlers);
}

uint32_t carbon_user_focus_target(void) { return ensure_focus_target(); }

int carbon_target_has_handler(uint32_t ref, uint32_t cls, uint32_t kind)
{
    struct ctarget *t = target_for(ref);
    for (struct chandler *h = t ? t->handlers : NULL; h; h = h->next) {
        if (!h->removed && matches(h, cls, kind)) return 1;
    }
    return 0;
}

uint32_t carbon_mouse_event(uint32_t kind, double h, double v, uint32_t button, uint32_t modifiers, uint32_t clicks)
{
    uint32_t event = carbon_event_create(kEventClassMouse, kind, nil);
    struct cevent *e = event_for(event);
    e->attributes = kEventAttributeUserEvent;
    float p[2] = {(float)h, (float)v};
    carbon_event_set_param(event, kEventParamMouseLocation, typeHIPoint, 8, p);
    uint16_t b = (uint16_t)button;
    if (kind != kEventMouseMoved) carbon_event_set_param(event, kEventParamMouseButton, typeMouseButton, 2, &b);
    carbon_event_set_param(event, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
    if (kind == kEventMouseDown || kind == kEventMouseUp)
        carbon_event_set_param(event, kEventParamClickCount, typeUInt32, 4, &clicks);
    return event;
}

uint32_t carbon_key_event(uint32_t kind, uint8_t ch, uint32_t code, uint32_t modifiers, const uint16_t *unicode, int units)
{
    uint32_t event = carbon_event_create(kEventClassKeyboard, kind, nil);
    struct cevent *e = event_for(event);
    e->attributes = kEventAttributeUserEvent;
    carbon_event_set_param(event, kEventParamKeyMacCharCodes, typeChar, 1, &ch);
    carbon_event_set_param(event, kEventParamKeyCode, typeUInt32, 4, &code);
    carbon_event_set_param(event, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
    if (unicode && units > 0)
        carbon_event_set_param(event, kEventParamKeyUnicodes, typeUnicodeText, (uint32_t)units * 2, unicode);
    uint32_t keyboard = 40;
    carbon_event_set_param(event, kEventParamKeyboardType, typeUInt32, 4, &keyboard);
    return event;
}

void carbon_post_window_event(uint32_t window, uint32_t kind)
{
    uint32_t event = carbon_event_create(kEventClassWindow, kind, nil);
    carbon_event_set_param(event, kEventParamDirectObject, typeWindowRef, 4, &window);
    carbon_event_post(event);
    carbon_event_release(event);
}

void carbon_post_command(uint32_t command, uint32_t menu, uint16_t index)
{
    uint32_t event = carbon_event_create(kEventClassCommand, kEventCommandProcess, nil);
    uint8_t bytes[14];
    uint32_t attributes = kHICommandFromMenu;
    memcpy(bytes, &attributes, 4);
    memcpy(bytes + 4, &command, 4);
    memcpy(bytes + 8, &menu, 4);
    memcpy(bytes + 12, &index, 2);
    carbon_event_set_param(event, kEventParamDirectObject, typeHICommand, 14, bytes);
    carbon_event_post(event);
    carbon_event_release(event);
}

void carbon_post_focus_command(uint32_t command)
{
    uint32_t event = carbon_event_create(kEventClassCommand, kEventCommandProcess, nil);
    uint8_t bytes[14] = {0};
    memcpy(bytes + 4, &command, 4);
    carbon_event_set_param(event, kEventParamDirectObject, typeHICommand, 14, bytes);
    carbon_event_post(event);
    carbon_event_release(event);
}

void carbon_post_control_command(uint32_t command, uint32_t control, uint32_t window)
{
    uint32_t event = carbon_event_create(kEventClassCommand, kEventCommandProcess, nil);
    uint8_t bytes[14] = {0};
    uint32_t attributes = kHICommandFromControl;
    memcpy(bytes, &attributes, 4);
    memcpy(bytes + 4, &command, 4);
    memcpy(bytes + 8, &control, 4);
    carbon_event_set_param(event, kEventParamDirectObject, typeHICommand, 14, bytes);
    uint32_t target = carbon_window_target(window);
    carbon_event_set_param(event, kEventParamPostTarget, typeEventTargetRef, 4, &target);
    carbon_event_post(event);
    carbon_event_release(event);
}

void carbon_post_application_event(uint32_t kind)
{
    if (kind == kEventAppHidden) kind = kEventAppWasHidden;
    if (kind == kEventAppShown) kind = kEventAppWasShown;
    uint32_t event = carbon_event_create(kEventClassApplication, kind, nil);
    carbon_event_post(event);
    carbon_event_release(event);
}

static int told_active, told_open;

void carbon_app_activated(void)
{
    told_active = 1;
    carbon_menu_bar_group();
    carbon_post_application_event(kEventAppActivated);
}

static uint32_t event_class_for_native(NSEvent *ns, uint32_t *kind)
{
    switch ([ns type]) {
    case NSEventTypeLeftMouseDown:
    case NSEventTypeRightMouseDown:
    case NSEventTypeOtherMouseDown:
        *kind = kEventMouseDown;
        return kEventClassMouse;
    case NSEventTypeLeftMouseUp:
    case NSEventTypeRightMouseUp:
    case NSEventTypeOtherMouseUp:
        *kind = kEventMouseUp;
        return kEventClassMouse;
    case NSEventTypeMouseMoved:
        *kind = kEventMouseMoved;
        return kEventClassMouse;
    case NSEventTypeLeftMouseDragged:
    case NSEventTypeRightMouseDragged:
    case NSEventTypeOtherMouseDragged:
        *kind = kEventMouseDragged;
        return kEventClassMouse;
    case NSEventTypeScrollWheel:
        *kind = kEventMouseWheelMoved;
        return kEventClassMouse;
    case NSEventTypeKeyDown:
        *kind = [ns isARepeat] ? kEventRawKeyRepeat : kEventRawKeyDown;
        return kEventClassKeyboard;
    case NSEventTypeKeyUp:
        *kind = kEventRawKeyUp;
        return kEventClassKeyboard;
    case NSEventTypeFlagsChanged:
        *kind = kEventRawKeyModifiersChanged;
        return kEventClassKeyboard;
    default:
        return 0;
    }
}

int carbon_host_frame_click(struct cwindow *w, double h, double v);

static int frame_tracking;

static void translate_native(NSEvent *ns)
{
    uint32_t kind = 0;
    uint32_t cls = event_class_for_native(ns, &kind);
    if (!cls) return;
    uint32_t window = 0;
    if (cls == kEventClassMouse) {
        struct cwindow *w = [ns window] ? carbon_window_for_ns([ns window]) : NULL;
        if (!w && [ns window] && !s32_cgl_is_fullscreen_window([ns window]) && !s32_display_is_shield([ns window])) return;
        double h, v;
        carbon_pointer_to_global(native_screen_point(ns), &h, &v);
        if (!w) {
            int part = 0;
            uint32_t found = carbon_window_at(h, v, &part);
            w = carbon_window(found);
        }
        if (kind == kEventMouseDown && w && carbon_host_frame_click(w, h, v)) frame_tracking = 1;
        if (frame_tracking) {
            if (kind == kEventMouseUp) frame_tracking = 0;
            return;
        }
        if (w) window = w->ref;
    }
    uint32_t event = carbon_event_create(cls, kind, ns);
    if (window) carbon_event_set_param(event, kEventParamWindowRef, typeWindowRef, 4, &window);
    carbon_event_post(event);
    carbon_event_release(event);
}

static int type_matches(uint32_t count, uint32_t list, struct cevent *e)
{
    if (!count || !list) return 1;
    for (uint32_t k = 0; k < count; ++k) {
        if (gr32(list + 8 * k) == e->cls && gr32(list + 8 * k + 4) == e->kind) return 1;
    }
    return 0;
}

static uint32_t find_matching(struct evloop *l, uint32_t count, uint32_t list, int pull)
{
    uint32_t event = 0;
    pthread_mutex_lock(&events_lock);
    for (int k = 0; k < l->count && !event; ++k) {
        struct cevent *e = event_for(l->events[k]);
        if (!e || !type_matches(count, list, e)) continue;
        event = l->events[k];
        if (pull) queue_take(l, event);
        else event_retain(e);
    }
    pthread_mutex_unlock(&events_lock);
    if (event && pull && l == &main_events) carbon_input_note_event(event);
    return event;
}

static uint32_t take_matching(uint32_t count, uint32_t list, int pull)
{
    for (int round = 0; round < 256; ++round) {
        uint32_t event = find_matching(&main_events, count, list, pull);
        if (event || !carbon_pending_update()) return event;
    }
    return 0;
}

int carbon_menu_mirror_is_main(void);
void carbon_menu_idle(void);
int s32_tsm_key(NSEvent *event);

static uint64_t poll_quiet_until;
static uint32_t poll_quiet_kinds;
static uint64_t poll_interval = 1;
static uint64_t loop_ran_at;

#define LOOP_PAUSE 50000

static int event_queued(void)
{
    static EventQueueRef queue;
    if (!queue) queue = GetMainEventQueue();
    return GetNumEventsInQueue(queue) != 0;
}

/* One pass of the run loop, and whether an event has come. The next poll makes another at once if this one had work. */
static int poll_run_loop(const void *mode)
{
    int32_t result;
    @autoreleasepool {
        result = CFRunLoopRunInMode((CFStringRef)mode, 0, true);
    }
    loop_ran_at = result == kCFRunLoopRunHandledSource ? 0 : clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    return event_queued();
}

/* A quiet poll leaves out AppKit's search, not the run loop: other threads may wait for what the main one does there. */
int s32_event_poll_skip(uint32_t kinds, const void *mode)
{
    s32_hid_events_taken();
    if (kinds & ~__atomic_load_n(&poll_quiet_kinds, __ATOMIC_RELAXED)) return 0;
    uint64_t until = __atomic_load_n(&poll_quiet_until, __ATOMIC_RELAXED), now;
    if (!until || (now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW)) >= until) return 0;
    if (!mode || now - loop_ran_at < LOOP_PAUSE) return 1;
    return !poll_run_loop(mode) && __atomic_load_n(&poll_quiet_until, __ATOMIC_RELAXED) == until;
}

static int peek_state = -1;
static uint64_t peek_check_due;
static double peek_checked_at;

void s32_event_peek_found(const void *found)
{
    NSEvent *event = (NSEvent *)found;
    if (peek_checked_at <= 0 || ![event isKindOfClass:[NSEvent class]]) return;
    switch ([event type]) {
    case NSEventTypeAppKitDefined:
    case NSEventTypeSystemDefined:
    case NSEventTypeApplicationDefined:
    case NSEventTypePeriodic:
    case NSEventTypeMouseEntered:
    case NSEventTypeMouseExited:
    case NSEventTypeCursorUpdate:
        return;
    default:
        break;
    }
    double timestamp = [event timestamp];
    if (timestamp > 0 && timestamp < peek_checked_at - 0.03) {
        peek_state = 0;
        s32_debug("events: a poll found an event (type %d) from %.0f ms before the queue looked empty; peeking is off",
                  (int)[event type], (peek_checked_at - timestamp) * 1e3);
    }
}

void s32_event_poll_done(int got_event, uint32_t kinds)
{
    peek_checked_at = 0;
    if (poll_interval == 1) {
        const char *text = getenv("S32_EVENT_POLL_MS");
        poll_interval = (uint64_t)((text && *text ? atof(text) : 4.0) * 1e6);
    }
    uint64_t until = got_event || !poll_interval ? 0 : clock_gettime_nsec_np(CLOCK_UPTIME_RAW) + poll_interval;
    __atomic_store_n(&poll_quiet_kinds, kinds, __ATOMIC_RELAXED);
    __atomic_store_n(&poll_quiet_until, until, __ATOMIC_RELAXED);
}

void s32_event_poll_reset(void) { __atomic_store_n(&poll_quiet_until, 0, __ATOMIC_RELAXED); }

int s32_event_poll_empty(const void *mode)
{
    if (peek_state < 0) {
        const char *text = getenv("S32_EVENT_PEEK");
        peek_state = !text || atoi(text) != 0;
    }
    if (!peek_state || !mode) return 0;
    if (event_queued() || poll_run_loop(mode)) return 0;
    uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (now >= peek_check_due) {
        peek_check_due = now + 50000000;
        peek_checked_at = [[NSProcessInfo processInfo] systemUptime];
        return 0;
    }
    s32_event_poll_done(0, UINT32_MAX);
    return 1;
}

static int loop_depth, loop_stops = INT32_MIN;

static void watch_loop(CFRunLoopObserverRef observer, CFRunLoopActivity activity, void *info)
{
    if (activity == kCFRunLoopEntry) ++loop_depth;
    else if (activity == kCFRunLoopExit) --loop_depth;
    else if (loop_depth == loop_stops && event_queued()) CFRunLoopStop(CFRunLoopGetCurrent());
}

/* Waits in the run loop until an event is queued. Loops that the program runs inside it go on. */
int s32_event_wait(const void *mode, double seconds)
{
    static CFRunLoopObserverRef watch;
    double end = CFAbsoluteTimeGetCurrent() + seconds, left = seconds;
    int outer = loop_stops;
    if (!watch) watch = CFRunLoopObserverCreate(NULL, kCFRunLoopEntry | kCFRunLoopBeforeWaiting | kCFRunLoopExit, true, INT32_MAX, watch_loop, NULL);
    CFRunLoopAddObserver(CFRunLoopGetMain(), watch, (CFStringRef)mode);
    while (!event_queued() && left > 0) {
        loop_stops = loop_depth + 1;
        @autoreleasepool {
            CFRunLoopRunInMode((CFStringRef)mode, left, true);
        }
        left = end - CFAbsoluteTimeGetCurrent();
    }
    loop_stops = outer;
    return event_queued();
}

static void tell_active(void)
{
    static int timers_first;
    if (!timers_first++) {
        carbon_ui_ensure_app();
        for (int k = 0; k < 16 && CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0, true) == kCFRunLoopRunHandledSource; ++k) {}
    }
    if (told_active && told_open) return;
    carbon_ui_ensure_app();
    if (!told_open && ![NSApp isRunning]) {
        uint32_t cls = kCoreEventClass, id = kAEOpenApplication;
        uint32_t event = carbon_event_create(kEventClassAppleEvent, kEventAppleEvent, nil);
        carbon_event_set_param(event, kEventParamAEEventClass, typeType, 4, &cls);
        carbon_event_set_param(event, kEventParamAEEventID, typeType, 4, &id);
        carbon_event_post(event);
        carbon_event_release(event);
    }
    told_open = 1;
    if (!told_active && (s32_headless() || [NSApp isActive])) carbon_app_activated();
}

struct hot_key {
    uint32_t code, modifiers, target;
    EventHotKeyID id;
    int down;
    struct hot_key *next;
};
static struct hot_key *hot_keys;

int carbon_hot_key(uint32_t code, int down, uint32_t modifiers)
{
    modifiers &= cmdKey | shiftKey | optionKey | controlKey;
    for (struct hot_key *k = hot_keys; k; k = k->next) {
        if (k->code != code || (down ? !k->down && k->modifiers != modifiers : !k->down)) continue;
        int repeated = down && k->down;
        k->down = down;
        if (repeated) return 1;
        uint32_t event = carbon_event_create(kEventClassKeyboard, down ? kEventHotKeyPressed : kEventHotKeyReleased, nil);
        carbon_event_set_param(event, kEventParamDirectObject, typeEventHotKeyID, 8, &k->id);
        carbon_event_set_param(event, kEventParamPostTarget, typeEventTargetRef, 4, &k->target);
        carbon_event_post(event);
        carbon_event_release(event);
        return 1;
    }
    return 0;
}

static NSEvent *translated;

/* The program finds the shortcuts of its menus in the Carbon event. AppKit must not choose the item a second time. */
int carbon_took_key(NSEvent *event) { return event && event == translated && [event type] == NSEventTypeKeyDown; }

/* waits until the time that clock says, see sleep.c */
static NSEvent *next_event_within(double wait)
{
    uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW), until = now + (uint64_t)(fmin(wait, 1e9) * 1e9);
    for (;;) {
        uint64_t rest = until > now ? until - now : 0, ask = rest < 50000 ? rest : s32_sleep_ask(rest);
        NSEvent *event = [NSApp nextEventMatchingMask:NSEventMaskAny
                                            untilDate:[NSDate dateWithTimeIntervalSinceNow:(double)ask / 1e9]
                                               inMode:NSDefaultRunLoopMode
                                              dequeue:YES];
        if (event) return event;
        uint64_t then = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        s32_sleep_took(rest, ask, then - now);
        now = then;
        if (now >= until) return nil;
    }
}

static struct sleep {
    int waits, for_updates, level;
} sleeping;
static int cocoa_turns = 1; /* counts what carbon_cocoa_event took */

/* AppKit waits for the events of a Cocoa program, and no Carbon loop of the program does */
int carbon_cocoa_waits(void)
{
    return (s32_cocoa_loop || [NSApp isRunning]) && !main_events.app_loops && !main_events.event_wait;
}
static int loop_level;
static double pumped_at;

/* Timers and sources run inside the wait for an event. Nothing else ends it for the updates they ask for and shows what they draw.
   Only a wait that takes the update may end for it, and not a run loop inside that wait: they would go round without a rest. */
static void before_sleep(CFRunLoopObserverRef observer, CFRunLoopActivity activity, void *info)
{
    static int showing;
    if (activity != kCFRunLoopBeforeWaiting) {
        loop_level += activity == kCFRunLoopEntry ? 1 : -1;
        return;
    }
    if (showing) return;
    if (!sleeping.waits) {
        static int asked;
        if (!carbon_cocoa_waits()) return;
        int waits = main_events.count || carbon_update_waits();
        if (waits && asked != cocoa_turns) {
            asked = cocoa_turns;
            wake_with_timers();
        }
        return;
    }
    showing = 1;
    if (sleeping.for_updates && loop_level == sleeping.level + 1 && carbon_update_waits()) carbon_wake_main();
    if (carbon_windows_need_present()) carbon_present_dirty();
    showing = 0;
}

void carbon_watch_sleep(void)
{
    static CFRunLoopObserverRef observer;
    if (observer) return;
    observer = CFRunLoopObserverCreate(NULL, kCFRunLoopEntry | kCFRunLoopBeforeWaiting | kCFRunLoopExit, true, 0, before_sleep, NULL);
    CFRunLoopAddObserver(CFRunLoopGetMain(), observer, kCFRunLoopCommonModes);
}

static void dispatch_and_release(uint32_t event);

static void dispatch_waiting(void)
{
    carbon_pending_update();
    pthread_mutex_lock(&events_lock);
    int count = main_events.count;
    uint32_t *waiting = malloc((size_t)count * sizeof(*waiting) + 1);
    for (int k = 0; k < count; ++k) {
        struct cevent *e = event_for(waiting[k] = main_events.events[k]);
        if (e) event_retain(e);
    }
    pthread_mutex_unlock(&events_lock);
    for (int k = 0; k < count; ++k) {
        if (queue_take(&main_events, waiting[k])) {
            carbon_input_note_event(waiting[k]);
            dispatch_and_release(waiting[k]);
        }
        carbon_event_release(waiting[k]);
    }
    free(waiting);
}

/* In a Cocoa program AppKit takes the events of Carbon from the main queue too and gives them to the dispatcher. What is posted or
   asked for in the meantime waits until the run loop has had its turn. */
void carbon_cocoa_event(id event, void (^send)(void))
{
    if (!pthread_main_np() || event == translated || !carbon_cocoa_waits() || (!main_events.count && !carbon_windows())) {
        send();
        return;
    }
    if (carbon_window_for_ns([(NSEvent *)event window])) translate_native(event);
    send();
    ++cocoa_turns;
    dispatch_waiting();
    ++cocoa_turns;
}

static int left_in_queue(NSEvent *event);

static int pump_event(double wait, int for_updates)
{
    if (!pthread_main_np()) {
        double part = wait < 0 || wait > 0.01 ? 0.01 : wait;
        if (CFRunLoopRunInMode(kCFRunLoopDefaultMode, part, true) == kCFRunLoopRunFinished && part > 0) usleep((useconds_t)(part * 1e6));
        return 0;
    }
    tell_active();
    carbon_settle_moves();
    pumped_at = now_seconds();
    if (wait == 0 && s32_event_poll_skip(UINT32_MAX, kCFRunLoopDefaultMode)) return 0;
    carbon_ui_ensure_app();
    if (wait == 0 && s32_event_poll_empty(kCFRunLoopDefaultMode)) return 0;
    @autoreleasepool {
        if (wait != 0) carbon_watch_sleep();
        struct sleep before = sleeping;
        if (wait != 0) sleeping = (struct sleep){1, for_updates, loop_level};
        NSEvent *ns = wait > 0 ? next_event_within(wait)
                               : [NSApp nextEventMatchingMask:NSEventMaskAny
                                                    untilDate:wait < 0 ? [NSDate distantFuture] : [NSDate distantPast]
                                                       inMode:NSDefaultRunLoopMode
                                                      dequeue:YES];
        sleeping = before;
        pumped_at = now_seconds();
        if (ns && peek_checked_at > 0) s32_event_peek_found(ns);
        s32_event_poll_done(ns != nil, UINT32_MAX);
        if (!ns) return 0;
        if ([ns type] == NSEventTypeApplicationDefined && [ns subtype] == 0x5332) return 1;
        if (left_in_queue(ns)) return 1;
        if (hot_keys && ([ns type] == NSEventTypeKeyDown || [ns type] == NSEventTypeKeyUp) &&
            carbon_hot_key([ns keyCode], [ns type] == NSEventTypeKeyDown, carbon_modifiers([ns modifierFlags])))
            return 1;
        if ([ns type] == NSEventTypeKeyDown && ([ns modifierFlags] & NSEventModifierFlagCommand) &&
            !carbon_menu_mirror_is_main() && [[NSApp mainMenu] performKeyEquivalent:ns]) {
            return 1;
        }
        if (s32_tsm_key(ns)) return 1;
        translate_native(ns);
        NSEvent *outer = translated;
        translated = ns;
        [NSApp sendEvent:ns];
        translated = outer;
        [NSApp updateWindows];
        return 1;
    }
}

static int pump_one(double wait) { return pump_event(wait, 0); }

/* Takes everything that waits. A program that asks once a frame falls behind if it gets one event of the system's a time:
   some mean nothing to it, like a trackpad's touches, and they keep the movements around them from being merged. */
static void pump_all(double wait)
{
    for (int left = 256; left && pump_event(wait, 1); --left) wait = 0;
}

void carbon_pump(double wait) { pump_one(wait); }

static void (*dispatch_hooks[4])(void);

void carbon_add_dispatch_hook(void (*hook)(void))
{
    for (int k = 0; k < 4; ++k) {
        if (!dispatch_hooks[k] || dispatch_hooks[k] == hook) {
            dispatch_hooks[k] = hook;
            return;
        }
    }
}

static void run_dispatch_hooks(void)
{
    for (int k = 0; k < 4 && dispatch_hooks[k]; ++k) dispatch_hooks[k]();
}

static void idle_menus(void)
{
    if (pthread_main_np()) carbon_menu_idle();
}

static void evloop_wait(struct evloop *l, double wait)
{
    if (!l->depth++) CFRunLoopAddSource(l->run_loop, l->wake, kCFRunLoopDefaultMode);
    uint64_t rest = wait <= 0 ? 0 : (uint64_t)(fmin(wait, 1e9) * 1e9), ask = rest < 50000 ? rest : s32_sleep_ask(rest);
    uint64_t from = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (CFRunLoopRunInMode(kCFRunLoopDefaultMode, (double)ask / 1e9, true) == kCFRunLoopRunTimedOut)
        s32_sleep_took(rest, ask, clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - from);
    if (!--l->depth) CFRunLoopRemoveSource(l->run_loop, l->wake, kCFRunLoopDefaultMode);
}

static void present_from_main(void)
{
    static int waiting;
    if (__atomic_load_n(&waiting, __ATOMIC_ACQUIRE) || !carbon_windows_need_present()) return;
    if (__atomic_exchange_n(&waiting, 1, __ATOMIC_ACQ_REL)) return;
    s32_main_later(^{
        __atomic_store_n(&waiting, 0, __ATOMIC_SEQ_CST);
        carbon_present_dirty();
    });
}

static void present(void)
{
    if (this_evloop() == &main_events) carbon_present_dirty();
    else present_from_main();
}

/* On macOS CFRunLoopStop also ends a wait for an event, and only the innermost one. AppKit's wait does not notice it.
   A run loop that the program runs inside a wait is a level too, and takes its stops itself. */
int carbon_loop_enter(int for_event)
{
    struct evloop *l = for_event ? this_evloop() : known_evloop();
    if (!l) return -1;
    int outer = __atomic_exchange_n(&l->event_wait, for_event, __ATOMIC_SEQ_CST);
    int level = __atomic_add_fetch(&l->wait_level, 1, __ATOMIC_SEQ_CST);
    __atomic_compare_exchange_n(&l->stopped_level, &level, 0, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    return outer;
}

void carbon_loop_leave(int outer)
{
    if (outer < 0) return;
    struct evloop *l = known_evloop();
    int level = __atomic_sub_fetch(&l->wait_level, 1, __ATOMIC_SEQ_CST);
    __atomic_store_n(&l->event_wait, outer, __ATOMIC_SEQ_CST);
    if (outer && __atomic_load_n(&l->stopped_level, __ATOMIC_SEQ_CST) == level) evloop_wake(l); /* this one may have taken the wakeup */
}

void carbon_loop_stop(CFRunLoopRef loop)
{
    pthread_mutex_lock(&events_lock);
    struct evloop *l = &main_events;
    if (loop != CFRunLoopGetMain()) {
        for (l = l->next; l && (l->unused || l->run_loop != loop);) l = l->next;
    }
    int stops = l && __atomic_load_n(&l->event_wait, __ATOMIC_SEQ_CST);
    if (stops) __atomic_store_n(&l->stopped_level, __atomic_load_n(&l->wait_level, __ATOMIC_SEQ_CST), __ATOMIC_SEQ_CST);
    pthread_mutex_unlock(&events_lock);
    if (stops) evloop_wake(l);
}

enum { WAIT_RUN = 2 }; /* event_wait in RunCurrentEventLoop */

static void (*original_post_event)(id, SEL, NSEvent *, BOOL);
static struct {
    int set;
    NSEventType type;
    NSTimeInterval time;
} ended_by;

/* On macOS an event that is posted to AppKit during RunCurrentEventLoop ends it, unless another wait is going on inside it, and stays
   in the queue. -[NSApplication abortModal] and stopModal post one, and programs count on that. */
static void post_event(id app, SEL sel, NSEvent *event, BOOL at_start)
{
    struct evloop *l = &main_events;
    int ends = event && !posting_quietly && __atomic_load_n(&l->event_wait, __ATOMIC_SEQ_CST) == WAIT_RUN && !s32_guest_waits();
    if (ends) {
        CFStringRef mode = CFRunLoopCopyCurrentMode(CFRunLoopGetMain());
        ends = !mode || CFEqual(mode, kCFRunLoopDefaultMode);
        if (mode) CFRelease(mode);
    }
    if (ends) {
        pthread_mutex_lock(&events_lock);
        if (!ended_by.set) {
            ended_by.type = [event type];
            ended_by.time = [event timestamp];
            ended_by.set = 1;
        }
        __atomic_store_n(&l->stopped_level, __atomic_load_n(&l->wait_level, __ATOMIC_SEQ_CST), __ATOMIC_SEQ_CST);
        pthread_mutex_unlock(&events_lock);
    }
    original_post_event(app, sel, event, at_start);
}

static int left_in_queue(NSEvent *event)
{
    pthread_mutex_lock(&events_lock);
    int found = ended_by.set && ended_by.type == [event type] && ended_by.time == [event timestamp];
    pthread_mutex_unlock(&events_lock);
    if (!found) return 0;
    s32_event_poll_reset();
    carbon_post_quietly(event, 1);
    return 1;
}

static void forget_ending(void)
{
    pthread_mutex_lock(&events_lock);
    ended_by.set = 0;
    pthread_mutex_unlock(&events_lock);
}

static void watch_posts(void)
{
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        Method m = class_getInstanceMethod([NSApplication class], @selector(postEvent:atStart:));
        original_post_event = (void (*)(id, SEL, NSEvent *, BOOL))method_getImplementation(m);
        method_setImplementation(m, (IMP)post_event);
    });
}

static int wait_stopped(struct evloop *l)
{
    int level = __atomic_load_n(&l->wait_level, __ATOMIC_SEQ_CST);
    return __atomic_compare_exchange_n(&l->stopped_level, &level, 0, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
}

/* Every thread has an event loop and a queue. Windows, menus and input belong to the main one. */
static int32_t receive_here(struct evloop *l, uint32_t count, uint32_t list, double timeout, int pull, uint32_t *out, const int *quit)
{
    double deadline = timeout < 0 ? INFINITY : now_seconds() + timeout;
    present_from_main();
    for (int waited = 0;; waited = 1) {
        if ((*out = find_matching(l, count, list, pull))) return noErr;
        if (l->quit || (quit && *quit) || wait_stopped(l)) return eventLoopQuitErr;
        double remaining = deadline - now_seconds();
        if (remaining <= 0 && waited) return eventLoopTimedOutErr;
        evloop_wait(l, remaining);
    }
}

static int32_t wait_for_event(uint32_t count, uint32_t list, double timeout, int pull, uint32_t *out, const int *quit)
{
    struct evloop *l = this_evloop();
    if (l != &main_events) return receive_here(l, count, list, timeout, pull, out, quit);
    double deadline = timeout < 0 ? INFINITY : now_seconds() + timeout;
    tell_active();
    /* a program that posts itself the next event with each one never waits, nor does one that asks for the next update in each */
    if (now_seconds() - pumped_at > 0.01 && (l->count || carbon_update_waits())) {
        pump_all(0);
        carbon_present_dirty();
        if (carbon_update_waits()) carbon_pending_update();
    }
    for (;;) {
        run_dispatch_hooks();
        uint32_t event = take_matching(count, list, pull);
        if (event) {
            *out = event;
            return noErr;
        }
        if (l->quit || (quit && *quit) || wait_stopped(l)) return eventLoopQuitErr;
        double remaining = deadline - now_seconds();
        if (remaining <= 0) {
            carbon_present_dirty();
            pump_all(0);
            event = take_matching(count, list, pull);
            if (event) {
                *out = event;
                return noErr;
            }
            idle_menus();
            return eventLoopTimedOutErr;
        }
        int queued = l->count;
        idle_menus();
        if (l->count != queued) continue;
        carbon_present_dirty();
        pump_all(isinf(remaining) ? -1 : remaining);
    }
}

static int32_t receive(uint32_t count, uint32_t list, double timeout, int pull, uint32_t *out, const int *quit)
{
    int outer = carbon_loop_enter(1);
    int32_t status = wait_for_event(count, list, timeout, pull, out, quit);
    carbon_loop_leave(outer);
    return status;
}

static void dispatch_and_release(uint32_t event)
{
    carbon_send(event, ensure_dispatcher(), 0);
    carbon_event_release(event);
    present();
}

BRIDGE(b_ReceiveNextEvent)
{
    uint32_t event = 0;
    int32_t status = receive(A(c, 0), A(c, 1), AD(c, 2), (uint8_t)A(c, 4) != 0, &event, NULL);
    if (status == eventLoopQuitErr) this_evloop()->quit = 0;
    for (uint32_t k = 0; carbon_trace() && k < A(c, 0); ++k) {
        char cls[5];
        s32_warn("carbon: asked for %s/%u within %g s: %d", fourcc(gr32(A(c, 1) + 8 * k), cls), gr32(A(c, 1) + 8 * k + 4), AD(c, 2), status);
    }
    if (A(c, 5)) gw32(A(c, 5), status == noErr ? event : 0);
    R32(c, (uint32_t)status);
}

BRIDGE(b_RunApplicationEventLoop)
{
    carbon_ui_ensure_app();
    ensure_dispatcher();
    struct evloop *l = this_evloop();
    l->app_quit = 0;
    ++l->app_loops;
    ++app_standard;
    while (!l->app_quit) {
        uint32_t event = 0;
        int32_t status = receive(0, 0, -1, 1, &event, &l->app_quit);
        if (status == noErr) dispatch_and_release(event);
        else if (status == eventLoopQuitErr) l->quit = 0;
    }
    --app_standard;
    --l->app_loops;
    l->app_quit = 0;
}

BRIDGE(b_QuitApplicationEventLoop)
{
    send_app_quit();
}

BRIDGE(b_RunCurrentEventLoop)
{
    struct evloop *l = this_evloop();
    double deadline = now_seconds() + (AD(c, 0) < 0 ? 1e9 : AD(c, 0));
    if (l == &main_events) watch_posts();
    int stopped = 0, outer = carbon_loop_enter(WAIT_RUN);
    l->quit = 0;
    ensure_dispatcher();
    if (l != &main_events) present_from_main();
    while (!l->quit && !(stopped = wait_stopped(l))) {
        double remaining = deadline - now_seconds();
        if (l != &main_events) {
            evloop_wait(l, remaining);
            if (remaining <= 0) break;
            continue;
        }
        run_dispatch_hooks();
        carbon_present_dirty();
        pump_one(remaining > 0 ? remaining : 0);
        if (remaining <= 0) break;
    }
    carbon_loop_leave(outer);
    if (l == &main_events) forget_ending();
    int quit = l->quit || stopped;
    l->quit = 0;
    R32(c, quit ? (uint32_t)eventLoopQuitErr : (uint32_t)eventLoopTimedOutErr);
}

BRIDGE(b_QuitEventLoop)
{
    struct evloop *l = evloop_for(A(c, 0));
    l->quit = 1;
    evloop_wake(l);
    R32(c, noErr);
}

int32_t carbon_begin_app_modal(uint32_t window);
int32_t carbon_end_app_modal(uint32_t window);

BRIDGE(b_RunAppModalLoopForWindow)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)(A(c, 0) ? errInvalidWindowRef : paramErr));
        return;
    }
    if (!w->visible) {
        R32(c, (uint32_t)windowWrongStateErr);
        return;
    }
    ensure_dispatcher();
    struct evloop *l = this_evloop();
    struct modal_loop *m = calloc(1, sizeof(*m)), **at;
    m->window = A(c, 0);
    m->loop = l;
    int began = carbon_begin_app_modal(m->window) == noErr;
    if (began && (w = carbon_window(m->window))) carbon_check_modal(w);
    pthread_mutex_lock(&events_lock);
    m->next = modal_loops;
    modal_loops = m;
    pthread_mutex_unlock(&events_lock);
    while (!m->quit) {
        uint32_t event = 0;
        int32_t status = receive(0, 0, -1, 1, &event, &m->quit);
        if (status == noErr) dispatch_and_release(event);
        else if (status == eventLoopQuitErr) l->quit = 0;
        if (!carbon_window(A(c, 0))) break;
    }
    if (began && carbon_window(A(c, 0))) carbon_end_app_modal(A(c, 0));
    pthread_mutex_lock(&events_lock);
    for (at = &modal_loops; *at != m;) at = &(*at)->next;
    *at = m->next;
    free(m);
    /* a loop around this one that was told to end meanwhile: this one took the wakeup */
    int more = l->quit || l->app_quit;
    for (m = modal_loops; m; m = m->next) more |= m->loop == l && m->quit;
    pthread_mutex_unlock(&events_lock);
    if (more) evloop_wake(l);
    R32(c, noErr);
}

BRIDGE(b_QuitAppModalLoopForWindow)
{
    pthread_mutex_lock(&events_lock);
    struct modal_loop *m = modal_loops;
    while (m && m->window != A(c, 0)) m = m->next;
    if (!m) m = modal_loops;
    if (m) m->quit = 1;
    struct evloop *l = m ? m->loop : NULL;
    pthread_mutex_unlock(&events_lock);
    if (l) evloop_wake(l);
    R32(c, noErr);
}

void carbon_modal_window_gone(uint32_t window)
{
    int of_main = 0;
    pthread_mutex_lock(&events_lock);
    for (struct modal_loop *m = modal_loops; m; m = m->next) {
        if (m->window != window) continue;
        m->quit = 1;
        if (m->loop == &main_events) of_main = 1;
        else evloop_wake(m->loop);
    }
    pthread_mutex_unlock(&events_lock);
    if (of_main) carbon_wake_main();
}

static void name_main_events(void)
{
    pthread_mutex_lock(&events_lock);
    if (!main_events.loop_ref) {
        main_events.queue_ref = bridge_data_alloc(16);
        main_events.loop_ref = bridge_data_alloc(16);
    }
    pthread_mutex_unlock(&events_lock);
}

BRIDGE(b_GetMainEventLoop)
{
    name_main_events();
    R32(c, main_events.loop_ref);
}

BRIDGE(b_GetMainEventQueue)
{
    name_main_events();
    R32(c, main_events.queue_ref);
}

BRIDGE(b_GetCurrentEventLoop)
{
    name_main_events();
    R32(c, this_evloop()->loop_ref);
}

BRIDGE(b_GetCurrentEventQueue)
{
    name_main_events();
    R32(c, this_evloop()->queue_ref);
}

static CFRunLoopRef copy_run_loop(uint32_t ref)
{
    pthread_mutex_lock(&events_lock);
    struct evloop *l = evloop_for(ref);
    CFRunLoopRef loop = (CFRunLoopRef)CFRetain(l->run_loop ? l->run_loop : CFRunLoopGetMain());
    pthread_mutex_unlock(&events_lock);
    return loop;
}

BRIDGE(b_GetCFRunLoopFromEventLoop)
{
    CFRunLoopRef loop = copy_run_loop(A(c, 0));
    R32(c, s32_cf_to_guest(loop));
    CFRelease(loop);
}

BRIDGE(b_GetApplicationEventTarget) { R32(c, carbon_application_target()); }
BRIDGE(b_GetEventDispatcherTarget) { R32(c, ensure_dispatcher()); }
BRIDGE(b_GetUserFocusEventTarget) { R32(c, ensure_focus_target()); }
BRIDGE(b_GetWindowEventTarget) { R32(c, carbon_window_target(A(c, 0))); }
BRIDGE(b_GetControlEventTarget) { R32(c, carbon_target_for_object(A(c, 0))); }

BRIDGE(b_InstallEventHandler)
{
    struct ctarget *t = target_for(A(c, 0));
    for (struct chandler *k = t ? t->handlers : NULL; k; k = k->next) {
        if (k->proc != A(c, 1) || k->user != A(c, 4) || k->class_handler) continue;
        R32(c, (uint32_t)eventHandlerAlreadyInstalledErr);
        return;
    }
    uint32_t count = A(c, 2);
    uint32_t *specs = calloc(count ? count * 2 : 1, 4);
    for (uint32_t k = 0; k < 2 * count; ++k) specs[k] = gr32(A(c, 3) + 4 * k);
    uint32_t ref = 0;
    int32_t status = carbon_install_handler(A(c, 0), A(c, 1), count, specs, A(c, 4), 0, &ref);
    free(specs);
    if (A(c, 5) && status == noErr) gw32(A(c, 5), ref);
    R32(c, (uint32_t)status);
}

static struct chandler *handler_for(uint32_t ref)
{
    if (!handle_is(ref)) return NULL;
    struct chandler *h = handle_host(ref);
    struct ctarget *t = h && !cf_is_tagged(h) ? target_for(h->target) : NULL;
    if (!t) return NULL;
    for (struct chandler *k = t->handlers; k; k = k->next) {
        if (k == h) return h;
    }
    return NULL;
}

BRIDGE(b_RemoveEventHandler)
{
    struct chandler *h = handler_for(A(c, 0));
    if (!h) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    struct ctarget *t = target_for(h->target);
    if (t) {
        struct chandler **link = &t->handlers;
        while (*link && *link != h) link = &(*link)->next;
        if (*link) *link = h->next;
    }
    h->removed = 1;
    R32(c, noErr);
}

BRIDGE(b_AddEventTypesToHandler)
{
    struct chandler *h = handler_for(A(c, 0));
    uint32_t extra = A(c, 1);
    if (!h || !extra) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    h->specs = realloc(h->specs, (h->nspecs + extra) * 8 + 8);
    for (uint32_t k = 0; k < 2 * extra; ++k) h->specs[2 * h->nspecs + k] = gr32(A(c, 2) + 4 * k);
    h->nspecs += extra;
    R32(c, noErr);
}

BRIDGE(b_RemoveEventTypesFromHandler)
{
    struct chandler *h = handler_for(A(c, 0));
    if (!h || !A(c, 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    for (uint32_t k = 0; k < A(c, 1); ++k) {
        uint32_t cls = gr32(A(c, 2) + 8 * k), kind = gr32(A(c, 2) + 8 * k + 4);
        for (uint32_t n = 0; n < h->nspecs; ++n) {
            if (h->specs[2 * n] != cls || h->specs[2 * n + 1] != kind) continue;
            h->specs[2 * n] = 0;
            break;
        }
    }
    R32(c, noErr);
}

BRIDGE(b_CallNextEventHandler)
{
    struct ccall *call = handle_is(A(c, 0)) ? handle_host(A(c, 0)) : NULL;
    if (!call || !call->chain) {
        R32(c, (uint32_t)eventNotHandledErr);
        return;
    }
    call->went_on = 1;
    R32(c, (uint32_t)run_chain(call->chain, call->index + 1, A(c, 1)));
}

BRIDGE(b_SendEventToEventTarget)
{
    ensure_dispatcher();
    R32(c, (uint32_t)carbon_send(A(c, 0), A(c, 1), 0));
}

BRIDGE(b_SendEventToEventTargetWithOptions)
{
    ensure_dispatcher();
    R32(c, (uint32_t)carbon_send(A(c, 0), A(c, 1), A(c, 2)));
}

int32_t carbon_install_standard_handler(uint32_t target);
int32_t carbon_remove_standard_handler(uint32_t target);

BRIDGE(b_InstallStandardEventHandler)
{
    if (A(c, 0) == carbon_application_target()) {
        ++app_standard;
        R32(c, noErr);
        return;
    }
    R32(c, (uint32_t)carbon_install_standard_handler(A(c, 0)));
}

BRIDGE(b_IdentityUPP) { R32(c, A(c, 0)); }
BRIDGE(b_DisposeUPP) { (void)c; }

BRIDGE(b_CreateEvent)
{
    uint32_t event = carbon_event_create(A(c, 1), A(c, 2), nil);
    struct cevent *e = event_for(event);
    double when = AD(c, 3);
    if (e && when > 0) e->when = when;
    if (e) e->attributes = A(c, 5);
    if (A(c, 6)) gw32(A(c, 6), event);
    R32(c, noErr);
}

static uint32_t copy_event(struct cevent *source, uint32_t cls, uint32_t kind)
{
    uint32_t copy = carbon_event_create(cls, kind, source->native);
    struct cevent *e = event_for(copy);
    e->when = source->when;
    e->attributes = source->attributes;
    for (int k = 0; k < source->nparams; ++k) {
        carbon_event_set_param(copy, source->params[k].name, source->params[k].type, source->params[k].size,
                               source->params[k].bytes);
    }
    return copy;
}

BRIDGE(b_CopyEvent)
{
    struct cevent *source = event_for(A(c, 0));
    R32(c, source ? copy_event(source, source->cls, source->kind) : 0);
}

BRIDGE(b_RetainEvent)
{
    struct cevent *e = event_for(A(c, 0));
    if (e) event_retain(e);
    R32(c, A(c, 0));
}

BRIDGE(b_ReleaseEvent) { carbon_event_release(A(c, 0)); }
BRIDGE(b_GetEventRetainCount)
{
    struct cevent *e = event_for(A(c, 0));
    R32(c, e ? (uint32_t)e->refs : 0);
}
BRIDGE(b_GetEventClass)
{
    struct cevent *e = event_for(A(c, 0));
    R32(c, e ? e->cls : 0);
}
BRIDGE(b_GetEventKind)
{
    struct cevent *e = event_for(A(c, 0));
    R32(c, e ? e->kind : 0);
}
BRIDGE(b_GetEventTime)
{
    struct cevent *e = event_for(A(c, 0));
    RD(c, e ? e->when : now_seconds());
}
BRIDGE(b_SetEventTime)
{
    struct cevent *e = event_for(A(c, 0));
    if (e) e->when = AD(c, 1);
    R32(c, noErr);
}
BRIDGE(b_GetCurrentEventTime)
{
    s32_picture_due(0);
    RD(c, now_seconds());
}

BRIDGE(b_SetEventParameter)
{
    if (A(c, 3) > 65536 || !event_for(A(c, 0))) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    carbon_event_set_param(A(c, 0), A(c, 1), A(c, 2), A(c, 3), A(c, 3) && A(c, 4) ? AP(c, 4) : NULL);
    R32(c, noErr);
}

static size_t point_param(uint32_t desired, double x, double y, uint8_t *out, uint32_t *type)
{
    if (desired == typeQDPoint) {
        int16_t q[2] = {(int16_t)lround(y), (int16_t)lround(x)};
        memcpy(out, q, 4);
        *type = typeQDPoint;
        return 4;
    }
    float f[2] = {(float)x, (float)y};
    memcpy(out, f, 8);
    *type = typeHIPoint;
    return 8;
}

void carbon_window_structure_origin(struct cwindow *w, double *left, double *top);

static int event_window(struct cevent *e, uint32_t *window)
{
    if (param_window(e, window)) return 1;
    double h, v;
    if (e->cls != kEventClassMouse || !event_location(e, &h, &v)) return 0;
    int part = 0;
    *window = carbon_window_at(h, v, &part);
    return *window != 0;
}

static int synthesized_param(struct cevent *e, uint32_t name, uint32_t desired, uint8_t *out, size_t *length,
                             uint32_t *type)
{
    NSEvent *native = e->native;
    int mouse = native && is_mouse_type([native type]);
    int keyboard = e->cls == kEventClassKeyboard;
    /* A control click is a copy of its mouse down and carries the same details. */
    int press = (e->cls == kEventClassMouse && (e->kind == kEventMouseDown || e->kind == kEventMouseUp)) ||
                (mouse && e->cls == kEventClassControl && e->kind == kEventControlClick);
    int drag = e->cls == kEventClassMouse && e->kind == kEventMouseDragged;
    switch (name) {
    case kEventParamMouseLocation: {
        ensure_input();
        double h = input.h, v = input.v;
        if (keyboard || (!event_location(e, &h, &v) && e->cls != kEventClassMouse)) return 0;
        *length = point_param(desired, h, v, out, type);
        return 1;
    }
    case kEventParamWindowMouseLocation: {
        uint32_t window = 0;
        double h, v;
        if (e->cls != kEventClassMouse || !event_window(e, &window) || !event_location(e, &h, &v)) return 0;
        struct cwindow *w = carbon_window(window);
        if (!w) return 0;
        double left, top;
        carbon_window_structure_origin(w, &left, &top);
        *length = point_param(desired, h - left, v - top, out, type);
        return 1;
    }
    case kEventParamWindowRef: {
        uint32_t window = 0;
        if (e->cls != kEventClassMouse || !event_window(e, &window)) return 0;
        memcpy(out, &window, 4);
        *length = 4;
        *type = typeWindowRef;
        return 1;
    }
    case kEventParamKeyModifiers: {
        if (e->cls != kEventClassMouse && !keyboard && !native) return 0;
        uint32_t m = event_modifiers(e, NULL);
        memcpy(out, &m, 4);
        *length = 4;
        *type = typeUInt32;
        return 1;
    }
    case kEventParamMouseButton: {
        if (!mouse || !(press || drag)) return 0;
        uint16_t button = native_button(native);
        memcpy(out, &button, 2);
        *length = 2;
        *type = typeMouseButton;
        return 1;
    }
    case kEventParamMouseChord: {
        if (!press && !drag) return 0;
        uint32_t chord = input.buttons;
        memcpy(out, &chord, 4);
        *length = 4;
        *type = typeUInt32;
        return 1;
    }
    case kEventParamClickCount: {
        if (!mouse || !(press || drag)) return 0;
        uint32_t count = (uint32_t)[native clickCount];
        memcpy(out, &count, 4);
        *length = 4;
        *type = typeUInt32;
        return 1;
    }
    case kEventParamMouseDelta: {
        if (!mouse || (!drag && e->kind != kEventMouseMoved)) return 0;
        s32_mouse_read(S32_MOUSE_DELTA, [native deltaX], [native deltaY]);
        *length = point_param(desired, [native deltaX], [native deltaY], out, type);
        return 1;
    }
    case kEventParamMouseWheelAxis: {
        if (!native || [native type] != NSEventTypeScrollWheel) return 0;
        uint16_t axis = fabs([native scrollingDeltaX]) > fabs([native scrollingDeltaY]) ? kEventMouseWheelAxisX
                                                                                        : kEventMouseWheelAxisY;
        memcpy(out, &axis, 2);
        *length = 2;
        *type = typeMouseWheelAxis;
        return 1;
    }
    case kEventParamMouseWheelDelta: {
        if (!native || [native type] != NSEventTypeScrollWheel) return 0;
        CGFloat d = fabs([native scrollingDeltaX]) > fabs([native scrollingDeltaY]) ? [native scrollingDeltaX]
                                                                                   : [native scrollingDeltaY];
        if ([native hasPreciseScrollingDeltas]) d /= 10.0;
        int32_t delta = d > 0 ? (int32_t)ceil(d) : (int32_t)floor(d);
        memcpy(out, &delta, 4);
        *length = 4;
        *type = typeSInt32;
        return 1;
    }
    case kEventParamKeyCode: {
        if (!native || is_mouse_type([native type])) return 0;
        uint32_t code = [native keyCode];
        memcpy(out, &code, 4);
        *length = 4;
        *type = typeUInt32;
        return 1;
    }
    case kEventParamKeyMacCharCodes: {
        NSString *characters = event_characters(native);
        if (!native || is_mouse_type([native type])) return 0;
        uint8_t ch = 0;
        if ([characters length]) {
            unichar u = [characters characterAtIndex:0];
            if (u < 0x80) ch = (uint8_t)u;
            else {
                NSData *d = [characters dataUsingEncoding:NSMacOSRomanStringEncoding allowLossyConversion:YES];
                ch = [d length] ? ((const uint8_t *)[d bytes])[0] : '?';
            }
        }
        out[0] = ch;
        *length = 1;
        *type = typeChar;
        return 1;
    }
    case kEventParamKeyUnicodes: {
        if (!keyboard) return 0;
        unichar units[16];
        int count = event_unicodes(e, units, 16);
        if (!count && !native) return 0;
        memcpy(out, units, (size_t)count * 2);
        *length = (size_t)count * 2;
        *type = typeUnicodeText;
        return 1;
    }
    case kEventParamKeyboardType: {
        if (!keyboard) return 0;
        uint32_t kbd = 40;
        memcpy(out, &kbd, 4);
        *length = 4;
        *type = typeUInt32;
        return 1;
    }
    case kEventParamWindowPartCode: {
        uint32_t window = 0;
        double h, v;
        if (e->cls != kEventClassMouse || !event_window(e, &window) || !event_location(e, &h, &v)) return 0;
        struct cwindow *w = carbon_window(window);
        int16_t part = w ? (int16_t)carbon_window_part(w, h, v) : 0;
        memcpy(out, &part, 2);
        *length = 2;
        *type = typeWindowPartCode;
        return 1;
    }
    default:
        return 0;
    }
}

BRIDGE(b_GetEventParameter)
{
    struct cevent *e = event_for(A(c, 0));
    if (!e) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint32_t name = A(c, 1), desired = A(c, 2);
    uint8_t temp[64];
    const uint8_t *bytes = NULL;
    size_t length = 0;
    uint32_t type = desired;
    struct cparam *p = find_param(e, name);
    if (p) {
        bytes = p->bytes;
        length = p->size;
        type = p->type;
    }
    if (!bytes && synthesized_param(e, name, desired, temp, &length, &type)) bytes = temp;
    if (carbon_trace() && e->cls == kEventClassKeyboard) {
        char n[5], d[5];
        s32_warn("carbon:   keyb/%u parameter %s as %s: %s", e->kind, fourcc(name, n), fourcc(desired, d),
                 bytes ? "found" : "missing");
    }
    if (!bytes) {
        R32(c, (uint32_t)eventParameterNotFoundErr);
        return;
    }
    uint8_t other[16];
    size_t changed = coerced_param(type, (uint32_t)length, bytes, desired, other);
    if (changed) {
        bytes = other;
        length = changed;
        type = desired;
    }
    if (A(c, 3)) gw32(A(c, 3), type);
    if (A(c, 5)) gw32(A(c, 5), (uint32_t)length);
    if (A(c, 6)) memcpy(AP(c, 6), bytes, A(c, 4) < length ? A(c, 4) : length);
    R32(c, noErr);
}

BRIDGE(b_PostEventToQueue)
{
    struct cevent *e = event_for(A(c, 1));
    if (!e) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    int16_t priority = (int16_t)A(c, 2);
    if (priority < kEventPriorityLow || priority > kEventPriorityHigh) priority = kEventPriorityStandard;
    R32(c, post_to(evloop_for(A(c, 0)), A(c, 1), priority) ? noErr : (uint32_t)eventAlreadyPostedErr);
}

BRIDGE(b_RemoveEventFromQueue)
{
    if (!queue_take(evloop_for(A(c, 0)), A(c, 1))) {
        R32(c, (uint32_t)(event_for(A(c, 1)) ? eventNotInQueueErr : paramErr));
        return;
    }
    carbon_event_release(A(c, 1));
    R32(c, noErr);
}

BRIDGE(b_IsEventInQueue) { R32(c, queue_index(evloop_for(A(c, 0)), A(c, 1)) >= 0); }

BRIDGE(b_GetNumEventsInQueue) { R32(c, (uint32_t)evloop_for(A(c, 0))->count); }

BRIDGE(b_FlushEventsMatchingListFromQueue)
{
    struct evloop *l = evloop_for(A(c, 0));
    for (int k = 0; k < l->count;) {
        uint32_t event = queue_at(l, k);
        struct cevent *e = event_for(event);
        if (e && type_matches(A(c, 1), A(c, 2), e)) queue_drop(l, event);
        else ++k;
    }
    R32(c, noErr);
}

BRIDGE(b_FlushEventQueue)
{
    struct evloop *l = evloop_for(A(c, 0));
    while (l->count) queue_drop(l, queue_at(l, l->count - 1));
    R32(c, noErr);
}


static int remove_param(struct cevent *e, uint32_t name)
{
    for (int k = 0; k < e->nparams; ++k) {
        if (e->params[k].name != name) continue;
        free(e->params[k].bytes);
        memmove(e->params + k, e->params + k + 1, (size_t)(e->nparams - k - 1) * sizeof(*e->params));
        --e->nparams;
        return 1;
    }
    return 0;
}

static int secure_input;
static uint8_t kbd_last;

static uint16_t input_modifiers(void)
{
    ensure_input();
    uint16_t m = (uint16_t)(input.modifiers & 0xFF00);
    if (!(input.buttons & 1)) m |= btnState;
    return m;
}

static void put_record(uint8_t record[16], uint16_t what, uint32_t message, uint32_t when, double h, double v, uint16_t modifiers)
{
    int16_t where[2] = {(int16_t)lround(v), (int16_t)lround(h)};
    memcpy(record, &what, 2);
    memcpy(record + 2, &message, 4);
    memcpy(record + 6, &when, 4);
    memcpy(record + 10, where, 4);
    memcpy(record + 14, &modifiers, 2);
}

static uint32_t ticks_now(void) { return (uint32_t)(now_seconds() * 60); }

void carbon_classic_null(uint8_t record[16])
{
    ensure_input();
    put_record(record, nullEvent, 0, ticks_now(), input.h, input.v, input_modifiers());
}

static int event_char(struct cevent *e, uint8_t *ch, uint32_t *code)
{
    *ch = 0;
    *code = 0;
    struct cparam *p = find_param(e, kEventParamKeyMacCharCodes);
    if (p && p->size >= 1) *ch = p->bytes[0];
    else if (e->native) {
        NSString *characters = event_characters(e->native);
        if ([characters length]) {
            unichar u = [characters characterAtIndex:0];
            if (u < 0x80) *ch = (uint8_t)u;
            else {
                NSData *d = [characters dataUsingEncoding:NSMacOSRomanStringEncoding allowLossyConversion:YES];
                *ch = [d length] ? ((const uint8_t *)[d bytes])[0] : '?';
            }
        }
    }
    p = find_param(e, kEventParamKeyCode);
    if (p && p->size >= 4) memcpy(code, p->bytes, 4);
    else if (e->native && !is_mouse_type([e->native type])) *code = [e->native keyCode];
    return 1;
}

static int classic_convert(struct cevent *e, uint8_t record[16])
{
    ensure_input();
    uint16_t what = 0;
    uint32_t message = 0;
    double h = input.h, v = input.v;
    event_location(e, &h, &v);
    uint16_t state = input_modifiers();
    int found = 0;
    uint16_t keys = (uint16_t)(event_modifiers(e, &found) & 0xFF00);
    uint16_t modifiers = state & (uint16_t)~btnState;
    uint32_t window = 0;
    switch (e->cls) {
    case kEventClassMouse:
        if (event_button(e) == kEventMouseButtonSecondary) keys |= controlKey;
        if (e->kind == kEventMouseDown) {
            what = mouseDown;
            modifiers = keys;
        } else if (e->kind == kEventMouseUp) {
            what = mouseUp;
            modifiers = keys;
        } else if (e->kind == kEventMouseMoved || e->kind == kEventMouseDragged) {
            what = osEvt;
            message = (uint32_t)mouseMovedMessage << 24;
            modifiers = keys;
        }
        if (what == mouseDown || what == mouseUp) {
            struct cparam *button = find_param(e, kEventParamMouseButton);
            uint16_t which = kEventMouseButtonPrimary;
            if (button && button->size >= 2) memcpy(&which, button->bytes, 2);
            if (which == kEventMouseButtonSecondary) modifiers |= controlKey;
        }
        break;
    case kEventClassKeyboard: {
        if (e->kind == kEventRawKeyDown) what = keyDown;
        else if (e->kind == kEventRawKeyRepeat) what = autoKey;
        else if (e->kind == kEventRawKeyUp) what = keyUp;
        if (!what) break;
        uint8_t ch;
        uint32_t code;
        event_char(e, &ch, &code);
        message = (code & 0xFF) << 8 | ch;
        modifiers = keys;
        break;
    }
    case kEventClassWindow:
        param_window(e, &window);
        if (e->kind == kEventWindowUpdate) {
            what = updateEvt;
            message = window;
        } else if (e->kind == kEventWindowActivated || e->kind == kEventWindowDeactivated) {
            what = activateEvt;
            message = window;
            if (e->kind == kEventWindowActivated) modifiers |= activeFlag;
        } else if (e->kind == kEventWindowCursorChange) {
            what = osEvt;
            message = (uint32_t)mouseMovedMessage << 24;
        }
        break;
    case kEventClassApplication:
        if (e->kind == kEventAppActivated || e->kind == kEventAppDeactivated) {
            what = osEvt;
            message = (uint32_t)suspendResumeMessage << 24 | (e->kind == kEventAppActivated ? resumeFlag : 0);
        }
        break;
    case kEventClassAppleEvent:
        if (e->kind == kEventAppleEvent) {
            what = kHighLevelEvent;
            struct cparam *p = find_param(e, kEventParamAEEventClass);
            if (p && p->size >= 4) memcpy(&message, p->bytes, 4);
            uint32_t id = 0;
            p = find_param(e, kEventParamAEEventID);
            if (p && p->size >= 4) memcpy(&id, p->bytes, 4);
            v = (int16_t)(id & 0xFFFF);
            h = (int16_t)(id >> 16);
        }
        break;
    case kEventClassControl:
        if (e->kind == kEventControlTrack) {
            what = mouseDown;
            modifiers = keys;
        }
        break;
    }
    if (!what) {
        carbon_classic_null(record);
        return 0;
    }
    put_record(record, what, message, (uint32_t)(e->when * 60), h, v, modifiers);
    return 1;
}

static int mask_has(uint16_t mask, uint16_t what)
{
    if (what == kHighLevelEvent) return (mask & highLevelEventMask) != 0;
    return what < 16 && (mask & (1 << what)) != 0;
}

static int classic_wanted(struct cevent *e, const uint8_t record[16], uint16_t mask)
{
    uint16_t what;
    memcpy(&what, record, 2);
    return mask_has(mask, what);
}

int carbon_update_picture(struct cwindow *w);

static int high_level_waiting;

static int classic_take(uint16_t mask, uint8_t record[16], int remove)
{
    struct evloop *l = &main_events;
    for (int k = 0; k < l->count;) {
        uint32_t event = queue_at(l, k);
        struct cevent *e = event_for(event);
        if (!e) {
            ++k;
            continue;
        }
        if (!remove) {
            if (classic_convert(e, record) && classic_wanted(e, record, mask)) return 1;
            ++k;
            continue;
        }
        if (e->masked_out) {
            if (classic_convert(e, record) && classic_wanted(e, record, mask)) {
                if (e->cls == kEventClassAppleEvent) high_level_waiting = 1;
                queue_drop(l, event);
                return 1;
            }
            ++k;
            continue;
        }
        /* Out of the queue first: a handler can run a loop of its own, which must not find this event. */
        if (!queue_take(l, event)) continue;
        carbon_input_note_event(event);
        int32_t status = carbon_send(event, ensure_dispatcher(), 0);
        present();
        if (status != eventNotHandledErr) {
            carbon_event_release(event);
            k = 0;
            continue;
        }
        int converts = classic_convert(e, record), wanted = converts && classic_wanted(e, record, mask);
        if (wanted && e->cls == kEventClassAppleEvent) high_level_waiting = 1;
        e->masked_out = converts && !wanted && !(e->cls == kEventClassMouse && e->kind != kEventMouseDown && e->kind != kEventMouseUp);
        if (e->masked_out) queue_put_back(l, event, k);
        carbon_event_release(event);
        if (wanted) return 1;
        k = 0;
    }
    return 0;
}

static int point_in_region(uint32_t rgn, double h, double v)
{
    struct qrgn *r = wm_rgn_new();
    wm_rgn_read(rgn, r);
    int in = wm_rgn_contains(r, (int)floor(v), (int)floor(h));
    wm_rgn_free(r);
    return in;
}

static int wait_next_event(uint16_t mask, uint8_t record[16], double sleep, uint32_t mouse_rgn)
{
    ensure_dispatcher();
    double deadline = now_seconds() + sleep;
    pump_all(0);
    for (;;) {
        run_dispatch_hooks();
        if (classic_take(mask, record, 1)) return 1;
        if (carbon_pending_update()) continue;
        ensure_input();
        if (mouse_rgn && !point_in_region(mouse_rgn, input.h, input.v)) {
            put_record(record, osEvt, (uint32_t)mouseMovedMessage << 24, ticks_now(), input.h, input.v, input_modifiers());
            return 1;
        }
        double remaining = deadline - now_seconds();
        idle_menus();
        if (remaining <= 0) break;
        present();
        pump_all(remaining);
    }
    carbon_classic_null(record);
    return 0;
}

BRIDGE(b_WaitNextEvent)
{
    uint8_t record[16];
    int got = wait_next_event((uint16_t)A(c, 0), record, (double)A(c, 2) / 60.0, A(c, 3));
    if (A(c, 1)) memcpy(AP(c, 1), record, 16);
    R32(c, (uint32_t)got);
}

BRIDGE(b_GetNextEvent)
{
    uint8_t record[16];
    int got = wait_next_event((uint16_t)A(c, 0), record, 0, 0);
    if (A(c, 1)) memcpy(AP(c, 1), record, 16);
    R32(c, (uint32_t)got);
}

BRIDGE(b_EventAvail)
{
    uint8_t record[16];
    uint16_t mask = (uint16_t)A(c, 0);
    pump_all(0);
    int got = classic_take(mask, record, 0);
    if (!got && carbon_pending_update()) got = classic_take(mask, record, 0);
    if (!got) carbon_classic_null(record);
    if (A(c, 1)) memcpy(AP(c, 1), record, 16);
    R32(c, (uint32_t)got);
}

BRIDGE(b_PostEvent)
{
    uint16_t what = (uint16_t)A(c, 0);
    uint32_t message = A(c, 1);
    if (what != mouseDown && what != mouseUp && what != keyDown && what != keyUp && what != autoKey && what != diskEvt) {
        R32(c, (uint32_t)evtNotEnb);
        return;
    }
    if (what == diskEvt) {
        R32(c, noErr);
        return;
    }
    ensure_input();
    uint32_t event;
    if (what == mouseDown || what == mouseUp) {
        event = carbon_mouse_event(what == mouseDown ? kEventMouseDown : kEventMouseUp, input.h, input.v, 1, input.modifiers, 1);
    } else {
        uint8_t ch = (uint8_t)(message & 0xFF);
        uint16_t unicode = ch;
        event = carbon_key_event(what == keyDown ? kEventRawKeyDown : what == keyUp ? kEventRawKeyUp : kEventRawKeyRepeat, ch,
                                 (message >> 8) & 0xFF, input.modifiers, &unicode, ch < 0x80 ? 1 : 0);
    }
    carbon_event_post(event);
    carbon_event_release(event);
    R32(c, noErr);
}

static uint16_t classic_what(struct cevent *e)
{
    uint8_t record[16];
    if (!classic_convert(e, record)) return 0;
    uint16_t what;
    memcpy(&what, record, 2);
    return what;
}

static int flushable(uint16_t what) { return what == mouseDown || what == mouseUp || what == keyDown || what == keyUp || what == autoKey || what == diskEvt; }

BRIDGE(b_FlushEvents)
{
    uint16_t which = (uint16_t)A(c, 0), stop = (uint16_t)A(c, 1);
    for (int k = 0; k < main_events.count;) {
        uint32_t event = queue_at(&main_events, k);
        struct cevent *e = event_for(event);
        uint16_t what = e ? classic_what(e) : 0;
        if (what && mask_has(stop, what)) break;
        if (what && flushable(what) && mask_has(which, what)) queue_drop(&main_events, event);
        else ++k;
    }
}

BRIDGE(b_SetEventMask) {}

BRIDGE(b_IsCmdChar)
{
    uint32_t record = A(c, 0), translate = bridge_lookup("_KeyTranslate");
    uint16_t what = gr16(record), modifiers = gr16(record + 14);
    int result = 0;
    if ((what == keyDown || what == autoKey) && translate) {
        uint32_t state = gcalloc(1, 4);
        uint32_t args[3] = {0, ((gr32(record + 2) >> 8) & 0x7F) | (modifiers & 0xFF00 & ~cmdKey), state};
        uint32_t out = (uint32_t)cpu_call(translate, args, 3);
        gfree(state);
        result = tolower((int)(out & 0xFF)) == tolower((int)(A(c, 1) & 0xFF));
    }
    R32(c, (uint32_t)result);
}

BRIDGE(b_IsEventInMask)
{
    struct cevent *e = event_for(A(c, 0));
    uint8_t record[16];
    R32(c, e && classic_convert(e, record) && mask_has((uint16_t)A(c, 1), classic_what(e)));
}

BRIDGE(b_GetLastUserEventTime)
{
    ensure_input();
    RD(c, input.last_user_event);
}

static int user_cancel(struct cevent *e)
{
    if (!e || e->cls != kEventClassKeyboard || e->kind != kEventRawKeyDown) return 0;
    uint8_t ch;
    uint32_t code;
    event_char(e, &ch, &code);
    uint32_t m = event_modifiers(e, NULL);
    return ch == 0x1B || (ch == '.' && (m & cmdKey));
}

BRIDGE(b_IsUserCancelEventRef) { R32(c, user_cancel(event_for(A(c, 0)))); }

int carbon_queue_cancel(int remove)
{
    for (int k = 0; k < main_events.count; ++k) {
        if (!user_cancel(event_for(queue_at(&main_events, k)))) continue;
        if (remove) {
            for (int j = k; j >= 0; --j) {
                uint32_t event = queue_at(&main_events, j);
                struct cevent *x = event_for(event);
                if (j == k || (x && (x->cls == kEventClassMouse || x->cls == kEventClassKeyboard)))
                    queue_drop(&main_events, event);
            }
        }
        return 1;
    }
    return 0;
}

BRIDGE(b_CheckEventQueueForUserCancel)
{
    pump_all(0);
    R32(c, (uint32_t)carbon_queue_cancel(1));
}

BRIDGE(b_ProcessHICommand)
{
    uint8_t command[14];
    if (!A(c, 0)) {
        R32(c, (uint32_t)eventNotHandledErr);
        return;
    }
    memcpy(command, AP(c, 0), 14);
    uint32_t attributes, menu;
    memcpy(&attributes, command, 4);
    memcpy(&menu, command + 8, 4);
    uint32_t event = carbon_event_create(kEventClassCommand, kEventCommandProcess, nil);
    carbon_event_set_param(event, kEventParamDirectObject, typeHICommand, 14, command);
    uint32_t target = (attributes & kHICommandFromMenu) && menu ? carbon_target_for_object(menu) : ensure_focus_target();
    int32_t status = carbon_send(event, target, 0);
    carbon_event_release(event);
    R32(c, (uint32_t)status);
}

BRIDGE(b_IsMouseCoalescingEnabled) { R32(c, (uint32_t)coalescing); }

BRIDGE(b_SetMouseCoalescingEnabled)
{
    if (A(c, 1)) gw8(A(c, 1), (uint8_t)coalescing);
    coalescing = (uint8_t)A(c, 0) != 0;
    R32(c, noErr);
}

BRIDGE(b_AcquireFirstMatchingEventInQueue)
{
    R32(c, find_matching(evloop_for(A(c, 0)), A(c, 1), A(c, 2), 0));
}

static int comparator_accepts(uint32_t comparator, uint32_t event, uint32_t data)
{
    uint32_t args[2] = {event, data};
    return (uint8_t)cpu_call(comparator, args, 2) != 0;
}

BRIDGE(b_FindSpecificEventInQueue)
{
    struct evloop *l = evloop_for(A(c, 0));
    for (int k = 0; k < l->count; ++k) {
        uint32_t event = queue_at(l, k);
        if (event && comparator_accepts(A(c, 1), event, A(c, 2))) {
            R32(c, event);
            return;
        }
    }
    R32(c, 0);
}

BRIDGE(b_FlushSpecificEventsFromQueue)
{
    struct evloop *l = evloop_for(A(c, 0));
    for (int k = 0; k < l->count;) {
        uint32_t event = queue_at(l, k);
        if (event && comparator_accepts(A(c, 1), event, A(c, 2))) {
            queue_drop(l, event);
            k = 0;
        } else {
            ++k;
        }
    }
    R32(c, noErr);
}

BRIDGE(b_CopyEventAs)
{
    struct cevent *source = event_for(A(c, 1));
    R32(c, source ? copy_event(source, A(c, 2), A(c, 3)) : 0);
}

BRIDGE(b_RemoveEventParameter)
{
    struct cevent *e = event_for(A(c, 0));
    if (!e) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    remove_param(e, A(c, 1));
    R32(c, noErr);
}

BRIDGE(b_GetCurrentEvent) { R32(c, current_user_event); }

void carbon_window_structure_origin(struct cwindow *w, double *left, double *top);
uint32_t carbon_view_window_origin(uint32_t view, double *left, double *top);

BRIDGE(b_HIGetMousePosition)
{
    uint32_t space = A(c, 0), object = A(c, 1);
    double h, v;
    carbon_live_mouse(&h, &v);
    s32_mouse_read(S32_MOUSE_PLACE, h, v);
    int ok = 1;
    if (space == kHICoordSpaceWindow) {
        struct cwindow *w = carbon_window(object);
        if (w) {
            double left, top;
            carbon_window_structure_origin(w, &left, &top);
            h -= left;
            v -= top;
        } else ok = 0;
    } else if (space == kHICoordSpaceView) {
        double left, top;
        if (carbon_view_window_origin(object, &left, &top)) {
            h -= left;
            v -= top;
        } else ok = 0;
    } else if (space != kHICoordSpaceScreenPixel && space != kHICoordSpace72DPIGlobal) {
        ok = 0;
    }
    float p[2] = {ok ? (float)h : 0, ok ? (float)v : 0};
    if (A(c, 2)) memcpy(AP(c, 2), p, 8);
    R32(c, A(c, 2));
}

BRIDGE(b_CopyEventCGEvent)
{
    struct cevent *e = event_for(A(c, 0));
    CGEventRef cg = e && e->native ? [e->native CGEvent] : NULL;
    R32(c, cg ? s32_cf_to_guest(CFRetain(cg)) : 0);
}

BRIDGE(b_CreateEventWithCGEvent)
{
    CGEventRef cg = (CGEventRef)s32_cf_from_guest(A(c, 1));
    if (A(c, 3)) gw32(A(c, 3), 0);
    NSEvent *ns = cg ? [NSEvent eventWithCGEvent:cg] : nil;
    uint32_t kind = 0, cls = ns ? event_class_for_native(ns, &kind) : 0;
    if (!cls) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint32_t event = carbon_event_create(cls, kind, ns);
    struct cevent *e = event_for(event);
    e->attributes = A(c, 2);
    if (A(c, 3)) gw32(A(c, 3), event);
    R32(c, noErr);
}

BRIDGE(b_KeyScript) { (void)c; }
BRIDGE(b_LMGetKbdLast) { R32(c, kbd_last); }
BRIDGE(b_LMSetKbdLast) { kbd_last = (uint8_t)A(c, 0); }
static uint8_t keyboard_type = 40;
BRIDGE(b_LMGetKbdType) { R32(c, keyboard_type); }
BRIDGE(b_LMSetKbdType) { keyboard_type = (uint8_t)A(c, 0); }
static uint32_t ticks(double seconds) { return (uint32_t)fmax(1, fmin(255, lround(seconds * 60))); }
BRIDGE(b_LMGetKeyThresh) { R32(c, ticks([NSEvent keyRepeatDelay])); }
BRIDGE(b_LMSetKeyThresh) { (void)c; }
BRIDGE(b_LMGetKeyRepThresh) { R32(c, ticks([NSEvent keyRepeatInterval])); }
BRIDGE(b_LMSetKeyRepThresh) { (void)c; }
BRIDGE(b_EnableSecureEventInput)
{
    ++secure_input;
    R32(c, noErr);
}
BRIDGE(b_DisableSecureEventInput)
{
    R32(c, secure_input > 0 ? noErr : (uint32_t)paramErr);
    if (secure_input > 0) --secure_input;
}
BRIDGE(b_IsSecureEventInputEnabled) { R32(c, secure_input > 0); }


int carbon_track_next(int assume_pressed, double timeout, int keep_up, int watch_keys, struct track_event *out)
{
    ensure_input();
    double deadline = timeout < 0 ? INFINITY : now_seconds() + timeout;
    uint32_t start_modifiers = input.modifiers;
    memset(out, 0, sizeof(*out));
    for (;;) {
        for (int k = 0; k < main_events.count; ++k) {
            uint32_t event = queue_at(&main_events, k);
            struct cevent *e = event_for(event);
            if (!e) continue;
            if (watch_keys && user_cancel(e)) {
                carbon_input_note_event(event);
                queue_drop(&main_events, event);
                out->kind = TRACK_CANCEL;
                out->h = input.h;
                out->v = input.v;
                out->modifiers = input.modifiers;
                return out->kind;
            }
            if (watch_keys && e->cls == kEventClassKeyboard && e->kind == kEventRawKeyModifiersChanged) {
                carbon_input_note_event(event);
                queue_drop(&main_events, event);
                if (input.modifiers != start_modifiers) {
                    out->kind = TRACK_MODIFIERS;
                    out->h = input.h;
                    out->v = input.v;
                    out->modifiers = input.modifiers;
                    return out->kind;
                }
                k = -1;
                continue;
            }
            if (e->cls != kEventClassMouse || (e->kind != kEventMouseDown && e->kind != kEventMouseUp &&
                                               e->kind != kEventMouseMoved && e->kind != kEventMouseDragged))
                continue;
            int up = e->kind == kEventMouseUp;
            if (up && keep_up) {
                double h = input.h, v = input.v;
                event_location(e, &h, &v);
                out->kind = TRACK_UP;
                out->h = h;
                out->v = v;
                out->modifiers = event_modifiers(e, NULL);
                return out->kind;
            }
            queue_take(&main_events, event);
            carbon_input_note_event(event);
            out->kind = e->kind == kEventMouseDown ? TRACK_DOWN : up ? TRACK_UP : e->kind == kEventMouseMoved ? TRACK_MOVED : TRACK_DRAGGED;
            out->h = input.h;
            out->v = input.v;
            out->modifiers = input.modifiers;
            carbon_event_release(event);
            return out->kind;
        }
        if (assume_pressed && !(input.buttons & 1)) {
            out->kind = TRACK_RELEASED;
            out->h = input.h;
            out->v = input.v;
            out->modifiers = input.modifiers;
            return out->kind;
        }
        double remaining = deadline - now_seconds();
        if (remaining <= 0) {
            out->kind = TRACK_TIMEOUT;
            out->h = input.h;
            out->v = input.v;
            out->modifiers = input.modifiers;
            return out->kind;
        }
        present();
        pump_one(remaining < 0.05 ? remaining : 0.05);
    }
}

BRIDGE(b_ConvertEventRefToEventRecord)
{
    struct cevent *e = event_for(A(c, 0));
    uint8_t record[16];
    int converted = 0;
    if (e) converted = classic_convert(e, record);
    else carbon_classic_null(record);
    if (A(c, 1)) memcpy(AP(c, 1), record, 16);
    R32(c, (uint32_t)converted);
}

static void idle_timer_fired(struct ctimer *t)
{
    double wait = input.last_user_event > 0 ? input.last_user_event + t->delay - now_seconds() : 0;
    uint32_t message = t->idling ? kEventLoopIdleTimerIdling : kEventLoopIdleTimerStarted;
    if (t->idling && t->interrupted) {
        message = kEventLoopIdleTimerStopped;
        if (wait < 0) wait = 0;
    } else if (wait > 0) {
        CFRunLoopTimerSetNextFireDate(t->timer, CFAbsoluteTimeGetCurrent() + wait);
        return;
    } else {
        wait = t->interval > 0 ? t->interval : 1e10;
    }
    t->idling = message != kEventLoopIdleTimerStopped;
    t->interrupted = 0;
    CFRunLoopTimerSetNextFireDate(t->timer, CFAbsoluteTimeGetCurrent() + wait);
    uint32_t args[3] = {t->ref, message, t->user};
    cpu_call(t->proc, args, 3);
}

static void timer_fired(CFRunLoopTimerRef timer, void *info)
{
    (void)timer;
    struct ctimer *t = info;
    if (t->idle) {
        idle_timer_fired(t);
        return;
    }
    uint32_t args[2] = {t->ref, t->user};
    cpu_call(t->proc, args, 2);
    if (this_evloop() != &main_events) present_from_main();
}

static CFAbsoluteTime fire_date(double delay)
{
    return delay < 0 ? CFAbsoluteTimeGetCurrent() + 1e10 : CFAbsoluteTimeGetCurrent() + delay;
}

static const void *retain_timer(const void *info)
{
    __atomic_add_fetch(&((struct ctimer *)(uintptr_t)info)->refs, 1, __ATOMIC_RELAXED);
    return info;
}

/* A program may remove a timer again that is gone: Scrabble does so four times a second, after a second change to or from full
   screen. So a new timer does not get the reference of one that went a moment ago. */
static void release_timer(const void *info)
{
    static struct ctimer *gone[1024];
    static unsigned at;
    struct ctimer *t = (struct ctimer *)(uintptr_t)info;
    if (__atomic_sub_fetch(&t->refs, 1, __ATOMIC_ACQ_REL)) return;
    CFRelease(t->timer);
    pthread_mutex_lock(&timers_lock);
    struct ctimer *old = gone[at];
    gone[at] = t;
    at = (at + 1) % (sizeof(gone) / sizeof(gone[0]));
    pthread_mutex_unlock(&timers_lock);
    if (!old) return;
    handle_drop(old->ref);
    free(old);
}

/* Taken out of the list, or retained */
static struct ctimer *timer_for(uint32_t ref, int take)
{
    pthread_mutex_lock(&timers_lock);
    struct ctimer **k = &timers;
    while (*k && (*k)->ref != ref) k = &(*k)->next;
    struct ctimer *t = *k;
    if (t && take) *k = t->next;
    else if (t) retain_timer(t);
    pthread_mutex_unlock(&timers_lock);
    return t;
}

static void install_timer(struct gcall *c, uint32_t loop, double delay, double interval, uint32_t proc, uint32_t user, uint32_t out,
                          int idle)
{
    struct ctimer *t = calloc(1, sizeof(*t));
    t->idle = idle;
    t->delay = delay;
    t->interval = interval;
    t->refs = 1;
    t->proc = proc;
    t->user = user;
    t->ref = handle_for_opaque(t);
    CFRunLoopTimerContext context = {0, t, retain_timer, release_timer, NULL};
    t->timer = CFRunLoopTimerCreate(NULL, fire_date(delay), interval > 0 ? interval : 1e10, 0, 0, timer_fired, &context);
    pthread_mutex_lock(&timers_lock);
    t->next = timers;
    timers = t;
    if (idle) __atomic_add_fetch(&idle_timers, 1, __ATOMIC_RELAXED);
    pthread_mutex_unlock(&timers_lock);
    if (out) gw32(out, t->ref);
    s32_debug("carbon: %stimer %08x every %gs after %gs calls 0x%08x", idle ? "idle " : "", t->ref, interval, delay, proc);
    CFRunLoopRef on = copy_run_loop(idle ? 0 : loop);
    CFRunLoopAddTimer(on, t->timer, kCFRunLoopCommonModes);
    CFRelease(on);
    R32(c, noErr);
}

BRIDGE(b_InstallEventLoopTimer)
{
    install_timer(c, A(c, 0), AD(c, 1), AD(c, 3), A(c, 5), A(c, 6), A(c, 7), 0);
}

BRIDGE(b_InstallEventLoopIdleTimer)
{
    install_timer(c, A(c, 0), AD(c, 1), AD(c, 3), A(c, 5), A(c, 6), A(c, 7), 1);
}

BRIDGE(b_RemoveEventLoopTimer)
{
    struct ctimer *t = timer_for(A(c, 0), 1);
    if (!t) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (t->idle) __atomic_sub_fetch(&idle_timers, 1, __ATOMIC_RELAXED);
    CFRunLoopTimerInvalidate(t->timer);
    release_timer(t);
    R32(c, noErr);
}

BRIDGE(b_SetEventLoopTimerNextFireTime)
{
    struct ctimer *t = timer_for(A(c, 0), 0);
    if (!t) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    CFRunLoopTimerSetNextFireDate(t->timer, fire_date(AD(c, 1)));
    release_timer(t);
    R32(c, noErr);
}

BRIDGE(b_AEInstallEventHandler)
{
    for (int k = 0; k < ae_handler_count; ++k) {
        if (ae_handlers[k].event_class == A(c, 0) && ae_handlers[k].event_id == A(c, 1)) {
            ae_handlers[k].proc = A(c, 2);
            ae_handlers[k].refcon = A(c, 3);
            R32(c, noErr);
            return;
        }
    }
    if (ae_handler_count < 64) {
        ae_handlers[ae_handler_count++] = (struct ae_handler){A(c, 0), A(c, 1), A(c, 2), A(c, 3)};
    }
    R32(c, noErr);
}

BRIDGE(b_AERemoveEventHandler)
{
    for (int k = 0; k < ae_handler_count; ++k) {
        if (ae_handlers[k].event_class == A(c, 0) && ae_handlers[k].event_id == A(c, 1)) {
            ae_handlers[k] = ae_handlers[--ae_handler_count];
            break;
        }
    }
    R32(c, noErr);
}

BRIDGE(b_AEProcessAppleEvent)
{
    uint32_t record = A(c, 0);
    if (!record || gr16(record) != kHighLevelEvent) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (!high_level_waiting) {
        R32(c, (uint32_t)noOutstandingHLE);
        return;
    }
    high_level_waiting = 0;
    uint32_t id = gr32(record + 10);
    R32(c, (uint32_t)ae_process(gr32(record + 2), id, kAELocalProcess));
}

BRIDGE(b_AEProcessEvent)
{
    struct cevent *e = event_for(A(c, 0));
    if (!e || e->cls != kEventClassAppleEvent || e->kind != kEventAppleEvent) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    R32(c, (uint32_t)ae_process_carbon(e));
}

BRIDGE(b_AESend)
{
    struct ae_record *r = ae_record_of(A(c, 0));
    uint32_t reply = A(c, 1), mode = A(c, 2);
    if (reply) {
        gw32(reply, typeNull);
        gw32(reply + 4, 0);
    }
    if (!r || r->reply) {
        R32(c, (uint32_t)connectionInvalid);
        return;
    }
    int32_t timeout = (int32_t)A(c, 4);
    r->send_mode = mode;
    r->timeout = timeout == kAEDefaultTimeout ? 7200 : timeout == kNoTimeOut ? INT32_MAX : timeout;
    r->sent = 1;
    int target = ae_target(r);
    if (target == AE_TARGET_NONE) {
        R32(c, (uint32_t)errAEDescNotFound);
        return;
    }
    if (target == AE_TARGET_OTHER) {
        R32(c, (uint32_t)ae_send_out(A(c, 0), reply, (int32_t)mode, timeout));
        return;
    }
    int direct = target == AE_TARGET_CURRENT;
    r->source = direct ? kAEDirectCall : kAESameProcess;
    int keep = reply && (direct || (mode & 3) == kAEWaitReply);
    uint32_t answer = keep ? reply : gcalloc(1, 8);
    ae_new(answer, kCoreEventClass, kAEAnswer, 1);
    int32_t status = ae_dispatch(A(c, 0), answer);
    r = ae_record_of(A(c, 0));
    if (r && r->suspended) status = errAETimeout;
    struct ae_record *made = ae_record_of(answer);
    if (made && direct) made->status = 0;
    if (!keep) {
        ae_dispose(answer);
        gfree(answer);
    }
    R32(c, (uint32_t)(direct ? status : noErr));
}

BRIDGE(b_AEResetTimer)
{
    struct ae_record *r = ae_record_of(A(c, 0));
    R32(c, r && r->reply && !r->host ? (uint32_t)procNotFound : noErr);
}

BRIDGE(b_AEGetInteractionAllowed)
{
    if (A(c, 0)) gw8(A(c, 0), (uint8_t)ae_level);
    R32(c, noErr);
}

BRIDGE(b_AESetInteractionAllowed)
{
    int8_t level = (int8_t)A(c, 0);
    if (level < 0 || level > 2) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    ae_level = level;
    R32(c, noErr);
}

BRIDGE(b_AEInteractWithUser)
{
    struct ae_record *r = ae_current[0] == typeAppleEvent ? ae_record_for_handle(ae_current[1]) : NULL;
    if (r && r->source != kAEDirectCall && (r->send_mode & 0x30) == kAENeverInteract) {
        R32(c, (uint32_t)errAENoUserInteraction);
        return;
    }
    if (!s32_headless()) [NSApp activateIgnoringOtherApps:YES];
    R32(c, noErr);
}

BRIDGE(b_AEGetTheCurrentEvent)
{
    if (A(c, 0)) {
        gw32(A(c, 0), ae_current[0]);
        gw32(A(c, 0) + 4, ae_current[1]);
    }
    R32(c, A(c, 0) ? noErr : (uint32_t)paramErr);
}

BRIDGE(b_AESetTheCurrentEvent)
{
    if (!A(c, 0)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    ae_current[0] = gr32(A(c, 0));
    ae_current[1] = gr32(A(c, 0) + 4);
    R32(c, noErr);
}

BRIDGE(b_AESuspendTheCurrentEvent)
{
    struct ae_record *r = ae_record_of(A(c, 0));
    if (r) r->suspended = 1;
    R32(c, A(c, 0) ? noErr : (uint32_t)paramErr);
}

BRIDGE(b_AEResumeTheCurrentEvent)
{
    uint32_t event = A(c, 0), reply = A(c, 1), dispatcher = A(c, 2);
    struct ae_record *r = ae_record_of(event);
    if (!event) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (r) r->suspended = 0;
    if (dispatcher == AE_USE_STANDARD_DISPATCH) {
        ae_dispatch(event, reply);
    } else if (dispatcher) {
        int32_t status = ae_call(dispatcher, A(c, 3), event, reply);
        struct ae_record *answer = ae_record_of(reply);
        if (answer) answer->status = status;
    }
    r = ae_record_of(event);
    if (r && r->dispatcher_owned && !r->suspended) ae_free(r);
    R32(c, noErr);
}

static uint32_t event_monitor;

BRIDGE(b_DebugSetEventTraceEnabled) { trace_enabled = (uint8_t)A(c, 0) != 0; }

BRIDGE(b_DebugTraceEvent)
{
    uint32_t cls = A(c, 0), kind = A(c, 1);
    int on = (uint8_t)A(c, 2) != 0;
    for (int k = 0; k < ntraced; ++k) {
        if (traced[k][0] != cls || traced[k][1] != kind) continue;
        if (!on) memmove(traced + k, traced + k + 1, (size_t)(--ntraced - k) * sizeof(*traced));
        return;
    }
    if (!on) return;
    traced = realloc(traced, (size_t)(ntraced + 1) * sizeof(*traced));
    traced[ntraced][0] = cls;
    traced[ntraced][1] = kind;
    ++ntraced;
}

BRIDGE(b_DebugTraceEventByName)
{
    if (!A(c, 0)) return;
    const char *name = (const char *)AP(c, 0);
    int on = (uint8_t)A(c, 1) != 0;
    for (int k = 0; k < ntraced_names; ++k) {
        if (strcmp(traced_names[k], name)) continue;
        if (!on) {
            free(traced_names[k]);
            memmove(traced_names + k, traced_names + k + 1, (size_t)(--ntraced_names - k) * sizeof(*traced_names));
        }
        return;
    }
    if (!on) return;
    traced_names = realloc(traced_names, (size_t)(ntraced_names + 1) * sizeof(*traced_names));
    traced_names[ntraced_names++] = strdup(name);
}

BRIDGE(b_DebugPrintTracedEvents)
{
    char cls[5];
    fprintf(stderr, "event tracing %s\n", trace_enabled ? "enabled" : "disabled");
    for (int k = 0; k < ntraced; ++k) fprintf(stderr, "  %s/%u\n", fourcc(traced[k][0], cls), traced[k][1]);
    for (int k = 0; k < ntraced_names; ++k) fprintf(stderr, "  %s\n", traced_names[k]);
}

static void describe_event(uint32_t event)
{
    struct cevent *e = event_for(event);
    char a[5], b[5];
    if (!e) {
        fprintf(stderr, "event %08x: not an event\n", event);
        return;
    }
    fprintf(stderr, "event %08x %s/%u time %.3f refs %d attributes %#x%s\n", event, fourcc(e->cls, a), e->kind, e->when, e->refs,
            e->attributes, e->queued ? " queued" : "");
    for (int k = 0; k < e->nparams; ++k)
        fprintf(stderr, "  param %s type %s size %u\n", fourcc(e->params[k].name, a), fourcc(e->params[k].type, b), e->params[k].size);
}

BRIDGE(b_DebugPrintEvent) { describe_event(A(c, 0)); }

BRIDGE(b_DebugPrintMainEventQueue)
{
    fprintf(stderr, "main event queue: %d events\n", main_events.count);
    for (int k = 0; k < main_events.count; ++k) describe_event(queue_at(&main_events, k));
}

BRIDGE(b_GetEventMonitorTarget)
{
    if (!event_monitor) event_monitor = carbon_target_new(0, 0);
    R32(c, event_monitor);
}

BRIDGE(b_GetCurrentKeyModifiers) { R32(c, carbon_live_modifiers()); }

BRIDGE(b_GetCurrentEventKeyModifiers)
{
    ensure_input();
    R32(c, input.modifiers);
}

BRIDGE(b_GetCurrentEventButtonState)
{
    ensure_input();
    R32(c, input.buttons);
}

BRIDGE(b_GetCurrentButtonState) { R32(c, carbon_live_buttons()); }
BRIDGE(b_Button)
{
    s32_picture_due(0);
    R32(c, carbon_live_buttons() & 1);
}

void carbon_queue_remove_event(uint32_t event, int note)
{
    if (!queue_take(&main_events, event)) return;
    if (note) carbon_input_note_event(event);
    carbon_event_release(event);
}

int carbon_queue_has_mouse_up(int remove)
{
    for (int k = 0; k < main_events.count; ++k) {
        uint32_t event = queue_at(&main_events, k);
        struct cevent *e = event_for(event);
        if (!e || e->cls != kEventClassMouse || e->kind != kEventMouseUp) continue;
        if (remove && queue_take(&main_events, event)) {
            carbon_input_note_event(event);
            carbon_event_release(event);
        }
        return 1;
    }
    return 0;
}

BRIDGE(b_StillDown)
{
    s32_picture_due(0);
    ensure_input();
    R32(c, (input.buttons & carbon_live_buttons() & 1) && !carbon_queue_has_mouse_up(0));
}

BRIDGE(b_WaitMouseUp)
{
    s32_picture_due(0);
    ensure_input();
    if (!(input.buttons & 1)) {
        R32(c, 0);
        return;
    }
    if (!(carbon_live_buttons() & 1) && !carbon_queue_has_mouse_up(0)) pump_one(0);
    R32(c, !carbon_queue_has_mouse_up(1) && (carbon_live_buttons() & 1));
}

BRIDGE(b_GetGlobalMouse)
{
    double h, v;
    s32_picture_due(0);
    carbon_live_mouse(&h, &v);
    s32_mouse_read(S32_MOUSE_PLACE, h, v);
    if (A(c, 0)) {
        gw16(A(c, 0), (uint16_t)(int16_t)lround(v));
        gw16(A(c, 0) + 2, (uint16_t)(int16_t)lround(h));
    }
}

void carbon_live_keys(uint8_t keys[16])
{
    struct live_input now;
    if (!s32_input_held(&now)) {
        ensure_input();
        static int works;
        memset(now.keys, 0, sizeof(now.keys));
        for (uint32_t k = 0; k < 128; ++k) {
            if (!CGEventSourceKeyState(kCGEventSourceStateCombinedSessionState, (CGKeyCode)k)) continue;
            now.keys[k >> 3] |= (uint8_t)(1u << (k & 7));
            works = 1;
        }
        uint8_t noted[16];
        memcpy(noted, input.keys, sizeof(noted));
        set_modifier_keys(carbon_live_modifiers());
        for (int k = 0; k < 16; ++k) now.keys[k] |= works && k != 6 && k != 7 ? 0 : input.keys[k];
        memcpy(input.keys, noted, sizeof(noted));
    }
    memcpy(keys, now.keys, sizeof(now.keys));
}

BRIDGE(b_GetKeys)
{
    uint8_t keys[16];
    s32_picture_due(0);
    carbon_live_keys(keys);
    if (A(c, 0)) memcpy(AP(c, 0), keys, sizeof(keys));
}

BRIDGE(b_RegisterEventHotKey)
{
    if (!A(c, 6) || !target_for(A(c, 4))) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    for (struct hot_key *k = hot_keys; k; k = k->next) {
        if (k->code != A(c, 0) || k->modifiers != A(c, 1)) continue;
        R32(c, (uint32_t)eventHotKeyExistsErr);
        return;
    }
    struct hot_key *k = calloc(1, sizeof(*k));
    k->code = A(c, 0);
    k->modifiers = A(c, 1);
    k->id = (EventHotKeyID){A(c, 2), A(c, 3)};
    k->target = A(c, 4);
    k->next = hot_keys;
    hot_keys = k;
    gw32(A(c, 6), handle_for_opaque(k));
    R32(c, noErr);
}

BRIDGE(b_UnregisterEventHotKey)
{
    struct hot_key **link = &hot_keys, *found = handle_is(A(c, 0)) ? handle_host(A(c, 0)) : NULL;
    while (*link && *link != found) link = &(*link)->next;
    if (!found || !*link) {
        R32(c, (uint32_t)(A(c, 0) ? eventHotKeyInvalidErr : paramErr));
        return;
    }
    *link = found->next;
    handle_drop(A(c, 0));
    free(found);
    R32(c, noErr);
}

/* Each region's language in its own words and its own Mac text encoding, by region code. */
static const char *const region_languages[] = {
    "English", "Fran\x8d" "ais", "English", "Deutsch", "Italiano", "Nederlands", "Vlaams", "Svenska",
    "Espa\x96ol", "Dansk", "Portugu\x90s", "Fran\x8d" "ais", "Norsk (Bokm\x8cl)", "\xf2\xe1\xf8\xe9\xfa",
    "\x93\xfa\x96{\x8c\xea", "English", "\xd9\xd1\xc8\xea", "Suomi", "Fran\x8d" "ais", "Deutsch",
    "\xb6\xec\xec\xe8\xee\xe9\xeb\xde", "\xeaslenskt", "[Maltese]", "\xb6\xec\xec\xe8\xee\xe9\xeb\xde",
    "T\x9frk\x8d" "e", "Hrvatski", "Nederlands", "Vlaams", "[Canada]", "[Canada]", "Portugu\x90s",
    "Norsk (Bokm\x8cl)", "Dansk", "\xd8\xdb\xc6\xe8\xc4\xdc", "[Urdu]", "T\x9frk\x8d" "e", "Italiano",
    "English", NULL, "Rom\x89neasc\xbe", "\xb6\xec\xec\xe8\xee\xe9\xeb\xde", "Lietuvi\xe4kai", "Polski",
    "Magyarul", "Eesti", "Latviski", "[Sami]", "F\xbfroyskt", "\xe1\xc7\xd1\xd3\xea",
    "\x90\xf3\xf1\xf1\xea\xe8\xe9", "Gaeilge", "\xc7\xd1\xb1\xdb", "\xba\xba\xd3\xef", "\xa4\xa4\xa4\xe5",
    "\xc0\xd2\xc9\xd2\xe4\xb7\xc2", "[Non-Roman base]", "\x89" "esk\x87", "Slov\x87k", "[East Asia base]",
    "Magyarul", "[Bengali]", "\x81\xe5\xeb\xe0\xf0\xf3\xf1", "\x93\xea\xf0\xe0\xbb\xed\xf1\xfc\xea\xe8\xe9",
    NULL, "\xb6\xec\xec\xe8\xee\xe9\xeb\xde", "[Serbian]", "Slovensko", "[Macedonian]", "Hrvatski", NULL,
    "Deutsch", "Portugu\x90s", "\x81\xfa\xeb\xe3\xe0\xf0\xf1\xea\xe8", "Catal\x88", "[Multilingual]",
    "[Scottish Gaelic]", "[Manx Gaelic]", "Brezhoneg", "[Inuktitut]", "Cymraeg", "[Canada]", "[Irish Gaelic]",
    "English", "[Dzongkha]", "[Armenian]", "[Georgian]", "Espa\x96ol", "Espa\x96ol", "[Tongan]", "Polski",
    "Catal\x88", "Fran\x8d" "ais", "Deutsch", "Espa\x96ol", "\xb5\xdd\xba\xcf\xda\xc2\xdc",
    "\xc8\xa2\xba\xda\xca\xdc", "[Urdu]", "[Vietnamese]", "Fran\x8d" "ais", "[Uzbek]", "[?\?]",
    "Norsk (Nynorsk)", "Afrikaans", "Esperanto", "\xcc\xcf\xda\xbe\xdc", "[Tibetan]",
    "\xc6\xe1\xc8\xda\xd1\xdc", "[Greenlandic]", "English",
};

BRIDGE(b_LocaleGetRegionLanguageName)
{
    uint32_t region = (uint16_t)A(c, 0), out = A(c, 1);
    const char *name = region < sizeof(region_languages) / sizeof(*region_languages) ? region_languages[region] : NULL;
    if (!name || !out) {
        R32(c, (uint32_t)(name ? paramErr : resNotFound));
        return;
    }
    size_t length = strlen(name);
    gw8(out, (uint8_t)length);
    memcpy(g2h(out + 1), name, length);
    R32(c, noErr);
}

static const struct bridge_def defs[] = {
    BFN("_WaitNextEvent", b_WaitNextEvent),
    BFN("_GetNextEvent", b_GetNextEvent),
    BFN("_EventAvail", b_EventAvail),
    BFN("_PostEvent", b_PostEvent),
    BFN("_FlushEvents", b_FlushEvents),
    BFN("_SetEventMask", b_SetEventMask),
    BFN("_IsCmdChar", b_IsCmdChar),
    BFN("_IsEventInMask", b_IsEventInMask),
    BFN("_GetLastUserEventTime", b_GetLastUserEventTime),
    BFN("_CheckEventQueueForUserCancel", b_CheckEventQueueForUserCancel),
    BFN("_IsUserCancelEventRef", b_IsUserCancelEventRef),
    BFN("_ProcessHICommand", b_ProcessHICommand),
    BFN("_IsMouseCoalescingEnabled", b_IsMouseCoalescingEnabled),
    BFN("_SetMouseCoalescingEnabled", b_SetMouseCoalescingEnabled),
    BFN("_AcquireFirstMatchingEventInQueue", b_AcquireFirstMatchingEventInQueue),
    BFN("_FindSpecificEventInQueue", b_FindSpecificEventInQueue),
    BFN("_FlushSpecificEventsFromQueue", b_FlushSpecificEventsFromQueue),
    BFN("_CopyEventAs", b_CopyEventAs),
    BFN("_RemoveEventParameter", b_RemoveEventParameter),
    BFN("_GetCurrentEvent", b_GetCurrentEvent),
    BFN("_HIGetMousePosition", b_HIGetMousePosition),
    BFN("_CopyEventCGEvent", b_CopyEventCGEvent),
    BFN("_CreateEventWithCGEvent", b_CreateEventWithCGEvent),
    BFN("_KeyScript", b_KeyScript),
    BFN("_LMGetKbdLast", b_LMGetKbdLast),
    BFN("_LMSetKbdLast", b_LMSetKbdLast),
    BFN("_LMGetKeyRepThresh", b_LMGetKeyRepThresh),
    BFN("_LMSetKeyRepThresh", b_LMSetKeyRepThresh),
    BFN("_LMGetKeyThresh", b_LMGetKeyThresh),
    BFN("_LMSetKeyThresh", b_LMSetKeyThresh),
    BFN("_LMGetKbdType", b_LMGetKbdType),
    BFN("_LMSetKbdType", b_LMSetKbdType),
    BFN("_IsSecureEventInputEnabled", b_IsSecureEventInputEnabled),
    BFN("_NewEventComparatorUPP", b_IdentityUPP),
    BFN("_DisposeEventComparatorUPP", b_DisposeUPP),
    BFN("_InvokeEventComparatorUPP", bridge_upp_invoke2),
    BFN("_InvokeEventHandlerUPP", bridge_upp_invoke3),
    BFN("_DisposeEventLoopIdleTimerUPP", b_DisposeUPP),
    BFN("_InvokeEventLoopIdleTimerUPP", bridge_upp_invoke3),
    BFN("_InvokeEventLoopTimerUPP", bridge_upp_invoke2),
    BFN("_ReceiveNextEvent", b_ReceiveNextEvent),
    BFN("_RunApplicationEventLoop", b_RunApplicationEventLoop),
    BFN("_QuitApplicationEventLoop", b_QuitApplicationEventLoop),
    BFN("_RunCurrentEventLoop", b_RunCurrentEventLoop),
    BFN("_QuitEventLoop", b_QuitEventLoop),
    BFN("_RunAppModalLoopForWindow", b_RunAppModalLoopForWindow),
    BFN("_QuitAppModalLoopForWindow", b_QuitAppModalLoopForWindow),
    BFN("_GetMainEventLoop", b_GetMainEventLoop),
    BFN("_GetCurrentEventLoop", b_GetCurrentEventLoop),
    BFN("_GetMainEventQueue", b_GetMainEventQueue),
    BFN("_GetCurrentEventQueue", b_GetCurrentEventQueue),
    BFN("_GetCFRunLoopFromEventLoop", b_GetCFRunLoopFromEventLoop),
    BFN("_GetApplicationEventTarget", b_GetApplicationEventTarget),
    BFN("_GetEventDispatcherTarget", b_GetEventDispatcherTarget),
    BFN("_GetUserFocusEventTarget", b_GetUserFocusEventTarget),
    BFN("_GetWindowEventTarget", b_GetWindowEventTarget),
    BFN("_GetControlEventTarget", b_GetControlEventTarget),
    BFN("_InstallEventHandler", b_InstallEventHandler),
    BFN("_RemoveEventHandler", b_RemoveEventHandler),
    BFN("_AddEventTypesToHandler", b_AddEventTypesToHandler),
    BFN("_RemoveEventTypesFromHandler", b_RemoveEventTypesFromHandler),
    BFN("_CallNextEventHandler", b_CallNextEventHandler),
    BFN("_SendEventToEventTarget", b_SendEventToEventTarget),
    BFN("_SendEventToEventTargetWithOptions", b_SendEventToEventTargetWithOptions),
    BFN("_InstallStandardEventHandler", b_InstallStandardEventHandler),
    BFN("_NewEventHandlerUPP", b_IdentityUPP),
    BFN("_NewEventLoopTimerUPP", b_IdentityUPP),
    BFN("_NewEventLoopIdleTimerUPP", b_IdentityUPP),
    BFN("_NewAEEventHandlerUPP", b_IdentityUPP),
    BFN("_NewNMUPP", b_IdentityUPP),
    BFN("_NewSndCallBackUPP", b_IdentityUPP),
    BFN("_NewSICompletionUPP", b_IdentityUPP),
    BFN("_NewOTNotifyUPP", b_IdentityUPP),
    BFN("_NewModalFilterUPP", b_IdentityUPP),
    BFN("_DisposeEventHandlerUPP", b_DisposeUPP),
    BFN("_DisposeEventLoopTimerUPP", b_DisposeUPP),
    BFN("_DisposeAEEventHandlerUPP", b_DisposeUPP),
    BFN("_CreateEvent", b_CreateEvent),
    BFN("_CopyEvent", b_CopyEvent),
    BFN("_RetainEvent", b_RetainEvent),
    BFN("_ReleaseEvent", b_ReleaseEvent),
    BFN("_GetEventRetainCount", b_GetEventRetainCount),
    BFN("_GetEventClass", b_GetEventClass),
    BFN("_GetEventKind", b_GetEventKind),
    BFN("_GetEventTime", b_GetEventTime),
    BFN("_SetEventTime", b_SetEventTime),
    BFN("_GetCurrentEventTime", b_GetCurrentEventTime),
    BFN("_SetEventParameter", b_SetEventParameter),
    BFN("_GetEventParameter", b_GetEventParameter),
    BFN("_PostEventToQueue", b_PostEventToQueue),
    BFN("_RemoveEventFromQueue", b_RemoveEventFromQueue),
    BFN("_IsEventInQueue", b_IsEventInQueue),
    BFN("_GetNumEventsInQueue", b_GetNumEventsInQueue),
    BFN("_FlushEventsMatchingListFromQueue", b_FlushEventsMatchingListFromQueue),
    BFN("_FlushEventQueue", b_FlushEventQueue),
    BFN("_ConvertEventRefToEventRecord", b_ConvertEventRefToEventRecord),
    BFN("_InstallEventLoopTimer", b_InstallEventLoopTimer),
    BFN("_InstallEventLoopIdleTimer", b_InstallEventLoopIdleTimer),
    BFN("_RemoveEventLoopTimer", b_RemoveEventLoopTimer),
    BFN("_SetEventLoopTimerNextFireTime", b_SetEventLoopTimerNextFireTime),
    BFN("_AEInstallEventHandler", b_AEInstallEventHandler),
    BFN("_AERemoveEventHandler", b_AERemoveEventHandler),
    BFN("_AEProcessAppleEvent", b_AEProcessAppleEvent),
    BFN("_AEProcessEvent", b_AEProcessEvent),
    BFN("_AESend", b_AESend),
    BFN("_AEResetTimer", b_AEResetTimer),
    BFN("_AEGetInteractionAllowed", b_AEGetInteractionAllowed),
    BFN("_AESetInteractionAllowed", b_AESetInteractionAllowed),
    BFN("_AEInteractWithUser", b_AEInteractWithUser),
    BFN("_AEGetTheCurrentEvent", b_AEGetTheCurrentEvent),
    BFN("_AESetTheCurrentEvent", b_AESetTheCurrentEvent),
    BFN("_AESuspendTheCurrentEvent", b_AESuspendTheCurrentEvent),
    BFN("_AEResumeTheCurrentEvent", b_AEResumeTheCurrentEvent),
    BFN("_GetEventMonitorTarget", b_GetEventMonitorTarget),
    BFN("_DebugSetEventTraceEnabled", b_DebugSetEventTraceEnabled),
    BFN("_DebugTraceEvent", b_DebugTraceEvent),
    BFN("_DebugTraceEventByName", b_DebugTraceEventByName),
    BFN("_DebugPrintTracedEvents", b_DebugPrintTracedEvents),
    BFN("_DebugPrintEvent", b_DebugPrintEvent),
    BFN("_DebugPrintEventQueue", b_DebugPrintMainEventQueue),
    BFN("_DebugPrintMainEventQueue", b_DebugPrintMainEventQueue),
    BFN("_GetCurrentKeyModifiers", b_GetCurrentKeyModifiers),
    BFN("_GetCurrentEventKeyModifiers", b_GetCurrentEventKeyModifiers),
    BFN("_GetCurrentEventButtonState", b_GetCurrentEventButtonState),
    BFN("_GetCurrentButtonState", b_GetCurrentButtonState),
    BFN("_Button", b_Button),
    BFN("_StillDown", b_StillDown),
    BFN("_WaitMouseUp", b_WaitMouseUp),
    BFN("_GetGlobalMouse", b_GetGlobalMouse),
    BFN("_GetKeys", b_GetKeys),
    BFN("_RegisterEventHotKey", b_RegisterEventHotKey),
    BFN("_UnregisterEventHotKey", b_UnregisterEventHotKey),
    BFN("_EnableSecureEventInput", b_EnableSecureEventInput),
    BFN("_DisableSecureEventInput", b_DisableSecureEventInput),
    BFN("_LocaleGetRegionLanguageName", b_LocaleGetRegionLanguageName),
};

void bridge_carbon_events_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
