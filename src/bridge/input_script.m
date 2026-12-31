#import <AppKit/AppKit.h>
#include <ctype.h>
#include <math.h>
#include <IOKit/hid/IOHIDUsageTables.h>
#include <pthread.h>
#include <objc/runtime.h>

#include "cocoa_display.h"
#include "hid_pads.h"
#include "carbon_ui.h"
#include "panels.h"
#include "../log.h"
#include "window.h"

int carbon_menu_has_bar(void);
void carbon_menu_script(const char *path);
int carbon_menu_script_command(uint32_t command);
int carbon_menu_bar_hit(double h, double v);

int s32_cocoa_loop;
static const char *script;
static const char *follow;
static double script_start;
static NSPoint pointer;
static int point_held;
static int pressed;
int carbon_choose_popup(struct cwindow *w, double x, double y, const char *item);
static int in_mouse_down;
static CFRunLoopTimerRef timer;
enum { DEFERRED_MAX = 256 };
static struct {
    double at;
    NSEventType type;
    uint16_t code;
    unichar character;
    uint32_t modifiers;
} deferred[DEFERRED_MAX];
static int deferred_count;

static void defer_key(double delay, NSEventType type, uint16_t code, unichar character, uint32_t modifiers)
{
    if (deferred_count < DEFERRED_MAX) {
        deferred[deferred_count].at = CFAbsoluteTimeGetCurrent() + delay;
        deferred[deferred_count].type = type;
        deferred[deferred_count].code = code;
        deferred[deferred_count].character = character;
        deferred[deferred_count].modifiers = modifiers;
        ++deferred_count;
    }
}

static void defer_event(double delay, NSEventType type, uint16_t code, unichar character)
{
    defer_key(delay, type, code, character, 0);
}

static void defer_mouse(double delay, NSEventType type) { defer_event(delay, type, 0, 0); }

static NSPoint scripted_mouse_location(id self, SEL _cmd)
{
    (void)self;
    (void)_cmd;
    return pointer;
}

static NSWindow *app_window(void)
{
    if ([[NSApp modalWindow] isVisible]) return [NSApp modalWindow];
    if (s32_headless()) {
        struct cwindow *focus = carbon_window(carbon_focus_window());
        if (focus && focus->ns) return focus->ns;
    }
    NSWindow *best = [NSApp keyWindow] ? [NSApp keyWindow] : [NSApp mainWindow];
    if (best) return best;
    double area = 0;
    for (NSWindow *window in [NSApp windows]) {
        NSRect frame = [window frame];
        if ((!s32_headless() && [window windowNumber] <= 0) || ![window contentView] || s32_display_is_shield(window) ||
            frame.size.width * frame.size.height <= area) {
            continue;
        }
        best = window;
        area = frame.size.width * frame.size.height;
    }
    return best;
}

static NSWindow *titled_window(const char *title)
{
    NSString *want = @(title);
    for (NSWindow *window in [NSApp windows]) {
        if ([[window title] rangeOfString:want options:NSCaseInsensitiveSearch | NSAnchoredSearch].location == 0) return window;
    }
    s32_warn("input script: no window titled %s", title);
    return nil;
}

static NSWindow *window_under_pointer(void)
{
    for (NSWindow *window in [NSApp windows]) {
        if (s32_cgl_is_fullscreen_window(window) && [window isVisible] && NSPointInRect(pointer, [window frame])) return window;
    }
    NSMutableArray *front = [NSMutableArray array]; /* orderedWindows has no panels */
    for (NSNumber *number in [NSWindow windowNumbersWithOptions:0]) {
        NSWindow *window = [NSApp windowWithWindowNumber:[number integerValue]];
        if (window && [window alphaValue] > 0 && ![window ignoresMouseEvents]) [front addObject:window];
    }
    [front addObjectsFromArray:[NSApp orderedWindows]];
    for (NSWindow *window in front) {
        if ([window windowNumber] > 0 && [window isVisible] && NSPointInRect(pointer, [window frame]) && !s32_display_is_shield(window))
            return window;
    }
    if (!s32_headless()) return nil;
    NSWindow *window = app_window();
    static NSWindow *logged;
    if (window && window != logged) {
        logged = window;
        s32_debug("input script: headless target window %s frame %s", object_getClassName(window),
                  [NSStringFromRect([window frame]) UTF8String]);
    }
    return window;
}

static double moved_h, moved_v;
static pthread_mutex_t delta_lock = PTHREAD_MUTEX_INITIALIZER;

static void take_moved(NSEventType type, double *h, double *v)
{
    int moves = type == NSEventTypeMouseMoved || type == NSEventTypeLeftMouseDragged || type == NSEventTypeRightMouseDragged ||
                type == NSEventTypeOtherMouseDragged;
    pthread_mutex_lock(&delta_lock);
    *h = moves ? moved_h : 0;
    *v = moves ? moved_v : 0;
    moved_h = moved_v = 0;
    pthread_mutex_unlock(&delta_lock);
}

static NSEvent *with_delta(NSEvent *event, double h, double v)
{
    CGEventRef moved = h || v ? CGEventCreateCopy([event CGEvent]) : NULL;
    if (!moved) return event;
    CGEventSetIntegerValueField(moved, kCGMouseEventDeltaX, (int64_t)lround(h));
    CGEventSetIntegerValueField(moved, kCGMouseEventDeltaY, (int64_t)lround(v));
    CGEventSetIntegerValueField(moved, kCGMouseEventWindowUnderMousePointer, [event windowNumber]);
    CGEventSetIntegerValueField(moved, kCGMouseEventWindowUnderMousePointerThatCanHandleThisEvent, [event windowNumber]);
    NSEvent *result = [NSEvent eventWithCGEvent:moved];
    CFRelease(moved);
    return result && [result window] == [event window] ? result : event;
}

static struct cwindow *carbon_target(NSWindow *window)
{
    return s32_headless() && window ? carbon_window_for_ns(window) : NULL;
}

static void post_carbon_mouse(NSEventType type, NSInteger clicks)
{
    double h, v;
    carbon_screen_to_global(pointer, &h, &v);
    int right = type == NSEventTypeRightMouseDown || type == NSEventTypeRightMouseUp;
    uint32_t kind = type == NSEventTypeLeftMouseDown || type == NSEventTypeRightMouseDown ? kEventMouseDown
                  : type == NSEventTypeLeftMouseUp || type == NSEventTypeRightMouseUp     ? kEventMouseUp
                  : type == NSEventTypeLeftMouseDragged ? kEventMouseDragged
                                                        : kEventMouseMoved;
    uint32_t event = carbon_mouse_event(kind, h, v, right ? kEventMouseButtonSecondary : kEventMouseButtonPrimary, 0,
                                        clicks > 0 ? (uint32_t)clicks : 1);
    double dh, dv;
    take_moved(type, &dh, &dv);
    float delta[2] = {(float)dh, (float)dv};
    if (kind == kEventMouseMoved || kind == kEventMouseDragged)
        carbon_event_set_param(event, kEventParamMouseDelta, typeHIPoint, 8, delta);
    if (dh || dv) s32_hid_feed_moved(dh, dv);
    carbon_event_post(event);
    carbon_event_release(event);
}

