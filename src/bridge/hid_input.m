#include "bridge.h"
#include "carbon_ui.h"
#include "cgdisplay.h"
#include "hid_pads.h"

#import <AppKit/AppKit.h>
#include <objc/runtime.h>
#include <pthread.h>
#include <time.h>

/* The mouse and the keyboard that programs find with IOKit. macOS gives the values of the real ones only to programs with the
   Input Monitoring permission, which it asks the person for, and the programs here come from before that. These two report what
   the events of the program's windows say. */

enum { BUTTONS = 8, KEYS_FROM = 0x04, KEYS_TO = 0xa4, CODES = 6, KEY_REPORT = 2 + CODES + 21, STALE = 60000000, AGAIN = 2000000, WARPS = 256 };

static const uint8_t mouse_descriptor[] = {
    0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x09, 0x01, 0xa1, 0x00,
    0x05, 0x09, 0x19, 0x01, 0x29, BUTTONS, 0x15, 0x00, 0x25, 0x01, 0x95, BUTTONS, 0x75, 0x01, 0x81, 0x02,
    0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x16, 0x01, 0x80, 0x26, 0xff, 0x7f, 0x75, 0x10, 0x95, 0x02, 0x81, 0x06,
    0x09, 0x38, 0x15, 0x81, 0x25, 0x7f, 0x75, 0x08, 0x95, 0x01, 0x81, 0x06,
    0x05, 0x0c, 0x0a, 0x38, 0x02, 0x95, 0x01, 0x81, 0x06, 0xc0, 0xc0,
};

/* A keyboard's plain report, as programs know it that read reports, with a bit for each key after it. */
static const uint8_t keyboard_descriptor[] = {
    0x05, 0x01, 0x09, 0x06, 0xa1, 0x01,
    0x05, 0x07, 0x19, 0xe0, 0x29, 0xe7, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02,
    0x75, 0x08, 0x95, 1 + CODES, 0x81, 0x01,
    0x05, 0x08, 0x19, 0x01, 0x29, 0x05, 0x75, 0x01, 0x95, 0x05, 0x91, 0x02, 0x75, 0x03, 0x95, 0x01, 0x91, 0x01,
    0x05, 0x07, 0x19, KEYS_FROM, 0x29, KEYS_TO, 0x75, 0x01, 0x95, KEYS_TO - KEYS_FROM + 1, 0x81, 0x02,
    0x75, 0x07, 0x95, 0x01, 0x81, 0x01, 0xc0,
};

static const uint8_t usages[128] = {
    0x04, 0x16, 0x07, 0x09, 0x0b, 0x0a, 0x1d, 0x1b, 0x06, 0x19, 0x64, 0x05, 0x14, 0x1a, 0x08, 0x15, 0x1c, 0x17, 0x1e, 0x1f, 0x20, 0x21,
    0x23, 0x22, 0x2e, 0x26, 0x24, 0x2d, 0x25, 0x27, 0x30, 0x12, 0x18, 0x2f, 0x0c, 0x13, 0x28, 0x0f, 0x0d, 0x34, 0x0e, 0x33, 0x31, 0x36,
    0x38, 0x11, 0x10, 0x37, 0x2b, 0x2c, 0x35, 0x2a, 0,    0x29, 0xe7, 0xe3, 0xe1, 0x39, 0xe2, 0xe0, 0xe5, 0xe6, 0xe4, 0,    0x6c, 0x63,
    0,    0x55, 0,    0x57, 0,    0x53, 0,    0,    0,    0x54, 0x58, 0,    0x56, 0x6d, 0x6e, 0x67, 0x62, 0x59, 0x5a, 0x5b, 0x5c, 0x5d,
    0x5e, 0x5f, 0x6f, 0x60, 0x61, 0x89, 0x87, 0x85, 0x3e, 0x3f, 0x40, 0x3c, 0x41, 0x42, 0x91, 0x44, 0x90, 0x68, 0x6b, 0x69, 0,    0x43,
    0x65, 0x45, 0,    0x6a, 0x49, 0x4a, 0x4b, 0x4c, 0x3d, 0x4d, 0x3b, 0x4e, 0x3a, 0x50, 0x4f, 0x51, 0x52, 0,
};

