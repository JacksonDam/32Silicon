// sdk: 10.6
// framework: ForceFeedback
/* A game pad found through the I/O Registry, with notifications for its arrival and its end: a program looks for joysticks and
   game pads by usage, hears of one that is taken away and of one that comes back, and its open device says that it has gone. */
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOCFPlugIn.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/IOMessage.h>
#include <IOKit/hid/IOHIDKeys.h>
#include <IOKit/hid/IOHIDLib.h>
#include <IOKit/hid/IOHIDUsageTables.h>
#include <ForceFeedback/ForceFeedback.h>
#include <stdio.h>

int s32_iohid_test_report(int pad, const uint8_t *bytes, CFIndex length);
int s32_iohid_test_connect(int pad, int connected);

typedef IOHIDDeviceInterface122 **Device;

static int number(CFTypeRef n)
{
    int v = -1;
    if (n && CFGetTypeID(n) == CFNumberGetTypeID()) CFNumberGetValue(n, kCFNumberIntType, &v);
    return v;
}

static CFMutableDictionaryRef pads(int usage)
{
    CFMutableDictionaryRef match = IOServiceMatching(kIOHIDDeviceKey);
    int page = kHIDPage_GenericDesktop;
    CFNumberRef p = CFNumberCreate(NULL, kCFNumberIntType, &page), u = CFNumberCreate(NULL, kCFNumberIntType, &usage);
    CFDictionarySetValue(match, CFSTR(kIOHIDPrimaryUsagePageKey), p);
    CFDictionarySetValue(match, CFSTR(kIOHIDPrimaryUsageKey), u);
    CFRelease(p);
    CFRelease(u);
    return match;
}

static int count(io_iterator_t i)
{
    int n = 0;
    for (io_object_t s; (s = IOIteratorNext(i)); ++n) IOObjectRelease(s);
    return n;
}

static int found(int usage)
{
    io_iterator_t i = 0;
    int n = IOServiceGetMatchingServices(kIOMasterPortDefault, pads(usage), &i) ? 0 : count(i);
    if (i) IOObjectRelease(i);
    return n;
}

static int came, went, ended, removed;
static void more(void *context, io_iterator_t i) { *(int *)context += count(i); }
static void interest(void *context, io_service_t service, natural_t message, void *argument)
{
    ended += context == &ended && message == kIOMessageServiceIsTerminated;
}
static void gone(void *target, IOReturn result, void *refcon, void *sender) { removed += target == &removed && refcon == &ended && sender != NULL; }

static void run(void)
{
    for (int k = 0; k < 10; ++k) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, false);
}

int main(void)
{
    static const uint8_t down[17] = {1, 0, 0x80, 0, 0x80, 0, 0x80, 0, 0x80, 0, 0, 0, 0, 0, 1};
    printf("game pads %d, joysticks %d, pedals %d\n", found(kHIDUsage_GD_GamePad), found(kHIDUsage_GD_Joystick), found(0x43));

    IONotificationPortRef port = IONotificationPortCreate(kIOMasterPortDefault);
    CFRunLoopAddSource(CFRunLoopGetCurrent(), IONotificationPortGetRunLoopSource(port), kCFRunLoopDefaultMode);
    io_iterator_t arriving = 0, leaving = 0;
    kern_return_t r = IOServiceAddMatchingNotification(port, kIOFirstMatchNotification, pads(kHIDUsage_GD_GamePad), more, &came, &arriving);
    printf("arrivals %x", r);
    r = IOServiceAddMatchingNotification(port, kIOTerminatedNotification, pads(kHIDUsage_GD_GamePad), more, &went, &leaving);
    io_object_t pad = IOIteratorNext(arriving);
    printf(", ends %x, there already %d and %d, gone %d\n", r, pad != 0, count(arriving), count(leaving));
    if (!pad) return 0;

    CFTypeRef product = IORegistryEntryCreateCFProperty(pad, CFSTR(kIOHIDProductKey), NULL, 0);
    CFTypeRef elements = IORegistryEntryCreateCFProperty(pad, CFSTR(kIOHIDElementKey), NULL, 0);
    char name[100] = "";
    if (product) CFStringGetCString(product, name, sizeof(name), kCFStringEncodingUTF8);
    printf("%s %04x:%04x, elements %d, force feedback %x\n", name, number(IORegistryEntryCreateCFProperty(pad, CFSTR(kIOHIDVendorIDKey), NULL, 0)),
           number(IORegistryEntryCreateCFProperty(pad, CFSTR(kIOHIDProductIDKey), NULL, 0)), elements && CFGetTypeID(elements) == CFArrayGetTypeID(),
           (unsigned)FFIsForceFeedback(pad));

    IOCFPlugInInterface **plugin = NULL;
    Device d = NULL;
    SInt32 score = 0;
    r = IOCreatePlugInInterfaceForService(pad, kIOHIDDeviceUserClientTypeID, kIOCFPlugInInterfaceID, &plugin, &score);
    if (!r) (*plugin)->QueryInterface(plugin, CFUUIDGetUUIDBytes(kIOHIDDeviceInterfaceID122), (void *)&d);
    printf("plug-in %x %d", r, d != NULL);
    if (!d) return 0;
    (*plugin)->Release(plugin);
    CFArrayRef list = NULL;
    const void *keys[] = {CFSTR(kIOHIDElementUsagePageKey), CFSTR(kIOHIDElementUsageKey)}, *values[2];
    int page = kHIDPage_Button, usage = 1;
    values[0] = CFNumberCreate(NULL, kCFNumberIntType, &page);
    values[1] = CFNumberCreate(NULL, kCFNumberIntType, &usage);
    CFDictionaryRef a = CFDictionaryCreate(NULL, keys, values, 2, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    (*d)->copyMatchingElements(d, a, &list);
    int cookie = list && CFArrayGetCount(list) == 1 ? number(CFDictionaryGetValue(CFArrayGetValueAtIndex(list, 0), CFSTR(kIOHIDElementCookieKey))) : 0;
    CFRunLoopSourceRef source = NULL;
    (*d)->createAsyncEventSource(d, &source);
    CFRunLoopAddSource(CFRunLoopGetCurrent(), source, kCFRunLoopDefaultMode);
    printf(", open %x, end %x", (*d)->open(d, 0), (*d)->setRemovalCallback(d, gone, &removed, &ended));
    s32_iohid_test_report(0, down, sizeof(down));
    IOHIDEventStruct e = {0};
    r = (*d)->getElementValue(d, (IOHIDElementCookie)(uintptr_t)cookie, &e);
    printf(", A %x %d\n", r, (int)e.value);

    io_object_t notification = 0;
    r = IOServiceAddInterestNotification(port, pad, kIOGeneralInterest, interest, &ended, &notification);
    run();
    printf("interest %x, so far: came %d, went %d, ended %d, removed %d\n", r, came, went, ended, removed);
    s32_iohid_test_connect(0, 0);
    run();
    printf("taken away: came %d, went %d, ended %d, removed %d, game pads %d\n", came, went, ended, removed, found(kHIDUsage_GD_GamePad));
    s32_iohid_test_connect(0, 1);
    run();
    printf("back: came %d, went %d, ended %d, removed %d, game pads %d\n", came, went, ended, removed, found(kHIDUsage_GD_GamePad));
    IOObjectRelease(notification);
    IOObjectRelease(arriving);
    s32_iohid_test_connect(0, 0);
    s32_iohid_test_connect(0, 1);
    run();
    printf("arrivals let go of: came %d, went %d, ended %d\n", came, went, ended);
    (*d)->close(d);
    (*d)->Release(d);
    IOObjectRelease(pad);
    return 0;
}