static void areas_under_pointer(NSView *view, NSPoint location, NSMutableArray *found)
{
    NSPoint point = [view convertPoint:location fromView:nil];
    for (NSTrackingArea *area in [view trackingAreas]) {
        NSRect rect = [area options] & NSTrackingInVisibleRect ? [view visibleRect] : [area rect];
        if ([area options] & NSTrackingMouseEnteredAndExited && NSMouseInRect(point, rect, [view isFlipped]))
            [found addObject:area];
    }
    for (NSView *child in [view subviews])
        if (![child isHidden]) areas_under_pointer(child, location, found);
}

static void refresh_tracking_areas(NSView *view)
{
    [view updateTrackingAreas];
    for (NSView *child in [view subviews]) refresh_tracking_areas(child);
}

static void cross_tracking_areas(NSWindow *window, NSPoint location)
{
    static NSMutableArray *inside;
    static NSRect refreshed;
    if (window && !NSEqualRects(refreshed, [window frame])) {
        refreshed = [window frame];
        refresh_tracking_areas([window contentView]);
    }
    NSMutableArray *now = [NSMutableArray array];
    if (window) areas_under_pointer([window contentView], location, now);
    NSArray *before = [[inside retain] autorelease];
    [inside release];
    inside = [now retain];
    for (int entered = 0; entered < 2; ++entered) {
        for (NSTrackingArea *area in entered ? now : before) {
            if ([entered ? before : now containsObject:area]) continue;
            NSEvent *event = [NSEvent enterExitEventWithType:entered ? NSEventTypeMouseEntered : NSEventTypeMouseExited
                                                    location:location modifierFlags:0
                                                   timestamp:[[NSProcessInfo processInfo] systemUptime]
                                                windowNumber:[window windowNumber] context:nil eventNumber:0
                                              trackingNumber:0 userData:NULL];
            SEL action = entered ? @selector(mouseEntered:) : @selector(mouseExited:);
            if ([[area owner] respondsToSelector:action]) [[area owner] performSelector:action withObject:event];
        }
    }
}

static void focus_view(NSView *view)
{
    NSWindow *window = [view window];
    if (view != [window firstResponder] && [view acceptsFirstResponder]) [window makeFirstResponder:view];
}

static int native_events;

static void post_mouse(NSEventType type, NSInteger clicks)
{
    point_held = 0;
    if (type == NSEventTypeLeftMouseDown || type == NSEventTypeLeftMouseUp)
        s32_input_hold_button(1, type == NSEventTypeLeftMouseDown);
    if (type == NSEventTypeRightMouseDown || type == NSEventTypeRightMouseUp)
        s32_input_hold_button(2, type == NSEventTypeRightMouseDown);
    if (s32_headless() && carbon_menu_has_bar()) {
        double h, v;
        carbon_screen_to_global(pointer, &h, &v);
        if (carbon_menu_bar_hit(h, v)) {
            post_carbon_mouse(type, clicks);
            return;
        }
    }
    NSWindow *window = window_under_pointer();
    if (!native_events && carbon_target(window)) {
        post_carbon_mouse(type, clicks);
        return;
    }
    NSPoint location = window ? [window convertPointFromScreen:pointer] : pointer;
    if (s32_headless() && type == NSEventTypeMouseMoved) cross_tracking_areas(window, location);
    NSEvent *event = [NSEvent mouseEventWithType:type location:location modifierFlags:0
                                       timestamp:[[NSProcessInfo processInfo] systemUptime]
                                    windowNumber:window ? [window windowNumber] : 0 context:nil eventNumber:0
                                      clickCount:clicks pressure:pressed ? 1 : 0];
    if (type == NSEventTypeLeftMouseDown && window) {
        NSView *top = [[window contentView] superview];
        NSView *hit = [top hitTest:[top convertPoint:location fromView:nil]];
        NSRect frame = [hit frame];
        s32_debug("input script: the pointer is over %s %g,%g %gx%g in %s", hit ? object_getClassName(hit) : "nothing", frame.origin.x,
                 frame.origin.y, frame.size.width, frame.size.height, hit ? object_getClassName([hit superview]) : "nothing");
    }
    double h, v;
    take_moved(type, &h, &v);
    event = with_delta(event, h, v);
    if (!window || !s32_headless() || native_events || type == NSEventTypeMouseMoved || type == NSEventTypeRightMouseDown ||
        type == NSEventTypeRightMouseUp || in_mouse_down) {
        s32_event_poll_reset();
        [NSApp postEvent:event atStart:NO];
        return;
    }
    if (h || v) s32_hid_feed_moved(h, v); /* no NSEvent tells the HID mouse */
    NSView *content = carbon_guest_view_for_ns(window);
    NSView *frame = [content superview] ? [content superview] : content;
    NSView *target = [frame hitTest:[frame convertPoint:location fromView:nil]];
    if (!target) target = content;
    if (type == NSEventTypeLeftMouseDown) {
        in_mouse_down = 1;
        [target retain];
        CFRunLoopPerformBlock(CFRunLoopGetMain(), kCFRunLoopCommonModes, ^{
            @autoreleasepool {
                focus_view(target);
                [target mouseDown:event];
            }
            [target release];
            in_mouse_down = 0;
        });
        CFRunLoopWakeUp(CFRunLoopGetMain());
    } else if (type == NSEventTypeLeftMouseUp) {
        [target mouseUp:event];
    } else if (type == NSEventTypeLeftMouseDragged) {
        [target mouseDragged:event];
    }
}

static NSString *key_characters(uint16_t code)
{
    static const struct {
        uint16_t code;
        unichar character;
    } keys[] = {{126, NSUpArrowFunctionKey}, {125, NSDownArrowFunctionKey}, {123, NSLeftArrowFunctionKey},
                {124, NSRightArrowFunctionKey}, {36, '\r'}, {76, 3}, {53, 27}, {49, ' '}, {51, 127}, {48, '\t'}};
    for (size_t k = 0; k < sizeof(keys) / sizeof(keys[0]); ++k) {
        if (keys[k].code == code) return [NSString stringWithCharacters:&keys[k].character length:1];
    }
    return @"";
}

static NSEventModifierFlags key_flags(uint32_t modifiers)
{
    return (modifiers & cmdKey ? NSEventModifierFlagCommand : 0) | (modifiers & shiftKey ? NSEventModifierFlagShift : 0) |
           (modifiers & optionKey ? NSEventModifierFlagOption : 0) | (modifiers & controlKey ? NSEventModifierFlagControl : 0);
}