static pthread_mutex_t lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
static struct pad *mouse, *keyboard;
static uint8_t held[32];
static uint32_t buttons;
static double left_x, left_y, left_wheel, left_pan;
static uint64_t looked, asked, placed; /* when the events were last taken, and buttons, keys and place last read without them */
static double place_h, place_v;
static int active;
/* What was reported from such a read and comes again with an event: changes of each key and button, and ways along each axis. */
static uint32_t keys_ahead[256], buttons_ahead[BUTTONS + 1];
static double ways_ahead[2][2];
static struct { uint64_t when; double x, y; } warps[WARPS];
static unsigned warp_count;

static uint64_t now(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }

static int32_t whole(double *left, double by, int most)
{
    *left += by;
    int32_t part = (int32_t)fmin(fmax(*left, -most), most);
    *left -= part;
    return part;
}

static void report_mouse(double x, double y, double wheel, double pan)
{
    int32_t dx = whole(&left_x, x, 32767), dy = whole(&left_y, y, 32767);
    int32_t dw = whole(&left_wheel, wheel, 127), dp = whole(&left_pan, pan, 127);
    const uint8_t r[] = {(uint8_t)buttons, (uint8_t)dx, (uint8_t)(dx >> 8), (uint8_t)dy, (uint8_t)(dy >> 8), (uint8_t)dw, (uint8_t)dp};
    pads_report(mouse, r, sizeof(r));
    if (dx || dy) s32_mouse_read(S32_MOUSE_DEVICE, dx, dy);
}

static int is_held(uint32_t usage) { return held[usage >> 3] >> (usage & 7) & 1; }

static void report_keys(void)
{
    uint8_t r[KEY_REPORT] = {held[0xe0 >> 3]};
    int codes = 0;
    for (uint32_t u = KEYS_FROM; u <= KEYS_TO; ++u) {
        if (!is_held(u)) continue;
        uint32_t bit = u - KEYS_FROM;
        r[2 + CODES + (bit >> 3)] |= (uint8_t)(1u << (bit & 7));
        if (codes < CODES) r[2 + codes++] = (uint8_t)u;
    }
    pads_report(keyboard, r, sizeof(r));
}

static void press(uint32_t usage, int down)
{
    uint8_t bit = (uint8_t)(1u << (usage & 7));
    held[usage >> 3] = down ? held[usage >> 3] | bit : held[usage >> 3] & (uint8_t)~bit;
}

static int is_pressed(uint32_t button) { return buttons >> (button - 1) & 1; }
static void press_button(uint32_t button, int down) { buttons = down ? buttons | 1u << (button - 1) : buttons & ~(1u << (button - 1)); }

/* A change that is read before its event comes, and one that an event brings: whether it is to be reported. */
static int seen(int is, int down, uint32_t *ahead)
{
    if (is == down) return 0;
    ++*ahead;
    return 1;
}

static int came(int is, int down, uint32_t *ahead, double when)
{
    if (when > asked) *ahead = 0;
    if (down == (is ^ (int)(*ahead & 1))) return 0;
    if (!*ahead) return 1;
    --*ahead;
    return 0;
}

static int key_seen(uint32_t usage, int down)
{
    if (!seen(is_held(usage), down, &keys_ahead[usage])) return 0;
    press(usage, down);
    return 1;
}

static int key_came(uint32_t usage, int down, double when)
{
    if (!came(is_held(usage), down, &keys_ahead[usage], when)) return 0;
    press(usage, down);
    return 1;
}

static int button_seen(uint32_t button, int down)
{
    if (button < 1 || button > BUTTONS || !seen(is_pressed(button), down, &buttons_ahead[button])) return 0;
    press_button(button, down);
    return 1;
}

static int button_came(uint32_t button, int down, double when)
{
    if (button < 1 || button > BUTTONS || !came(is_pressed(button), down, &buttons_ahead[button], when)) return 0;
    press_button(button, down);
    return 1;
}

