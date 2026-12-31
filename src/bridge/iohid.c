#pragma clang diagnostic ignored "-Wdeprecated-declarations"

#include "bridge.h"
#include "cf.h"
#include "handles.h"
#include "hid_pads.h"
#include "iokit.h"
#include "../log.h"

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/hid/IOHIDLib.h>
#include <IOKit/hid/IOHIDManager.h>
#include <objc/runtime.h>
#include <mach/mach_time.h>
#include <stdlib.h>

enum { HID_BYTES_COPY = 0x48494442u };

static const void *typed(struct gcall *c, unsigned i, CFTypeID type)
{
    const void *object = A(c, i) ? s32_cf_from_guest(A(c, i)) : NULL;
    return object && CFGetTypeID(object) == type ? object : NULL;
}

#define MANAGER(i) ((IOHIDManagerRef)typed(c, i, IOHIDManagerGetTypeID()))
#define DEVICE(i) ((IOHIDDeviceRef)typed(c, i, IOHIDDeviceGetTypeID()))
#define ELEMENT(i) ((IOHIDElementRef)typed(c, i, IOHIDElementGetTypeID()))
#define VALUE(i) ((IOHIDValueRef)typed(c, i, IOHIDValueGetTypeID()))
#define QUEUE(i) ((IOHIDQueueRef)typed(c, i, IOHIDQueueGetTypeID()))
#define TRANSACTION(i) ((IOHIDTransactionRef)typed(c, i, IOHIDTransactionGetTypeID()))

static const void *object(struct gcall *c, unsigned i)
{
    return A(c, i) ? s32_cf_from_guest(A(c, i)) : NULL;
}

#define PAD(i) pad_device(object(c, i))
#define PAD_CLIENT(i) pad_device_client(object(c, i))
#define PAD_ELEMENT(i) pad_element(object(c, i))
#define PAD_VALUE_ARG(i) pad_value(object(c, i))
#define PAD_QUEUE_ARG(i) pad_queue_of(object(c, i))
#define PAD_TRANSACTION(i) pad_transaction(object(c, i))

static CFIndex index_arg(struct gcall *c, unsigned i)
{
    return (CFIndex)(int32_t)A(c, i);
}

static uint32_t cf_out(const void *host)
{
    return host ? s32_cf_to_guest(host) : 0;
}

static void callback_call(const struct iokit_target *t, IOReturn result, void *sender, const void *item)
{
    uint32_t args[4] = {t->context, (uint32_t)result, cf_out(sender), cf_out(item)};
    cpu_call(t->function, args, 4);
}

static void hid_callback(void *context, IOReturn result, void *sender)
{
    const struct iokit_target *t = context;
    uint32_t args[3] = {t->context, (uint32_t)result, cf_out(sender)};
    cpu_call(t->function, args, 3);
}

static void hid_value_callback(void *context, IOReturn result, void *sender, IOHIDValueRef value)
{
    callback_call(context, result, sender, value);
}

static void hid_device_callback(void *context, IOReturn result, void *sender, IOHIDDeviceRef device)
{
    callback_call(context, result, sender, device);
}

static void hid_multiple_callback(void *context, IOReturn result, void *sender, CFDictionaryRef multiple)
{
    callback_call(context, result, sender, multiple);
}

static void report_call(uint32_t function, uint32_t context, IOReturn result, void *sender, IOHIDReportType type,
                        uint32_t report_id, uint8_t *report, CFIndex length)
{
    uint32_t copy = 0, guest = 0;
    if (report && h_in_guest(report)) guest = h2g(report);
    else if (report && length > 0) guest = copy = gmemdup(report, (size_t)length);
    uint32_t args[7] = {context, (uint32_t)result, cf_out(sender), (uint32_t)type, report_id, guest, (uint32_t)length};
    cpu_call(function, args, 7);
    if (copy) gfree(copy);
}

static void hid_report_callback(void *context, IOReturn result, void *sender, IOHIDReportType type, uint32_t report_id,
                                uint8_t *report, CFIndex length)
{
    const struct iokit_target *t = context;
    report_call(t->function, t->context, result, sender, type, report_id, report, length);
}

static void manager_value_callback(void *context, IOReturn result, void *sender, IOHIDValueRef value)
{
    if (!pads_replace(IOHIDElementGetDevice(IOHIDValueGetElement(value)))) hid_value_callback(context, result, sender, value);
}

static void manager_report_callback(void *context, IOReturn result, void *sender, IOHIDReportType type, uint32_t report_id,
                                    uint8_t *report, CFIndex length)
{
    if (!pads_replace(sender)) hid_report_callback(context, result, sender, type, report_id, report, length);
}

void pads_call(struct iokit_target *t, enum pad_callback kind, const void *sender, const void *item)
{
    if (t->host) {
        t->host(t, kind, 0);
        return;
    }
    if (item) callback_call(t, kIOReturnSuccess, (void *)sender, item);
    else hid_callback(t, kIOReturnSuccess, (void *)sender);
}

void pads_call_report(struct iokit_target *t, const void *sender, uint32_t report, uint32_t buffer, CFIndex size,
                      const uint8_t *bytes, CFIndex length)
{
    if (buffer) {
        if (length > size) length = size;
        memcpy(g2h(buffer), bytes, (size_t)length);
        bytes = g2h(buffer);
    }
    if (t->host) {
        t->host(t, PAD_REPORT, length);
        return;
    }
    report_call(t->function, t->context, kIOReturnSuccess, (void *)sender, kIOHIDReportTypeInput, report, (uint8_t *)bytes, length);
}

struct hid_once {
    uint32_t function;
    uint32_t context;
    CFIndex length;
    IOHIDValueRef value;
    CFDictionaryRef multiple;
    int refs;
    int called;
};

static struct hid_once *once_new(struct gcall *c, unsigned function)
{
    struct hid_once *o = calloc(1, sizeof(*o));
    if (!o) return NULL;
    o->function = A(c, function);
    o->context = A(c, function + 1);
    o->refs = 2;
    return o;
}

static void once_drop(struct hid_once *o)
{
    if (__atomic_sub_fetch(&o->refs, 1, __ATOMIC_ACQ_REL) == 0) free(o);
}

static void once_called(struct hid_once *o)
{
    if (!__atomic_exchange_n(&o->called, 1, __ATOMIC_ACQ_REL)) once_drop(o);
}

static void once_finish(struct hid_once *o, IOReturn r)
{
    if (r != kIOReturnSuccess) once_called(o);
    once_drop(o);
}

static void once_report(void *context, IOReturn result, void *sender, IOHIDReportType type, uint32_t report_id,
                        uint8_t *report, CFIndex length)
{
    struct hid_once *o = context;
    report_call(o->function, o->context, result, sender, type, report_id, report, length);
    once_called(o);
}

static void once_value(void *context, IOReturn result, void *sender, IOHIDValueRef value)
{
    struct hid_once *o = context;
    uint32_t args[4] = {o->context, (uint32_t)result, cf_out(sender), cf_out(value)};
    cpu_call(o->function, args, 4);
    once_called(o);
}

static void once_multiple(void *context, IOReturn result, void *sender, CFDictionaryRef multiple)
{
    struct hid_once *o = context;
    uint32_t args[4] = {o->context, (uint32_t)result, cf_out(sender), cf_out(multiple)};
    cpu_call(o->function, args, 4);
    once_called(o);
}

static struct iokit_target *target_arg(struct gcall *c, unsigned function)
{
    return iokit_target(A(c, function), A(c, function + 1));
}

#define CALLBACK_OR_NULL(t, fn) ((t) ? (fn) : NULL)

BRIDGE(b_type_manager) { R32(c, (uint32_t)IOHIDManagerGetTypeID()); }
BRIDGE(b_type_device) { R32(c, (uint32_t)IOHIDDeviceGetTypeID()); }
BRIDGE(b_type_element) { R32(c, (uint32_t)IOHIDElementGetTypeID()); }
BRIDGE(b_type_value) { R32(c, (uint32_t)IOHIDValueGetTypeID()); }
BRIDGE(b_type_queue) { R32(c, (uint32_t)IOHIDQueueGetTypeID()); }
BRIDGE(b_type_transaction) { R32(c, (uint32_t)IOHIDTransactionGetTypeID()); }

static const void *manager_properties_key = &manager_properties_key;

static CFMutableDictionaryRef manager_properties(IOHIDManagerRef manager, int create)
{
    CFMutableDictionaryRef d =
        (CFMutableDictionaryRef)(uintptr_t)objc_getAssociatedObject((id)(uintptr_t)manager, manager_properties_key);
    if (d || !create) return d;
    d = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    objc_setAssociatedObject((id)(uintptr_t)manager, manager_properties_key, (id)(uintptr_t)d,
                             OBJC_ASSOCIATION_RETAIN);
    CFRelease(d);
    return d;
}

/* What a program has asked of a manager. IOKit opens every device of a manager that is opened, and opening a mouse or a keyboard
   makes macOS ask the person for the Input Monitoring permission. The host's manager is opened only if what it looks for can't be
   one of those. Otherwise it stays closed, and the devices that programs see are opened one by one, as it would do it. */
struct asked {
    int matched, wide, open;
    IOOptionBits options;
    struct iokit_target *found, *value, *report;
    CFArrayRef values;
};

static void asked_ended(void *of, void *info)
{
    (void)info;
    struct asked *a = of;
    if (a->values) CFRelease(a->values);
    free(a);
}

static struct asked *asked_of(IOHIDManagerRef manager)
{
    static const void *key = &key;
    static CFAllocatorRef ending;
    CFDataRef known = (CFDataRef)(uintptr_t)objc_getAssociatedObject((id)(uintptr_t)manager, key);
    if (known) return (struct asked *)(uintptr_t)CFDataGetBytePtr(known);
    if (!ending) {
        CFAllocatorContext context = {.deallocate = asked_ended};
        ending = CFAllocatorCreate(NULL, &context);
    }
    struct asked *a = calloc(1, sizeof(*a));
    if (!a) s32_fatal("out of memory for a HID manager");
    known = CFDataCreateWithBytesNoCopy(NULL, (const UInt8 *)a, sizeof(*a), ending);
    objc_setAssociatedObject((id)(uintptr_t)manager, key, (id)(uintptr_t)known, OBJC_ASSOCIATION_RETAIN);
    CFRelease(known);
    return a;
}