static uint16_t key_code_for(unichar c)
{
    static const char *layout = "asdfhgzxcv\x01" "bqweryt123465=97-80]ou[ip\x01" "lj'k;\\,/nm.";
    if (c >= 'A' && c <= 'Z') c = (unichar)(c - 'A' + 'a');
    if (c == ' ') return 49;
    for (uint16_t k = 0; layout[k]; ++k) {
        if ((unichar)layout[k] == c) return k;
    }
    return 0;
}

/* A key press with Shift, Option or Control has other characters than the key alone. */
static void press_characters(uint16_t code, int up, uint32_t modifiers, NSString **characters, NSString **plain)
{
    *plain = *characters;
    if (!(modifiers & (shiftKey | optionKey | controlKey))) return;
    CGEventRef key = CGEventCreateKeyboardEvent(NULL, code, !up);
    if (!key) return;
    CGEventSetFlags(key, 0);
    if (![*characters length] || [[[NSEvent eventWithCGEvent:key] characters] isEqualToString:*characters]) {
        CGEventSetFlags(key, (CGEventFlags)key_flags(modifiers));
        NSEvent *pressed_key = [NSEvent eventWithCGEvent:key];
        *characters = [pressed_key characters];
        *plain = [pressed_key charactersIgnoringModifiers];
    }
    CFRelease(key);
}

static void post_carbon_key(uint16_t code, NSString *characters, int up, uint32_t modifiers)
{
    if (carbon_hot_key(code, !up, modifiers)) return;
    unichar units[8] = {0};
    int count = (int)([characters length] < 8 ? [characters length] : 8);
    if (count) [characters getCharacters:units range:NSMakeRange(0, (NSUInteger)count)];
    uint8_t ch = 0;
    if (count) {
        static const unichar arrows[4] = {0x1E, 0x1F, 0x1C, 0x1D};
        if (units[0] >= NSUpArrowFunctionKey && units[0] <= NSRightArrowFunctionKey) units[0] = arrows[units[0] - NSUpArrowFunctionKey];
        if (units[0] == 0x7f) units[0] = 0x08;
        if (units[0] < 0x80) ch = (uint8_t)units[0];
        else [characters getBytes:&ch maxLength:1 usedLength:NULL encoding:NSMacOSRomanStringEncoding options:0
                            range:NSMakeRange(0, 1) remainingRange:NULL];
    }
    uint32_t event = carbon_key_event(up ? kEventRawKeyUp : kEventRawKeyDown, ch, code, modifiers, units, count);
    carbon_event_post(event);
    carbon_event_release(event);
}

static void post_key_event(uint16_t code, NSString *characters, int up, uint32_t modifiers)
{
    s32_input_hold_key(code, !up);
    NSString *plain;
    press_characters(code, up, modifiers, &characters, &plain);
    NSWindow *window = [NSApp keyWindow] ? [NSApp keyWindow] : window_under_pointer();
    if (!native_events && ((!window && s32_headless()) || carbon_target(window))) {
        post_carbon_key(code, characters, up, modifiers);
        return;
    }
    {
        NSEvent *event = [NSEvent keyEventWithType:up ? NSEventTypeKeyUp : NSEventTypeKeyDown location:pointer
                                     modifierFlags:key_flags(modifiers)
                                         timestamp:[[NSProcessInfo processInfo] systemUptime]
                                      windowNumber:[window windowNumber] context:nil
                                        characters:characters charactersIgnoringModifiers:plain isARepeat:NO
                                           keyCode:code];
        if (!window || !s32_headless() || native_events || in_mouse_down || (modifiers & cmdKey)) {
            s32_event_poll_reset();
            [NSApp postEvent:event atStart:NO];
            return;
        }
        [NSApp postEvent:event atStart:YES];
        event = [NSApp nextEventMatchingMask:NSEventMaskKeyDown | NSEventMaskKeyUp untilDate:[NSDate distantPast]
                                      inMode:NSDefaultRunLoopMode dequeue:YES];
        s32_debug("input script: key %d %s to %s in %s, key window %s", code, up ? "up" : "down",
                  object_getClassName([window firstResponder]), [[window title] UTF8String], [[[NSApp keyWindow] title] UTF8String]);
        if ([NSApp keyWindow] == window) {
            [NSApp sendEvent:event];
            return;
        }
        NSResponder *responder = [window firstResponder] ? [window firstResponder] : [window contentView];
        if (up) [responder keyUp:event];
        else [responder keyDown:event];
    }
}

static void post_key(uint16_t code, unichar character, uint32_t modifiers)
{
    post_key_event(code, character ? [NSString stringWithCharacters:&character length:1] : key_characters(code), 0, modifiers);
    defer_key(0.08, NSEventTypeKeyUp, code, character, modifiers);
}

static void queue_key(uint16_t code, int up)
{
    static const NSUInteger flags[] = {0x100010, 0x100008, 0x20002, 0x10000, 0x80020, 0x40001, 0x20004, 0x80040, 0x42000};
    int modifier = code >= 54 && code <= 62;
    NSString *characters = modifier ? @"" : key_characters(code);
    s32_input_hold_key(code, !up);
    s32_event_poll_reset();
    [NSApp postEvent:[NSEvent keyEventWithType:modifier ? NSEventTypeFlagsChanged : up ? NSEventTypeKeyUp : NSEventTypeKeyDown
                                      location:pointer modifierFlags:modifier && !up ? flags[code - 54] : 0
                                     timestamp:[[NSProcessInfo processInfo] systemUptime] windowNumber:0 context:nil
                                    characters:characters charactersIgnoringModifiers:characters isARepeat:NO keyCode:code]
             atStart:NO];
}

static void type_text(const char *text)
{
    double delay = 0;
    for (const char *p = text; *p; ++p, delay += 0.15) {
        unichar c = (unichar)(unsigned char)*p;
        defer_event(delay, NSEventTypeKeyDown, key_code_for(c), c);
        defer_event(delay + 0.08, NSEventTypeKeyUp, key_code_for(c), c);
    }
}

static double last_h = NAN, last_v = NAN, delta_h, delta_v;

void s32_input_script_take_delta(int32_t *dx, int32_t *dy)
{
    pthread_mutex_lock(&delta_lock);
    *dx = (int32_t)lround(delta_h);
    *dy = (int32_t)lround(delta_v);
    delta_h -= *dx;
    delta_v -= *dy;
    pthread_mutex_unlock(&delta_lock);
}

static void add_delta(double h, double v)
{
    pthread_mutex_lock(&delta_lock);
    moved_h = isnan(last_h) ? 0 : h - last_h;
    moved_v = isnan(last_v) ? 0 : v - last_v;
    delta_h += moved_h;
    delta_v += moved_v;
    last_h = h;
    last_v = v;
    pthread_mutex_unlock(&delta_lock);
}

