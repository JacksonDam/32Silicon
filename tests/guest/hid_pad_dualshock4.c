// sdk: 10.6
/* The DualShock 4 of today sends a short report at first and a long one after a host has asked for it. Both have to come as the
   buttons and sticks of the wired Xbox 360 controller. */
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/hid/IOHIDLib.h>
#include <IOKit/hid/IOHIDKeys.h>
#include <stdio.h>
#include <string.h>

int s32_iohid_test_report(int pad, const uint8_t *bytes, CFIndex length);

static void came(void *context, IOReturn result, void *sender, IOHIDValueRef v)
{
    IOHIDElementRef e = IOHIDValueGetElement(v);
    printf(" %x:%x=%d", (unsigned)IOHIDElementGetUsagePage(e), (unsigned)IOHIDElementGetUsage(e), (int)IOHIDValueGetIntegerValue(v));
}

static void send(const char *what, const uint8_t state[9])
{
    static const uint8_t rest[9] = {128, 128, 128, 128, 8};
    for (int full = 0; full < 2; ++full) {
        uint8_t report[78] = {full ? 0x11 : 0x01, 0xc0};
        CFIndex length = full ? sizeof(report) : 10;
        uint8_t *at = report + (full ? 3 : 1);
        printf("%s, %s:", what, full ? "long" : "short");
        memcpy(at, state, 9);
        s32_iohid_test_report(0, report, length);
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false);
        printf("\n  let go:");
        memcpy(at, rest, 9);
        s32_iohid_test_report(0, report, length);
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false);
        printf("\n");
    }
}

static int number(IOHIDDeviceRef d, CFStringRef key)
{
    int v = -1;
    CFTypeRef n = IOHIDDeviceGetProperty(d, key);
    if (n) CFNumberGetValue(n, kCFNumberIntType, &v);
    return v;
}

int main(void)
{
    IOHIDManagerRef m = IOHIDManagerCreate(NULL, kIOHIDOptionsTypeNone);
    IOHIDDeviceRef d = NULL;
    IOHIDManagerSetDeviceMatching(m, NULL);
    IOHIDManagerRegisterInputValueCallback(m, came, NULL);
    IOHIDManagerScheduleWithRunLoop(m, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
    IOHIDManagerOpen(m, 0);
    CFSetRef set = IOHIDManagerCopyDevices(m);
    IOHIDDeviceRef all[64];
    CFIndex n = set ? CFSetGetCount(set) : 0;
    if (n > 64) return 1;
    CFSetGetValues(set, (const void **)all);
    for (CFIndex k = 0; k < n; ++k) if (number(all[k], CFSTR(kIOHIDPrimaryUsageKey)) == kHIDUsage_GD_GamePad) d = all[k];
    if (!d) return 1;
    printf("%04x:%04x\n", number(d, CFSTR(kIOHIDVendorIDKey)), number(d, CFSTR(kIOHIDProductIDKey)));
    send("cross", (uint8_t[9]){128, 128, 128, 128, 0x28});
    send("circle, up", (uint8_t[9]){128, 128, 128, 128, 0x40});
    send("options, L1", (uint8_t[9]){128, 128, 128, 128, 0x08, 0x21});
    send("PS, both triggers", (uint8_t[9]){128, 128, 128, 128, 0x08, 0, 1, 64, 255});
    send("left stick up, right stick right", (uint8_t[9]){128, 0, 255, 128, 0x08});
    return 0;
}
