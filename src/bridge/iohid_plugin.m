/* The HID plug-in interfaces of before Mac OS X 10.5 (IOHIDLibObsolete.h): tables of functions a program gets from
   IOCreatePlugInInterfaceForService, for the runtime's input devices (hid_pads.m) and for the host's IOHIDDevice. */
#pragma clang diagnostic ignored "-Wdeprecated-declarations"

#include <IOKit/IOKitLib.h>
#include <IOKit/OSMessageNotification.h>
#include <IOKit/hid/IOHIDLib.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <stdlib.h>

#include "bridge.h"
#include "cf.h"
#include "hid_pads.h"
#include "iokit.h"
#include "../log.h"

enum { NO_INTERFACE = (int32_t)0x80000004, SLOTS = 24, DEFAULT_DEPTH = 32, MAX_DEPTH = 4096 };

struct callout {
    uint32_t function, target, refcon;
};

struct scheduled {
    CFRunLoopSourceRef source;
    CFRunLoopRef loop;
    CFStringRef mode;
};

struct hook {
    struct iokit_target target;
    void *of;
};

/* A queue and a transaction keep their device: it stays when the program has released that. */
struct plugin {
    unsigned refs;
    uint32_t base, device; /* the two interfaces the program holds, 0 once it has released them */
    const void *pad;       /* one of the runtime's devices, or else */
    IOHIDDeviceRef host;
    CFArrayRef elements;
    int open;
    struct scheduled when;
    struct callout removal, report;
    struct hook gone, came;
    mach_port_t port;
    struct queue *queues;
    struct transaction *transactions;
    struct plugin *next;
};

struct hid_event {
    uint32_t type, cookie;
    int32_t value;
    uint64_t time;
};

struct queue {
    unsigned refs;
    uint32_t guest;
    struct plugin *owner;
    const void *pad;
    IOHIDQueueRef host;
    int created, started;
    uint32_t ncookies;
    uint32_t *cookies;
    struct scheduled when;
    struct callout callout;
    struct hook ready;
    mach_port_t port;
    struct queue *next;
};

struct transaction {
    unsigned refs;
    uint32_t guest;
    struct plugin *owner;
    const void *pad;
    IOHIDTransactionRef host;
    struct scheduled when;
    struct transaction *next;
};

static pthread_mutex_t lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
static struct plugin *plugins;

static struct plugin *plugin_at(uint32_t guest)
{
    for (struct plugin *p = plugins; p; p = p->next)
        if (guest && (p->base == guest || p->device == guest)) return p;
    return NULL;
}

static struct queue *queue_at(uint32_t guest)
{
    for (struct plugin *p = plugins; p; p = p->next)
        for (struct queue *q = p->queues; q; q = q->next)
            if (guest && q->guest == guest) return q;
    return NULL;
}

static struct transaction *transaction_at(uint32_t guest)
{
    for (struct plugin *p = plugins; p; p = p->next)
        for (struct transaction *t = p->transactions; t; t = t->next)
            if (guest && t->guest == guest) return t;
    return NULL;
}

static const void *element_for(struct plugin *p, uint32_t cookie)
{
    if (p->pad) return pad_element_with(p->pad, cookie);
    for (CFIndex k = 0; k < CFArrayGetCount(p->elements); ++k) {
        IOHIDElementRef e = (IOHIDElementRef)CFArrayGetValueAtIndex(p->elements, k);
        if ((uint32_t)IOHIDElementGetCookie(e) == cookie) return e;
    }
    return NULL;
}

static void call_out(struct callout to, IOReturn result, uint32_t sender)
{
    uint32_t args[4] = {to.target, (uint32_t)result, to.refcon, sender};
    if (to.function) cpu_call(to.function, args, 4);
}

static int holds(const struct queue *q, uint32_t cookie)
{
    for (uint32_t k = 0; k < q->ncookies; ++k)
        if (q->cookies[k] == cookie) return 1;
    return 0;
}

static void put_event(uint32_t at, struct hid_event e)
{
    if (!at) return;
    gw32(at, e.type);
    gw32(at + 4, e.cookie);
    gw32(at + 8, (uint32_t)e.value);
    gw64(at + 12, e.time ? s32_time_to_guest(e.time) : 0);
    gw32(at + 20, 0);
    gw32(at + 24, 0);
}

static struct hid_event event_of(IOHIDValueRef value)
{
    IOHIDElementRef e = IOHIDValueGetElement(value);
    return (struct hid_event){(uint32_t)IOHIDElementGetType(e), (uint32_t)IOHIDElementGetCookie(e),
                              IOHIDValueGetLength(value) <= 4 ? (int32_t)IOHIDValueGetIntegerValue(value) : 0, IOHIDValueGetTimeStamp(value)};
}

static struct hid_event event_of_pad(const void *value)
{
    const struct pad_element *e = pad_element_info(pad_value_element(value));
    return (struct hid_event){e->type, e->cookie, pad_value_integer(value), pad_value_time(value)};
}

static void schedule_device(void *info, CFRunLoopRef loop, CFStringRef mode)
{
    struct plugin *p = info;
    p->when.loop = loop;
    p->when.mode = mode;
    if (p->pad) pads_client_schedule(pad_device_client(p->pad), loop, mode, 1);
    else IOHIDDeviceScheduleWithRunLoop(p->host, loop, mode);
}

static void cancel_device(void *info, CFRunLoopRef loop, CFStringRef mode)
{
    struct plugin *p = info;
    p->when.loop = NULL;
    if (p->pad) pads_client_schedule(pad_device_client(p->pad), loop, mode, 0);
    else IOHIDDeviceUnscheduleFromRunLoop(p->host, loop, mode);
}

static void perform_nothing(void *info) { (void)info; }

static void schedule_made(struct queue *q, int on)
{
    if (!q->when.loop) return;
    if (q->pad) pads_client_schedule(pad_queue_of(q->pad), q->when.loop, q->when.mode, on);
    else if (q->host && on) IOHIDQueueScheduleWithRunLoop(q->host, q->when.loop, q->when.mode);
    else if (q->host) IOHIDQueueUnscheduleFromRunLoop(q->host, q->when.loop, q->when.mode);
}