static struct live_input held;
static int pointer_owned;
static pthread_mutex_t held_lock = PTHREAD_MUTEX_INITIALIZER;

int s32_input_scripted(void) { return pointer_owned; }

void s32_input_hold_point(double h, double v)
{
    pthread_mutex_lock(&held_lock);
    held.h = h;
    held.v = v;
    point_held = 1;
    pthread_mutex_unlock(&held_lock);
}

void s32_input_hold_button(uint32_t button, int down)
{
    if (button < 1 || button > 32) return;
    pthread_mutex_lock(&held_lock);
    if (down) held.buttons |= 1u << (button - 1);
    else held.buttons &= ~(1u << (button - 1));
    pthread_mutex_unlock(&held_lock);
    s32_hid_feed_button(button, down != 0);
}

void s32_input_hold_key(uint32_t code, int down)
{
    static const uint32_t masks[] = {cmdKey, cmdKey, shiftKey, alphaLock, optionKey, controlKey, shiftKey, optionKey, controlKey};
    if (code >= 128) return;
    pthread_mutex_lock(&held_lock);
    if (down) held.keys[code >> 3] |= (uint8_t)(1u << (code & 7));
    else held.keys[code >> 3] &= (uint8_t)~(1u << (code & 7));
    held.modifiers = 0;
    for (uint32_t k = 54; k <= 62; ++k) {
        if (held.keys[k >> 3] >> (k & 7) & 1) held.modifiers |= masks[k - 54];
    }
    pthread_mutex_unlock(&held_lock);
    s32_hid_feed_key(code, down);
}

int s32_input_held(struct live_input *out)
{
    if (!s32_headless() && !pointer_owned) return 0;
    pthread_mutex_lock(&held_lock);
    int known = point_held;
    *out = held;
    pthread_mutex_unlock(&held_lock);
    if (known) return 1;
    if (pointer_owned) {
        carbon_screen_to_global(pointer, &out->h, &out->v);
    } else {
        struct carbon_input *input = carbon_input_state();
        out->h = input->h;
        out->v = input->v;
    }
    return 1;
}

static void own_pointer(void)
{
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        pointer_owned = 1;
        Method method = class_getClassMethod([NSEvent class], @selector(mouseLocation));
        if (method) method_setImplementation(method, (IMP)scripted_mouse_location);
    });
}

void s32_input_warp(double h, double v)
{
    struct carbon_input *input = carbon_input_state();
    own_pointer();
    pthread_mutex_lock(&delta_lock);
    last_h = h;
    last_v = v;
    pthread_mutex_unlock(&delta_lock);
    pointer = carbon_global_to_screen(h, v);
    input->h = h;
    input->v = v;
}

void s32_input_post_mouse(uint32_t kind, uint32_t button, uint32_t modifiers, uint32_t clicks, float dx, float dy)
{
    pthread_mutex_lock(&delta_lock);
    delta_h += dx;
    delta_v += dy;
    moved_h = dx;
    moved_v = dy;
    pthread_mutex_unlock(&delta_lock);
    NSWindow *window = window_under_pointer();
    if (window ? !carbon_target(window) : (s32_cocoa_loop || [NSApp isRunning]) && s32_cgl_fullscreen_contexts()) {
        static const NSEventType types[3][4] = {
            {NSEventTypeLeftMouseDown, NSEventTypeLeftMouseUp, NSEventTypeMouseMoved, NSEventTypeLeftMouseDragged},
            {NSEventTypeRightMouseDown, NSEventTypeRightMouseUp, NSEventTypeMouseMoved, NSEventTypeRightMouseDragged},
            {NSEventTypeOtherMouseDown, NSEventTypeOtherMouseUp, NSEventTypeMouseMoved, NSEventTypeOtherMouseDragged},
        };
        if ((dx || dy) && (kind == kEventMouseDown || kind == kEventMouseUp)) s32_hid_feed_moved(dx, dy);
        int column = kind == kEventMouseDown ? 0 : kind == kEventMouseUp ? 1 : kind == kEventMouseMoved ? 2 : 3;
        post_mouse(types[button <= 1 ? 0 : button == 2 ? 1 : 2][column], (NSInteger)clicks);
        return;
    }
    if (dx || dy) s32_hid_feed_moved(dx, dy);
    struct carbon_input *input = carbon_input_state();
    float delta[2] = {dx, dy};
    uint32_t event = carbon_mouse_event(kind, input->h, input->v, button, modifiers, clicks);
    if (kind == kEventMouseMoved || kind == kEventMouseDragged)
        carbon_event_set_param(event, kEventParamMouseDelta, typeHIPoint, 8, delta);
    carbon_event_post(event);
    carbon_event_release(event);
}

void s32_input_post_key(uint16_t code, NSString *characters, CGEventType type, uint32_t modifiers)
{
    if (type != kCGEventFlagsChanged) {
        post_key_event(code, characters, type == kCGEventKeyUp, modifiers);
        return;
    }
    uint32_t event = carbon_key_event(kEventRawKeyModifiersChanged, 0, code, modifiers, NULL, 0);
    carbon_event_post(event);
    carbon_event_release(event);
}

static void move_to(const char *text)
{
    double h = 0, v = 0;
    if (sscanf(text, "%lf,%lf", &h, &v) != 2) return;
    add_delta(h, v);
    NSWindow *window = s32_headless() ? app_window() : nil;
    NSView *content = carbon_guest_view_for_ns(window);
    if (!content) {
        pointer = carbon_global_to_screen(h, v);
        return;
    }
    NSRect bounds = [content bounds];
    NSPoint local = NSMakePoint(bounds.origin.x + h, [content isFlipped] ? bounds.origin.y + v : NSMaxY(bounds) - v);
    pointer = [window convertPointToScreen:[content convertPoint:local toView:nil]];
}

static NSView *view_at(NSView *view, NSView *root, NSPoint point)
{
    if ([view isHidden] || !NSPointInRect(point, [view convertRect:[view bounds] toView:root])) return nil;
    for (NSView *child in [[view subviews] reverseObjectEnumerator]) {
        NSView *hit = view_at(child, root, point);
        if (hit) return hit;
    }
    return view;
}