static void each_device(IOHIDManagerRef manager, void (^visit)(IOHIDDeviceRef))
{
    CFSetRef devices = IOHIDManagerCopyDevices(manager);
    CFIndex n = devices ? CFSetGetCount(devices) : 0;
    const void **list = calloc((size_t)n + 1, sizeof(*list));
    if (n) CFSetGetValues(devices, list);
    for (CFIndex k = 0; k < n; ++k) visit((IOHIDDeviceRef)list[k]);
    free(list);
    if (devices) CFRelease(devices);
}

static void listen_to_reports(IOHIDManagerRef manager, IOHIDDeviceRef d)
{
    static const void *key = &key;
    struct iokit_target *t = asked_of(manager)->report;
    CFMutableDataRef buffer = (CFMutableDataRef)(uintptr_t)objc_getAssociatedObject((id)(uintptr_t)d, key);
    if (!buffer) {
        CFIndex length = 64;
        CFTypeRef most = IOHIDDeviceGetProperty(d, CFSTR(kIOHIDMaxInputReportSizeKey));
        if (most && CFGetTypeID(most) == CFNumberGetTypeID()) CFNumberGetValue(most, kCFNumberCFIndexType, &length);
        buffer = CFDataCreateMutable(NULL, 0);
        CFDataSetLength(buffer, length);
        objc_setAssociatedObject((id)(uintptr_t)d, key, (id)(uintptr_t)buffer, OBJC_ASSOCIATION_RETAIN);
        CFRelease(buffer);
    }
    IOHIDDeviceRegisterInputReportCallback(d, CFDataGetMutableBytePtr(buffer), CFDataGetLength(buffer), CALLBACK_OR_NULL(t, manager_report_callback), t);
}

static void open_one(IOHIDManagerRef manager, IOHIDDeviceRef d)
{
    struct asked *a = asked_of(manager);
    if (pads_hide(d) || iokit_refuses_devices()) return;
    IOReturn r = IOHIDDeviceOpen(d, a->options);
    if (r != kIOReturnSuccess) s32_debug("iohid: opening a manager's device returned 0x%08x", (unsigned)r);
    if (a->values) IOHIDDeviceSetInputValueMatchingMultiple(d, a->values);
    if (a->value) IOHIDDeviceRegisterInputValueCallback(d, manager_value_callback, a->value);
    if (a->report) listen_to_reports(manager, d);
}

static int one_by_one(IOHIDManagerRef manager) { return asked_of(manager)->open && asked_of(manager)->wide && !iokit_refuses_devices(); }

static IOReturn open_manager(IOHIDManagerRef manager)
{
    struct asked *a = asked_of(manager);
    __block IOOptionBits options = a->options;
    if (iokit_refuses_devices() || !a->matched) return kIOReturnSuccess;
    if (a->wide) {
        each_device(manager, ^(IOHIDDeviceRef d) { open_one(manager, d); });
        return kIOReturnSuccess;
    }
    each_device(manager, ^(IOHIDDeviceRef d) { options = pads_open_options(d, options); });
    return IOHIDManagerOpen(manager, options);
}

static IOReturn close_manager(IOHIDManagerRef manager)
{
    struct asked *a = asked_of(manager);
    if (one_by_one(manager)) each_device(manager, ^(IOHIDDeviceRef d) { if (!pads_hide(d)) IOHIDDeviceClose(d, 0); });
    int open = a->open, host = open && a->matched && !a->wide && !iokit_refuses_devices();
    a->open = 0;
    IOReturn r = IOHIDManagerClose(manager, 0);
    return host ? r : open ? kIOReturnSuccess : kIOReturnNotOpen;
}

static int is_number(CFDictionaryRef d, CFStringRef key, int64_t *value)
{
    CFTypeRef n = CFDictionaryGetValue(d, key);
    return n && CFGetTypeID(n) == CFNumberGetTypeID() && CFNumberGetValue(n, kCFNumberSInt64Type, value);
}

static int names_a_pad(CFDictionaryRef d, CFStringRef page_key, CFStringRef usage_key)
{
    int64_t page = 0, usage = 0;
    if (!is_number(d, page_key, &page) || !is_number(d, usage_key, &usage) || page != kHIDPage_GenericDesktop) return 0;
    return usage == kHIDUsage_GD_Joystick || usage == kHIDUsage_GD_GamePad || usage == kHIDUsage_GD_MultiAxisController;
}

static int only_pads(CFArrayRef matching)
{
    CFIndex n = matching ? CFArrayGetCount(matching) : 0, pads = 0;
    for (CFIndex k = 0; k < n; ++k) {
        CFTypeRef d = CFArrayGetValueAtIndex(matching, k);
        if (!d || CFGetTypeID(d) != CFDictionaryGetTypeID()) return 0;
        CFTypeRef pairs = CFDictionaryGetValue(d, CFSTR(kIOHIDDeviceUsagePairsKey));
        pads += names_a_pad(d, CFSTR(kIOHIDDeviceUsagePageKey), CFSTR(kIOHIDDeviceUsageKey)) ||
                names_a_pad(d, CFSTR(kIOHIDPrimaryUsagePageKey), CFSTR(kIOHIDPrimaryUsageKey)) ||
                (pairs && CFGetTypeID(pairs) == CFArrayGetTypeID() && only_pads(pairs));
    }
    return n && pads == n;
}

static void device_found(void *context, IOReturn result, void *sender, IOHIDDeviceRef d)
{
    (void)context;
    struct asked *a = asked_of(sender);
    if (one_by_one(sender)) open_one(sender, d);
    if (a->found && !pads_hide(d)) hid_device_callback(a->found, result, sender, d);
}

static void device_lost(void *context, IOReturn result, void *sender, IOHIDDeviceRef d)
{
    if (!pads_hide(d)) hid_device_callback(context, result, sender, d);
}

BRIDGE(b_IOHIDManagerCreate)
{
    IOOptionBits options = A(c, 1) & ~(IOOptionBits)kIOHIDManagerOptionUsePersistentProperties;
    IOHIDManagerRef m = IOHIDManagerCreate(kCFAllocatorDefault, options);
    if (m) IOHIDManagerRegisterDeviceMatchingCallback(m, device_found, NULL);
    RGIVE(c, m);
}

BRIDGE(b_IOHIDManagerOpen)
{
    IOHIDManagerRef m = MANAGER(0);
    if (!m) {
        R32(c, (uint32_t)kIOReturnBadArgument);
        return;
    }
    struct asked *a = asked_of(m);
    pads_client_open(pads_manager(m), 1);
    IOReturn r = kIOReturnSuccess;
    if (!a->open) {
        a->open = 1;
        a->options = A(c, 1);
        r = open_manager(m);
    }
    R32(c, (uint32_t)r);
}

BRIDGE(b_IOHIDManagerClose)
{
    IOHIDManagerRef m = MANAGER(0);
    if (m) pads_client_open(pads_manager(m), 0);
    R32(c, m ? (uint32_t)close_manager(m) : (uint32_t)kIOReturnBadArgument);
}

/* The devices the manager has when this is called again are not its devices any more. */
static void match(IOHIDManagerRef m, CFArrayRef list)
{
    struct asked *a = asked_of(m);
    int open = a->open;
    if (open && a->matched) close_manager(m);
    a->matched = 1;
    a->wide = !only_pads(list);
    s32_debug("iohid: a manager looks for %s", !a->wide ? "game pads" : list ? "mice, keyboards or others" : "every device");
    a->open = open;
    IOHIDManagerSetDeviceMatchingMultiple(m, list);
    pads_client_match(pads_manager(m), list);
    if (!open) return;
    IOReturn r = open_manager(m);
    if (r != kIOReturnSuccess) s32_debug("iohid: IOHIDManagerOpen returned 0x%08x", (unsigned)r);
}

BRIDGE(b_IOHIDManagerGetProperty)
{
    IOHIDManagerRef m = MANAGER(0);
    CFStringRef key = object(c, 1);
    RCF(c, m && key ? IOHIDManagerGetProperty(m, key) : NULL);
}

BRIDGE(b_IOHIDManagerSetProperty)
{
    IOHIDManagerRef m = MANAGER(0);
    CFStringRef key = object(c, 1);
    CFTypeRef value = object(c, 2);
    Boolean ok = m && key && value ? IOHIDManagerSetProperty(m, key, value) : false;
    if (ok) CFDictionarySetValue(manager_properties(m, 1), key, value);
    RBOOL(c, ok);
}

BRIDGE(b_IOHIDManagerSaveToPropertyDomain)
{
    IOHIDManagerRef m = MANAGER(0);
    CFStringRef application = object(c, 1), user = object(c, 2), host = object(c, 3);
    CFDictionaryRef properties = m ? manager_properties(m, 0) : NULL;
    if (!properties || !application || !user || !host) return;
    CFIndex count = CFDictionaryGetCount(properties);
    const void **keys = calloc((size_t)(count ? count : 1), 2 * sizeof(void *));
    if (!keys) return;
    const void **values = keys + (count ? count : 1);
    CFDictionaryGetKeysAndValues(properties, keys, values);
    for (CFIndex k = 0; k < count; ++k) s32_prefs_set_value(keys[k], values[k], application, user, host);
    s32_prefs_synchronize(application, user, host);
    free(keys);
}

BRIDGE(b_IOHIDManagerCopyDevices)
{
    IOHIDManagerRef m = MANAGER(0);
    if (!m) {
        R32(c, 0);
        return;
    }
    struct pad_client *client = pads_manager(m);
    CFSetRef host = IOHIDManagerCopyDevices(m);
    RGIVE(c, pads_copy_devices(client, host));
    if (host) CFRelease(host);
}

BRIDGE(b_IOHIDManagerSetDeviceMatching)
{
    IOHIDManagerRef m = MANAGER(0);
    if (!m) return;
    const void *one = object(c, 1);
    CFArrayRef list = one ? CFArrayCreate(NULL, &one, 1, &kCFTypeArrayCallBacks) : NULL;
    match(m, list);
    if (list) CFRelease(list);
}