static void schedule_queue(void *info, CFRunLoopRef loop, CFStringRef mode)
{
    struct queue *q = info;
    q->when.loop = loop;
    q->when.mode = mode;
    schedule_made(q, 1);
}

static void cancel_queue(void *info, CFRunLoopRef loop, CFStringRef mode)
{
    struct queue *q = info;
    (void)loop;
    (void)mode;
    schedule_made(q, 0);
    q->when.loop = NULL;
}

static void schedule_nothing(void *info, CFRunLoopRef loop, CFStringRef mode)
{
    (void)info;
    (void)loop;
    (void)mode;
}

/* Programs that wait for messages themselves only use this one to know that they should look. */
void iokit_post(mach_port_t port)
{
    mach_msg_header_t m = {.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_MAKE_SEND_ONCE, 0), .msgh_size = sizeof(m), .msgh_remote_port = port,
                           .msgh_id = kOSNotificationMessageID};
    if (mach_msg(&m, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof(m), 0, MACH_PORT_NULL, 0, MACH_PORT_NULL) != KERN_SUCCESS) mach_msg_destroy(&m);
}

static mach_port_t new_port(mach_port_t *port, struct pad_client *client)
{
    if (!*port && mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, port) == KERN_SUCCESS) {
        mach_port_limits_t limits = {1};
        mach_port_set_attributes(mach_task_self(), *port, MACH_PORT_LIMITS_INFO, (mach_port_info_t)&limits, MACH_PORT_LIMITS_INFO_COUNT);
    }
    if (client) pads_client_port(client, *port);
    return *port;
}

static void free_port(mach_port_t port)
{
    if (port) mach_port_mod_refs(mach_task_self(), port, MACH_PORT_RIGHT_RECEIVE, -1);
}

static uint32_t make_source(struct scheduled *when, void *info, void (*schedule)(void *, CFRunLoopRef, CFStringRef),
                            void (*cancel)(void *, CFRunLoopRef, CFStringRef), void (*perform)(void *))
{
    if (!when->source) {
        CFRunLoopSourceContext context = {.info = info, .schedule = schedule, .cancel = cancel, .perform = perform};
        when->source = CFRunLoopSourceCreate(NULL, 0, &context);
    }
    return cf_give(CFRetain(when->source));
}

static void drop_source(struct scheduled *when)
{
    if (!when->source) return;
    CFRunLoopSourceInvalidate(when->source);
    CFRelease(when->source);
    when->source = NULL;
    when->loop = NULL;
}

static void queue_ready(void *context, IOReturn result, void *sender)
{
    (void)sender;
    struct queue *q = context;
    call_out(q->callout, result, q->guest);
}

static void device_gone(void *context, IOReturn result, void *sender)
{
    (void)sender;
    struct plugin *p = context;
    call_out(p->removal, result, p->device);
}

static void report_came(void *context, IOReturn result, void *sender, IOHIDReportType type, uint32_t id, uint8_t *report, CFIndex length)
{
    (void)sender;
    (void)type;
    (void)id;
    (void)report;
    struct plugin *p = context;
    uint32_t args[5] = {p->report.target, (uint32_t)result, p->report.refcon, p->device, (uint32_t)length};
    if (p->report.function) cpu_call(p->report.function, args, 5);
}

static void pad_told(struct iokit_target *target, int kind, CFIndex length)
{
    void *of = ((struct hook *)target)->of;
    if (kind == PAD_AVAILABLE) queue_ready(of, kIOReturnSuccess, NULL);
    else if (kind == PAD_LOST) device_gone(of, kIOReturnSuccess, NULL);
    else report_came(of, kIOReturnSuccess, NULL, kIOHIDReportTypeInput, 0, NULL, length);
}

static struct iokit_target *hooked(struct hook *h, void *of, int on)
{
    h->target.host = pad_told;
    h->of = of;
    return on ? &h->target : NULL;
}

static void empty_queue(struct queue *q)
{
    schedule_made(q, 0);
    if (q->host) IOHIDQueueStop(q->host);
    if (q->host) CFRelease(q->host);
    if (q->pad) pads_client_callback(pad_queue_of(q->pad), PAD_AVAILABLE, NULL);
    if (q->pad) CFRelease(q->pad);
    q->host = NULL;
    q->pad = NULL;
    free(q->cookies);
    q->cookies = NULL;
    q->created = q->started = 0;
    q->ncookies = 0;
}

static void free_unused(struct plugin *p)
{
    if (p->refs || p->queues || p->transactions) return;
    struct plugin **at = &plugins;
    while (*at != p) at = &(*at)->next;
    *at = p->next;
    if (p->elements) CFRelease(p->elements);
    if (p->host) CFRelease(p->host);
    if (p->pad) CFRelease(p->pad);
    free_port(p->port);
    free(p);
}

static void free_queue(struct queue *q)
{
    struct plugin *p = q->owner;
    struct queue **at = &p->queues;
    while (*at != q) at = &(*at)->next;
    *at = q->next;
    empty_queue(q);
    drop_source(&q->when);
    free_port(q->port);
    gfree(q->guest);
    free(q);
    free_unused(p);
}

static void empty_transaction(struct transaction *t)
{
    if (t->pad) CFRelease(t->pad);
    if (t->host) CFRelease(t->host);
    t->pad = NULL;
    t->host = NULL;
}

static void free_transaction(struct transaction *t)
{
    struct plugin *p = t->owner;
    struct transaction **at = &p->transactions;
    while (*at != t) at = &(*at)->next;
    *at = t->next;
    empty_transaction(t);
    drop_source(&t->when);
    gfree(t->guest);
    free(t);
    free_unused(p);
}

static IOReturn set_started(struct queue *q, int on)
{
    if (!q->created) return kIOReturnError;
    if (q->pad) pads_client_open(pad_queue_of(q->pad), on);
    else if (on) IOHIDQueueStart(q->host);
    else IOHIDQueueStop(q->host);
    q->started = on;
    return kIOReturnSuccess;
}

