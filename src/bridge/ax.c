#include "bridge.h"
#include "cf.h"
#include "handles.h"

#include <ApplicationServices/ApplicationServices.h>
#include <pthread.h>
#include <stdlib.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

extern AXError host_AXUIElementPostKeyboardEvent(AXUIElementRef, CGCharCode, CGKeyCode, Boolean)
    __asm("_AXUIElementPostKeyboardEvent");

#define FAIL(c, v)                      \
    do {                                \
        R32(c, (uint32_t)(int32_t)(v)); \
        return;                         \
    } while (0)

static AXUIElementRef elem(uint32_t g)
{
    CFTypeRef o = s32_cf_from_guest(g);
    return o && CFGetTypeID(o) == AXUIElementGetTypeID() ? (AXUIElementRef)o : NULL;
}

#define ELEM(c, i) elem(A(c, i))
#define STR(c, i) ((CFStringRef)s32_cf_from_guest(A(c, i)))

static void give_out(uint32_t out, CFTypeRef v)
{
    if (out) gw32(out, v ? cf_give(v) : 0);
    else if (v) CFRelease(v);
}

BRIDGE(b_AXUIElementCreateSystemWide) { R32(c, cf_give(AXUIElementCreateSystemWide())); }
BRIDGE(b_AXUIElementCreateApplication) { R32(c, cf_give(AXUIElementCreateApplication((pid_t)A(c, 0)))); }

BRIDGE(b_AXUIElementGetPid)
{
    pid_t pid = 0;
    AXError err = AXUIElementGetPid(ELEM(c, 0), &pid);
    if (A(c, 1)) gw32(A(c, 1), (uint32_t)pid);
    R32(c, (uint32_t)err);
}

BRIDGE(b_AXUIElementCopyAttributeNames)
{
    CFArrayRef names = NULL;
    AXError err = AXUIElementCopyAttributeNames(ELEM(c, 0), &names);
    give_out(A(c, 1), names);
    R32(c, (uint32_t)err);
}

BRIDGE(b_AXUIElementCopyParameterizedAttributeNames)
{
    CFArrayRef names = NULL;
    AXError err = AXUIElementCopyParameterizedAttributeNames(ELEM(c, 0), &names);
    give_out(A(c, 1), names);
    R32(c, (uint32_t)err);
}

BRIDGE(b_AXUIElementCopyActionNames)
{
    CFArrayRef names = NULL;
    AXError err = AXUIElementCopyActionNames(ELEM(c, 0), &names);
    give_out(A(c, 1), names);
    R32(c, (uint32_t)err);
}

BRIDGE(b_AXUIElementCopyActionDescription)
{
    CFStringRef d = NULL;
    AXError err = AXUIElementCopyActionDescription(ELEM(c, 0), STR(c, 1), &d);
    give_out(A(c, 2), d);
    R32(c, (uint32_t)err);
}

BRIDGE(b_AXUIElementCopyAttributeValue)
{
    CFTypeRef v = NULL;
    AXError err = AXUIElementCopyAttributeValue(ELEM(c, 0), STR(c, 1), &v);
    give_out(A(c, 2), v);
    R32(c, (uint32_t)err);
}

BRIDGE(b_AXUIElementCopyAttributeValues)
{
    CFArrayRef v = NULL;
    AXError err = AXUIElementCopyAttributeValues(ELEM(c, 0), STR(c, 1), (CFIndex)(int32_t)A(c, 2), (CFIndex)(int32_t)A(c, 3), &v);
    give_out(A(c, 4), v);
    R32(c, (uint32_t)err);
}

BRIDGE(b_AXUIElementCopyMultipleAttributeValues)
{
    CFArrayRef v = NULL, names = cf_array_of_objects(s32_cf_from_guest(A(c, 1)));
    AXError err = AXUIElementCopyMultipleAttributeValues(ELEM(c, 0), names, A(c, 2), &v);
    if (names) CFRelease(names);
    give_out(A(c, 3), v);
    R32(c, (uint32_t)err);
}

BRIDGE(b_AXUIElementCopyParameterizedAttributeValue)
{
    CFTypeRef v = NULL;
    AXError err = AXUIElementCopyParameterizedAttributeValue(ELEM(c, 0), STR(c, 1), s32_cf_from_guest(A(c, 2)), &v);
    give_out(A(c, 3), v);
    R32(c, (uint32_t)err);
}

BRIDGE(b_AXUIElementCopyElementAtPosition)
{
    AXUIElementRef e = NULL;
    AXError err = AXUIElementCopyElementAtPosition(ELEM(c, 0), AF(c, 1), AF(c, 2), &e);
    give_out(A(c, 3), e);
    R32(c, (uint32_t)err);
}