static void press_view(NSView *view, NSView *root, NSPoint point)
{
    for (NSView *up = view; up && up != root; up = [up superview]) {
        if ([up isKindOfClass:[NSButton class]]) {
            view = up;
            break;
        }
    }
    if ([view isKindOfClass:[NSButton class]]) {
        [(NSButton *)view performClick:nil];
        [NSApp postEvent:[NSEvent otherEventWithType:NSEventTypeApplicationDefined location:NSZeroPoint modifierFlags:0
                                           timestamp:[[NSProcessInfo processInfo] systemUptime] windowNumber:0
                                             context:nil subtype:0 data1:0 data2:0]
                 atStart:NO];
        return;
    }
    NSWindow *window = [view window];
    NSPoint location = [root convertPoint:point toView:nil];
    NSEvent *events[2];
    for (int k = 0; k < 2; ++k) {
        events[k] = [NSEvent mouseEventWithType:k ? NSEventTypeLeftMouseUp : NSEventTypeLeftMouseDown location:location
                                  modifierFlags:0 timestamp:[[NSProcessInfo processInfo] systemUptime]
                                   windowNumber:[window windowNumber] context:nil eventNumber:0 clickCount:1
                                       pressure:k ? 0 : 1];
    }
    NSEvent *down = events[0], *up = events[1];
    __block int queued = 0;
    [view retain];
    in_mouse_down = 1;
    CFRunLoopTimerRef late = CFRunLoopTimerCreateWithHandler(NULL, CFAbsoluteTimeGetCurrent() + 0.05, 0, 0, 0,
                                                             ^(CFRunLoopTimerRef t) {
        if (in_mouse_down && !queued) {
            queued = 1;
            s32_event_poll_reset();
            [NSApp postEvent:up atStart:NO];
        }
    });
    CFRunLoopAddTimer(CFRunLoopGetMain(), late, kCFRunLoopCommonModes);
    CFRunLoopPerformBlock(CFRunLoopGetMain(), kCFRunLoopCommonModes, ^{
        @autoreleasepool {
            focus_view(view);
            [view mouseDown:down];
            in_mouse_down = 0;
            CFRunLoopTimerInvalidate(late);
            CFRelease(late);
            if (!queued) [view mouseUp:up];
        }
        [view release];
    });
    CFRunLoopWakeUp(CFRunLoopGetMain());
}

static void list_views(NSView *view, NSView *content, int depth)
{
    NSRect r = [view convertRect:[view bounds] toView:content];
    if (![content isFlipped]) r.origin.y = NSMaxY([content bounds]) - NSMaxY(r);
    NSString *title = [view respondsToSelector:@selector(title)] ? [(id)view title] : nil;
    if (![title isKindOfClass:[NSString class]]) title = nil;
    s32_debug("input script: view %*s%s %.0f,%.0f %.0fx%.0f%s%s%s", depth * 2, "", object_getClassName(view), r.origin.x,
              r.origin.y, r.size.width, r.size.height, [view isHidden] ? " hidden" : "", title ? " " : "",
              title ? [title UTF8String] : "");
    for (NSView *child in [view subviews]) list_views(child, content, depth + 1);
}

static NSString *plain_title(NSString *title)
{
    if ([title hasSuffix:@"\u2026"]) title = [title substringToIndex:[title length] - 1];
    else if ([title hasSuffix:@"..."]) title = [title substringToIndex:[title length] - 3];
    return [title stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceCharacterSet]];
}

static id menu_target(NSMenuItem *item)
{
    SEL action = [item action];
    if (!action) return nil;
    if ([item target]) return [item target];
    NSWindow *window = app_window();
    for (NSResponder *r = [window firstResponder] ? [window firstResponder] : window; r; r = [r nextResponder]) {
        if ([r respondsToSelector:action]) return r;
    }
    id candidates[] = {window, [window delegate], [[window windowController] document]};
    for (size_t k = 0; k < sizeof(candidates) / sizeof(candidates[0]); ++k) {
        if ([candidates[k] respondsToSelector:action]) return candidates[k];
    }
    return [NSApp targetForAction:action to:nil from:item];
}

static int menu_item_enabled(NSMenuItem *item, id target)
{
    if (!target) return 0;
    if (![[item menu] autoenablesItems]) return [item isEnabled];
    if ([target respondsToSelector:@selector(validateMenuItem:)]) return [target validateMenuItem:item];
    if ([target respondsToSelector:@selector(validateUserInterfaceItem:)])
        return [target validateUserInterfaceItem:(id<NSValidatedUserInterfaceItem>)item];
    return 1;
}

static NSArray *script_menu_items(NSMenu *menu)
{
    id delegate = [menu delegate];
    [menu update];
    if ([delegate respondsToSelector:@selector(menuNeedsUpdate:)]) [delegate menuNeedsUpdate:menu];
    return [menu itemArray];
}

static void list_menu(NSMenu *menu, NSString *prefix)
{
    for (NSMenuItem *item in script_menu_items(menu)) {
        if ([item isSeparatorItem]) continue;
        NSString *path = [prefix length] ? [NSString stringWithFormat:@"%@/%@", prefix, [item title]] : [item title];
        if ([item hasSubmenu]) list_menu([item submenu], path);
        else s32_debug("input script: menu item %s%s", [path UTF8String], menu_item_enabled(item, menu_target(item)) ? "" : " (disabled)");
    }
}

static void open_document(const char *path)
{
    NSURL *url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path]];
    NSAppleEventDescriptor *list = [NSAppleEventDescriptor listDescriptor];
    [list insertDescriptor:[NSAppleEventDescriptor descriptorWithDescriptorType:typeFileURL
                                                                           data:[[url absoluteString]
                                                                                    dataUsingEncoding:NSUTF8StringEncoding]]
                   atIndex:1];
    NSAppleEventDescriptor *event =
        [NSAppleEventDescriptor appleEventWithEventClass:kCoreEventClass eventID:kAEOpenDocuments
                                        targetDescriptor:[NSAppleEventDescriptor currentProcessDescriptor]
                                                returnID:kAutoGenerateReturnID transactionID:kAnyTransactionID];
    [event setParamDescriptor:list forKeyword:keyDirectObject];
    AppleEvent reply = {typeNull, NULL};
    AEEventHandlerUPP handler = NULL;
    SRefCon refcon = NULL;
    OSErr err = AEGetEventHandler(kCoreEventClass, kAEOpenDocuments, &handler, &refcon, false);
    if (!err && handler) err = (OSErr)InvokeAEEventHandlerUPP([event aeDesc], &reply, refcon, handler);
    AEDisposeDesc(&reply);
    s32_debug("input script: open %s -> %d", path, err);
}