BRIDGE(b_IOHIDManagerSetDeviceMatchingMultiple)
{
    IOHIDManagerRef m = MANAGER(0);
    if (!m) return;
    CFArrayRef list = cf_array_of_objects(object(c, 1));
    match(m, list);
    if (list) CFRelease(list);
}

static void match_values(IOHIDManagerRef m, CFArrayRef list)
{
    struct asked *a = asked_of(m);
    IOHIDManagerSetInputValueMatchingMultiple(m, list);
    if (a->values) CFRelease(a->values);
    a->values = list ? CFRetain(list) : NULL;
    if (one_by_one(m)) each_device(m, ^(IOHIDDeviceRef d) { if (!pads_hide(d)) IOHIDDeviceSetInputValueMatchingMultiple(d, list); });
    pads_client_match_values(pads_manager(m), list);
}

BRIDGE(b_IOHIDManagerSetInputValueMatching)
{
    IOHIDManagerRef m = MANAGER(0);
    if (!m) return;
    const void *one = object(c, 1);
    CFArrayRef list = one ? CFArrayCreate(NULL, &one, 1, &kCFTypeArrayCallBacks) : NULL;
    match_values(m, list);
    if (list) CFRelease(list);
}

BRIDGE(b_IOHIDManagerSetInputValueMatchingMultiple)
{
    IOHIDManagerRef m = MANAGER(0);
    if (!m) return;
    CFArrayRef list = cf_array_of_objects(object(c, 1));
    match_values(m, list);
    if (list) CFRelease(list);
}

BRIDGE(b_IOHIDManagerScheduleWithRunLoop)
{
    IOHIDManagerRef m = MANAGER(0);
    CFRunLoopRef loop = (CFRunLoopRef)object(c, 1);
    CFStringRef mode = object(c, 2);
    if (m && loop && mode) {
        IOHIDManagerScheduleWithRunLoop(m, loop, mode);
        pads_client_schedule(pads_manager(m), loop, mode, 1);
    }
}

BRIDGE(b_IOHIDManagerUnscheduleFromRunLoop)
{
    IOHIDManagerRef m = MANAGER(0);
    CFRunLoopRef loop = (CFRunLoopRef)object(c, 1);
    CFStringRef mode = object(c, 2);
    if (m && loop && mode) {
        IOHIDManagerUnscheduleFromRunLoop(m, loop, mode);
        pads_client_schedule(pads_manager(m), loop, mode, 0);
    }
}

BRIDGE(b_IOHIDManagerRegisterDeviceMatchingCallback)
{
    IOHIDManagerRef m = MANAGER(0);
    struct iokit_target *t = target_arg(c, 1);
    if (!m) return;
    asked_of(m)->found = t;
    pads_client_callback(pads_manager(m), PAD_FOUND, t);
}

BRIDGE(b_IOHIDManagerRegisterDeviceRemovalCallback)
{
    IOHIDManagerRef m = MANAGER(0);
    struct iokit_target *t = target_arg(c, 1);
    if (m) IOHIDManagerRegisterDeviceRemovalCallback(m, CALLBACK_OR_NULL(t, device_lost), t);
    if (m) pads_client_callback(pads_manager(m), PAD_LOST, t);
}

BRIDGE(b_IOHIDManagerRegisterInputValueCallback)
{
    IOHIDManagerRef m = MANAGER(0);
    struct iokit_target *t = target_arg(c, 1);
    if (!m) return;
    struct iokit_target *of = t ? t : asked_of(m)->value; /* a callback is known by its context, also to take it away */
    asked_of(m)->value = t;
    IOHIDManagerRegisterInputValueCallback(m, CALLBACK_OR_NULL(t, manager_value_callback), of);
    if (one_by_one(m)) each_device(m, ^(IOHIDDeviceRef d) {
        if (!pads_hide(d)) IOHIDDeviceRegisterInputValueCallback(d, CALLBACK_OR_NULL(t, manager_value_callback), of);
    });
    pads_client_callback(pads_manager(m), PAD_VALUE, t);
}

BRIDGE(b_IOHIDManagerRegisterInputReportCallback)
{
    IOHIDManagerRef m = MANAGER(0);
    struct iokit_target *t = target_arg(c, 1);
    if (!m) return;
    asked_of(m)->report = t;
    IOHIDManagerRegisterInputReportCallback(m, CALLBACK_OR_NULL(t, manager_report_callback), t);
    if (one_by_one(m)) each_device(m, ^(IOHIDDeviceRef d) { if (!pads_hide(d)) listen_to_reports(m, d); });
    pads_client_callback(pads_manager(m), PAD_REPORT, t);
}

BRIDGE(b_IOHIDDeviceCreate)
{
    pads_start();
    struct pad *made = pads_in_place_of(A(c, 1));
    if (made) {
        RGIVE(c, iokit_device_is_gone(A(c, 1)) ? NULL : pad_create_device(made));
        return;
    }
    RGIVE(c, A(c, 1) && iokit_refuses_devices() ? NULL : IOHIDDeviceCreate(kCFAllocatorDefault, A(c, 1)));
}

BRIDGE(b_IOHIDDeviceGetService)
{
    IOHIDDeviceRef d = DEVICE(0);
    R32(c, PAD(0) ? pad_service(PAD(0)) : d ? IOHIDDeviceGetService(d) : 0);
}

BRIDGE(b_IOHIDDeviceOpen)
{
    if (PAD(0)) {
        pads_client_open(PAD_CLIENT(0), 1);
        R32(c, (uint32_t)kIOReturnSuccess);
        return;
    }
    IOHIDDeviceRef d = DEVICE(0);
    if (!d) R32(c, (uint32_t)kIOReturnBadArgument);
    else if (iokit_refuses_devices()) R32(c, (uint32_t)kIOReturnNotPermitted);
    else R32(c, (uint32_t)IOHIDDeviceOpen(d, pads_open_options(d, A(c, 1))));
}

BRIDGE(b_IOHIDDeviceClose)
{
    if (PAD(0)) {
        int open = pad_is_open(PAD(0));
        pads_client_open(PAD_CLIENT(0), 0);
        R32(c, (uint32_t)(open ? kIOReturnSuccess : kIOReturnNotOpen));
        return;
    }
    IOHIDDeviceRef d = DEVICE(0);
    R32(c, d ? (uint32_t)IOHIDDeviceClose(d, A(c, 1)) : (uint32_t)kIOReturnBadArgument);
}

BRIDGE(b_IOHIDDeviceConformsTo)
{
    if (PAD(0)) {
        RBOOL(c, pad_conforms(PAD(0), A(c, 1), A(c, 2)));
        return;
    }
    IOHIDDeviceRef d = DEVICE(0);
    RBOOL(c, d && IOHIDDeviceConformsTo(d, A(c, 1), A(c, 2)));
}

BRIDGE(b_IOHIDDeviceGetProperty)
{
    if (PAD(0)) {
        RCF(c, A(c, 1) ? pad_property(PAD(0), object(c, 1)) : NULL);
        return;
    }
    IOHIDDeviceRef d = DEVICE(0);
    CFStringRef key = object(c, 1);
    RCF(c, d && key ? IOHIDDeviceGetProperty(d, key) : NULL);
}

BRIDGE(b_IOHIDDeviceSetProperty)
{
    if (PAD(0)) {
        int ok = object(c, 1) && object(c, 2);
        if (ok) pad_set_property(PAD(0), object(c, 1), object(c, 2));
        RBOOL(c, ok);
        return;
    }
    IOHIDDeviceRef d = DEVICE(0);
    CFStringRef key = object(c, 1);
    CFTypeRef value = object(c, 2);
    RBOOL(c, d && key && IOHIDDeviceSetProperty(d, key, value));
}

BRIDGE(b_IOHIDDeviceCopyMatchingElements)
{
    if (PAD(0)) {
        RGIVE(c, pad_copy_elements(PAD(0), object(c, 1)));
        return;
    }
    IOHIDDeviceRef d = DEVICE(0);
    RGIVE(c, d ? IOHIDDeviceCopyMatchingElements(d, object(c, 1), A(c, 2)) : NULL);
}

BRIDGE(b_IOHIDDeviceScheduleWithRunLoop)
{
    IOHIDDeviceRef d = DEVICE(0);
    CFRunLoopRef loop = (CFRunLoopRef)object(c, 1);
    CFStringRef mode = object(c, 2);
    if (d && loop && mode) IOHIDDeviceScheduleWithRunLoop(d, loop, mode);
    else if (PAD(0) && loop && mode) pads_client_schedule(PAD_CLIENT(0), loop, mode, 1);
}

BRIDGE(b_IOHIDDeviceUnscheduleFromRunLoop)
{
    IOHIDDeviceRef d = DEVICE(0);
    CFRunLoopRef loop = (CFRunLoopRef)object(c, 1);
    CFStringRef mode = object(c, 2);
    if (d && loop && mode) IOHIDDeviceUnscheduleFromRunLoop(d, loop, mode);
    else if (PAD(0) && loop && mode) pads_client_schedule(PAD_CLIENT(0), loop, mode, 0);
}

BRIDGE(b_IOHIDDeviceRegisterRemovalCallback)
{
    IOHIDDeviceRef d = DEVICE(0);
    struct iokit_target *t = target_arg(c, 1);
    if (d) IOHIDDeviceRegisterRemovalCallback(d, CALLBACK_OR_NULL(t, hid_callback), t);
    else if (PAD(0)) pads_client_callback(PAD_CLIENT(0), PAD_LOST, t);
}

BRIDGE(b_IOHIDDeviceRegisterInputValueCallback)
{
    IOHIDDeviceRef d = DEVICE(0);
    struct iokit_target *t = target_arg(c, 1);
    if (d) IOHIDDeviceRegisterInputValueCallback(d, CALLBACK_OR_NULL(t, hid_value_callback), t);
    else if (PAD(0)) pads_client_callback(PAD_CLIENT(0), PAD_VALUE, t);
}