static void close_device(struct plugin *p)
{
    if (!p->open) return;
    p->open = 0;
    for (struct queue *q = p->queues; q; q = q->next) set_started(q, 0);
    if (p->pad) pads_client_open(pad_device_client(p->pad), 0);
    else IOHIDDeviceClose(p->host, 0);
}

static void let_go(struct plugin *p)
{
    close_device(p);
    drop_source(&p->when);
    p->removal = p->report = (struct callout){0, 0, 0};
    for (int kind = 0; p->pad && kind < PAD_CALLBACKS; ++kind) pads_client_callback(pad_device_client(p->pad), kind, NULL);
    if (p->pad) pads_client_port(pad_device_client(p->pad), MACH_PORT_NULL);
    gfree(p->base);
    gfree(p->device);
    p->base = p->device = 0;
    free_unused(p);
}

#define ENTER(type, name, find, otherwise)                                                                                       \
    pthread_mutex_lock(&lock);                                                                                                   \
    struct type *name = find(A(c, 0));                                                                                           \
    if (!name) {                                                                                                                 \
        pthread_mutex_unlock(&lock);                                                                                             \
        R32(c, (uint32_t)(otherwise));                                                                                           \
        return;                                                                                                                  \
    }
#define PLUGIN(otherwise) ENTER(plugin, p, plugin_at, otherwise)
#define QUEUE(otherwise) ENTER(queue, q, queue_at, otherwise)
#define TRANSACTION(otherwise) ENTER(transaction, t, transaction_at, otherwise)
#define LEAVE(value)                                                                                                             \
    do {                                                                                                                         \
        uint32_t result_ = (uint32_t)(value);                                                                                    \
        pthread_mutex_unlock(&lock);                                                                                             \
        R32(c, result_);                                                                                                         \
        return;                                                                                                                  \
    } while (0)

static const CFUUIDBytes unknown_id = {0, 0, 0, 0, 0, 0, 0, 0, 0xC0, 0, 0, 0, 0, 0, 0, 0x46};
static const CFUUIDBytes base_id = {0xC2, 0x44, 0xE8, 0x58, 0x10, 0x9C, 0x11, 0xD4, 0x91, 0xD4, 0x00, 0x50, 0xE4, 0xC6, 0x42, 0x6F};
static const CFUUIDBytes type_id = {0xFA, 0x12, 0xFA, 0x38, 0x6F, 0x1A, 0x11, 0xD4, 0xBA, 0x0C, 0x00, 0x05, 0x02, 0x8F, 0x18, 0xD5};
static const CFUUIDBytes queue_id = {0x81, 0x38, 0x62, 0x9E, 0x6F, 0x14, 0x11, 0xD4, 0x97, 0x0E, 0x00, 0x05, 0x02, 0x8F, 0x18, 0xD5};
static const CFUUIDBytes transaction_id = {0x80, 0xCD, 0xCC, 0x00, 0x75, 0x5D, 0x11, 0xD4, 0x80, 0xEF, 0x00, 0x05, 0x02, 0x8F, 0x18, 0xD5};
static const CFUUIDBytes device_ids[] = {
    {0x78, 0xBD, 0x42, 0x0C, 0x6F, 0x14, 0x11, 0xD4, 0x94, 0x74, 0x00, 0x05, 0x02, 0x8F, 0x18, 0xD5},
    {0x7d, 0x0b, 0x51, 0x0e, 0x16, 0xd5, 0x11, 0xd7, 0x9e, 0x9b, 0x00, 0x03, 0x93, 0x99, 0x2e, 0x38},
    {0xb7, 0x0a, 0xbf, 0x31, 0x16, 0xd5, 0x11, 0xd7, 0xab, 0x35, 0x00, 0x03, 0x93, 0x99, 0x2e, 0x38},
};

static int same_id(const void *a, const CFUUIDBytes *b) { return !memcmp(a, b, sizeof(*b)); }

BRIDGE(b_query)
{
    const void *id = &c->args[1];
    uint32_t out = A(c, 5), found = 0;
    PLUGIN(NO_INTERFACE);
    if (same_id(id, &unknown_id) || same_id(id, &base_id)) found = p->base;
    for (size_t k = 0; k < sizeof(device_ids) / sizeof(device_ids[0]); ++k)
        if (same_id(id, &device_ids[k])) found = p->device;
    if (found) ++p->refs;
    if (out) gw32(out, found);
    LEAVE(found ? 0 : NO_INTERFACE);
}

BRIDGE(b_add_ref)
{
    PLUGIN(0);
    LEAVE(++p->refs);
}

BRIDGE(b_release)
{
    PLUGIN(0);
    unsigned left = --p->refs;
    if (!left) let_go(p);
    LEAVE(left);
}

BRIDGE(b_success) { R32(c, kIOReturnSuccess); }
BRIDGE(b_unsupported) { R32(c, (uint32_t)kIOReturnUnsupported); }
BRIDGE(b_none) { R32(c, 0); }

static IOReturn give_port(uint32_t out, mach_port_t *port, struct pad_client *client, int possible)
{
    if (!out) return kIOReturnBadArgument;
    if (!possible) return kIOReturnUnsupported;
    gw32(out, new_port(port, client));
    return kIOReturnSuccess;
}

BRIDGE(b_device_make_port)
{
    PLUGIN(kIOReturnBadArgument);
    LEAVE(give_port(A(c, 1), &p->port, p->pad ? pad_device_client(p->pad) : NULL, p->pad != NULL));
}

BRIDGE(b_device_port)
{
    PLUGIN(0);
    LEAVE(p->port);
}

BRIDGE(b_device_make_source)
{
    if (!A(c, 1)) {
        R32(c, (uint32_t)kIOReturnBadArgument);
        return;
    }
    PLUGIN(kIOReturnBadArgument);
    gw32(A(c, 1), make_source(&p->when, p, schedule_device, cancel_device, perform_nothing));
    LEAVE(kIOReturnSuccess);
}