static void run_menu_item(const char *path)
{
    if (carbon_menu_has_bar()) {
        carbon_menu_script(path);
        return;
    }
    NSMenu *menu = [NSApp mainMenu];
    if (!strcmp(path, "?")) {
        list_menu(menu, @"");
        return;
    }
    NSMenuItem *item = nil;
    for (NSString *part in [@(path) componentsSeparatedByString:@"/"]) {
        item = nil;
        NSMenuItem *prefixed = nil;
        int prefixes = 0;
        for (NSMenuItem *candidate in script_menu_items(menu)) {
            NSString *title = plain_title([candidate title]), *want = plain_title(part);
            if ([title caseInsensitiveCompare:want] == NSOrderedSame) {
                item = candidate;
                break;
            }
            if ([want length] && [title rangeOfString:want options:NSCaseInsensitiveSearch | NSAnchoredSearch].location == 0) {
                prefixed = candidate;
                prefixes++;
            }
        }
        if (!item && prefixes == 1) item = prefixed;
        if (!item) break;
        menu = [item submenu];
    }
    if (!item || [item hasSubmenu]) {
        s32_warn("input script: no menu item %s", path);
        return;
    }
    id target = menu_target(item);
    if (!menu_item_enabled(item, target)) {
        s32_warn("input script: menu item %s is disabled", path);
        return;
    }
    s32_debug("input script: menu %s sends %s to %s", path, sel_getName([item action]), object_getClassName(target));
    [NSApp sendAction:[item action] to:target from:item];
}

static void perform(const char *action, const char *argument)
{
    s32_debug("input script: %s %s", action, argument);
    if (!strcmp(action, "move")) {
        move_to(argument);
        post_mouse(pressed ? NSEventTypeLeftMouseDragged : NSEventTypeMouseMoved, 0);
    } else if (!strcmp(action, "down")) {
        move_to(argument);
        pressed = 1;
        post_mouse(NSEventTypeLeftMouseDown, 1);
    } else if (!strcmp(action, "up")) {
        move_to(argument);
        pressed = 0;
        post_mouse(NSEventTypeLeftMouseUp, 1);
    } else if (!strcmp(action, "click")) {
        move_to(argument);
        post_mouse(NSEventTypeMouseMoved, 0);
        defer_mouse(0.05, NSEventTypeLeftMouseDown);
        defer_mouse(0.13, NSEventTypeLeftMouseUp);
    } else if (!strcmp(action, "rclick")) {
        move_to(argument);
        post_mouse(NSEventTypeMouseMoved, 0);
        defer_mouse(0.05, NSEventTypeRightMouseDown);
        defer_mouse(0.13, NSEventTypeRightMouseUp);
    } else if (!strcmp(action, "dclick")) {
        move_to(argument);
        post_mouse(NSEventTypeMouseMoved, 0);
        defer_event(0.05, NSEventTypeLeftMouseDown, 1, 0);
        defer_event(0.10, NSEventTypeLeftMouseUp, 1, 0);
        defer_event(0.18, NSEventTypeLeftMouseDown, 2, 0);
        defer_event(0.24, NSEventTypeLeftMouseUp, 2, 0);
    } else if (!strcmp(action, "key")) {
        uint32_t modifiers = 0;
        const char *k = argument;
        for (;;) {
            if (!strncmp(k, "cmd+", 4)) modifiers |= cmdKey, k += 4;
            else if (!strncmp(k, "shift+", 6)) modifiers |= shiftKey, k += 6;
            else if (!strncmp(k, "opt+", 4)) modifiers |= optionKey, k += 4;
            else if (!strncmp(k, "ctrl+", 5)) modifiers |= controlKey, k += 5;
            else break;
        }
        if (k[0] && !k[1] && !isdigit((unsigned char)k[0])) post_key(key_code_for((unichar)k[0]), (unichar)k[0], modifiers);
        else post_key((uint16_t)atoi(k), 0, modifiers);
    } else if (!strcmp(action, "hold")) {
        uint16_t code = (uint16_t)atoi(argument);
        const char *comma = strchr(argument, ',');
        double seconds = comma ? atof(comma + 1) : 1;
        queue_key(code, 0);
        s32_main_turn_after(seconds, ^{ queue_key(code, 1); });
    } else if (!strcmp(action, "hidkey")) {
        uint32_t usage = (uint32_t)strtoul(argument, NULL, 0);
        int delivered = s32_hid_feed_usage(usage, 1);
        s32_debug("input script: hidkey 0x%x reached %d HID listener%s", usage, delivered, delivered == 1 ? "" : "s");
        s32_main_turn_after(1.0 / 12, ^{ s32_hid_feed_usage(usage, 0); });
    } else if (!strcmp(action, "pad")) {
        char what[32];
        const char *comma = strchr(argument, ',');
        snprintf(what, sizeof(what), "%.*s", comma ? (int)(comma - argument) : (int)strlen(argument), argument);
        int pressed = pads_test_press(what, comma ? atof(comma + 1) : 1.0 / 12);
        s32_debug("input script: pad %s %s", argument, pressed ? "pressed" : "found no test pad or no such button");
    } else if (!strcmp(action, "type")) {
        type_text(argument);
    } else if (!strcmp(action, "press")) {
        double h = 0, v = 0;
        const char *at = strchr(argument, '@');
        NSView *content = carbon_guest_view_for_ns(at ? titled_window(at + 1) : app_window());
        if (sscanf(argument, "%lf,%lf", &h, &v) == 2 && content) {
            NSPoint point = NSMakePoint(h, [content isFlipped] ? v : NSMaxY([content bounds]) - v);
            NSView *target = view_at(content, content, point);
            for (NSView *up = target; up && up != content; up = [up superview]) {
                if ([up isKindOfClass:[NSControl class]]) {
                    target = up;
                    break;
                }
            }
            s32_debug("input script: press %s found %s", argument, target ? object_getClassName(target) : "nothing");
            struct cwindow *carbon = carbon_target([content window]);
            if (carbon && (!target || target == content)) {
                NSPoint local = NSMakePoint([content bounds].origin.x + h, [content isFlipped] ? [content bounds].origin.y + v
                                                                                               : NSMaxY([content bounds]) - v);
                pointer = [[content window] convertPointToScreen:[content convertPoint:local toView:nil]];
                post_carbon_mouse(NSEventTypeLeftMouseDown, 1);
                defer_mouse(0.05, NSEventTypeLeftMouseUp);
            } else if (target) {
                press_view(target, content, point);
            }
        }
    } else if (!strcmp(action, "choose")) {
        char where[96];
        const char *equals = strchr(argument, '=');
        size_t n = equals ? (size_t)(equals - argument) : strlen(argument);
        if (n >= sizeof(where)) n = sizeof(where) - 1;
        memcpy(where, argument, n);
        where[n] = 0;
        char *at = strchr(where, '@');
        if (at) *at++ = 0;
        double h = 0, v = 0;
        NSView *content = carbon_guest_view_for_ns(at ? titled_window(at) : app_window());
        struct cwindow *carbon = content ? carbon_window_for_ns([content window]) : NULL;
        if (equals && carbon && sscanf(where, "%lf,%lf", &h, &v) == 2 && carbon_choose_popup(carbon, h, v, equals + 1)) {
            s32_debug("input script: chose %s in a pop-up button", equals + 1);
        } else if (equals && content && sscanf(where, "%lf,%lf", &h, &v) == 2) {
            NSPoint point = NSMakePoint(h, [content isFlipped] ? v : NSMaxY([content bounds]) - v);
            NSView *target = view_at(content, content, point);
            while (target && ![target isKindOfClass:[NSPopUpButton class]]) target = [target superview];
            NSPopUpButton *popup = (NSPopUpButton *)target;
            NSInteger index = popup ? [popup indexOfItemWithTitle:@(equals + 1)] : -1;
            if (index < 0) {
                s32_warn("input script: no pop-up item %s at %s", equals + 1, where);
            } else {
                [popup selectItemAtIndex:index];
                [popup sendAction:[popup action] to:[popup target]];
            }
        }
    } else if (!strcmp(action, "views")) {
        NSWindow *window = *argument == '@' ? titled_window(argument + 1) : app_window();
        NSView *content = carbon_guest_view_for_ns(window);
        struct cwindow *carbon = window ? carbon_window_for_ns(window) : NULL;
        double h, v;
        NSRect frame = [window convertRectToScreen:[content convertRect:[content bounds] toView:nil]];
        carbon_screen_to_global(NSMakePoint(NSMinX(frame), NSMaxY(frame)), &h, &v);
        s32_debug("input script: %s \"%s\" begins at %.0f,%.0f", object_getClassName(window), [[window title] UTF8String], h, v);
        if (carbon) carbon_log_views(carbon);
        if (content) list_views(content, content, 0);
        carbon_dump_windows();
    } else if (!strcmp(action, "deactivate") || !strcmp(action, "activate")) {
        int key = action[0] == 'a';
        if (!key) carbon_script_key_change(0);
        NSString *name = key ? NSApplicationDidBecomeActiveNotification : NSApplicationDidResignActiveNotification;
        [[NSNotificationCenter defaultCenter] postNotificationName:name object:NSApp];
        if (key) carbon_script_key_change(1);
    } else if (!strcmp(action, "menu")) {
        if (s32_headless()) {
            run_menu_item(argument);
        } else { /* the script goes on while the item's dialog runs */
            NSString *path = [NSString stringWithUTF8String:argument];
            CFRunLoopPerformBlock(CFRunLoopGetMain(), kCFRunLoopCommonModes, ^{ run_menu_item([path UTF8String]); });
            CFRunLoopWakeUp(CFRunLoopGetMain());
        }
    } else if (!strcmp(action, "open")) {
        open_document(argument);
    } else if (!strcmp(action, "panel")) {
        s32_panel_script(argument);
    } else if (!strcmp(action, "command") && strlen(argument) == 4) {
        uint32_t code = (uint32_t)(uint8_t)argument[0] << 24 | (uint32_t)(uint8_t)argument[1] << 16 |
                        (uint32_t)(uint8_t)argument[2] << 8 | (uint8_t)argument[3];
        if (!carbon_menu_script_command(code)) carbon_post_focus_command(code);
    } else if (!strcmp(action, "quit")) {
        [NSApp performSelector:@selector(terminate:) withObject:nil afterDelay:0];
    } else if (!strcmp(action, "shot")) {
        s32_gl_shot(argument);
    } else if (!strcmp(action, "native")) {
        native_events = atoi(argument);
    } else if (!strcmp(action, "trace")) {
        s32_trace_gate = atoi(argument);
    } else if (!strcmp(action, "peek")) {
        char *end;
        uint32_t at = (uint32_t)strtoul(argument, &end, 16);
        for (int left = *end == ',' ? atoi(end + 1) : 1; left > 0 && gmem_is_mapped(at, 4); --left, at += 4)
            s32_debug("input script: %08x holds %08x", at, gr32(at));
    } else {
        s32_warn("input script: unknown action %s", action);
    }
}