BRIDGE(b_IOHIDDeviceRegisterInputReportCallback)
{
    IOHIDDeviceRef d = DEVICE(0);
    struct iokit_target *t = target_arg(c, 3);
    if (d) IOHIDDeviceRegisterInputReportCallback(d, AP(c, 1), index_arg(c, 2), CALLBACK_OR_NULL(t, hid_report_callback), t);
    else if (PAD(0)) {
        pads_client_buffer(PAD_CLIENT(0), A(c, 1), index_arg(c, 2));
        pads_client_callback(PAD_CLIENT(0), PAD_REPORT, t);
    }
}

BRIDGE(b_IOHIDDeviceSetInputValueMatching)
{
    IOHIDDeviceRef d = DEVICE(0);
    const void *match = object(c, 1);
    if (d) IOHIDDeviceSetInputValueMatching(d, match);
    else if (PAD(0)) {
        CFArrayRef list = match ? CFArrayCreate(NULL, &match, 1, &kCFTypeArrayCallBacks) : NULL;
        pads_client_match_values(PAD_CLIENT(0), list);
        if (list) CFRelease(list);
    }
}

BRIDGE(b_IOHIDDeviceSetInputValueMatchingMultiple)
{
    IOHIDDeviceRef d = DEVICE(0);
    if (!d && !PAD(0)) return;
    CFArrayRef list = cf_array_of_objects(object(c, 1));
    if (d) IOHIDDeviceSetInputValueMatchingMultiple(d, list);
    else pads_client_match_values(PAD_CLIENT(0), list);
    if (list) CFRelease(list);
}

static IOReturn set_pad_value(struct gcall *c)
{
    return PAD_ELEMENT(1) && PAD_VALUE_ARG(2) ? pad_set_value(PAD(0), PAD_ELEMENT(1), PAD_VALUE_ARG(2)) : kIOReturnBadArgument;
}

static IOReturn set_pad_values(const void *device, CFDictionaryRef multiple)
{
    CFIndex n = multiple ? CFDictionaryGetCount(multiple) : 0;
    const void **keys = calloc(2 * (size_t)n + 1, sizeof(*keys));
    IOReturn r = n ? kIOReturnSuccess : kIOReturnBadArgument;
    if (n) CFDictionaryGetKeysAndValues(multiple, keys, keys + n);
    for (CFIndex k = 0; k < n && r == kIOReturnSuccess; ++k)
        r = pad_element(keys[k]) && pad_value(keys[n + k]) ? pad_set_value(device, keys[k], keys[n + k]) : kIOReturnBadArgument;
    free(keys);
    return r;
}

static IOReturn copy_pad_values(const void *device, CFArrayRef elements, uint32_t out)
{
    if (!pad_is_open(device)) return kIOReturnNotOpen;
    if (!elements || !out) return kIOReturnBadArgument;
    CFMutableDictionaryRef found = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    for (CFIndex k = 0; k < CFArrayGetCount(elements); ++k) {
        const void *e = pad_element(CFArrayGetValueAtIndex(elements, k)), *value = e ? pad_current_value(device, e) : NULL;
        if (value) CFDictionarySetValue(found, e, value);
    }
    gw32(out, cf_give(found));
    return kIOReturnSuccess;
}

static void call_back(struct gcall *c, unsigned function, IOReturn r, uint32_t item)
{
    uint32_t args[4] = {A(c, function + 1), (uint32_t)r, A(c, 0), item};
    if (A(c, function) && r == kIOReturnSuccess) cpu_call(A(c, function), args, 4);
    R32(c, (uint32_t)r);
}

BRIDGE(b_IOHIDDeviceSetValue)
{
    if (PAD(0)) {
        R32(c, (uint32_t)set_pad_value(c));
        return;
    }
    IOHIDDeviceRef d = DEVICE(0);
    IOHIDElementRef e = ELEMENT(1);
    IOHIDValueRef v = VALUE(2);
    R32(c, d && e && v ? (uint32_t)IOHIDDeviceSetValue(d, e, v) : (uint32_t)kIOReturnBadArgument);
}

BRIDGE(b_IOHIDDeviceSetValueMultiple)
{
    if (PAD(0)) {
        R32(c, (uint32_t)set_pad_values(PAD(0), object(c, 1)));
        return;
    }
    IOHIDDeviceRef d = DEVICE(0);
    CFDictionaryRef multiple = object(c, 1);
    R32(c, d && multiple ? (uint32_t)IOHIDDeviceSetValueMultiple(d, multiple) : (uint32_t)kIOReturnBadArgument);
}

BRIDGE(b_IOHIDDeviceSetValueWithCallback)
{
    if (PAD(0)) {
        call_back(c, 5, set_pad_value(c), A(c, 2));
        return;
    }
    IOHIDDeviceRef d = DEVICE(0);
    IOHIDElementRef e = ELEMENT(1);
    IOHIDValueRef v = VALUE(2);
    struct iokit_target *t = target_arg(c, 5);
    R32(c, d && e && v ? (uint32_t)IOHIDDeviceSetValueWithCallback(d, e, v, AD(c, 3), CALLBACK_OR_NULL(t, hid_value_callback), t)
                       : (uint32_t)kIOReturnBadArgument);
}

BRIDGE(b_IOHIDDeviceSetValueMultipleWithCallback)
{
    if (PAD(0)) {
        call_back(c, 4, set_pad_values(PAD(0), object(c, 1)), A(c, 1));
        return;
    }
    IOHIDDeviceRef d = DEVICE(0);
    CFDictionaryRef multiple = object(c, 1);
    struct iokit_target *t = target_arg(c, 4);
    R32(c, d && multiple ? (uint32_t)IOHIDDeviceSetValueMultipleWithCallback(d, multiple, AD(c, 2),
                                                                             CALLBACK_OR_NULL(t, hid_multiple_callback), t)
                         : (uint32_t)kIOReturnBadArgument);
}

static IOReturn get_pad_value(struct gcall *c)
{
    if (!pad_is_open(PAD(0))) return kIOReturnNotOpen;
    const void *value = PAD_ELEMENT(1) && A(c, 2) ? pad_current_value(PAD(0), PAD_ELEMENT(1)) : NULL;
    if (value) gw32(A(c, 2), cf_out(value));
    return value ? kIOReturnSuccess : kIOReturnBadArgument;
}

static void get_value(struct gcall *c, uint32_t options)
{
    if (PAD(0)) {
        R32(c, (uint32_t)get_pad_value(c));
        return;
    }
    IOHIDDeviceRef d = DEVICE(0);
    IOHIDElementRef e = ELEMENT(1);
    IOHIDValueRef value = NULL;
    if (!d || !e || !A(c, 2)) {
        R32(c, (uint32_t)kIOReturnBadArgument);
        return;
    }
    IOReturn r = options ? IOHIDDeviceGetValueWithOptions(d, e, &value, options) : IOHIDDeviceGetValue(d, e, &value);
    if (r == kIOReturnSuccess) gw32(A(c, 2), cf_out(value));
    R32(c, (uint32_t)r);
}
BRIDGE(b_IOHIDDeviceGetValue) { get_value(c, 0); }
BRIDGE(b_IOHIDDeviceGetValueWithOptions) { get_value(c, A(c, 3)); }

BRIDGE(b_IOHIDDeviceGetValueWithCallback)
{
    if (PAD(0)) {
        IOReturn r = get_pad_value(c);
        call_back(c, 5, r, r == kIOReturnSuccess ? gr32(A(c, 2)) : 0);
        return;
    }
    IOHIDDeviceRef d = DEVICE(0);
    IOHIDElementRef e = ELEMENT(1);
    if (!d || !e || !A(c, 2)) {
        R32(c, (uint32_t)kIOReturnBadArgument);
        return;
    }
    IOHIDValueRef value = NULL;
    IOReturn r;
    if (!A(c, 5)) {
        r = IOHIDDeviceGetValueWithCallback(d, e, &value, AD(c, 3), NULL, NULL);
    } else {
        struct hid_once *o = once_new(c, 5);
        if (!o) {
            R32(c, (uint32_t)kIOReturnNoMemory);
            return;
        }
        r = IOHIDDeviceGetValueWithCallback(d, e, &o->value, AD(c, 3), once_value, o);
        value = __atomic_load_n(&o->value, __ATOMIC_ACQUIRE);
        once_finish(o, r);
    }
    if (r == kIOReturnSuccess && value) gw32(A(c, 2), cf_out(value));
    R32(c, (uint32_t)r);
}

BRIDGE(b_IOHIDDeviceCopyValueMultiple)
{
    if (PAD(0)) {
        CFArrayRef list = cf_array_of_objects(object(c, 1));
        R32(c, (uint32_t)copy_pad_values(PAD(0), list, A(c, 2)));
        if (list) CFRelease(list);
        return;
    }
    IOHIDDeviceRef d = DEVICE(0);
    CFDictionaryRef multiple = NULL;
    if (!d) {
        R32(c, (uint32_t)kIOReturnBadArgument);
        return;
    }
    CFArrayRef list = cf_array_of_objects(object(c, 1));
    IOReturn r = IOHIDDeviceCopyValueMultiple(d, list, A(c, 2) ? &multiple : NULL);
    if (list) CFRelease(list);
    if (r == kIOReturnSuccess && A(c, 2)) gw32(A(c, 2), multiple ? cf_give(multiple) : 0);
    R32(c, (uint32_t)r);
}

BRIDGE(b_IOHIDDeviceCopyValueMultipleWithCallback)
{
    if (PAD(0)) {
        CFArrayRef list = cf_array_of_objects(object(c, 1));
        IOReturn r = copy_pad_values(PAD(0), list, A(c, 2));
        if (list) CFRelease(list);
        call_back(c, 5, r, r == kIOReturnSuccess ? gr32(A(c, 2)) : 0);
        return;
    }
    IOHIDDeviceRef d = DEVICE(0);
    if (!d) {
        R32(c, (uint32_t)kIOReturnBadArgument);
        return;
    }
    CFDictionaryRef multiple = NULL;
    IOReturn r;
    if (!A(c, 5)) {
        r = IOHIDDeviceCopyValueMultipleWithCallback(d, object(c, 1), A(c, 2) ? &multiple : NULL, AD(c, 3), NULL, NULL);
    } else {
        struct hid_once *o = once_new(c, 5);
        if (!o) {
            R32(c, (uint32_t)kIOReturnNoMemory);
            return;
        }
        r = IOHIDDeviceCopyValueMultipleWithCallback(d, object(c, 1), A(c, 2) ? &o->multiple : NULL, AD(c, 3),
                                                     once_multiple, o);
        multiple = __atomic_load_n(&o->multiple, __ATOMIC_ACQUIRE);
        once_finish(o, r);
    }
    if (r == kIOReturnSuccess && A(c, 2) && multiple) gw32(A(c, 2), cf_give(multiple));
    R32(c, (uint32_t)r);
}

