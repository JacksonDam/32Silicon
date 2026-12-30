// sdk: 10.6
/* A program that asks again and again and never lets go of an iterator still gets an answer. */
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/hid/IOHIDKeys.h>
#include <stdio.h>

enum { TIMES = 70000 };

int main(void)
{
    io_service_t mouse = IOServiceGetMatchingService(kIOMasterPortDefault, IOServiceMatching(kIOHIDDeviceKey));
    io_registry_entry_t above = 0;
    IORegistryEntryGetParentEntry(mouse, kIOServicePlane, &above);
    printf("a device %d, what it is connected to %d\n", mouse != 0, above != 0);
    int made = 0, right = 0;
    for (int k = 0; k < TIMES; ++k) {
        io_iterator_t all = 0;
        if (IORegistryEntryGetChildIterator(above, kIOServicePlane, &all)) break;
        ++made;
        io_registry_entry_t below = IOIteratorNext(all);
        right += below && IOObjectIsEqualTo(below, mouse);
        IOObjectRelease(below);
    }
    printf("iterators %d, right %d\n", made, right);
    io_iterator_t all = 0;
    kern_return_t r = IOServiceGetMatchingServices(kIOMasterPortDefault, IOServiceMatching(kIOHIDDeviceKey), &all);
    printf("devices %x %d\n", r, IOIteratorNext(all) != 0);
    return 0;
}