static void follow_file(void)
{
    static FILE *file;
    static char line[PATH_MAX + 64];
    static size_t used;
    if (!file && !(file = fopen(follow, "r"))) return;
    clearerr(file);
    while (!deferred_count && fgets(line + used, (int)(sizeof(line) - used), file)) {
        used += strlen(line + used);
        if (line[used - 1] != '\n' && used < sizeof(line) - 1) return;
        line[strcspn(line, "\n")] = '\0';
        used = 0;
        char *argument = strchr(line, ':');
        if (argument) *argument++ = '\0';
        if (*line) perform(line, argument ? argument : "");
    }
}

static void run_script(void)
{
    if (!NSApp) return;
    double now = CFAbsoluteTimeGetCurrent(), elapsed = now - script_start;
    while (deferred_count && deferred[0].at <= now) {
        NSEventType type = deferred[0].type;
        uint16_t code = deferred[0].code;
        unichar character = deferred[0].character;
        uint32_t modifiers = deferred[0].modifiers;
        memmove(deferred, deferred + 1, sizeof(deferred[0]) * (size_t)--deferred_count);
        if (type == NSEventTypeKeyDown || type == NSEventTypeKeyUp) {
            NSString *characters = character ? [NSString stringWithCharacters:&character length:1] : key_characters(code);
            post_key_event(code, characters, type == NSEventTypeKeyUp, modifiers);
            continue;
        }
        if (type != NSEventTypeRightMouseDown && type != NSEventTypeRightMouseUp) pressed = type == NSEventTypeLeftMouseDown;
        post_mouse(type, code ? code : 1);
    }
    if (deferred_count) return;
    while (*script) {
        char entry[PATH_MAX + 64];
        size_t length = strcspn(script, ";");
        if (length >= sizeof(entry)) length = sizeof(entry) - 1;
        memcpy(entry, script, length);
        entry[length] = '\0';
        char *at_end = NULL;
        double at = strtod(entry, &at_end);
        if (at_end == entry || *at_end != ':') {
            s32_warn("input script: cannot read entry \"%s\"", entry);
            script = "";
            break;
        }
        if (elapsed < at) return;
        char *action = at_end + 1, *argument = strchr(action, ':');
        if (argument) *argument++ = '\0';
        script += length;
        if (*script == ';') ++script;
        perform(action, argument ? argument : "");
        carbon_window_dump_all();
        if (deferred_count) return;
    }
    if (follow) follow_file();
    else CFRunLoopTimerInvalidate(timer);
}

@interface S32DraggingInfo : NSObject <NSDraggingInfo> {
@public
    NSPasteboard *pasteboard;
    id source;
    NSImage *image;
    NSWindow *window;
    NSDragOperation mask;
    NSInteger sequence;
}
@end

