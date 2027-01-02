// sdk: 10.6
// The sensors inside newer Macs, which no program from before them expects among the HID devices
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/hid/IOHIDLib.h>
#include <stdio.h>

static int inside(CFTypeRef page, CFTypeRef transport)
{
    int n = 0;
    if (page && CFGetTypeID(page) == CFNumberGetTypeID()) CFNumberGetValue(page, kCFNumberIntType, &n);
    if (n != 0x20 && n < kHIDPage_VendorDefinedStart) return 0;
    return transport && CFGetTypeID(transport) == CFStringGetTypeID() && !CFStringHasPrefix(transport, CFSTR("USB")) &&
           !CFStringHasPrefix(transport, CFSTR("Bluetooth"));
}

int main(void)
{
    int services = 0, sensors = 0;
    io_iterator_t list = 0;
    IOServiceGetMatchingServices(kIOMasterPortDefault, IOServiceMatching(kIOHIDDeviceKey), &list);
    for (io_object_t s; (s = IOIteratorNext(list)); IOObjectRelease(s)) {
        CFTypeRef page = IORegistryEntryCreateCFProperty(s, CFSTR(kIOHIDPrimaryUsagePageKey), NULL, 0);
        CFTypeRef transport = IORegistryEntryCreateCFProperty(s, CFSTR(kIOHIDTransportKey), NULL, 0);
        ++services;
        sensors += inside(page, transport);
        if (page) CFRelease(page);
        if (transport) CFRelease(transport);
    }
    printf("services: %s, sensors %d\n", services ? "some" : "none", sensors);
    IOHIDManagerRef m = IOHIDManagerCreate(NULL, kIOHIDOptionsTypeNone);
    IOHIDManagerSetDeviceMatching(m, NULL);
    CFSetRef devices = IOHIDManagerCopyDevices(m);
    CFIndex n = devices ? CFSetGetCount(devices) : 0;
    const void *all[256];
    sensors = 0;
    if (n && n <= 256) CFSetGetValues(devices, all);
    for (CFIndex k = 0; k < n && n <= 256; ++k)
        sensors += inside(IOHIDDeviceGetProperty((IOHIDDeviceRef)all[k], CFSTR(kIOHIDPrimaryUsagePageKey)),
                          IOHIDDeviceGetProperty((IOHIDDeviceRef)all[k], CFSTR(kIOHIDTransportKey)));
    printf("devices: %s, sensors %d\n", n ? "some" : "none", sensors);
    return 0;
}