BRIDGE(b_device_source)
{
    PLUGIN(0);
    LEAVE(p->when.source ? s32_cf_to_guest(p->when.source) : 0);
}

BRIDGE(b_device_open)
{
    PLUGIN(kIOReturnBadArgument);
    if (p->open) LEAVE(kIOReturnSuccess);
    if (p->pad) {
        pads_client_open(pad_device_client(p->pad), 1);
    } else {
        IOReturn result = iokit_refuses_devices() ? kIOReturnNotPermitted : IOHIDDeviceOpen(p->host, pads_open_options(p->host, A(c, 1)));
        s32_debug("iohid: opening a device through its plug-in returned 0x%08x", (unsigned)result);
        if (result != kIOReturnSuccess) LEAVE(result);
    }
    p->open = 1;
    LEAVE(kIOReturnSuccess);
}

BRIDGE(b_device_close)
{
    PLUGIN(kIOReturnBadArgument);
    if (!p->open) LEAVE(kIOReturnNotOpen);
    close_device(p);
    LEAVE(kIOReturnSuccess);
}

BRIDGE(b_device_removal)
{
    PLUGIN(kIOReturnBadArgument);
    p->removal = (struct callout){A(c, 1), A(c, 2), A(c, 3)};
    if (p->pad) pads_client_callback(pad_device_client(p->pad), PAD_LOST, hooked(&p->gone, p, A(c, 1) != 0));
    else IOHIDDeviceRegisterRemovalCallback(p->host, A(c, 1) ? device_gone : NULL, p);
    LEAVE(kIOReturnSuccess);
}

static IOReturn get_element(struct plugin *p, uint32_t cookie, uint32_t out)
{
    const void *e = element_for(p, cookie), *value = NULL;
    if (!p->open) return kIOReturnNotOpen;
    if (!e || !out) return kIOReturnBadArgument;
    IOReturn result = kIOReturnSuccess;
    if (p->pad) value = pad_current_value(p->pad, e);
    else result = IOHIDDeviceGetValue(p->host, (IOHIDElementRef)e, (IOHIDValueRef *)&value);
    if (result == kIOReturnSuccess && !value) result = p->pad ? kIOReturnBadArgument : kIOReturnError;
    if (result == kIOReturnSuccess) put_event(out, p->pad ? event_of_pad(value) : event_of((IOHIDValueRef)value));
    return result;
}

BRIDGE(b_device_get)
{
    PLUGIN(kIOReturnBadArgument);
    LEAVE(get_element(p, A(c, 1), A(c, 2)));
}

static void element_done(struct gcall *c, IOReturn result)
{
    uint32_t args[5] = {A(c, 5), (uint32_t)result, A(c, 6), A(c, 0), A(c, 1)};
    if (A(c, 4) && result == kIOReturnSuccess) cpu_call(A(c, 4), args, 5);
    R32(c, (uint32_t)result);
}

BRIDGE(b_device_query)
{
    pthread_mutex_lock(&lock);
    struct plugin *p = plugin_at(A(c, 0));
    IOReturn result = p ? get_element(p, A(c, 1), A(c, 2)) : kIOReturnBadArgument;
    pthread_mutex_unlock(&lock);
    element_done(c, result);
}

static const void *value_for(struct plugin *p, const void *element, uint32_t integer)
{
    if (p->pad) return pad_value_create_integer(element, mach_absolute_time(), (int32_t)integer);
    return IOHIDValueCreateWithIntegerValue(NULL, (IOHIDElementRef)element, mach_absolute_time(), (int32_t)integer);
}

BRIDGE(b_device_set)
{
    pthread_mutex_lock(&lock);
    struct plugin *p = plugin_at(A(c, 0));
    const void *e = p ? element_for(p, A(c, 1)) : NULL;
    IOReturn result = !p || !e || !A(c, 2) ? kIOReturnBadArgument : !p->open ? kIOReturnNotOpen : kIOReturnSuccess;
    if (result == kIOReturnSuccess) {
        const void *value = value_for(p, e, gr32(A(c, 2) + 8));
        result = !value ? kIOReturnNoMemory : p->pad ? pad_set_value(p->pad, e, value) : IOHIDDeviceSetValue(p->host, (IOHIDElementRef)e, (IOHIDValueRef)value);
        if (value) CFRelease(value);
    }
    pthread_mutex_unlock(&lock);
    element_done(c, result);
}

static void all_queues(struct gcall *c, int on)
{
    PLUGIN(kIOReturnBadArgument);
    for (struct queue *q = p->queues; q; q = q->next)
        if (q->created) set_started(q, on);
    LEAVE(kIOReturnSuccess);
}

BRIDGE(b_device_start) { all_queues(c, 1); }
BRIDGE(b_device_stop) { all_queues(c, 0); }

BRIDGE(b_device_set_report)
{
    PLUGIN(kIOReturnBadArgument);
    if (!p->open) LEAVE(kIOReturnNotOpen);
    if (!A(c, 3)) LEAVE(kIOReturnBadArgument);
    if (p->pad) LEAVE(kIOReturnUnsupported);
    LEAVE(IOHIDDeviceSetReport(p->host, (IOHIDReportType)A(c, 1), A(c, 2), g2h(A(c, 3)), A(c, 4)));
}

BRIDGE(b_device_get_report)
{
    PLUGIN(kIOReturnBadArgument);
    if (!p->open) LEAVE(kIOReturnNotOpen);
    if (!A(c, 3) || !A(c, 4)) LEAVE(kIOReturnBadArgument);
    CFIndex length = gr32(A(c, 4));
    IOReturn result = p->pad ? pad_get_report(p->pad, A(c, 1), A(c, 2), AP(c, 3), &length) : IOHIDDeviceGetReport(p->host, (IOHIDReportType)A(c, 1), A(c, 2), g2h(A(c, 3)), &length);
    if (result == kIOReturnSuccess) gw32(A(c, 4), (uint32_t)length);
    LEAVE(result);
}