@implementation S32DraggingInfo
- (NSWindow *)draggingDestinationWindow { return window; }
- (NSDragOperation)draggingSourceOperationMask { return mask; }
- (NSPoint)draggingLocation { return window ? [window convertPointFromScreen:pointer] : pointer; }
- (NSPoint)draggedImageLocation { return [self draggingLocation]; }
- (NSImage *)draggedImage { return image; }
- (NSPasteboard *)draggingPasteboard { return pasteboard; }
- (id)draggingSource { return source; }
- (NSInteger)draggingSequenceNumber { return sequence; }
- (void)slideDraggedImageTo:(NSPoint)screenPoint { }
- (NSArray *)namesOfPromisedFilesDroppedAtDestination:(NSURL *)dropDestination { return nil; }
- (NSDraggingFormation)draggingFormation { return NSDraggingFormationDefault; }
- (void)setDraggingFormation:(NSDraggingFormation)formation { }
- (BOOL)animatesToDestination { return NO; }
- (void)setAnimatesToDestination:(BOOL)animates { }
- (NSInteger)numberOfValidItemsForDrop { return 1; }
- (void)setNumberOfValidItemsForDrop:(NSInteger)count { }
- (void)enumerateDraggingItemsWithOptions:(NSDraggingItemEnumerationOptions)options forView:(NSView *)view
                                  classes:(NSArray *)classes searchOptions:(NSDictionary *)search
                               usingBlock:(void (^)(NSDraggingItem *, NSInteger, BOOL *))block { }
- (NSSpringLoadingHighlight)springLoadingHighlight { return NSSpringLoadingHighlightNone; }
- (void)resetSpringLoading { }
@end

static NSView *drop_target(NSPasteboard *pasteboard, NSWindow **found)
{
    NSArray *types = [pasteboard types];
    NSMutableArray *windows = [NSMutableArray arrayWithArray:[NSApp orderedWindows]];
    for (NSWindow *w in [NSApp windows]) {
        if (![windows containsObject:w]) [windows addObject:w];
    }
    for (NSWindow *w in windows) {
        if (![w isVisible] || !NSPointInRect(pointer, [w frame])) continue;
        NSView *root = [[w contentView] superview] ? [[w contentView] superview] : [w contentView];
        NSView *view = view_at(root, root, [root convertPoint:[w convertPointFromScreen:pointer] fromView:nil]);
        for (; view; view = [view superview]) {
            NSArray *registered = [view registeredDraggedTypes];
            if ([registered firstObjectCommonWithArray:types]) {
                *found = w;
                return view;
            }
        }
    }
    *found = nil;
    return nil;
}

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
static void headless_drag(id self, SEL _cmd, NSImage *image, NSPoint at, NSSize offset, NSEvent *event,
                          NSPasteboard *pasteboard, id source, BOOL slide)
{
    static NSInteger sequence;
    S32DraggingInfo *info = [[S32DraggingInfo alloc] init];
    info->pasteboard = pasteboard;
    info->source = source;
    info->image = image;
    info->sequence = ++sequence;
    info->mask = [source respondsToSelector:@selector(draggingSourceOperationMaskForLocal:)]
                     ? [source draggingSourceOperationMaskForLocal:YES]
                     : NSDragOperationEvery;
    if ([source respondsToSelector:@selector(draggedImage:beganAt:)]) [source draggedImage:image beganAt:pointer];
    NSView *target = nil;
    NSDragOperation operation = NSDragOperationNone;
    for (;;) {
        NSEvent *next = [NSApp nextEventMatchingMask:NSEventMaskLeftMouseDragged | NSEventMaskLeftMouseUp | NSEventMaskMouseMoved
                                           untilDate:[NSDate distantFuture] inMode:NSEventTrackingRunLoopMode dequeue:YES];
        NSWindow *window = nil;
        NSView *view = drop_target(pasteboard, &window);
        if (view != target) {
            if ([target respondsToSelector:@selector(draggingExited:)]) [target draggingExited:info];
            target = view;
            info->window = window;
            operation = [target respondsToSelector:@selector(draggingEntered:)] ? [target draggingEntered:info] : NSDragOperationNone;
        } else if ([target respondsToSelector:@selector(draggingUpdated:)]) {
            operation = [target draggingUpdated:info];
        }
        if ([source respondsToSelector:@selector(draggedImage:movedTo:)]) [source draggedImage:image movedTo:pointer];
        if (!next || [next type] == NSEventTypeLeftMouseUp) break;
    }
    BOOL dropped = NO;
    if (target && (operation & info->mask)) {
        if (![target respondsToSelector:@selector(prepareForDragOperation:)] || [target prepareForDragOperation:info])
            dropped = [target performDragOperation:info];
        if (dropped && [target respondsToSelector:@selector(concludeDragOperation:)]) [target concludeDragOperation:info];
    } else if ([target respondsToSelector:@selector(draggingExited:)]) {
        [target draggingExited:info];
    }
    s32_debug("input script: drag ended on %s, %s", target ? object_getClassName(target) : "nothing", dropped ? "dropped" : "not dropped");
    if ([source respondsToSelector:@selector(draggedImage:endedAt:operation:)])
        [source draggedImage:image endedAt:pointer operation:dropped ? (operation & info->mask) : NSDragOperationNone];
    [info release];
}
#pragma clang diagnostic pop

int s32_input_script_pending(const char *action)
{
    size_t n = strlen(action);
    for (const char *p = script; p && *p;) {
        size_t length = strcspn(p, ";");
        const char *colon = memchr(p, ':', length);
        if (colon && (size_t)(p + length - colon - 1) >= n && !strncmp(colon + 1, action, n) &&
            (colon[1 + n] == ':' || colon + 1 + n == p + length))
            return 1;
        p += length;
        if (*p == ';') ++p;
    }
    return follow != NULL; /* the file may still get it */
}

void s32_input_script_poll(void)
{
    if (script && (*script || follow)) {
        @autoreleasepool {
            run_script();
        }
    }
}

void s32_input_script_init(void)
{
    if (s32_headless()) {
        Method drag = class_getInstanceMethod(objc_getClass("NSView"),
                                              @selector(dragImage:at:offset:event:pasteboard:source:slideBack:));
        if (drag) method_setImplementation(drag, (IMP)headless_drag);
    }
    script = getenv("S32_INPUT_SCRIPT");
    follow = getenv("S32_INPUT_FOLLOW");
    if (follow && !*follow) follow = NULL;
    if (!script && follow) script = "";
    if (!script || (!*script && !follow)) return;
    script_start = CFAbsoluteTimeGetCurrent();
    NSRect screen = [[[NSScreen screens] firstObject] frame];
    pointer = NSMakePoint(NSMidX(screen), NSMidY(screen));
    own_pointer();
    timer = CFRunLoopTimerCreateWithHandler(NULL, CFAbsoluteTimeGetCurrent(), 0.01, 0, 0, ^(CFRunLoopTimerRef t) {
        (void)t;
        @autoreleasepool {
            run_script();
        }
    });
    CFRunLoopAddTimer(CFRunLoopGetMain(), timer, kCFRunLoopCommonModes);
}
