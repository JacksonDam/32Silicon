// sdk: 10.6
/* One manager for game pads, mice and keyboards: each is found, and what each does comes once, until the manager is taken off the
   run loop, closed or released, which stops all of them. */
#include <ApplicationServices/ApplicationServices.h>
#include <IOKit/hid/IOHIDLib.h>
#include <IOKit/hid/IOHIDKeys.h>
#include <stdio.h>
#include <unistd.h>

int s32_iohid_test_report(int pad, const uint8_t *bytes, CFIndex length);

enum { PAD, MOUSE, KEYBOARD, KINDS };
static const int usages[KINDS] = {kHIDUsage_GD_GamePad, kHIDUsage_GD_Mouse, kHIDUsage_GD_Keyboard};
#define OTHER_MODE CFSTR("another mode")

struct record { int devices, found[KINDS], values[KINDS], device_values, let_go; IOHIDDeviceRef mouse; IOHIDManagerRef manager; };

static void device_value(void *context, IOReturn result, void *sender, IOHIDValueRef v) { ++((struct record *)context)->device_values; }

static void found(void *context, IOReturn result, void *sender, IOHIDDeviceRef d)
{
    struct record *r = context;
    int usage = 0;
    CFNumberRef n = IOHIDDeviceGetProperty(d, CFSTR(kIOHIDPrimaryUsageKey));
    if (n) CFNumberGetValue(n, kCFNumberIntType, &usage);
    ++r->devices;
    for (int k = 0; k < KINDS; ++k) r->found[k] += IOHIDDeviceConformsTo(d, kHIDPage_GenericDesktop, usages[k]);
    if (usage == kHIDUsage_GD_Mouse) r->mouse = d;
}

static void value(void *context, IOReturn result, void *sender, IOHIDValueRef v)
{
    struct record *r = context;
    IOHIDElementRef e = IOHIDValueGetElement(v);
    int page = IOHIDElementGetUsagePage(e), usage = IOHIDElementGetUsage(e);
    int pad = IOHIDDeviceConformsTo(IOHIDElementGetDevice(e), kHIDPage_GenericDesktop, kHIDUsage_GD_GamePad);
    if (page == kHIDPage_Button && usage == 1) ++r->values[pad ? PAD : MOUSE];
    if (page == kHIDPage_KeyboardOrKeypad && usage == kHIDUsage_KeyboardSpacebar) ++r->values[KEYBOARD];
    if (r->let_go && r->let_go-- == 1) CFRelease(r->manager);
}

static void run(void)
{
    usleep(50000);
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false);
    CFRunLoopRunInMode(OTHER_MODE, 0.05, false);
}

static void use_all(void)
{
    static const uint8_t down[17] = {1, 0, 0x80, 0, 0x80, 0, 0x80, 0, 0x80, 0, 0, 0, 0, 0, 1}, up[17] = {1, 0, 0x80, 0, 0x80, 0, 0x80, 0, 0x80};
    for (int k = 0; k < 2; ++k) {
        s32_iohid_test_report(0, k ? up : down, 17);
        CGEventRef e = CGEventCreateMouseEvent(NULL, k ? kCGEventLeftMouseUp : kCGEventLeftMouseDown, CGPointMake(200, 200), kCGMouseButtonLeft);
        CGEventPost(kCGHIDEventTap, e);
        CFRelease(e);
        run();
        e = CGEventCreateKeyboardEvent(NULL, 49, !k);
        CGEventPost(kCGHIDEventTap, e);
        CFRelease(e);
        run();
    }
}

static void show(const char *what, struct record *r)
{
    use_all();
    printf("%s: A %d, the button %d, the space bar %d, the mouse by itself %d\n", what, r->values[PAD], r->values[MOUSE], r->values[KEYBOARD],
           r->device_values);
    r->values[PAD] = r->values[MOUSE] = r->values[KEYBOARD] = r->device_values = 0;
}

static CFDictionaryRef kind(int usage)
{
    int page = kHIDPage_GenericDesktop;
    const void *keys[] = {CFSTR(kIOHIDDeviceUsagePageKey), CFSTR(kIOHIDDeviceUsageKey)};
    const void *values[] = {CFNumberCreate(NULL, kCFNumberIntType, &page), CFNumberCreate(NULL, kCFNumberIntType, &usage)};
    return CFDictionaryCreate(NULL, keys, values, 2, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
}

static IOHIDManagerRef manager(struct record *r)
{
    const void *kinds[KINDS] = {kind(usages[PAD]), kind(usages[MOUSE]), kind(usages[KEYBOARD])};
    IOHIDManagerRef m = r->manager = IOHIDManagerCreate(NULL, 0);
    IOHIDManagerSetDeviceMatchingMultiple(m, CFArrayCreate(NULL, kinds, KINDS, &kCFTypeArrayCallBacks));
    IOHIDManagerRegisterDeviceMatchingCallback(m, found, r);
    IOHIDManagerRegisterInputValueCallback(m, value, r);
    IOHIDManagerScheduleWithRunLoop(m, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
    run();
    return m;
}

int main(void)
{
    static struct record a, b, c;
    IOHIDManagerRef m = manager(&a);
    CFSetRef devices = IOHIDManagerCopyDevices(m);
    printf("found: pads %d, a mouse %d, a keyboard %d, each once %d\n", a.found[PAD], a.mouse != NULL, a.found[KEYBOARD] > 0,
           CFSetGetCount(devices) == a.devices);
    if (!a.mouse) return 0;
    IOHIDDeviceRegisterInputValueCallback(a.mouse, device_value, &a);
    IOHIDDeviceScheduleWithRunLoop(a.mouse, CFRunLoopGetCurrent(), OTHER_MODE);
    show("not open", &a);
    printf("open %x\n", IOHIDManagerOpen(m, 0));
    IOHIDDeviceOpen(a.mouse, 0);
    show("open", &a);
    IOHIDManagerUnscheduleFromRunLoop(m, CFRunLoopGetCurrent(), OTHER_MODE);
    show("unscheduled from a mode it is not in", &a);
    IOHIDManagerUnscheduleFromRunLoop(m, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
    show("unscheduled", &a);
    IOHIDManagerScheduleWithRunLoop(m, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
    show("scheduled again", &a);
    printf("close %x\n", IOHIDManagerClose(m, 0));
    show("closed", &a);
    CFRelease(devices);
    CFRelease(m);

    m = manager(&b);
    IOHIDManagerOpen(m, 0);
    show("another manager", &b);
    CFRelease(m);
    show("released", &b);

    m = manager(&c);
    IOHIDManagerOpen(m, 0);
    c.let_go = 3;
    use_all();
    c.values[PAD] = c.values[MOUSE] = c.values[KEYBOARD] = 0;
    show("released in its callback", &c);
    return 0;
}