static void put_number(CFMutableDictionaryRef d, CFStringRef key, int64_t value)
{
    int32_t small = (int32_t)value;
    CFNumberRef n = CFNumberCreate(NULL, kCFNumberSInt32Type, &small);
    CFDictionarySetValue(d, key, n);
    CFRelease(n);
}

static void put_flag(CFMutableDictionaryRef d, CFStringRef key, Boolean value)
{
    CFDictionarySetValue(d, key, value ? kCFBooleanTrue : kCFBooleanFalse);
}

static CFDictionaryRef describe(IOHIDElementRef e)
{
    CFMutableDictionaryRef d = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    put_number(d, CFSTR(kIOHIDElementCookieKey), (uint32_t)IOHIDElementGetCookie(e));
    put_number(d, CFSTR(kIOHIDElementTypeKey), IOHIDElementGetType(e));
    put_number(d, CFSTR(kIOHIDElementUsagePageKey), IOHIDElementGetUsagePage(e));
    put_number(d, CFSTR(kIOHIDElementUsageKey), IOHIDElementGetUsage(e));
    put_number(d, CFSTR(kIOHIDElementReportIDKey), IOHIDElementGetReportID(e));
    if (IOHIDElementGetType(e) == kIOHIDElementTypeCollection) {
        put_number(d, CFSTR(kIOHIDElementCollectionTypeKey), IOHIDElementGetCollectionType(e));
        return d;
    }
    put_number(d, CFSTR(kIOHIDElementMinKey), IOHIDElementGetLogicalMin(e));
    put_number(d, CFSTR(kIOHIDElementMaxKey), IOHIDElementGetLogicalMax(e));
    put_number(d, CFSTR(kIOHIDElementScaledMinKey), IOHIDElementGetPhysicalMin(e));
    put_number(d, CFSTR(kIOHIDElementScaledMaxKey), IOHIDElementGetPhysicalMax(e));
    put_number(d, CFSTR(kIOHIDElementSizeKey), (int64_t)IOHIDElementGetReportSize(e) * IOHIDElementGetReportCount(e));
    put_number(d, CFSTR(kIOHIDElementReportSizeKey), IOHIDElementGetReportSize(e));
    put_number(d, CFSTR(kIOHIDElementReportCountKey), IOHIDElementGetReportCount(e));
    put_number(d, CFSTR(kIOHIDElementUnitKey), IOHIDElementGetUnit(e));
    put_number(d, CFSTR(kIOHIDElementUnitExponentKey), IOHIDElementGetUnitExponent(e));
    put_flag(d, CFSTR(kIOHIDElementIsArrayKey), IOHIDElementIsArray(e));
    put_flag(d, CFSTR(kIOHIDElementIsRelativeKey), IOHIDElementIsRelative(e));
    put_flag(d, CFSTR(kIOHIDElementIsWrappingKey), IOHIDElementIsWrapping(e));
    put_flag(d, CFSTR(kIOHIDElementIsNonLinearKey), IOHIDElementIsNonLinear(e));
    put_flag(d, CFSTR(kIOHIDElementHasPreferredStateKey), IOHIDElementHasPreferredState(e));
    put_flag(d, CFSTR(kIOHIDElementHasNullStateKey), IOHIDElementHasNullState(e));
    if (IOHIDElementGetName(e)) CFDictionarySetValue(d, CFSTR(kIOHIDElementNameKey), IOHIDElementGetName(e));
    return d;
}

BRIDGE(b_device_elements)
{
    if (!A(c, 2)) {
        R32(c, (uint32_t)kIOReturnBadArgument);
        return;
    }
    CFDictionaryRef match = A(c, 1) ? s32_cf_from_guest(A(c, 1)) : NULL;
    if (match && CFGetTypeID(match) != CFDictionaryGetTypeID()) match = NULL;
    PLUGIN(kIOReturnBadArgument);
    CFArrayRef found = p->pad ? pad_copy_elements(p->pad, match) : IOHIDDeviceCopyMatchingElements(p->host, match, 0);
    CFMutableArrayRef list = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    for (CFIndex k = 0; found && k < CFArrayGetCount(found); ++k) {
        const void *e = CFArrayGetValueAtIndex(found, k);
        CFDictionaryRef d = p->pad ? pad_element_copy_description(e) : describe((IOHIDElementRef)e);
        CFArrayAppendValue(list, d);
        CFRelease(d);
    }
    if (found) CFRelease(found);
    gw32(A(c, 2), cf_give(list));
    LEAVE(kIOReturnSuccess);
}

BRIDGE(b_device_interrupts)
{
    PLUGIN(kIOReturnBadArgument);
    if (!A(c, 1) || !A(c, 2)) LEAVE(kIOReturnBadArgument);
    p->report = (struct callout){A(c, 3), A(c, 4), A(c, 5)};
    if (p->pad) {
        pads_client_buffer(pad_device_client(p->pad), A(c, 1), A(c, 2));
        pads_client_callback(pad_device_client(p->pad), PAD_REPORT, hooked(&p->came, p, A(c, 3) != 0));
        LEAVE(kIOReturnSuccess);
    }
    IOHIDDeviceRegisterInputReportCallback(p->host, g2h(A(c, 1)), A(c, 2), A(c, 3) ? report_came : NULL, p);
    LEAVE(kIOReturnSuccess);
}

BRIDGE(b_queue_query)
{
    const void *id = &c->args[1];
    uint32_t out = A(c, 5);
    QUEUE(NO_INTERFACE);
    int ours = same_id(id, &unknown_id) || same_id(id, &queue_id);
    if (ours) ++q->refs;
    if (out) gw32(out, ours ? q->guest : 0);
    LEAVE(ours ? 0 : NO_INTERFACE);
}

BRIDGE(b_queue_add_ref)
{
    QUEUE(0);
    LEAVE(++q->refs);
}

BRIDGE(b_queue_release)
{
    QUEUE(0);
    unsigned left = --q->refs;
    if (!left) free_queue(q);
    LEAVE(left);
}

