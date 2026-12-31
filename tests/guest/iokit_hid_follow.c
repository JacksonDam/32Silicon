// sdk: 10.6
// The mouse and the keyboard read through an IOHIDManager and through devices by themselves: callbacks and values.
#include <ApplicationServices/ApplicationServices.h>
#include <IOKit/hid/IOHIDLib.h>
#include <stdio.h>
#include <unistd.h>

static CFDictionaryRef two(CFStringRef a, int x, CFStringRef b, int y)
{
    CFNumberRef n = CFNumberCreate(NULL, kCFNumberIntType, &x), m = CFNumberCreate(NULL, kCFNumberIntType, &y);
    const void *keys[] = {a, b}, *values[] = {n, m};
    return CFDictionaryCreate(NULL, keys, values, 2, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
}

static CFDictionaryRef kind(int usage) { return two(CFSTR(kIOHIDDeviceUsagePageKey), kHIDPage_GenericDesktop, CFSTR(kIOHIDDeviceUsageKey), usage); }
static CFDictionaryRef part(int page, int usage) { return two(CFSTR(kIOHIDElementUsagePageKey), page, CFSTR(kIOHIDElementUsageKey), usage); }

static void came(void *context, IOReturn result, void *sender, IOHIDValueRef value)
{
    IOHIDElementRef e = IOHIDValueGetElement(value);
    printf(" [%s %d usage %d/%d now %ld]", (const char *)context, result, (int)IOHIDElementGetUsagePage(e), (int)IOHIDElementGetUsage(e),
           (long)IOHIDValueGetIntegerValue(value));
}

static void click(CGMouseButton button)
{
    for (int up = 0; up < 2; ++up) {
        CGEventType type = button == kCGMouseButtonRight ? (up ? kCGEventRightMouseUp : kCGEventRightMouseDown) : (up ? kCGEventLeftMouseUp : kCGEventLeftMouseDown);
        CGEventRef e = CGEventCreateMouseEvent(NULL, type, CGPointMake(200, 200), button);
        CGEventPost(kCGHIDEventTap, e);
        CFRelease(e);
        usleep(50000);
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false);
    }
}

static void type(int code, int down)
{
    CGEventRef e = CGEventCreateKeyboardEvent(NULL, code, down);
    CGEventPost(kCGHIDEventTap, e);
    CFRelease(e);
    usleep(50000);
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false);
}

static IOHIDDeviceRef device_having(CFSetRef devices, CFDictionaryRef want, IOHIDElementRef *element)
{
    const void *all[64];
    if (!devices || CFSetGetCount(devices) > 64) return NULL;
    CFSetGetValues(devices, all);
    for (CFIndex k = 0; k < CFSetGetCount(devices); ++k) {
        CFArrayRef found = IOHIDDeviceCopyMatchingElements((IOHIDDeviceRef)all[k], want, 0);
        if (!found || !CFArrayGetCount(found)) continue;
        *element = (IOHIDElementRef)CFArrayGetValueAtIndex(found, 0);
        return (IOHIDDeviceRef)all[k];
    }
    return NULL;
}

IOReturn IOHIDDeviceGetValueWithOptions(IOHIDDeviceRef device, IOHIDElementRef element, IOHIDValueRef *value, uint32_t options);
static int value_of(IOHIDDeviceRef d, IOHIDElementRef e)
{
    IOHIDValueRef v = NULL;
    IOReturn r = IOHIDDeviceGetValue(d, e, &v);
    static int asked;
    IOHIDValueRef last = NULL;
    if (!r && ++asked < 20 && (IOHIDDeviceGetValueWithOptions(d, e, &last, 0x00040000) || IOHIDValueGetIntegerValue(last) != IOHIDValueGetIntegerValue(v))) return -1;
    return r ? (int)r : (int)IOHIDValueGetIntegerValue(v);
}