BRIDGE(b_AXUIElementGetAttributeValueCount)
{
    CFIndex n = 0;
    AXError err = AXUIElementGetAttributeValueCount(ELEM(c, 0), STR(c, 1), &n);
    if (A(c, 2)) gw32(A(c, 2), (uint32_t)n);
    R32(c, (uint32_t)err);
}

BRIDGE(b_AXUIElementIsAttributeSettable)
{
    Boolean ok = false;
    AXError err = AXUIElementIsAttributeSettable(ELEM(c, 0), STR(c, 1), &ok);
    if (A(c, 2)) gw8(A(c, 2), ok);
    R32(c, (uint32_t)err);
}

BRIDGE(b_AXUIElementSetAttributeValue)
{
    R32(c, (uint32_t)AXUIElementSetAttributeValue(ELEM(c, 0), STR(c, 1), s32_cf_from_guest(A(c, 2))));
}

BRIDGE(b_AXUIElementPerformAction) { R32(c, (uint32_t)AXUIElementPerformAction(ELEM(c, 0), STR(c, 1))); }

BRIDGE(b_AXUIElementSetMessagingTimeout) { R32(c, (uint32_t)AXUIElementSetMessagingTimeout(ELEM(c, 0), AF(c, 1))); }

BRIDGE(b_AXUIElementPostKeyboardEvent)
{
    R32(c, (uint32_t)host_AXUIElementPostKeyboardEvent(ELEM(c, 0), (CGCharCode)A(c, 1), (CGKeyCode)A(c, 2),
                                                       (uint8_t)A(c, 3)));
}

BRIDGE(b_AXMakeProcessTrusted) { R32(c, (uint32_t)kAXErrorAPIDisabled); }

static int value_in(uint32_t type, uint32_t p, uint8_t *out)
{
    float f[4];
    switch (type) {
    case kAXValueCGPointType:
    case kAXValueCGSizeType: {
        memcpy(f, g2h(p), 8);
        double d[2] = {f[0], f[1]};
        memcpy(out, d, 16);
        return 1;
    }
    case kAXValueCGRectType: {
        memcpy(f, g2h(p), 16);
        double d[4] = {f[0], f[1], f[2], f[3]};
        memcpy(out, d, 32);
        return 1;
    }
    case kAXValueCFRangeType: {
        CFRange r = {(CFIndex)(int32_t)gr32(p), (CFIndex)(int32_t)gr32(p + 4)};
        memcpy(out, &r, sizeof(r));
        return 1;
    }
    case kAXValueAXErrorType:
        memcpy(out, g2h(p), 4);
        return 1;
    }
    return 0;
}

static void value_out(uint32_t type, const uint8_t *in, uint32_t p)
{
    double d[4];
    float f[4];
    switch (type) {
    case kAXValueCGPointType:
    case kAXValueCGSizeType:
        memcpy(d, in, 16);
        f[0] = (float)d[0];
        f[1] = (float)d[1];
        memcpy(g2h(p), f, 8);
        break;
    case kAXValueCGRectType:
        memcpy(d, in, 32);
        for (int k = 0; k < 4; ++k) f[k] = (float)d[k];
        memcpy(g2h(p), f, 16);
        break;
    case kAXValueCFRangeType: {
        CFRange r;
        memcpy(&r, in, sizeof(r));
        gw32(p, (uint32_t)r.location);
        gw32(p + 4, (uint32_t)r.length);
        break;
    }
    case kAXValueAXErrorType:
        memcpy(g2h(p), in, 4);
        break;
    }
}

BRIDGE(b_AXValueCreate)
{
    uint8_t host[32];
    if (!A(c, 1) || !value_in(A(c, 0), A(c, 1), host)) FAIL(c, 0);
    R32(c, cf_give(AXValueCreate(A(c, 0), host)));
}

BRIDGE(b_AXValueGetType)
{
    AXValueRef v = (AXValueRef)s32_cf_from_guest(A(c, 0));
    R32(c, v ? (uint32_t)AXValueGetType(v) : kAXValueIllegalType);
}

BRIDGE(b_AXValueGetValue)
{
    AXValueRef v = (AXValueRef)s32_cf_from_guest(A(c, 0));
    uint8_t host[32];
    if (!v || !A(c, 2)) FAIL(c, 0);
    Boolean ok = AXValueGetValue(v, A(c, 1), host);
    if (ok) value_out(A(c, 1), host, A(c, 2));
    R32(c, ok);
}

struct observer {
    AXObserverRef host;
    uint32_t callback;
};

