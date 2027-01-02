#import <AppKit/AppKit.h>
#include <pthread.h>

#include "carbon_ui.h"
#include "cgdisplay.h"
#include "cf.h"
#include "../log.h"

void s32_input_post_mouse(uint32_t kind, uint32_t button, uint32_t modifiers, uint32_t clicks, float dx, float dy);
void s32_input_post_key(uint16_t code, NSString *characters, CGEventType type, uint32_t modifiers);

void s32_input_post_wheel(int32_t vertical, int32_t horizontal, uint32_t modifiers);

static CGEventRef event_arg(struct gcall *c, int k)
{
    CFTypeRef o = A(c, k) ? s32_cf_from_guest(A(c, k)) : NULL;
    return o && CFGetTypeID(o) == CGEventGetTypeID() ? (CGEventRef)o : NULL;
}

static uint32_t mouse_kind(CGEventType type, uint32_t *button, CGEventRef event)
{
    *button = kEventMouseButtonPrimary;
    switch (type) {
    case kCGEventLeftMouseDown: return kEventMouseDown;
    case kCGEventLeftMouseUp: return kEventMouseUp;
    case kCGEventLeftMouseDragged: return kEventMouseDragged;
    case kCGEventMouseMoved: *button = 0; return kEventMouseMoved;
    default: break;
    }
    *button = (uint32_t)CGEventGetIntegerValueField(event, kCGMouseEventButtonNumber) + 1;
    switch (type) {
    case kCGEventRightMouseDown: *button = kEventMouseButtonSecondary; return kEventMouseDown;
    case kCGEventRightMouseUp: *button = kEventMouseButtonSecondary; return kEventMouseUp;
    case kCGEventRightMouseDragged: *button = kEventMouseButtonSecondary; return kEventMouseDragged;
    case kCGEventOtherMouseDown: return kEventMouseDown;
    case kCGEventOtherMouseUp: return kEventMouseUp;
    case kCGEventOtherMouseDragged: return kEventMouseDragged;
    default: return 0;
    }
}