int main(void)
{
    IOHIDManagerRef m = IOHIDManagerCreate(NULL, 0);
    IOHIDManagerSetDeviceMatching(m, kind(kHIDUsage_GD_Mouse));
    IOHIDManagerRegisterInputValueCallback(m, came, "manager");
    IOHIDManagerScheduleWithRunLoop(m, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
    printf("before open:");
    click(kCGMouseButtonLeft);
    printf("\nopen %x:", IOHIDManagerOpen(m, 0));
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.1, false);
    click(kCGMouseButtonLeft);
    click(kCGMouseButtonRight);
    IOHIDManagerSetInputValueMatching(m, part(kHIDPage_Button, 2));
    printf("\nonly the right one:");
    click(kCGMouseButtonLeft);
    click(kCGMouseButtonRight);
    IOHIDElementRef button = NULL, space = NULL;
    IOHIDDeviceRef mouse = device_having(IOHIDManagerCopyDevices(m), part(kHIDPage_Button, 1), &button);
    printf("\nvalue %d", value_of(mouse, button));
    IOHIDManagerRegisterInputValueCallback(m, NULL, NULL);
    CGEventRef e = CGEventCreateMouseEvent(NULL, kCGEventLeftMouseDown, CGPointMake(200, 200), 0);
    CGEventPost(kCGHIDEventTap, e);
    usleep(50000);
    printf(" pressed %d", value_of(mouse, button));
    CGEventSetType(e, kCGEventLeftMouseUp);
    CGEventPost(kCGHIDEventTap, e);
    usleep(50000);
    printf(" let go %d\n", value_of(mouse, button));
    IOHIDManagerUnscheduleFromRunLoop(m, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
    printf("close %x\n", IOHIDManagerClose(m, 0));

    IOHIDManagerRef keyboards = IOHIDManagerCreate(NULL, 0);
    IOHIDManagerSetDeviceMatching(keyboards, kind(kHIDUsage_GD_Keyboard));
    IOHIDDeviceRef d = device_having(IOHIDManagerCopyDevices(keyboards), part(kHIDPage_KeyboardOrKeypad, kHIDUsage_KeyboardSpacebar), &space);
    if (!d) return printf("no keyboard\n"), 0;
    IOHIDDeviceRegisterInputValueCallback(d, came, "device");
    IOHIDDeviceSetInputValueMatching(d, part(kHIDPage_KeyboardOrKeypad, kHIDUsage_KeyboardSpacebar));
    IOHIDDeviceScheduleWithRunLoop(d, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
    printf("keyboard open %x:", IOHIDDeviceOpen(d, 0));
    type(49, 1);
    printf(" value %d", value_of(d, space));
    type(0, 1);
    type(0, 0);
    type(49, 0);
    printf(" value %d\nclose %x:", value_of(d, space), IOHIDDeviceClose(d, 0));
    type(49, 1);
    type(49, 0);
    printf(" nothing\n");
    CFAbsoluteTime start = CFAbsoluteTimeGetCurrent();
    int up = 0, reads = 0;
    IOHIDDeviceOpen(d, 0);
    while (reads < 100000 && CFAbsoluteTimeGetCurrent() - start < 10) {
        for (int k = 0; k < 1000; ++k, ++reads) up += value_of(d, space) == 0;
    }
    printf("read %d times, up %d\n", reads, up);
    IOHIDDeviceClose(d, 0);

    IOHIDManagerRef finder = IOHIDManagerCreate(NULL, 0);
    IOHIDManagerSetDeviceMatching(finder, kind(kHIDUsage_GD_Keyboard));
    CFSetRef found = IOHIDManagerCopyDevices(finder);
    IOHIDDeviceRef alone = (IOHIDDeviceRef)CFRetain(device_having(found, part(kHIDPage_KeyboardOrKeypad, kHIDUsage_KeyboardSpacebar), &space));
    CFRelease(found);
    CFRelease(finder);
    IOHIDDeviceRegisterInputValueCallback(alone, came, "device");
    IOHIDDeviceSetInputValueMatching(alone, part(kHIDPage_KeyboardOrKeypad, kHIDUsage_KeyboardSpacebar));
    IOHIDDeviceScheduleWithRunLoop(alone, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
    printf("without its manager: open %x:", IOHIDDeviceOpen(alone, 0));
    type(49, 1);
    CFRelease(alone);
    printf(" released:");
    type(49, 0);
    printf(" nothing\n");
    return 0;
}