static struct observer observers[64];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static void observer_callback(AXObserverRef observer, AXUIElementRef element, CFStringRef notification, void *refcon)
{
    uint32_t cb = 0;
    pthread_mutex_lock(&lock);
    for (int k = 0; k < 64 && !cb; ++k)
        if (observers[k].host == observer) cb = observers[k].callback;
    pthread_mutex_unlock(&lock);
    if (!cb) return;
    uint32_t args[4] = {s32_cf_to_guest(observer), s32_cf_to_guest(element), s32_cf_to_guest(notification),
                        (uint32_t)(uintptr_t)refcon};
    cpu_call(cb, args, 4);
}

BRIDGE(b_AXObserverCreate)
{
    AXObserverRef o = NULL;
    if (!A(c, 1) || !A(c, 2)) FAIL(c, kAXErrorIllegalArgument);
    AXError err = AXObserverCreate((pid_t)A(c, 0), observer_callback, &o);
    if (!err && o) {
        pthread_mutex_lock(&lock);
        int slot = -1;
        for (int k = 0; k < 64 && slot < 0; ++k)
            if (!observers[k].host || CFGetRetainCount(observers[k].host) <= 1) slot = k;
        if (slot >= 0) {
            if (observers[slot].host) CFRelease(observers[slot].host);
            observers[slot] = (struct observer){(AXObserverRef)CFRetain(o), A(c, 1)};
        }
        pthread_mutex_unlock(&lock);
    }
    give_out(A(c, 2), o);
    R32(c, (uint32_t)err);
}

BRIDGE(b_AXObserverAddNotification)
{
    R32(c, (uint32_t)AXObserverAddNotification((AXObserverRef)s32_cf_from_guest(A(c, 0)), ELEM(c, 1), STR(c, 2),
                                               (void *)(uintptr_t)A(c, 3)));
}

BRIDGE(b_AXObserverRemoveNotification)
{
    R32(c, (uint32_t)AXObserverRemoveNotification((AXObserverRef)s32_cf_from_guest(A(c, 0)), ELEM(c, 1), STR(c, 2)));
}

BRIDGE(b_AXObserverGetRunLoopSource)
{
    AXObserverRef o = (AXObserverRef)s32_cf_from_guest(A(c, 0));
    R32(c, o ? s32_cf_to_guest(AXObserverGetRunLoopSource(o)) : 0);
}

static const struct bridge_def defs[] = {
    BFN("_AXUIElementCreateSystemWide", b_AXUIElementCreateSystemWide),
    BFN("_AXUIElementCreateApplication", b_AXUIElementCreateApplication),
    BFN("_AXUIElementGetPid", b_AXUIElementGetPid),
    BFN("_AXUIElementCopyAttributeNames", b_AXUIElementCopyAttributeNames),
    BFN("_AXUIElementCopyParameterizedAttributeNames", b_AXUIElementCopyParameterizedAttributeNames),
    BFN("_AXUIElementCopyActionNames", b_AXUIElementCopyActionNames),
    BFN("_AXUIElementCopyActionDescription", b_AXUIElementCopyActionDescription),
    BFN("_AXUIElementCopyAttributeValue", b_AXUIElementCopyAttributeValue),
    BFN("_AXUIElementCopyAttributeValues", b_AXUIElementCopyAttributeValues),
    BFN("_AXUIElementCopyMultipleAttributeValues", b_AXUIElementCopyMultipleAttributeValues),
    BFN("_AXUIElementCopyParameterizedAttributeValue", b_AXUIElementCopyParameterizedAttributeValue),
    BFN("_AXUIElementCopyElementAtPosition", b_AXUIElementCopyElementAtPosition),
    BFN("_AXUIElementGetAttributeValueCount", b_AXUIElementGetAttributeValueCount),
    BFN("_AXUIElementIsAttributeSettable", b_AXUIElementIsAttributeSettable),
    BFN("_AXUIElementSetAttributeValue", b_AXUIElementSetAttributeValue),
    BFN("_AXUIElementPerformAction", b_AXUIElementPerformAction),
    BFN("_AXUIElementSetMessagingTimeout", b_AXUIElementSetMessagingTimeout),
    BFN("_AXUIElementPostKeyboardEvent", b_AXUIElementPostKeyboardEvent),
    BFN("_AXMakeProcessTrusted", b_AXMakeProcessTrusted),
    BFN("_AXValueCreate", b_AXValueCreate),
    BFN("_AXValueGetType", b_AXValueGetType),
    BFN("_AXValueGetValue", b_AXValueGetValue),
    BFN("_AXObserverCreate", b_AXObserverCreate),
    BFN("_AXObserverAddNotification", b_AXObserverAddNotification),
    BFN("_AXObserverRemoveNotification", b_AXObserverRemoveNotification),
    BFN("_AXObserverGetRunLoopSource", b_AXObserverGetRunLoopSource),
};

void ax_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