static void post_wheel(CGEventRef event, uint32_t modifiers)
{
    if (CGEventGetIntegerValueField(event, kCGScrollWheelEventIsContinuous)) {
        int32_t y = (int32_t)CGEventGetIntegerValueField(event, kCGScrollWheelEventPointDeltaAxis1);
        int32_t x = (int32_t)CGEventGetIntegerValueField(event, kCGScrollWheelEventPointDeltaAxis2);
        uint32_t e = carbon_event_create(kEventClassMouse, kEventMouseScroll, nil);
        struct carbon_input *input = carbon_input_state();
        float where[2] = {(float)input->h, (float)input->v};
        carbon_event_set_param(e, kEventParamMouseLocation, typeHIPoint, 8, where);
        carbon_event_set_param(e, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
        carbon_event_set_param(e, kEventParamMouseWheelSmoothVerticalDelta, typeSInt32, 4, &y);
        carbon_event_set_param(e, kEventParamMouseWheelSmoothHorizontalDelta, typeSInt32, 4, &x);
        carbon_event_post(e);
        carbon_event_release(e);
        return;
    }
    s32_input_post_wheel((int32_t)CGEventGetIntegerValueField(event, kCGScrollWheelEventDeltaAxis1),
                         (int32_t)CGEventGetIntegerValueField(event, kCGScrollWheelEventDeltaAxis2), modifiers);
}

void s32_input_post_wheel(int32_t vertical, int32_t horizontal, uint32_t modifiers)
{
    if (!vertical && !horizontal) return;
    uint16_t axis = vertical ? kEventMouseWheelAxisY : kEventMouseWheelAxisX;
    int32_t delta = vertical ? vertical : horizontal;
    struct carbon_input *input = carbon_input_state();
    float where[2] = {(float)input->h, (float)input->v};
    uint32_t e = carbon_event_create(kEventClassMouse, kEventMouseWheelMoved, nil);
    carbon_event_set_param(e, kEventParamMouseLocation, typeHIPoint, 8, where);
    carbon_event_set_param(e, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
    carbon_event_set_param(e, kEventParamMouseWheelAxis, typeMouseWheelAxis, 2, &axis);
    carbon_event_set_param(e, kEventParamMouseWheelDelta, typeSInt32, 4, &delta);
    carbon_event_post(e);
    carbon_event_release(e);
}

static void deliver(CGEventRef event)
{
    CGEventType type = CGEventGetType(event);
    uint32_t modifiers = carbon_modifiers((NSEventModifierFlags)CGEventGetFlags(event)), button = 0;
    if (type == kCGEventScrollWheel) {
        post_wheel(event, modifiers);
        return;
    }
    if (type == kCGEventKeyDown || type == kCGEventKeyUp || type == kCGEventFlagsChanged) {
        UniChar units[8] = {0};
        UniCharCount count = 0;
        CGEventKeyboardGetUnicodeString(event, 8, &count, units);
        uint16_t code = (uint16_t)CGEventGetIntegerValueField(event, kCGKeyboardEventKeycode);
        s32_input_post_key(code, [NSString stringWithCharacters:units length:count > 8 ? 8 : count], type, modifiers);
        return;
    }
    uint32_t kind = mouse_kind(type, &button, event);
    if (!kind) return;
    CGPoint p = CGEventGetLocation(event);
    s32_input_warp(p.x, p.y);
    int64_t clicks = CGEventGetIntegerValueField(event, kCGMouseEventClickState);
    s32_input_post_mouse(kind, button, modifiers, clicks > 0 || kind == kEventMouseUp ? (uint32_t)clicks : 1,
                         CGEventGetIntegerValueField(event, kCGMouseEventDeltaX),
                         CGEventGetIntegerValueField(event, kCGMouseEventDeltaY));
}

static void hold(CGEventRef event)
{
    CGEventType type = CGEventGetType(event);
    uint32_t button = 0, kind = mouse_kind(type, &button, event);
    struct live_input held;
    if (kind) {
        CGPoint p = CGEventGetLocation(event);
        s32_input_hold_point(p.x, p.y);
    }
    if (kind == kEventMouseDown || kind == kEventMouseUp) s32_input_hold_button(button, kind == kEventMouseDown);
    if (type == kCGEventKeyDown || type == kCGEventKeyUp || type == kCGEventFlagsChanged) {
        uint32_t code = (uint32_t)CGEventGetIntegerValueField(event, kCGKeyboardEventKeycode);
        const CGEventFlags any = kCGEventFlagMaskCommand | kCGEventFlagMaskShift | kCGEventFlagMaskAlphaShift |
                                 kCGEventFlagMaskAlternate | kCGEventFlagMaskControl;
        s32_input_hold_key(code, type == kCGEventKeyDown || (type == kCGEventFlagsChanged && (CGEventGetFlags(event) & any)));
    }
    if (!s32_input_held(&held) || type == kCGEventFlagsChanged) return;
    CGEventFlags flags = CGEventGetFlags(event);
    if (held.modifiers & cmdKey) flags |= kCGEventFlagMaskCommand;
    if (held.modifiers & shiftKey) flags |= kCGEventFlagMaskShift;
    if (held.modifiers & alphaLock) flags |= kCGEventFlagMaskAlphaShift;
    if (held.modifiers & optionKey) flags |= kCGEventFlagMaskAlternate;
    if (held.modifiers & controlKey) flags |= kCGEventFlagMaskControl;
    CGEventSetFlags(event, flags);
}

void s32_headless_post(CGEventRef posted)
{
    CGEventRef event = CGEventCreateCopy(posted);
    hold(event);
    if (pthread_main_np()) {
        deliver(event);
        CFRelease(event);
        return;
    }
    CFRunLoopPerformBlock(CFRunLoopGetMain(), kCFRunLoopCommonModes, ^{
        @autoreleasepool {
            deliver(event);
        }
        CFRelease(event);
    });
    CFRunLoopWakeUp(CFRunLoopGetMain());
}

BRIDGE(b_CGEventPost)
{
    CGEventRef event = event_arg(c, 1);
    if (!event) return;
    if (s32_headless()) s32_headless_post(event);
    else CGEventPost((CGEventTapLocation)A(c, 0), event);
}

static CGEventFlags held_flags(void)
{
    uint32_t m = carbon_live_modifiers();
    return kCGEventFlagMaskNonCoalesced | (m & cmdKey ? kCGEventFlagMaskCommand : 0) |
           (m & shiftKey ? kCGEventFlagMaskShift : 0) | (m & alphaLock ? kCGEventFlagMaskAlphaShift : 0) |
           (m & optionKey ? kCGEventFlagMaskAlternate : 0) | (m & controlKey ? kCGEventFlagMaskControl : 0);
}

static CGPoint to_host(double x, double y)
{
    if (!s32_headless() && s32_display_mapped()) s32_display_to_host(x, y, &x, &y);
    return CGPointMake(x, y);
}

static CGPoint to_guest(CGPoint p)
{
    double x = p.x, y = p.y;
    if (!s32_headless() && s32_display_mapped()) {
        s32_display_to_guest(x, y, &x, &y);
        s32_display_hold_pointer(&x, &y);
    }
    return CGPointMake(x, y);
}

static void return_point(struct gcall *c, CGPoint p)
{
    float f[2] = {(float)p.x, (float)p.y};
    uint64_t bits;
    memcpy(&bits, f, 8);
    R64(c, bits);
}

static CGEventSourceRef source_arg(struct gcall *c)
{
    CFTypeRef source = s32_cf_from_guest(A(c, 0));
    return source && CFGetTypeID(source) == CGEventSourceGetTypeID() ? (CGEventSourceRef)source : NULL;
}

BRIDGE(b_CGEventCreate)
{
    s32_settle_pointer();
    CGEventRef event = CGEventCreate(source_arg(c));
    if (event && s32_headless()) {
        double h, v;
        carbon_live_mouse(&h, &v);
        CGEventSetLocation(event, CGPointMake(h, v));
        CGEventSetFlags(event, held_flags());
    }
    R32(c, event ? cf_give(event) : 0);
}

BRIDGE(b_CGEventCreateMouseEvent)
{
    CGEventRef event = CGEventCreateMouseEvent(source_arg(c), (CGEventType)A(c, 1), to_host(AF(c, 2), AF(c, 3)),
                                               (CGMouseButton)A(c, 4));
    R32(c, event ? cf_give(event) : 0);
}

int s32_pointer_now(double *h, double *v)
{
    CGEventRef event = CGEventCreate(NULL);
    if (!event) return 0;
    CGPoint p = to_guest(CGEventGetLocation(event));
    CFRelease(event);
    *h = p.x;
    *v = p.y;
    return 1;
}

BRIDGE(b_CGEventGetLocation)
{
    CGEventRef event = event_arg(c, 0);
    CGPoint p = event ? to_guest(CGEventGetLocation(event)) : CGPointZero;
    if (event && (CGEventGetType(event) == kCGEventNull || (CGEventGetType(event) >= kCGEventMouseMoved && CGEventGetType(event) <= kCGEventRightMouseDragged)))
        s32_mouse_read(S32_MOUSE_PLACE, p.x, p.y);
    return_point(c, p);
}

BRIDGE(b_CGEventGetUnflippedLocation)
{
    CGEventRef event = event_arg(c, 0);
    CGPoint p = event ? to_guest(CGEventGetLocation(event)) : CGPointZero;
    uint32_t width = 0, height = 0;
    s32_display_mode(&width, &height, NULL);
    return_point(c, event ? CGPointMake(p.x, height - p.y) : p);
}

BRIDGE(b_CGEventSetLocation)
{
    CGEventRef event = event_arg(c, 0);
    if (event) CGEventSetLocation(event, to_host(AF(c, 1), AF(c, 2)));
}

BRIDGE(b_CGEventSourceFlagsState)
{
    R64(c, s32_headless() ? held_flags() : CGEventSourceFlagsState((CGEventSourceStateID)A(c, 0)));
}

BRIDGE(b_CGEventSourceButtonState)
{
    uint32_t button = A(c, 1);
    if (s32_headless()) R32(c, button < 32 && (carbon_live_buttons() >> button & 1));
    else R32(c, CGEventSourceButtonState((CGEventSourceStateID)A(c, 0), (CGMouseButton)button));
}

BRIDGE(b_CGEventSourceKeyState)
{
    R32(c, !s32_headless() && CGEventSourceKeyState((CGEventSourceStateID)A(c, 0), (CGKeyCode)A(c, 1)));
}

BRIDGE(b_CGPostKeyboardEvent)
{
    if (!s32_headless()) {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        R32(c, (uint32_t)CGPostKeyboardEvent((CGCharCode)A(c, 0), (CGKeyCode)A(c, 1), A(c, 2) != 0));
#pragma clang diagnostic pop
        return;
    }
    static CGEventFlags held;
    static const struct {
        uint16_t code;
        CGEventFlags flag;
    } modifiers[] = {{55, kCGEventFlagMaskCommand}, {56, kCGEventFlagMaskShift}, {57, kCGEventFlagMaskAlphaShift},
                     {58, kCGEventFlagMaskAlternate}, {59, kCGEventFlagMaskControl}, {60, kCGEventFlagMaskShift},
                     {61, kCGEventFlagMaskAlternate}, {62, kCGEventFlagMaskControl}};
    uint16_t code = (uint16_t)A(c, 1);
    CGEventRef event = CGEventCreateKeyboardEvent(NULL, code, A(c, 2) != 0);
    for (size_t k = 0; k < sizeof(modifiers) / sizeof(modifiers[0]); ++k) {
        if (modifiers[k].code != code) continue;
        held = A(c, 2) ? held | modifiers[k].flag : held & ~modifiers[k].flag;
        CGEventSetType(event, kCGEventFlagsChanged);
    }
    CGEventSetFlags(event, held);
    s32_headless_post(event);
    CFRelease(event);
    R32(c, kCGErrorSuccess);
}

enum { OWN_STATES = 64 };
static _Atomic int32_t own_states[OWN_STATES];
static _Atomic unsigned own_state_count;

static int state_exists(int32_t state)
{
    if (state >= kCGEventSourceStatePrivate && state <= kCGEventSourceStateHIDSystemState) return 1;
    for (unsigned k = 0; k < OWN_STATES; ++k)
        if (state && own_states[k] == state) return 1;
    return 0;
}

/* CGEventSourceCreate never returns for a state that does not exist. */
BRIDGE(b_CGEventSourceCreate)
{
    CGEventSourceRef source = state_exists((int32_t)A(c, 0)) ? CGEventSourceCreate((CGEventSourceStateID)A(c, 0)) : NULL;
    if (source && (int32_t)A(c, 0) == kCGEventSourceStatePrivate) own_states[own_state_count++ % OWN_STATES] = CGEventSourceGetSourceStateID(source);
    RGIVE(c, source);
}

static const struct bridge_def defs[] = {
    BFN("_CGEventSourceCreate", b_CGEventSourceCreate),
    BFN("_CGPostKeyboardEvent", b_CGPostKeyboardEvent),
    BFN("_CGEventCreate", b_CGEventCreate),
    BFN("_CGEventCreateMouseEvent", b_CGEventCreateMouseEvent),
    BFN("_CGEventGetLocation", b_CGEventGetLocation),
    BFN("_CGEventGetUnflippedLocation", b_CGEventGetUnflippedLocation),
    BFN("_CGEventSetLocation", b_CGEventSetLocation),
    BFN("_CGEventSourceFlagsState", b_CGEventSourceFlagsState),
    BFN("_CGEventSourceButtonState", b_CGEventSourceButtonState),
    BFN("_CGEventSourceKeyState", b_CGEventSourceKeyState),
    BFN("_CGEventPost", b_CGEventPost),
};

void bridge_cg_events_register(void) { bridge_register(defs, sizeof(defs) / sizeof(defs[0])); }