BRIDGE(b_IOHIDDeviceSetReport)
{
    if (PAD(0)) {
        R32(c, (uint32_t)kIOReturnUnsupported);
        return;
    }
    IOHIDDeviceRef d = DEVICE(0);
    R32(c, d ? (uint32_t)IOHIDDeviceSetReport(d, A(c, 1), index_arg(c, 2), AP(c, 3), index_arg(c, 4))
             : (uint32_t)kIOReturnBadArgument);
}

BRIDGE(b_IOHIDDeviceSetReportWithCallback)
{
    if (PAD(0)) {
        R32(c, (uint32_t)kIOReturnUnsupported);
        return;
    }
    IOHIDDeviceRef d = DEVICE(0);
    struct iokit_target *t = target_arg(c, 7);
    R32(c, d ? (uint32_t)IOHIDDeviceSetReportWithCallback(d, A(c, 1), index_arg(c, 2), AP(c, 3), index_arg(c, 4), AD(c, 5),
                                                          CALLBACK_OR_NULL(t, hid_report_callback), t)
             : (uint32_t)kIOReturnBadArgument);
}

BRIDGE(b_IOHIDDeviceGetReport)
{
    if (PAD(0) && A(c, 3) && A(c, 4)) {
        CFIndex length = (int32_t)gr32(A(c, 4));
        IOReturn r = pad_get_report(PAD(0), A(c, 1), A(c, 2), AP(c, 3), &length);
        gw32(A(c, 4), (uint32_t)length);
        R32(c, (uint32_t)r);
        return;
    }
    IOHIDDeviceRef d = DEVICE(0);
    if (!d || !A(c, 4)) {
        R32(c, (uint32_t)kIOReturnBadArgument);
        return;
    }
    CFIndex length = (int32_t)gr32(A(c, 4));
    IOReturn r = IOHIDDeviceGetReport(d, A(c, 1), index_arg(c, 2), AP(c, 3), &length);
    gw32(A(c, 4), (uint32_t)length);
    R32(c, (uint32_t)r);
}

BRIDGE(b_IOHIDDeviceGetReportWithCallback)
{
    if (PAD(0)) {
        R32(c, (uint32_t)kIOReturnUnsupported);
        return;
    }
    IOHIDDeviceRef d = DEVICE(0);
    if (!d || !A(c, 4)) {
        R32(c, (uint32_t)kIOReturnBadArgument);
        return;
    }
    CFIndex length = (int32_t)gr32(A(c, 4));
    IOReturn r;
    if (!A(c, 7)) {
        r = IOHIDDeviceGetReport(d, A(c, 1), index_arg(c, 2), AP(c, 3), &length);
    } else {
        struct hid_once *o = once_new(c, 7);
        if (!o) {
            R32(c, (uint32_t)kIOReturnNoMemory);
            return;
        }
        o->length = length;
        r = IOHIDDeviceGetReportWithCallback(d, A(c, 1), index_arg(c, 2), AP(c, 3), &o->length, AD(c, 5), once_report, o);
        length = __atomic_load_n(&o->length, __ATOMIC_ACQUIRE);
        once_finish(o, r);
    }
    gw32(A(c, 4), (uint32_t)length);
    R32(c, (uint32_t)r);
}

#define ELEMENT_WORD(name, call, of_pad)                                                                                    \
    BRIDGE(name)                                                                                                       \
    {                                                                                                                  \
        IOHIDElementRef e = ELEMENT(0);                                                                                \
        const struct pad_element *p = e ? NULL : pad_element_info(PAD_ELEMENT(0));                                     \
        R32(c, e ? (uint32_t)call(e) : p ? (uint32_t)(of_pad) : 0);                                                    \
    }

#define ELEMENT_BOOL(name, call, of_pad)                                                                                    \
    BRIDGE(name)                                                                                                       \
    {                                                                                                                  \
        IOHIDElementRef e = ELEMENT(0);                                                                                \
        const struct pad_element *p = e ? NULL : pad_element_info(PAD_ELEMENT(0));                                     \
        RBOOL(c, e ? call(e) : p ? (of_pad) : 0);                                                                      \
    }

#define ELEMENT_OBJECT(name, call, of_pad)                                                                                  \
    BRIDGE(name)                                                                                                       \
    {                                                                                                                  \
        IOHIDElementRef e = ELEMENT(0);                                                                                \
        const void *p = e ? NULL : PAD_ELEMENT(0);                                                                     \
        RCF(c, e ? call(e) : p ? (of_pad) : NULL);                                                                     \
    }

ELEMENT_WORD(b_IOHIDElementGetCookie, IOHIDElementGetCookie, p->cookie)
ELEMENT_WORD(b_IOHIDElementGetType, IOHIDElementGetType, p->type)
ELEMENT_WORD(b_IOHIDElementGetCollectionType, IOHIDElementGetCollectionType, p->collection)
ELEMENT_WORD(b_IOHIDElementGetUsagePage, IOHIDElementGetUsagePage, p->page)
ELEMENT_WORD(b_IOHIDElementGetUsage, IOHIDElementGetUsage, p->usage)
ELEMENT_WORD(b_IOHIDElementGetUnit, IOHIDElementGetUnit, p->unit)
ELEMENT_WORD(b_IOHIDElementGetUnitExponent, IOHIDElementGetUnitExponent, p->unit_exponent)
ELEMENT_WORD(b_IOHIDElementGetReportID, IOHIDElementGetReportID, p->report)
ELEMENT_WORD(b_IOHIDElementGetReportSize, IOHIDElementGetReportSize, p->size * p->count)
ELEMENT_WORD(b_IOHIDElementGetReportCount, IOHIDElementGetReportCount, p->count)
ELEMENT_WORD(b_IOHIDElementGetLogicalMin, IOHIDElementGetLogicalMin, p->logical_min)
ELEMENT_WORD(b_IOHIDElementGetLogicalMax, IOHIDElementGetLogicalMax, p->logical_max)
ELEMENT_WORD(b_IOHIDElementGetPhysicalMin, IOHIDElementGetPhysicalMin, p->physical_min)
ELEMENT_WORD(b_IOHIDElementGetPhysicalMax, IOHIDElementGetPhysicalMax, p->physical_max)
ELEMENT_BOOL(b_IOHIDElementIsVirtual, IOHIDElementIsVirtual, 0)
ELEMENT_BOOL(b_IOHIDElementIsRelative, IOHIDElementIsRelative, p->flags >> 2 & 1)
ELEMENT_BOOL(b_IOHIDElementIsWrapping, IOHIDElementIsWrapping, p->flags >> 3 & 1)
ELEMENT_BOOL(b_IOHIDElementIsArray, IOHIDElementIsArray, p->type != kIOHIDElementTypeCollection && !(p->flags >> 1 & 1))
ELEMENT_BOOL(b_IOHIDElementIsNonLinear, IOHIDElementIsNonLinear, p->flags >> 4 & 1)
ELEMENT_BOOL(b_IOHIDElementHasPreferredState, IOHIDElementHasPreferredState, !(p->flags >> 5 & 1))
ELEMENT_BOOL(b_IOHIDElementHasNullState, IOHIDElementHasNullState, p->flags >> 6 & 1)
ELEMENT_OBJECT(b_IOHIDElementGetName, IOHIDElementGetName, NULL)
ELEMENT_OBJECT(b_IOHIDElementGetDevice, IOHIDElementGetDevice, pad_element_device(p))
ELEMENT_OBJECT(b_IOHIDElementGetParent, IOHIDElementGetParent, pad_element_parent(p))
ELEMENT_OBJECT(b_IOHIDElementGetChildren, IOHIDElementGetChildren, pad_element_children(p))

BRIDGE(b_IOHIDElementCreateWithDictionary)
{
    CFDictionaryRef d = object(c, 1);
    RGIVE(c, d ? IOHIDElementCreateWithDictionary(kCFAllocatorDefault, d) : NULL);
}

BRIDGE(b_IOHIDElementCopyAttached)
{
    IOHIDElementRef e = ELEMENT(0);
    RGIVE(c, e ? IOHIDElementCopyAttached(e) : NULL);
}

BRIDGE(b_IOHIDElementAttach)
{
    IOHIDElementRef e = ELEMENT(0), other = ELEMENT(1);
    if (e && other) IOHIDElementAttach(e, other);
}

BRIDGE(b_IOHIDElementDetach)
{
    IOHIDElementRef e = ELEMENT(0), other = ELEMENT(1);
    if (e && other) IOHIDElementDetach(e, other);
}

BRIDGE(b_IOHIDElementGetProperty)
{
    const void *p = PAD_ELEMENT(0);
    if (p) {
        RCF(c, A(c, 1) ? pad_element_property(p, object(c, 1)) : NULL);
        return;
    }
    IOHIDElementRef e = ELEMENT(0);
    CFStringRef key = object(c, 1);
    RCF(c, e && key ? IOHIDElementGetProperty(e, key) : NULL);
}

BRIDGE(b_IOHIDElementSetProperty)
{
    const void *p = PAD_ELEMENT(0);
    if (p) {
        int ok = object(c, 1) && object(c, 2);
        if (ok) pad_element_set_property(p, object(c, 1), object(c, 2));
        RBOOL(c, ok);
        return;
    }
    IOHIDElementRef e = ELEMENT(0);
    CFStringRef key = object(c, 1);
    CFTypeRef value = object(c, 2);
    RBOOL(c, e && key && value && IOHIDElementSetProperty(e, key, value));
}