BRIDGE(b_queue_make_source)
{
    if (!A(c, 1)) {
        R32(c, (uint32_t)kIOReturnBadArgument);
        return;
    }
    QUEUE(kIOReturnBadArgument);
    gw32(A(c, 1), make_source(&q->when, q, schedule_queue, cancel_queue, perform_nothing));
    LEAVE(kIOReturnSuccess);
}

BRIDGE(b_queue_source)
{
    QUEUE(0);
    LEAVE(q->when.source ? s32_cf_to_guest(q->when.source) : 0);
}

BRIDGE(b_queue_make_port)
{
    QUEUE(kIOReturnBadArgument);
    LEAVE(give_port(A(c, 1), &q->port, q->pad ? pad_queue_of(q->pad) : NULL, q->owner->pad != NULL));
}

BRIDGE(b_queue_port)
{
    QUEUE(0);
    LEAVE(q->port);
}

BRIDGE(b_queue_create)
{
    QUEUE(kIOReturnBadArgument);
    empty_queue(q);
    uint32_t depth = !A(c, 2) ? DEFAULT_DEPTH : A(c, 2) > MAX_DEPTH ? MAX_DEPTH : A(c, 2);
    if (q->owner->pad) {
        q->pad = pad_queue_create(q->owner->pad, depth);
        pads_client_port(pad_queue_of(q->pad), q->port);
        pads_client_callback(pad_queue_of(q->pad), PAD_AVAILABLE, hooked(&q->ready, q, q->callout.function != 0));
    } else {
        q->host = IOHIDQueueCreate(NULL, q->owner->host, depth, 0);
        if (!q->host) LEAVE(kIOReturnNoMemory);
        if (q->callout.function) IOHIDQueueRegisterValueAvailableCallback(q->host, queue_ready, q);
    }
    schedule_made(q, 1);
    q->created = 1;
    LEAVE(kIOReturnSuccess);
}

BRIDGE(b_queue_dispose)
{
    QUEUE(kIOReturnBadArgument);
    if (!q->created) LEAVE(kIOReturnError);
    empty_queue(q);
    LEAVE(kIOReturnSuccess);
}

BRIDGE(b_queue_add)
{
    QUEUE(kIOReturnBadArgument);
    const void *e = element_for(q->owner, A(c, 1));
    if (!q->created) LEAVE(kIOReturnError);
    if (!e) LEAVE(kIOReturnBadArgument);
    if (holds(q, A(c, 1))) LEAVE(kIOReturnSuccess);
    uint32_t *cookies = realloc(q->cookies, (q->ncookies + 1) * sizeof(*cookies));
    if (!cookies) LEAVE(kIOReturnNoMemory);
    q->cookies = cookies;
    q->cookies[q->ncookies++] = A(c, 1);
    if (q->pad) pad_queue_element(pad_queue_of(q->pad), e, 1);
    else IOHIDQueueAddElement(q->host, (IOHIDElementRef)e);
    LEAVE(kIOReturnSuccess);
}

BRIDGE(b_queue_remove)
{
    QUEUE(kIOReturnBadArgument);
    const void *e = element_for(q->owner, A(c, 1));
    if (!e || !holds(q, A(c, 1))) LEAVE(kIOReturnBadArgument);
    for (uint32_t k = 0; k < q->ncookies; ++k)
        if (q->cookies[k] == A(c, 1)) q->cookies[k] = q->cookies[--q->ncookies];
    if (q->pad) pad_queue_element(pad_queue_of(q->pad), e, 0);
    else IOHIDQueueRemoveElement(q->host, (IOHIDElementRef)e);
    LEAVE(kIOReturnSuccess);
}

BRIDGE(b_queue_has)
{
    QUEUE(0);
    LEAVE(holds(q, A(c, 1)));
}

BRIDGE(b_queue_start)
{
    QUEUE(kIOReturnBadArgument);
    LEAVE(set_started(q, 1));
}

BRIDGE(b_queue_stop)
{
    QUEUE(kIOReturnBadArgument);
    LEAVE(set_started(q, 0));
}

BRIDGE(b_queue_next)
{
    QUEUE(kIOReturnBadArgument);
    if (!A(c, 1)) LEAVE(kIOReturnBadArgument);
    if (!q->created) LEAVE(kIOReturnUnderrun);
    const void *value = q->pad ? pad_queue_copy_next(pad_queue_of(q->pad)) : IOHIDQueueCopyNextValue(q->host);
    if (!value) LEAVE(kIOReturnUnderrun);
    put_event(A(c, 1), q->pad ? event_of_pad(value) : event_of((IOHIDValueRef)value));
    CFRelease(value);
    LEAVE(kIOReturnSuccess);
}

BRIDGE(b_queue_set_callout)
{
    QUEUE(kIOReturnBadArgument);
    q->callout = (struct callout){A(c, 1), A(c, 2), A(c, 3)};
    if (q->pad) pads_client_callback(pad_queue_of(q->pad), PAD_AVAILABLE, hooked(&q->ready, q, A(c, 1) != 0));
    else if (q->host) IOHIDQueueRegisterValueAvailableCallback(q->host, A(c, 1) ? queue_ready : NULL, q);
    LEAVE(kIOReturnSuccess);
}

BRIDGE(b_queue_get_callout)
{
    QUEUE(kIOReturnBadArgument);
    if (A(c, 1)) gw32(A(c, 1), q->callout.function);
    if (A(c, 2)) gw32(A(c, 2), q->callout.target);
    if (A(c, 3)) gw32(A(c, 3), q->callout.refcon);
    LEAVE(kIOReturnSuccess);
}

BRIDGE(b_transaction_query)
{
    const void *id = &c->args[1];
    uint32_t out = A(c, 5);
    TRANSACTION(NO_INTERFACE);
    int ours = same_id(id, &unknown_id) || same_id(id, &transaction_id);
    if (ours) ++t->refs;
    if (out) gw32(out, ours ? t->guest : 0);
    LEAVE(ours ? 0 : NO_INTERFACE);
}

