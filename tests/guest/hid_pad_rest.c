// sdk: 10.6
/* In the LEGO games a pad that holds something at rest, an element of one bit or an axis past the half, keeps the pads after it
   from setting a button. Pads at rest are never quite still, and one may go to sleep and come back. */
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/hid/IOHIDLib.h>
#include <IOKit/hid/IOHIDKeys.h>
#include <IOKit/hid/IOHIDUsageTables.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

int s32_iohid_test_report(int pad, const uint8_t *bytes, CFIndex length);
int s32_iohid_test_connect(int pad, int connected);

enum { PADS = 3, NONE = -1, NO_REPORTS = -2 };
static const char *const names[PADS] = {"xbox", "dualsense", "dualshock4"};

static int shake(int range)
{
    static uint32_t seed = 1;
    seed = seed * 1103515245 + 12345;
    return (int)(seed >> 16) % range;
}

static void send(int pad, int down)
{
    uint8_t r[17] = {1};
    if (pad) {
        for (int k = 1; k < 5; ++k) r[k] = (uint8_t)(0x78 + shake(16));
        r[5] = (uint8_t)(8 | down << 5);
        r[8] = (uint8_t)shake(4);
        r[9] = (uint8_t)shake(4);
    } else {
        for (int k = 0; k < 4; ++k) {
            r[1 + 2 * k] = (uint8_t)shake(256);
            r[2 + 2 * k] = (uint8_t)(0x78 + shake(16));
        }
        r[9] = (uint8_t)shake(16);
        r[11] = (uint8_t)shake(16);
        r[14] = (uint8_t)down;
    }
    s32_iohid_test_report(pad, r, pad ? 10 : 17);
}

static int held(IOHIDDeviceRef d, IOHIDElementRef e)
{
    IOHIDValueRef v = NULL;
    uint32_t page = IOHIDElementGetUsagePage(e), usage = IOHIDElementGetUsage(e);
    if (IOHIDElementGetType(e) > kIOHIDElementTypeInput_ScanCodes) return 0;
    int button = IOHIDElementGetReportSize(e) == 1, axis = page == kHIDPage_GenericDesktop && usage >= kHIDUsage_GD_X && usage <= kHIDUsage_GD_Rz;
    if ((!button && !axis) || IOHIDDeviceGetValue(d, e, &v) != kIOReturnSuccess) return 0;
    double low = IOHIDElementGetLogicalMin(e), range = IOHIDElementGetLogicalMax(e) - low, at = IOHIDValueGetIntegerValue(v);
    if (button) return at > range / 2;
    if (usage == kHIDUsage_GD_Z || usage == kHIDUsage_GD_Rz) return (at - low) / range > 0.5;
    return (at - low) / range > 0.75 || (at - low) / range < 0.25;
}

static int place_of(IOHIDDeviceRef d)
{
    int place = 0;
    CFNumberRef n = IOHIDDeviceGetProperty(d, CFSTR(kIOHIDLocationIDKey));
    if (n) CFNumberGetValue(n, kCFNumberIntType, &place);
    return place;
}

/* what each pad holds, at any time of the next reports */
static void show(const char *when, IOHIDManagerRef m, int down)
{
    char text[PADS][80] = {"", "", ""};
    CFSetRef set = IOHIDManagerCopyDevices(m);
    CFIndex count = set ? CFSetGetCount(set) : 0;
    const void *all[PADS];
    int first = INT_MAX;
    printf("%s: %d pads\n", when, (int)count);
    if (count != PADS) return;
    CFSetGetValues(set, all);
    for (int k = 0; k < PADS; ++k) {
        if (place_of((IOHIDDeviceRef)all[k]) < first) first = place_of((IOHIDDeviceRef)all[k]);
    }
    for (int turn = 0; turn < 200; ++turn) {
        for (int k = 0; k < PADS && down != NO_REPORTS; ++k) send(k, k == down);
        for (CFIndex k = 0; k < count; ++k) {
            IOHIDDeviceRef d = (IOHIDDeviceRef)all[k];
            int place = place_of(d) - first;
            if (place >= PADS) return;
            CFArrayRef elements = IOHIDDeviceCopyMatchingElements(d, NULL, 0);
            for (CFIndex j = 0; j < CFArrayGetCount(elements); ++j) {
                IOHIDElementRef e = (IOHIDElementRef)CFArrayGetValueAtIndex(elements, j);
                char one[16];
                snprintf(one, sizeof(one), " %x:%x", (unsigned)IOHIDElementGetUsagePage(e), (unsigned)IOHIDElementGetUsage(e));
                if (held(d, e) && !strstr(text[place], one)) strlcat(text[place], one, sizeof(text[place]));
            }
            CFRelease(elements);
        }
    }
    for (int k = 0; k < PADS; ++k) printf("  %s holds%s\n", names[k], text[k][0] ? text[k] : " nothing");
    CFRelease(set);
}

int main(void)
{
    int page = kHIDPage_GenericDesktop, usage = kHIDUsage_GD_GamePad;
    const void *keys[] = {CFSTR(kIOHIDDeviceUsagePageKey), CFSTR(kIOHIDDeviceUsageKey)};
    const void *values[] = {CFNumberCreate(NULL, kCFNumberIntType, &page), CFNumberCreate(NULL, kCFNumberIntType, &usage)};
    IOHIDManagerRef m = IOHIDManagerCreate(NULL, 0);
    IOHIDManagerSetDeviceMatching(m, CFDictionaryCreate(NULL, keys, values, 2, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks));
    IOHIDManagerScheduleWithRunLoop(m, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
    IOHIDManagerOpen(m, 0);
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false);
    show("at rest", m, NONE);
    for (int k = 0; k < PADS; ++k) show("A or cross", m, k);
    static const uint8_t battery[2] = {4, 0xff};
    for (int k = 0; k < PADS; ++k) send(k, 0);
    s32_iohid_test_report(0, battery, sizeof(battery));
    show("after another report", m, NO_REPORTS);
    send(0, 1);
    s32_iohid_test_connect(0, 0);
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false);
    s32_iohid_test_connect(0, 1);
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false);
    show("gone with A down, and back", m, NO_REPORTS);
    return 0;
}