BRIDGE(b_IOHIDValueCreateWithIntegerValue)
{
    if (PAD_ELEMENT(1)) {
        RGIVE(c, pad_value_create_integer(PAD_ELEMENT(1), s32_time_to_host((uint64_t)AQ(c, 2)), (int32_t)A(c, 4)));
        return;
    }
    IOHIDElementRef e = ELEMENT(1);
    RGIVE(c, e ? IOHIDValueCreateWithIntegerValue(kCFAllocatorDefault, e, s32_time_to_host((uint64_t)AQ(c, 2)), index_arg(c, 4)) : NULL);
}

BRIDGE(b_IOHIDValueCreateWithBytes)
{
    if (PAD_ELEMENT(1)) {
        RGIVE(c, A(c, 4) && index_arg(c, 5) > 0
                     ? pad_value_create(PAD_ELEMENT(1), s32_time_to_host((uint64_t)AQ(c, 2)), AP(c, 4), index_arg(c, 5)) : NULL);
        return;
    }
    IOHIDElementRef e = ELEMENT(1);
    CFIndex length = index_arg(c, 5);
    RGIVE(c, e && (A(c, 4) || !length) && length >= 0
                 ? IOHIDValueCreateWithBytes(kCFAllocatorDefault, e, s32_time_to_host((uint64_t)AQ(c, 2)), AP(c, 4), length)
                 : NULL);
}

BRIDGE(b_IOHIDValueCreateWithBytesNoCopy)
{
    if (PAD_ELEMENT(1)) {
        RGIVE(c, A(c, 4) && index_arg(c, 5) > 0
                     ? pad_value_create(PAD_ELEMENT(1), s32_time_to_host((uint64_t)AQ(c, 2)), AP(c, 4), index_arg(c, 5)) : NULL);
        return;
    }
    IOHIDElementRef e = ELEMENT(1);
    CFIndex length = index_arg(c, 5);
    RGIVE(c, e && (A(c, 4) || !length) && length >= 0
                 ? IOHIDValueCreateWithBytesNoCopy(kCFAllocatorDefault, e, s32_time_to_host((uint64_t)AQ(c, 2)), AP(c, 4), length)
                 : NULL);
}

BRIDGE(b_IOHIDValueGetElement)
{
    IOHIDValueRef v = VALUE(0);
    const void *p = v ? NULL : PAD_VALUE_ARG(0);
    RCF(c, v ? (const void *)IOHIDValueGetElement(v) : p ? pad_value_element(p) : NULL);
}

BRIDGE(b_IOHIDValueGetTimeStamp)
{
    IOHIDValueRef v = VALUE(0);
    const void *p = v ? NULL : PAD_VALUE_ARG(0);
    R64(c, v ? s32_time_to_guest(IOHIDValueGetTimeStamp(v)) : p ? s32_time_to_guest(pad_value_time(p)) : 0);
}

BRIDGE(b_IOHIDValueGetLength)
{
    IOHIDValueRef v = VALUE(0);
    const void *p = v ? NULL : PAD_VALUE_ARG(0);
    R32(c, v ? (uint32_t)IOHIDValueGetLength(v) : p ? (uint32_t)CFDataGetLength(pad_value_bytes(p)) : 0);
}

BRIDGE(b_IOHIDValueGetIntegerValue)
{
    IOHIDValueRef v = VALUE(0);
    const void *p = v ? NULL : PAD_VALUE_ARG(0);
    R32(c, v ? (uint32_t)IOHIDValueGetIntegerValue(v) : p ? (uint32_t)pad_value_integer(p) : 0);
}

BRIDGE(b_IOHIDValueGetScaledValue)
{
    IOHIDValueRef v = VALUE(0);
    const void *p = v ? NULL : PAD_VALUE_ARG(0);
    RD(c, v ? IOHIDValueGetScaledValue(v, A(c, 1)) : p ? pad_value_scaled(p, A(c, 1)) : 0.0);
}

BRIDGE(b_IOHIDValueGetBytePtr)
{
    const void *p = PAD_VALUE_ARG(0);
    if (p) {
        CFDataRef data = pad_value_bytes(p);
        R32(c, cf_guest_copy(p, HID_BYTES_COPY, CFDataGetBytePtr(data), (uint32_t)CFDataGetLength(data)));
        return;
    }
    IOHIDValueRef v = VALUE(0);
    const uint8_t *bytes = v ? IOHIDValueGetBytePtr(v) : NULL;
    if (!bytes) {
        R32(c, 0);
        return;
    }
    if (h_in_guest(bytes)) {
        R32(c, h2g(bytes));
        return;
    }
    CFIndex length = IOHIDValueGetLength(v);
    R32(c, cf_guest_copy(v, HID_BYTES_COPY, bytes, length > 0 ? (uint32_t)length : 0));
}

BRIDGE(b_IOHIDQueueCreate)
{
    if (PAD(1)) {
        RGIVE(c, pad_queue_create(PAD(1), index_arg(c, 2)));
        return;
    }
    IOHIDDeviceRef d = DEVICE(1);
    RGIVE(c, d ? IOHIDQueueCreate(kCFAllocatorDefault, d, index_arg(c, 2), A(c, 3)) : NULL);
}

BRIDGE(b_IOHIDQueueGetDevice)
{
    struct pad_client *p = PAD_QUEUE_ARG(0);
    if (p) {
        RCF(c, pad_queue_device(p));
        return;
    }
    IOHIDQueueRef q = QUEUE(0);
    RCF(c, q ? IOHIDQueueGetDevice(q) : NULL);
}

BRIDGE(b_IOHIDQueueGetDepth)
{
    struct pad_client *p = PAD_QUEUE_ARG(0);
    if (p) {
        R32(c, (uint32_t)pad_queue_depth(p, -1));
        return;
    }
    IOHIDQueueRef q = QUEUE(0);
    R32(c, q ? (uint32_t)IOHIDQueueGetDepth(q) : 0);
}

BRIDGE(b_IOHIDQueueSetDepth)
{
    struct pad_client *p = PAD_QUEUE_ARG(0);
    if (p) {
        pad_queue_depth(p, index_arg(c, 1));
        return;
    }
    IOHIDQueueRef q = QUEUE(0);
    if (q) IOHIDQueueSetDepth(q, index_arg(c, 1));
}

BRIDGE(b_IOHIDQueueAddElement)
{
    struct pad_client *p = PAD_QUEUE_ARG(0);
    if (p) {
        if (PAD_ELEMENT(1)) pad_queue_element(p, PAD_ELEMENT(1), 1);
        return;
    }
    IOHIDQueueRef q = QUEUE(0);
    IOHIDElementRef e = ELEMENT(1);
    if (q && e) IOHIDQueueAddElement(q, e);
}

BRIDGE(b_IOHIDQueueRemoveElement)
{
    struct pad_client *p = PAD_QUEUE_ARG(0);
    if (p) {
        if (PAD_ELEMENT(1)) pad_queue_element(p, PAD_ELEMENT(1), 0);
        return;
    }
    IOHIDQueueRef q = QUEUE(0);
    IOHIDElementRef e = ELEMENT(1);
    if (q && e) IOHIDQueueRemoveElement(q, e);
}

BRIDGE(b_IOHIDQueueContainsElement)
{
    struct pad_client *p = PAD_QUEUE_ARG(0);
    if (p) {
        RBOOL(c, PAD_ELEMENT(1) && pad_queue_contains(p, PAD_ELEMENT(1)));
        return;
    }
    IOHIDQueueRef q = QUEUE(0);
    IOHIDElementRef e = ELEMENT(1);
    RBOOL(c, q && e && IOHIDQueueContainsElement(q, e));
}

BRIDGE(b_IOHIDQueueStart)
{
    struct pad_client *p = PAD_QUEUE_ARG(0);
    if (p) {
        pads_client_open(p, 1);
        return;
    }
    IOHIDQueueRef q = QUEUE(0);
    if (q) IOHIDQueueStart(q);
}

BRIDGE(b_IOHIDQueueStop)
{
    struct pad_client *p = PAD_QUEUE_ARG(0);
    if (p) {
        pads_client_open(p, 0);
        return;
    }
    IOHIDQueueRef q = QUEUE(0);
    if (q) IOHIDQueueStop(q);
}

BRIDGE(b_IOHIDQueueScheduleWithRunLoop)
{
    struct pad_client *p = PAD_QUEUE_ARG(0);
    if (p) {
        if (object(c, 1) && object(c, 2)) pads_client_schedule(p, (CFRunLoopRef)object(c, 1), object(c, 2), 1);
        return;
    }
    IOHIDQueueRef q = QUEUE(0);
    CFRunLoopRef loop = (CFRunLoopRef)object(c, 1);
    CFStringRef mode = object(c, 2);
    if (q && loop && mode) IOHIDQueueScheduleWithRunLoop(q, loop, mode);
}

BRIDGE(b_IOHIDQueueUnscheduleFromRunLoop)
{
    struct pad_client *p = PAD_QUEUE_ARG(0);
    if (p) {
        if (object(c, 1) && object(c, 2)) pads_client_schedule(p, (CFRunLoopRef)object(c, 1), object(c, 2), 0);
        return;
    }
    IOHIDQueueRef q = QUEUE(0);
    CFRunLoopRef loop = (CFRunLoopRef)object(c, 1);
    CFStringRef mode = object(c, 2);
    if (q && loop && mode) IOHIDQueueUnscheduleFromRunLoop(q, loop, mode);
}

BRIDGE(b_IOHIDQueueRegisterValueAvailableCallback)
{
    struct pad_client *p = PAD_QUEUE_ARG(0);
    if (p) {
        pads_client_callback(p, PAD_AVAILABLE, target_arg(c, 1));
        return;
    }
    IOHIDQueueRef q = QUEUE(0);
    struct iokit_target *t = target_arg(c, 1);
    if (q) IOHIDQueueRegisterValueAvailableCallback(q, CALLBACK_OR_NULL(t, hid_callback), t);
}

BRIDGE(b_IOHIDQueueCopyNextValue)
{
    struct pad_client *p = PAD_QUEUE_ARG(0);
    if (p) {
        RGIVE(c, pad_queue_copy_next(p));
        return;
    }
    IOHIDQueueRef q = QUEUE(0);
    RGIVE(c, q ? IOHIDQueueCopyNextValue(q) : NULL);
}