BRIDGE(b_transaction_add_ref)
{
    TRANSACTION(0);
    LEAVE(++t->refs);
}

BRIDGE(b_transaction_release)
{
    TRANSACTION(0);
    unsigned left = --t->refs;
    if (!left) free_transaction(t);
    LEAVE(left);
}

BRIDGE(b_transaction_make_source)
{
    if (!A(c, 1)) {
        R32(c, (uint32_t)kIOReturnBadArgument);
        return;
    }
    TRANSACTION(kIOReturnBadArgument);
    gw32(A(c, 1), make_source(&t->when, t, schedule_nothing, schedule_nothing, perform_nothing));
    LEAVE(kIOReturnSuccess);
}

BRIDGE(b_transaction_source)
{
    TRANSACTION(0);
    LEAVE(t->when.source ? s32_cf_to_guest(t->when.source) : 0);
}

BRIDGE(b_transaction_create)
{
    TRANSACTION(kIOReturnBadArgument);
    empty_transaction(t);
    if (t->owner->pad) t->pad = pad_transaction_create(t->owner->pad, kIOHIDTransactionDirectionTypeOutput);
    else t->host = IOHIDTransactionCreate(NULL, t->owner->host, kIOHIDTransactionDirectionTypeOutput, 0);
    LEAVE(t->pad || t->host ? kIOReturnSuccess : kIOReturnNoMemory);
}

BRIDGE(b_transaction_dispose)
{
    TRANSACTION(kIOReturnBadArgument);
    if (!t->pad && !t->host) LEAVE(kIOReturnNotOpen);
    empty_transaction(t);
    LEAVE(kIOReturnSuccess);
}

static int in_transaction(struct transaction *t, const void *e)
{
    return t->pad ? pad_transaction_contains(t->pad, e) : IOHIDTransactionContainsElement(t->host, (IOHIDElementRef)e);
}

#define WITH_ELEMENT(otherwise)                                                                                                  \
    TRANSACTION(otherwise);                                                                                                      \
    const void *e = element_for(t->owner, A(c, 1));                                                                              \
    if (!e || (!t->pad && !t->host)) LEAVE(otherwise)

static void element_in(struct gcall *c, int add)
{
    WITH_ELEMENT(kIOReturnBadArgument);
    if (t->pad) pad_transaction_element(t->pad, e, add);
    else if (add) IOHIDTransactionAddElement(t->host, (IOHIDElementRef)e);
    else IOHIDTransactionRemoveElement(t->host, (IOHIDElementRef)e);
    LEAVE(kIOReturnSuccess);
}

BRIDGE(b_transaction_add) { element_in(c, 1); }
BRIDGE(b_transaction_remove) { element_in(c, 0); }

BRIDGE(b_transaction_has)
{
    WITH_ELEMENT(0);
    LEAVE(in_transaction(t, e));
}

static void set_in(struct gcall *c, IOOptionBits options)
{
    WITH_ELEMENT(kIOReturnBadArgument);
    if (!A(c, 2) || !in_transaction(t, e)) LEAVE(kIOReturnBadArgument);
    const void *value = value_for(t->owner, e, gr32(A(c, 2) + 8));
    if (t->pad) pad_transaction_set(t->pad, e, value, options);
    else IOHIDTransactionSetValue(t->host, (IOHIDElementRef)e, (IOHIDValueRef)value, options);
    CFRelease(value);
    LEAVE(kIOReturnSuccess);
}

static void get_in(struct gcall *c, IOOptionBits options)
{
    WITH_ELEMENT(kIOReturnBadArgument);
    const void *value = t->pad ? pad_transaction_get(t->pad, e, options) : IOHIDTransactionGetValue(t->host, (IOHIDElementRef)e, options);
    if (!A(c, 2) || !value) LEAVE(kIOReturnBadArgument);
    put_event(A(c, 2), t->pad ? event_of_pad(value) : event_of((IOHIDValueRef)value));
    LEAVE(kIOReturnSuccess);
}

BRIDGE(b_transaction_set_default) { set_in(c, kIOHIDTransactionOptionDefaultOutputValue); }
BRIDGE(b_transaction_get_default) { get_in(c, kIOHIDTransactionOptionDefaultOutputValue); }
BRIDGE(b_transaction_set) { set_in(c, 0); }
BRIDGE(b_transaction_get) { get_in(c, 0); }

BRIDGE(b_transaction_commit)
{
    TRANSACTION(kIOReturnBadArgument);
    if (!t->pad && !t->host) LEAVE(kIOReturnNotOpen);
    LEAVE(t->pad ? pad_transaction_commit(t->pad) : IOHIDTransactionCommit(t->host));
}

BRIDGE(b_transaction_clear)
{
    TRANSACTION(kIOReturnBadArgument);
    if (t->pad) pad_transaction_clear(t->pad);
    else if (t->host) IOHIDTransactionClear(t->host);
    LEAVE(kIOReturnSuccess);
}

BRIDGE(b_device_queue);
BRIDGE(b_device_transaction);

struct entry {
    bridge_fn fn;
    const char *name;
};

static const struct entry base_table[] = {{b_query, "QueryInterface"}, {b_add_ref, "AddRef"}, {b_release, "Release"}, {NULL, NULL},
                                          {b_success, "Probe"},        {b_success, "Start"},  {b_success, "Stop"}};

static const struct entry device_table[] = {
    {b_query, "QueryInterface"}, {b_add_ref, "AddRef"}, {b_release, "Release"},
    {b_device_make_source, "createAsyncEventSource"}, {b_device_source, "getAsyncEventSource"},
    {b_device_make_port, "createAsyncPort"}, {b_device_port, "getAsyncPort"}, {b_device_open, "open"}, {b_device_close, "close"},
    {b_device_removal, "setRemovalCallback"}, {b_device_get, "getElementValue"}, {b_device_set, "setElementValue"},
    {b_device_query, "queryElementValue"}, {b_device_start, "startAllQueues"}, {b_device_stop, "stopAllQueues"},
    {b_device_queue, "allocQueue"}, {b_device_transaction, "allocOutputTransaction"}, {b_device_set_report, "setReport"}, {b_device_get_report, "getReport"},
    {b_device_elements, "copyMatchingElements"}, {b_device_interrupts, "setInterruptReportHandlerCallback"},
};