static void way_seen(int axis, double by) { ways_ahead[axis][by < 0] += fabs(by); }

static double way_came(int axis, double by, double when)
{
    if (when > asked) ways_ahead[axis][0] = ways_ahead[axis][1] = 0;
    double *ahead = &ways_ahead[axis][by < 0], had = fmin(fabs(by), *ahead);
    *ahead -= had;
    return by < 0 ? by + had : by - had;
}

void s32_hid_feed_button(uint32_t button, int down)
{
    if (!mouse) return;
    pthread_mutex_lock(&lock);
    asked = now();
    if (button_seen(button, down)) report_mouse(0, 0, 0, 0);
    pthread_mutex_unlock(&lock);
}

void s32_hid_feed_moved(double x, double y)
{
    if (!mouse) return;
    pthread_mutex_lock(&lock);
    placed = 0;
    warp_count = 0;
    report_mouse(x, y, 0, 0);
    pthread_mutex_unlock(&lock);
}

int s32_hid_feed_usage(uint32_t usage, int down)
{
    if (!keyboard || usage < KEYS_FROM || usage > 0xe7) return 0;
    pthread_mutex_lock(&lock);
    asked = now();
    if (key_seen(usage, down)) report_keys();
    pthread_mutex_unlock(&lock);
    return pads_listeners(keyboard);
}

void s32_hid_feed_key(uint32_t code, int down)
{
    if (code < 128 && usages[code]) s32_hid_feed_usage(usages[code], down);
}

static void let_go(void)
{
    pthread_mutex_lock(&lock);
    asked = now();
    for (uint32_t usage = 0; usage < 256; ++usage) key_seen(usage, 0);
    for (uint32_t button = 1; button <= BUTTONS; ++button) button_seen(button, 0);
    report_keys();
    report_mouse(0, 0, 0, 0);
    pthread_mutex_unlock(&lock);
}

static void flags_changed(NSEvent *event, double when)
{
    static const struct { uint16_t code; uint32_t flag; } keys[] = {{54, 0x10}, {55, 0x08}, {56, 0x02}, {57, NSEventModifierFlagCapsLock},
                                                                   {58, 0x20}, {59, 0x01}, {60, 0x04}, {61, 0x40}, {62, 0x2000}};
    int news = 0;
    for (size_t k = 0; k < sizeof(keys) / sizeof(keys[0]); ++k)
        if ([event keyCode] == keys[k].code) news = key_came(usages[keys[k].code], ([event modifierFlags] & keys[k].flag) != 0, when);
    if (news) report_keys();
}

/* The first event after a warp counts from where the pointer was before it, which a mouse knows nothing about. */
static void moved(NSEvent *event, double when)
{
    double x = [event deltaX], y = [event deltaY];
    unsigned past = 0;
    while (past < warp_count && warps[past].when < when) ++past;
    CGEventRef native = past ? [event CGEvent] : NULL;
    if (native) {
        CGPoint at = CGEventGetLocation(native);
        x = at.x - warps[past - 1].x;
        y = at.y - warps[past - 1].y;
        warp_count -= past;
        memmove(warps, warps + past, warp_count * sizeof(warps[0]));
    }
    x = way_came(0, x, when);
    y = way_came(1, y, when);
    placed = 0;
    if (x || y) report_mouse(x, y, 0, 0);
}