BRIDGE(b_IOHIDQueueCopyNextValueWithTimeout)
{
    struct pad_client *p = PAD_QUEUE_ARG(0);
    if (p) {
        RGIVE(c, pad_queue_copy_next(p)); /* IOKit doesn't wait either */
        return;
    }
    IOHIDQueueRef q = QUEUE(0);
    RGIVE(c, q ? IOHIDQueueCopyNextValueWithTimeout(q, AD(c, 1)) : NULL);
}

BRIDGE(b_IOHIDTransactionCreate)
{
    IOHIDDeviceRef d = DEVICE(1);
    RGIVE(c, PAD(1) ? pad_transaction_create(PAD(1), A(c, 2)) : d ? IOHIDTransactionCreate(kCFAllocatorDefault, d, A(c, 2), A(c, 3)) : NULL);
}

BRIDGE(b_IOHIDTransactionGetDevice)
{
    IOHIDTransactionRef t = TRANSACTION(0);
    const void *p = PAD_TRANSACTION(0);
    RCF(c, p ? pad_transaction_device(p) : t ? IOHIDTransactionGetDevice(t) : NULL);
}

BRIDGE(b_IOHIDTransactionGetDirection)
{
    IOHIDTransactionRef t = TRANSACTION(0);
    const void *p = PAD_TRANSACTION(0);
    R32(c, p ? pad_transaction_direction(p, -1) : t ? IOHIDTransactionGetDirection(t) : 0);
}

BRIDGE(b_IOHIDTransactionSetDirection)
{
    IOHIDTransactionRef t = TRANSACTION(0);
    if (t) IOHIDTransactionSetDirection(t, A(c, 1));
    else if (PAD_TRANSACTION(0)) pad_transaction_direction(PAD_TRANSACTION(0), A(c, 1));
}

BRIDGE(b_IOHIDTransactionAddElement)
{
    IOHIDTransactionRef t = TRANSACTION(0);
    IOHIDElementRef e = ELEMENT(1);
    if (t && e) IOHIDTransactionAddElement(t, e);
    else if (PAD_TRANSACTION(0) && PAD_ELEMENT(1)) pad_transaction_element(PAD_TRANSACTION(0), PAD_ELEMENT(1), 1);
}

BRIDGE(b_IOHIDTransactionRemoveElement)
{
    IOHIDTransactionRef t = TRANSACTION(0);
    IOHIDElementRef e = ELEMENT(1);
    if (t && e) IOHIDTransactionRemoveElement(t, e);
    else if (PAD_TRANSACTION(0) && PAD_ELEMENT(1)) pad_transaction_element(PAD_TRANSACTION(0), PAD_ELEMENT(1), 0);
}

BRIDGE(b_IOHIDTransactionContainsElement)
{
    IOHIDTransactionRef t = TRANSACTION(0);
    IOHIDElementRef e = ELEMENT(1);
    const void *p = PAD_TRANSACTION(0);
    RBOOL(c, p ? PAD_ELEMENT(1) && pad_transaction_contains(p, PAD_ELEMENT(1)) : t && e && IOHIDTransactionContainsElement(t, e));
}

BRIDGE(b_IOHIDTransactionSetValue)
{
    IOHIDTransactionRef t = TRANSACTION(0);
    IOHIDElementRef e = ELEMENT(1);
    IOHIDValueRef v = VALUE(2);
    if (t && e && v) IOHIDTransactionSetValue(t, e, v, A(c, 3));
    else if (PAD_TRANSACTION(0) && PAD_ELEMENT(1) && PAD_VALUE_ARG(2))
        pad_transaction_set(PAD_TRANSACTION(0), PAD_ELEMENT(1), PAD_VALUE_ARG(2), A(c, 3));
}

BRIDGE(b_IOHIDTransactionGetValue)
{
    IOHIDTransactionRef t = TRANSACTION(0);
    IOHIDElementRef e = ELEMENT(1);
    const void *p = PAD_TRANSACTION(0);
    if (p) RCF(c, PAD_ELEMENT(1) ? pad_transaction_get(p, PAD_ELEMENT(1), A(c, 2)) : NULL);
    else RCF(c, t && e ? IOHIDTransactionGetValue(t, e, A(c, 2)) : NULL);
}

BRIDGE(b_IOHIDTransactionCommit)
{
    IOHIDTransactionRef t = TRANSACTION(0);
    const void *p = PAD_TRANSACTION(0);
    R32(c, p ? (uint32_t)pad_transaction_commit(p) : t ? (uint32_t)IOHIDTransactionCommit(t) : (uint32_t)kIOReturnBadArgument);
}

BRIDGE(b_IOHIDTransactionCommitWithCallback)
{
    IOHIDTransactionRef t = TRANSACTION(0);
    struct iokit_target *target = target_arg(c, 3);
    if (PAD_TRANSACTION(0)) {
        IOReturn r = pad_transaction_commit(PAD_TRANSACTION(0));
        if (target && r == kIOReturnSuccess) hid_callback(target, r, (void *)(uintptr_t)PAD_TRANSACTION(0));
        R32(c, (uint32_t)r);
        return;
    }
    R32(c, t ? (uint32_t)IOHIDTransactionCommitWithCallback(t, AD(c, 1), CALLBACK_OR_NULL(target, hid_callback), target)
             : (uint32_t)kIOReturnBadArgument);
}

BRIDGE(b_IOHIDTransactionClear)
{
    IOHIDTransactionRef t = TRANSACTION(0);
    if (t) IOHIDTransactionClear(t);
    else if (PAD_TRANSACTION(0)) pad_transaction_clear(PAD_TRANSACTION(0));
}

BRIDGE(b_IOHIDTransactionScheduleWithRunLoop)
{
    IOHIDTransactionRef t = TRANSACTION(0);
    CFRunLoopRef loop = (CFRunLoopRef)object(c, 1);
    CFStringRef mode = object(c, 2);
    if (t && loop && mode) IOHIDTransactionScheduleWithRunLoop(t, loop, mode);
}

BRIDGE(b_IOHIDTransactionUnscheduleFromRunLoop)
{
    IOHIDTransactionRef t = TRANSACTION(0);
    CFRunLoopRef loop = (CFRunLoopRef)object(c, 1);
    CFStringRef mode = object(c, 2);
    if (t && loop && mode) IOHIDTransactionUnscheduleFromRunLoop(t, loop, mode);
}

BRIDGE(b_s32_iohid_test_callback)
{
    struct iokit_target *t = iokit_target(A(c, 1), A(c, 2));
    const void *sender = object(c, 3), *item = object(c, 4);
    if (!t) return;
    switch (A(c, 0)) {
    case 0: hid_callback(t, (IOReturn)A(c, 5), (void *)sender); break;
    case 1: hid_value_callback(t, (IOReturn)A(c, 5), (void *)sender, (IOHIDValueRef)item); break;
    case 2: hid_device_callback(t, (IOReturn)A(c, 5), (void *)sender, (IOHIDDeviceRef)item); break;
    case 3: hid_multiple_callback(t, (IOReturn)A(c, 5), (void *)sender, (CFDictionaryRef)item); break;
    case 4: hid_report_callback(t, (IOReturn)A(c, 5), (void *)sender, kIOHIDReportTypeInput, 3, AP(c, 6), index_arg(c, 7)); break;
    case 5: {
        CFIndex length = index_arg(c, 7);
        uint8_t *report = malloc(length > 0 ? (size_t)length : 1);
        if (!report) return;
        if (A(c, 6) && length > 0) memcpy(report, AP(c, 6), (size_t)length);
        hid_report_callback(t, (IOReturn)A(c, 5), (void *)sender, kIOHIDReportTypeInput, 3, report, length);
        free(report);
        break;
    }
    }
}

BRIDGE(b_s32_iohid_test_report) { R32(c, (uint32_t)pads_test_report(A(c, 0), AP(c, 1), index_arg(c, 2))); }
BRIDGE(b_s32_iohid_test_connect) { R32(c, (uint32_t)pads_test_connect(A(c, 0), (int)A(c, 1))); }