static const struct entry queue_table[] = {
    {b_queue_query, "QueryInterface"}, {b_queue_add_ref, "AddRef"}, {b_queue_release, "Release"},
    {b_queue_make_source, "createAsyncEventSource"}, {b_queue_source, "getAsyncEventSource"},
    {b_queue_make_port, "createAsyncPort"}, {b_queue_port, "getAsyncPort"}, {b_queue_create, "create"}, {b_queue_dispose, "dispose"},
    {b_queue_add, "addElement"}, {b_queue_remove, "removeElement"}, {b_queue_has, "hasElement"}, {b_queue_start, "start"},
    {b_queue_stop, "stop"}, {b_queue_next, "getNextEvent"}, {b_queue_set_callout, "setEventCallout"},
    {b_queue_get_callout, "getEventCallout"},
};

static const struct entry transaction_table[] = {
    {b_transaction_query, "QueryInterface"}, {b_transaction_add_ref, "AddRef"}, {b_transaction_release, "Release"},
    {b_transaction_make_source, "createAsyncEventSource"}, {b_transaction_source, "getAsyncEventSource"},
    {b_unsupported, "createAsyncPort"}, {b_none, "getAsyncPort"}, {b_transaction_create, "create"}, {b_transaction_dispose, "dispose"},
    {b_transaction_add, "addElement"}, {b_transaction_remove, "removeElement"}, {b_transaction_has, "hasElement"},
    {b_transaction_set_default, "setElementDefault"}, {b_transaction_get_default, "getElementDefault"},
    {b_transaction_set, "setElementValue"}, {b_transaction_get, "getElementValue"}, {b_transaction_commit, "commit"},
    {b_transaction_clear, "clear"},
};

static uint32_t interface_with(uint32_t *table, const struct entry *entries, unsigned count)
{
    if (!*table) {
        uint32_t made = gcalloc(SLOTS, 4);
        for (unsigned k = 0; k < count; ++k) {
            gw32(made + 4 + 4 * k, entries[k].fn ? bridge_callback(entries[k].fn, entries[k].name) : 1);
        }
        *table = made;
    }
    uint32_t guest = gcalloc(2, 4);
    gw32(guest, *table);
    return guest;
}

#define INTERFACE(entries)                                                                                                       \
    ({                                                                                                                           \
        static uint32_t table_;                                                                                                  \
        interface_with(&table_, entries, sizeof(entries) / sizeof(entries[0]));                                                  \
    })

BRIDGE(b_device_queue)
{
    PLUGIN(0);
    struct queue *q = calloc(1, sizeof(*q));
    if (!q) LEAVE(0);
    q->refs = 1;
    q->owner = p;
    q->guest = INTERFACE(queue_table);
    q->next = p->queues;
    p->queues = q;
    LEAVE(q->guest);
}

BRIDGE(b_device_transaction)
{
    PLUGIN(0);
    struct transaction *t = calloc(1, sizeof(*t));
    if (!t) LEAVE(0);
    t->refs = 1;
    t->owner = p;
    t->guest = INTERFACE(transaction_table);
    t->next = p->transactions;
    p->transactions = t;
    LEAVE(t->guest);
}

static int is_type(uint32_t guest, const CFUUIDBytes *wanted)
{
    CFTypeRef id = guest ? s32_cf_from_guest(guest) : NULL;
    if (!id || CFGetTypeID(id) != CFUUIDGetTypeID()) return 0;
    CFUUIDBytes bytes = CFUUIDGetUUIDBytes(id);
    return same_id(&bytes, wanted);
}

BRIDGE(b_IOCreatePlugInInterfaceForService)
{
    io_service_t service = A(c, 0);
    if (!service || !A(c, 3) || !is_type(A(c, 1), &type_id) || !is_type(A(c, 2), &base_id)) {
        R32(c, (uint32_t)kIOReturnUnsupported);
        return;
    }
    gw32(A(c, 3), 0);
    pads_start();
    struct pad *made = pads_in_place_of(service);
    IOHIDDeviceRef host = made ? NULL : IOHIDDeviceCreate(NULL, service);
    CFArrayRef elements = host ? IOHIDDeviceCopyMatchingElements(host, NULL, 0) : NULL;
    if (made ? iokit_device_is_gone(service) : !elements) {
        if (host) CFRelease(host);
        R32(c, (uint32_t)kIOReturnNoResources);
        return;
    }
    struct plugin *p = calloc(1, sizeof(*p));
    p->refs = 1;
    p->pad = made ? pad_create_device(made) : NULL;
    p->host = host;
    p->elements = elements;
    pthread_mutex_lock(&lock);
    p->base = INTERFACE(base_table);
    p->device = INTERFACE(device_table);
    p->next = plugins;
    plugins = p;
    pthread_mutex_unlock(&lock);
    gw32(A(c, 3), p->base);
    if (A(c, 4)) gw32(A(c, 4), 0);
    s32_debug("iohid: a program uses a device's plug-in%s", made ? "; the device is the runtime's" : "");
    R32(c, kIOReturnSuccess);
}

BRIDGE(b_IODestroyPlugInInterface)
{
    pthread_mutex_lock(&lock);
    struct plugin *p = plugin_at(A(c, 0));
    if (p && !--p->refs) let_go(p);
    pthread_mutex_unlock(&lock);
    R32(c, kIOReturnSuccess);
}

static const struct bridge_def defs[] = {
    BFN("_IOCreatePlugInInterfaceForService", b_IOCreatePlugInInterfaceForService),
    BFN("_IODestroyPlugInInterface", b_IODestroyPlugInInterface),
};

void bridge_iohid_plugin_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