static void event_came(NSEvent *event)
{
    NSEventType type = [event type];
    double when = [event timestamp] * 1e9;
    pthread_mutex_lock(&lock);
    switch (type) {
    case NSEventTypeLeftMouseDown: case NSEventTypeRightMouseDown: case NSEventTypeOtherMouseDown:
    case NSEventTypeLeftMouseUp: case NSEventTypeRightMouseUp: case NSEventTypeOtherMouseUp: {
        int second = type == NSEventTypeRightMouseDown || type == NSEventTypeRightMouseUp;
        int down = type == NSEventTypeLeftMouseDown || type == NSEventTypeRightMouseDown || type == NSEventTypeOtherMouseDown;
        if (button_came(second ? 2 : (uint32_t)[event buttonNumber] + 1, down, when)) report_mouse(0, 0, 0, 0);
        break;
    }
    case NSEventTypeMouseMoved: case NSEventTypeLeftMouseDragged: case NSEventTypeRightMouseDragged: case NSEventTypeOtherMouseDragged:
        moved(event, when);
        break;
    case NSEventTypeScrollWheel:
        if ([event deltaX] || [event deltaY]) report_mouse(0, 0, [event deltaY], -[event deltaX]);
        break;
    case NSEventTypeKeyDown: case NSEventTypeKeyUp:
        if ([event keyCode] < 128 && usages[[event keyCode]] && key_came(usages[[event keyCode]], type == NSEventTypeKeyDown, when)) report_keys();
        break;
    case NSEventTypeFlagsChanged:
        flags_changed(event, when);
        break;
    default:
        break;
    }
    pthread_mutex_unlock(&lock);
}

/* The program puts the pointer somewhere, which is no movement of the mouse. The place is given as the program and as macOS count. */
void s32_hid_warp(double h, double v, double x, double y, void (^warp)(void))
{
    double from_h, from_v, to_h, to_v;
    if (!mouse) {
        warp();
        return;
    }
    carbon_live_mouse_moved();
    carbon_live_mouse(&from_h, &from_v);
    warp();
    carbon_live_mouse_moved();
    carbon_live_mouse(&to_h, &to_v);
    if (from_h == to_h && from_v == to_v) {
        if (fabs(h - from_h) <= 2 && fabs(v - from_v) <= 2) return;
        to_h = h;
        to_v = v;
    }
    pthread_mutex_lock(&lock);
    place_h += to_h - from_h;
    place_v += to_v - from_v;
    if (warp_count == WARPS) memmove(warps, warps + 1, --warp_count * sizeof(warps[0]));
    warps[warp_count].when = now();
    warps[warp_count].x = x;
    warps[warp_count++].y = y;
    pthread_mutex_unlock(&lock);
}

void s32_hid_events_taken(void)
{
    if (mouse) __atomic_store_n(&looked, now(), __ATOMIC_RELAXED);
}

static void read_without_events(uint64_t at)
{
    struct live_input held_by_script;
    double h, v;
    uint8_t keys[16];
    int sees_pointer = pthread_main_np() || s32_input_held(&held_by_script), news = 0;
    pthread_mutex_lock(&lock);
    asked = at;
    uint32_t down = carbon_live_buttons();
    carbon_live_keys(keys);
    uint32_t modifiers = (keys[54 >> 3] >> (54 & 7) | keys[55 >> 3] >> (55 & 7)) & 1;
    for (uint32_t code = 0; code < 128; ++code) {
        int is_modifier = code >= 54 && code <= 62;
        if (usages[code] && (is_modifier || !modifiers)) news |= key_seen(usages[code], keys[code >> 3] >> (code & 7) & 1);
    }
    if (news) report_keys();
    news = 0;
    for (uint32_t button = 1; button <= BUTTONS; ++button) news |= button_seen(button, down >> (button - 1) & 1);
    if (sees_pointer) carbon_live_mouse(&h, &v);
    double x = sees_pointer && placed > looked ? h - place_h : 0, y = sees_pointer && placed > looked ? v - place_v : 0;
    if (sees_pointer) {
        placed = at;
        place_h = h;
        place_v = v;
    }
    way_seen(0, x);
    way_seen(1, y);
    if (x || y || news) report_mouse(x, y, 0, 0);
    pthread_mutex_unlock(&lock);
}

/* Some programs read the devices and leave their events waiting, for a while or for good. */
void hid_input_poll(void)
{
    uint64_t at = now();
    if (at - __atomic_load_n(&looked, __ATOMIC_RELAXED) < STALE || !__atomic_load_n(&active, __ATOMIC_RELAXED)) return;
    if (at - __atomic_load_n(&asked, __ATOMIC_RELAXED) >= AGAIN) read_without_events(at);
}

