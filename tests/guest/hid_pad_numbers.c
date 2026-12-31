// sdk: 10.6
/* The number of a button is its place among the pad's elements, and games count them in different ways. With the driver for the
   Xbox 360 controller, Unity's games (every element that is a button) had A as 16 and the cross up as 5, and Feral's (elements
   of one bit) had A as 13 and up as 2. SDL 1.2 (the button page) had them as 11 and 0. The axes came as X, Y, Rx, Ry, Z, Rz. */
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/hid/IOHIDKeys.h>
#include <IOKit/hid/IOHIDLib.h>
#include <IOKit/hid/IOHIDUsageTables.h>
#include <stdio.h>

int s32_iohid_test_report(int pad, const uint8_t *bytes, CFIndex length);

static const char *const names[] = {"?", "A", "B", "X", "Y", "LB", "RB", "LS", "RS", "start", "back", "guide", "up", "down", "left", "right"};
enum { COUNT = sizeof(names) / sizeof(*names) };
static int every[COUNT], one_bit[COUNT], on_page[COUNT], everys, one_bits, on_pages, axis_count, axes[16];

static int number(CFDictionaryRef d, CFStringRef key)
{
    int v = -1;
    CFNumberRef n = CFDictionaryGetValue(d, key);
    if (n) CFNumberGetValue(n, kCFNumberIntType, &v);
    return v;
}

static void seen(int type, int page, int usage, int size)
{
    int which = page == kHIDPage_Button && usage < COUNT ? usage : 0;
    if (type == kIOHIDElementTypeInput_Button) every[which] = everys++;
    if (type <= kIOHIDElementTypeInput_ScanCodes && size == 1) one_bit[which] = one_bits++;
    if (page == kHIDPage_Button) on_page[which] = on_pages++;
    if (page == kHIDPage_GenericDesktop && type == kIOHIDElementTypeInput_Misc && axis_count < 16) axes[axis_count++] = usage;
}

static void show(const char *how)
{
    printf("%s: every button, one bit, button page\n", how);
    for (int k = 1; k < COUNT; ++k) printf("  %s %d %d %d\n", names[k], every[k], one_bit[k], on_page[k]);
    printf("  axes");
    for (int k = 0; k < axis_count; ++k) printf(" %x", (unsigned)axes[k]);
    printf("\n");
    everys = one_bits = on_pages = axis_count = 0;
}

static void walk(const void *value, void *context)
{
    CFDictionaryRef e = value;
    CFArrayRef below = CFDictionaryGetValue(e, CFSTR(kIOHIDElementKey));
    int type = number(e, CFSTR(kIOHIDElementTypeKey));
    if (type != kIOHIDElementTypeCollection)
        seen(type, number(e, CFSTR(kIOHIDElementUsagePageKey)), number(e, CFSTR(kIOHIDElementUsageKey)), number(e, CFSTR(kIOHIDElementSizeKey)));
    if (below) CFArrayApplyFunction(below, CFRangeMake(0, CFArrayGetCount(below)), walk, context);
}

static int values;
static void value_came(void *context, IOReturn result, void *sender, IOHIDValueRef v)
{
    IOHIDElementRef e = IOHIDValueGetElement(v);
    ++values;
    printf("  %x:%x = %d\n", (unsigned)IOHIDElementGetUsagePage(e), (unsigned)IOHIDElementGetUsage(e), (int)IOHIDValueGetIntegerValue(v));
}

int main(void)
{
    CFMutableDictionaryRef match = IOServiceMatching(kIOHIDDeviceKey);
    int page = kHIDPage_GenericDesktop, usage = kHIDUsage_GD_GamePad;
    CFDictionarySetValue(match, CFSTR(kIOHIDPrimaryUsagePageKey), CFNumberCreate(NULL, kCFNumberIntType, &page));
    CFDictionarySetValue(match, CFSTR(kIOHIDPrimaryUsageKey), CFNumberCreate(NULL, kCFNumberIntType, &usage));
    CFRetain(match);
    io_service_t service = IOServiceGetMatchingService(kIOMasterPortDefault, match);
    CFArrayRef top = IORegistryEntryCreateCFProperty(service, CFSTR(kIOHIDElementKey), NULL, 0);
    if (!top) return 1;
    CFArrayApplyFunction(top, CFRangeMake(0, CFArrayGetCount(top)), walk, NULL);
    show("I/O Registry");

    IOHIDManagerRef m = IOHIDManagerCreate(NULL, kIOHIDOptionsTypeNone);
    IOHIDManagerSetDeviceMatching(m, match);
    CFSetRef found = IOHIDManagerCopyDevices(m);
    IOHIDDeviceRef d = NULL;
    if (!found || CFSetGetCount(found) != 1) return 1;
    CFSetGetValues(found, (const void **)&d);
    CFArrayRef all = IOHIDDeviceCopyMatchingElements(d, NULL, 0);
    int last = 0, unique = 1;
    for (CFIndex k = 0; k < CFArrayGetCount(all); ++k) {
        IOHIDElementRef e = (IOHIDElementRef)CFArrayGetValueAtIndex(all, k);
        if (IOHIDElementGetType(e) != kIOHIDElementTypeCollection)
            seen(IOHIDElementGetType(e), IOHIDElementGetUsagePage(e), IOHIDElementGetUsage(e), IOHIDElementGetReportSize(e));
        for (CFIndex other = 0; other < k; ++other)
            unique &= IOHIDElementGetCookie(e) != IOHIDElementGetCookie((IOHIDElementRef)CFArrayGetValueAtIndex(all, other));
        if ((int)IOHIDElementGetCookie(e) > last) last = (int)IOHIDElementGetCookie(e);
    }
    show("IOHIDDevice");
    printf("%d elements, cookies to %d, each once %d\n", (int)CFArrayGetCount(all), last, unique);

    printf("the two bytes in front of the buttons\n");
    IOHIDManagerRegisterInputValueCallback(m, value_came, NULL);
    IOHIDManagerScheduleWithRunLoop(m, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
    IOHIDManagerOpen(m, 0);
    for (CFIndex k = 0; k < CFArrayGetCount(all); ++k) {
        IOHIDElementRef e = (IOHIDElementRef)CFArrayGetValueAtIndex(all, k);
        IOHIDValueRef v = NULL;
        if (!IOHIDElementIsArray(e) || IOHIDDeviceGetValue(d, e, &v) != kIOReturnSuccess) continue;
        printf("  %x: %d of %d bits = %d\n", (unsigned)IOHIDElementGetUsage(e), (int)IOHIDElementGetReportCount(e), (int)IOHIDElementGetReportSize(e),
               (int)IOHIDValueGetIntegerValue(v));
    }
    static const uint8_t a[17] = {1, 0, 0x80, 0, 0x80, 0, 0x80, 0, 0x80, 0, 0, 0, 0, 0, 1};
    printf("A\n");
    s32_iohid_test_report(0, a, sizeof(a));
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false);
    printf("%d change\n", values);
    return 0;
}