static const struct bridge_def defs[] = {
    BFN("_IOHIDManagerGetTypeID", b_type_manager),
    BFN("_IOHIDDeviceGetTypeID", b_type_device),
    BFN("_IOHIDElementGetTypeID", b_type_element),
    BFN("_IOHIDValueGetTypeID", b_type_value),
    BFN("_IOHIDQueueGetTypeID", b_type_queue),
    BFN("_IOHIDTransactionGetTypeID", b_type_transaction),
    BFN("_IOHIDManagerCreate", b_IOHIDManagerCreate),
    BFN("_IOHIDManagerOpen", b_IOHIDManagerOpen),
    BFN("_IOHIDManagerClose", b_IOHIDManagerClose),
    BFN("_IOHIDManagerGetProperty", b_IOHIDManagerGetProperty),
    BFN("_IOHIDManagerSetProperty", b_IOHIDManagerSetProperty),
    BFN("_IOHIDManagerSaveToPropertyDomain", b_IOHIDManagerSaveToPropertyDomain),
    BFN("_IOHIDManagerCopyDevices", b_IOHIDManagerCopyDevices),
    BFN("_IOHIDManagerSetDeviceMatching", b_IOHIDManagerSetDeviceMatching),
    BFN("_IOHIDManagerSetDeviceMatchingMultiple", b_IOHIDManagerSetDeviceMatchingMultiple),
    BFN("_IOHIDManagerSetInputValueMatching", b_IOHIDManagerSetInputValueMatching),
    BFN("_IOHIDManagerSetInputValueMatchingMultiple", b_IOHIDManagerSetInputValueMatchingMultiple),
    BFN("_IOHIDManagerScheduleWithRunLoop", b_IOHIDManagerScheduleWithRunLoop),
    BFN("_IOHIDManagerUnscheduleFromRunLoop", b_IOHIDManagerUnscheduleFromRunLoop),
    BFN("_IOHIDManagerRegisterDeviceMatchingCallback", b_IOHIDManagerRegisterDeviceMatchingCallback),
    BFN("_IOHIDManagerRegisterDeviceRemovalCallback", b_IOHIDManagerRegisterDeviceRemovalCallback),
    BFN("_IOHIDManagerRegisterInputValueCallback", b_IOHIDManagerRegisterInputValueCallback),
    BFN("_IOHIDManagerRegisterInputReportCallback", b_IOHIDManagerRegisterInputReportCallback),
    BFN("_IOHIDDeviceCreate", b_IOHIDDeviceCreate),
    BFN("_IOHIDDeviceGetService", b_IOHIDDeviceGetService),
    BFN("_IOHIDDeviceOpen", b_IOHIDDeviceOpen),
    BFN("_IOHIDDeviceClose", b_IOHIDDeviceClose),
    BFN("_IOHIDDeviceConformsTo", b_IOHIDDeviceConformsTo),
    BFN("_IOHIDDeviceGetProperty", b_IOHIDDeviceGetProperty),
    BFN("_IOHIDDeviceSetProperty", b_IOHIDDeviceSetProperty),
    BFN("_IOHIDDeviceCopyMatchingElements", b_IOHIDDeviceCopyMatchingElements),
    BFN("_IOHIDDeviceScheduleWithRunLoop", b_IOHIDDeviceScheduleWithRunLoop),
    BFN("_IOHIDDeviceUnscheduleFromRunLoop", b_IOHIDDeviceUnscheduleFromRunLoop),
    BFN("_IOHIDDeviceRegisterRemovalCallback", b_IOHIDDeviceRegisterRemovalCallback),
    BFN("_IOHIDDeviceRegisterInputValueCallback", b_IOHIDDeviceRegisterInputValueCallback),
    BFN("_IOHIDDeviceRegisterInputReportCallback", b_IOHIDDeviceRegisterInputReportCallback),
    BFN("_IOHIDDeviceSetInputValueMatching", b_IOHIDDeviceSetInputValueMatching),
    BFN("_IOHIDDeviceSetInputValueMatchingMultiple", b_IOHIDDeviceSetInputValueMatchingMultiple),
    BFN("_IOHIDDeviceSetValue", b_IOHIDDeviceSetValue),
    BFN("_IOHIDDeviceSetValueMultiple", b_IOHIDDeviceSetValueMultiple),
    BFN("_IOHIDDeviceSetValueWithCallback", b_IOHIDDeviceSetValueWithCallback),
    BFN("_IOHIDDeviceSetValueMultipleWithCallback", b_IOHIDDeviceSetValueMultipleWithCallback),
    BFN("_IOHIDDeviceGetValue", b_IOHIDDeviceGetValue),
    BFN("_IOHIDDeviceGetValueWithOptions", b_IOHIDDeviceGetValueWithOptions),
    BFN("_IOHIDDeviceGetValueWithCallback", b_IOHIDDeviceGetValueWithCallback),
    BFN("_IOHIDDeviceCopyValueMultiple", b_IOHIDDeviceCopyValueMultiple),
    BFN("_IOHIDDeviceCopyValueMultipleWithCallback", b_IOHIDDeviceCopyValueMultipleWithCallback),
    BFN("_IOHIDDeviceSetReport", b_IOHIDDeviceSetReport),
    BFN("_IOHIDDeviceSetReportWithCallback", b_IOHIDDeviceSetReportWithCallback),
    BFN("_IOHIDDeviceGetReport", b_IOHIDDeviceGetReport),
    BFN("_IOHIDDeviceGetReportWithCallback", b_IOHIDDeviceGetReportWithCallback),
    BFN("_IOHIDElementCreateWithDictionary", b_IOHIDElementCreateWithDictionary),
    BFN("_IOHIDElementGetDevice", b_IOHIDElementGetDevice),
    BFN("_IOHIDElementGetParent", b_IOHIDElementGetParent),
    BFN("_IOHIDElementGetChildren", b_IOHIDElementGetChildren),
    BFN("_IOHIDElementAttach", b_IOHIDElementAttach),
    BFN("_IOHIDElementDetach", b_IOHIDElementDetach),
    BFN("_IOHIDElementCopyAttached", b_IOHIDElementCopyAttached),
    BFN("_IOHIDElementGetCookie", b_IOHIDElementGetCookie),
    BFN("_IOHIDElementGetType", b_IOHIDElementGetType),
    BFN("_IOHIDElementGetCollectionType", b_IOHIDElementGetCollectionType),
    BFN("_IOHIDElementGetUsagePage", b_IOHIDElementGetUsagePage),
    BFN("_IOHIDElementGetUsage", b_IOHIDElementGetUsage),
    BFN("_IOHIDElementIsVirtual", b_IOHIDElementIsVirtual),
    BFN("_IOHIDElementIsRelative", b_IOHIDElementIsRelative),
    BFN("_IOHIDElementIsWrapping", b_IOHIDElementIsWrapping),
    BFN("_IOHIDElementIsArray", b_IOHIDElementIsArray),
    BFN("_IOHIDElementIsNonLinear", b_IOHIDElementIsNonLinear),
    BFN("_IOHIDElementHasPreferredState", b_IOHIDElementHasPreferredState),
    BFN("_IOHIDElementHasNullState", b_IOHIDElementHasNullState),
    BFN("_IOHIDElementGetName", b_IOHIDElementGetName),
    BFN("_IOHIDElementGetReportID", b_IOHIDElementGetReportID),
    BFN("_IOHIDElementGetReportSize", b_IOHIDElementGetReportSize),
    BFN("_IOHIDElementGetReportCount", b_IOHIDElementGetReportCount),
    BFN("_IOHIDElementGetUnit", b_IOHIDElementGetUnit),
    BFN("_IOHIDElementGetUnitExponent", b_IOHIDElementGetUnitExponent),
    BFN("_IOHIDElementGetLogicalMin", b_IOHIDElementGetLogicalMin),
    BFN("_IOHIDElementGetLogicalMax", b_IOHIDElementGetLogicalMax),
    BFN("_IOHIDElementGetPhysicalMin", b_IOHIDElementGetPhysicalMin),
    BFN("_IOHIDElementGetPhysicalMax", b_IOHIDElementGetPhysicalMax),
    BFN("_IOHIDElementGetProperty", b_IOHIDElementGetProperty),
    BFN("_IOHIDElementSetProperty", b_IOHIDElementSetProperty),
    BFN("_IOHIDValueCreateWithIntegerValue", b_IOHIDValueCreateWithIntegerValue),
    BFN("_IOHIDValueCreateWithBytes", b_IOHIDValueCreateWithBytes),
    BFN("_IOHIDValueCreateWithBytesNoCopy", b_IOHIDValueCreateWithBytesNoCopy),
    BFN("_IOHIDValueGetElement", b_IOHIDValueGetElement),
    BFN("_IOHIDValueGetTimeStamp", b_IOHIDValueGetTimeStamp),
    BFN("_IOHIDValueGetLength", b_IOHIDValueGetLength),
    BFN("_IOHIDValueGetBytePtr", b_IOHIDValueGetBytePtr),
    BFN("_IOHIDValueGetIntegerValue", b_IOHIDValueGetIntegerValue),
    BFN("_IOHIDValueGetScaledValue", b_IOHIDValueGetScaledValue),
    BFN("_IOHIDQueueCreate", b_IOHIDQueueCreate),
    BFN("_IOHIDQueueGetDevice", b_IOHIDQueueGetDevice),
    BFN("_IOHIDQueueGetDepth", b_IOHIDQueueGetDepth),
    BFN("_IOHIDQueueSetDepth", b_IOHIDQueueSetDepth),
    BFN("_IOHIDQueueAddElement", b_IOHIDQueueAddElement),
    BFN("_IOHIDQueueRemoveElement", b_IOHIDQueueRemoveElement),
    BFN("_IOHIDQueueContainsElement", b_IOHIDQueueContainsElement),
    BFN("_IOHIDQueueStart", b_IOHIDQueueStart),
    BFN("_IOHIDQueueStop", b_IOHIDQueueStop),
    BFN("_IOHIDQueueScheduleWithRunLoop", b_IOHIDQueueScheduleWithRunLoop),
    BFN("_IOHIDQueueUnscheduleFromRunLoop", b_IOHIDQueueUnscheduleFromRunLoop),
    BFN("_IOHIDQueueRegisterValueAvailableCallback", b_IOHIDQueueRegisterValueAvailableCallback),
    BFN("_IOHIDQueueCopyNextValue", b_IOHIDQueueCopyNextValue),
    BFN("_IOHIDQueueCopyNextValueWithTimeout", b_IOHIDQueueCopyNextValueWithTimeout),
    BFN("_IOHIDTransactionCreate", b_IOHIDTransactionCreate),
    BFN("_IOHIDTransactionGetDevice", b_IOHIDTransactionGetDevice),
    BFN("_IOHIDTransactionGetDirection", b_IOHIDTransactionGetDirection),
    BFN("_IOHIDTransactionSetDirection", b_IOHIDTransactionSetDirection),
    BFN("_IOHIDTransactionAddElement", b_IOHIDTransactionAddElement),
    BFN("_IOHIDTransactionRemoveElement", b_IOHIDTransactionRemoveElement),
    BFN("_IOHIDTransactionContainsElement", b_IOHIDTransactionContainsElement),
    BFN("_IOHIDTransactionSetValue", b_IOHIDTransactionSetValue),
    BFN("_IOHIDTransactionGetValue", b_IOHIDTransactionGetValue),
    BFN("_IOHIDTransactionCommit", b_IOHIDTransactionCommit),
    BFN("_IOHIDTransactionCommitWithCallback", b_IOHIDTransactionCommitWithCallback),
    BFN("_IOHIDTransactionClear", b_IOHIDTransactionClear),
    BFN("_IOHIDTransactionScheduleWithRunLoop", b_IOHIDTransactionScheduleWithRunLoop),
    BFN("_IOHIDTransactionUnscheduleFromRunLoop", b_IOHIDTransactionUnscheduleFromRunLoop),
    BFN("_s32_iohid_test_callback", b_s32_iohid_test_callback),
    BFN("_s32_iohid_test_report", b_s32_iohid_test_report),
    BFN("_s32_iohid_test_connect", b_s32_iohid_test_connect),
};

void bridge_iohid_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