static IMP original_next_event, original_discard;

static NSEvent *next_event(id self, SEL _cmd, NSEventMask mask, NSDate *until, NSString *mode, BOOL dequeue)
{
    int all = dequeue && (mask & NSEventMaskLeftMouseDown) && (mask & NSEventMaskKeyDown);
    if (all) s32_hid_events_taken();
    NSEvent *event = ((NSEvent *(*)(id, SEL, NSEventMask, NSDate *, NSString *, BOOL))original_next_event)(self, _cmd, mask, until, mode, dequeue);
    if (all) s32_hid_events_taken();
    if (event && dequeue) event_came(event);
    return event;
}

static void discard(id self, SEL _cmd, NSEventMask mask, NSEvent *before)
{
    ((void (*)(id, SEL, NSEventMask, NSEvent *))original_discard)(self, _cmd, mask, before);
    if (__atomic_load_n(&active, __ATOMIC_RELAXED)) read_without_events(now());
}

static void watch_events(void)
{
    Method m = class_getInstanceMethod([NSApplication class], @selector(nextEventMatchingMask:untilDate:inMode:dequeue:));
    /* The main thread may ask for an event at this moment. */
    __atomic_store_n(&original_next_event, method_getImplementation(m), __ATOMIC_RELEASE);
    method_setImplementation(m, (IMP)next_event);
    m = class_getInstanceMethod([NSApplication class], @selector(discardEventsMatchingMask:beforeEvent:));
    __atomic_store_n(&original_discard, method_getImplementation(m), __ATOMIC_RELEASE);
    method_setImplementation(m, (IMP)discard);
    NSNotificationCenter *center = [NSNotificationCenter defaultCenter];
    [center addObserverForName:NSApplicationDidResignActiveNotification object:nil queue:nil usingBlock:^(NSNotification *note) {
        (void)note;
        __atomic_store_n(&active, 0, __ATOMIC_RELAXED);
        let_go();
    }];
    [center addObserverForName:NSApplicationDidBecomeActiveNotification object:nil queue:nil usingBlock:^(NSNotification *note) {
        (void)note;
        __atomic_store_n(&active, 1, __ATOMIC_RELAXED);
    }];
    active = s32_headless() || [[NSRunningApplication currentApplication] isActive];
}

void hid_input_start(void)
{
    mouse = pads_add(mouse_descriptor, sizeof(mouse_descriptor), (CFDictionaryRef)@{
        @kIOHIDTransportKey : @"USB", @kIOHIDVendorIDKey : @0x05ac, @kIOHIDProductIDKey : @0x0304, @kIOHIDVersionNumberKey : @0x0110,
        @kIOHIDManufacturerKey : @"Mitsumi Electric", @kIOHIDProductKey : @"Apple Optical USB Mouse", @kIOHIDCountryCodeKey : @0,
        @kIOHIDLocationIDKey : @0xfd110000,
    });
    keyboard = pads_add(keyboard_descriptor, sizeof(keyboard_descriptor), (CFDictionaryRef)@{
        @kIOHIDTransportKey : @"USB", @kIOHIDVendorIDKey : @0x05ac, @kIOHIDProductIDKey : @0x0220, @kIOHIDVersionNumberKey : @0x0069,
        @kIOHIDManufacturerKey : @"Apple, Inc", @kIOHIDProductKey : @"Apple Keyboard", @kIOHIDCountryCodeKey : @33,
        @kIOHIDLocationIDKey : @0xfd120000,
    });
    watch_events();
}

struct pad *hid_input_in_place_of(io_service_t service)
{
    NSNumber *usage = [(id)IORegistryEntryCreateCFProperty(service, CFSTR(kIOHIDPrimaryUsageKey), NULL, 0) autorelease];
    int types = [usage isKindOfClass:[NSNumber class]] && ([usage intValue] == kHIDUsage_GD_Keyboard || [usage intValue] == kHIDUsage_GD_Keypad);
    return types ? keyboard : mouse;
}
