// sdk: 10.6
/* The mouse and the keyboard as programs looked for them that began with Apple's samples: each HID service with its nested
   elements and the names in the USB device above it, a plug-in interface with an event source or a port, reports, and the lights
   of the keyboard. */
#include <ApplicationServices/ApplicationServices.h>
#include <IOKit/IOCFPlugIn.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/hid/IOHIDKeys.h>
#include <IOKit/hid/IOHIDLib.h>
#include <IOKit/hid/IOHIDUsageTables.h>
#include <mach/mach.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

typedef IOHIDDeviceInterface122 **Device;
typedef IOHIDQueueInterface **Queue;
typedef IOHIDOutputTransactionInterface **Transaction;

static int number(CFDictionaryRef d, CFStringRef key)
{
    int v = -1;
    CFTypeRef n = d ? CFDictionaryGetValue(d, key) : NULL;
    if (n && CFGetTypeID(n) == CFNumberGetTypeID()) CFNumberGetValue(n, kCFNumberIntType, &v);
    return v;
}

static int has_text(CFDictionaryRef d, CFStringRef key)
{
    CFTypeRef t = d ? CFDictionaryGetValue(d, key) : NULL;
    return t && CFGetTypeID(t) == CFStringGetTypeID() && CFStringGetLength(t) > 0;
}

static struct { int all, inputs, outputs, collections, deepest, empty; } seen;

static void walk(CFArrayRef list, int depth)
{
    if (!list || CFGetTypeID(list) != CFArrayGetTypeID()) return;
    if (depth > seen.deepest) seen.deepest = depth;
    for (CFIndex k = 0; k < CFArrayGetCount(list); ++k) {
        CFDictionaryRef d = CFArrayGetValueAtIndex(list, k);
        int type = number(d, CFSTR(kIOHIDElementTypeKey));
        ++seen.all;
        seen.inputs += type >= kIOHIDElementTypeInput_Misc && type <= kIOHIDElementTypeInput_ScanCodes;
        seen.outputs += type == kIOHIDElementTypeOutput;
        seen.collections += type == kIOHIDElementTypeCollection;
        seen.empty += number(d, CFSTR(kIOHIDElementCookieKey)) < 0 || number(d, CFSTR(kIOHIDElementUsagePageKey)) < 0;
        walk(CFDictionaryGetValue(d, CFSTR(kIOHIDElementKey)), depth + 1);
    }
}

static IOHIDElementCookie find(CFArrayRef list, int page, int usage, int output)
{
    for (CFIndex k = 0; list && k < CFArrayGetCount(list); ++k) {
        CFDictionaryRef d = CFArrayGetValueAtIndex(list, k);
        IOHIDElementCookie below = find(CFDictionaryGetValue(d, CFSTR(kIOHIDElementKey)), page, usage, output);
        if (below) return below;
        int type = number(d, CFSTR(kIOHIDElementTypeKey));
        if (number(d, CFSTR(kIOHIDElementUsagePageKey)) == page && number(d, CFSTR(kIOHIDElementUsageKey)) == usage &&
            (output ? type == kIOHIDElementTypeOutput : type <= kIOHIDElementTypeInput_ScanCodes))
            return (IOHIDElementCookie)(uintptr_t)number(d, CFSTR(kIOHIDElementCookieKey));
    }
    return 0;
}

static CFMutableDictionaryRef parent_properties(io_registry_entry_t entry, io_registry_entry_t *parent)
{
    CFMutableDictionaryRef properties = NULL;
    *parent = 0;
    if (IORegistryEntryGetParentEntry(entry, kIOServicePlane, parent) == KERN_SUCCESS)
        IORegistryEntryCreateCFProperties(*parent, &properties, kCFAllocatorDefault, kNilOptions);
    return properties;
}

static io_object_t hid_service(int usage, CFMutableDictionaryRef *properties)
{
    io_iterator_t all = 0;
    if (IOServiceGetMatchingServices(kIOMasterPortDefault, IOServiceMatching(kIOHIDDeviceKey), &all) != KERN_SUCCESS) return 0;
    for (io_object_t service; (service = IOIteratorNext(all)); IOObjectRelease(service)) {
        if (IORegistryEntryCreateCFProperties(service, properties, kCFAllocatorDefault, kNilOptions) != KERN_SUCCESS) continue;
        if (number(*properties, CFSTR(kIOHIDPrimaryUsagePageKey)) == kHIDPage_GenericDesktop &&
            number(*properties, CFSTR(kIOHIDPrimaryUsageKey)) == usage) {
            IOObjectRelease(all);
            return service;
        }
        CFRelease(*properties);
    }
    IOObjectRelease(all);
    return 0;
}

static Device open_service(const char *label, int usage, CFMutableDictionaryRef *properties)
{
    io_object_t service = hid_service(usage, properties);
    if (!service) {
        printf("%s: none\n", label);
        return NULL;
    }
    CFMutableDictionaryRef p = *properties;
    io_registry_entry_t interface = 0, device = 0;
    CFMutableDictionaryRef above = parent_properties(service, &interface), usb = parent_properties(interface, &device);
    io_string_t path = "";
    uint64_t id = 0;
    CFTypeRef found = IORegistryEntrySearchCFProperty(service, kIOServicePlane, CFSTR("USB Product Name"), NULL,
                                                      kIORegistryIterateRecursively | kIORegistryIterateParents);
    printf("%s: conforms %d %d, transport %d, product %d, id %d, parents %d %d\n", label, IOObjectConformsTo(service, kIOHIDDeviceKey),
           IOObjectConformsTo(service, "IOMedia"), has_text(p, CFSTR(kIOHIDTransportKey)), has_text(p, CFSTR(kIOHIDProductKey)),
           IORegistryEntryGetRegistryEntryID(service, &id) == KERN_SUCCESS && id != 0, above != NULL, usb != NULL);
    printf("  USB: product name %d %d, vendor %d, product %d\n", has_text(usb, CFSTR("USB Product Name")),
           found && CFEqual(found, CFDictionaryGetValue(usb, CFSTR("USB Product Name"))),
           number(usb, CFSTR("idVendor")) == number(p, CFSTR(kIOHIDVendorIDKey)), number(usb, CFSTR("idProduct")) == number(p, CFSTR(kIOHIDProductIDKey)));
    printf("  path %d", IORegistryEntryGetPath(service, kIOServicePlane, path) == KERN_SUCCESS && !strncmp(path, "IOService:/", 11));
    CFArrayRef elements = CFDictionaryGetValue(p, CFSTR(kIOHIDElementKey));
    memset(&seen, 0, sizeof(seen));
    walk(elements, 0);
    CFDictionaryRef top = elements && CFArrayGetCount(elements) ? CFArrayGetValueAtIndex(elements, 0) : NULL;
    printf(", elements nested %d, inputs %d, lights %d, incomplete %d, the first a collection for the same use %d\n", seen.deepest > 0,
           seen.inputs > 5, seen.outputs > 2, seen.empty,
           number(top, CFSTR(kIOHIDElementTypeKey)) == kIOHIDElementTypeCollection && number(top, CFSTR(kIOHIDElementUsageKey)) == usage);

    IOCFPlugInInterface **plugin = NULL;
    Device d = NULL;
    SInt32 score = 0;
    IOReturn r = IOCreatePlugInInterfaceForService(service, kIOHIDDeviceUserClientTypeID, kIOCFPlugInInterfaceID, &plugin, &score);
    if (r == kIOReturnSuccess) (*plugin)->QueryInterface(plugin, CFUUIDGetUUIDBytes(kIOHIDDeviceInterfaceID), (void *)&d);
    printf("  plug-in %x, interface %d", r, d != NULL);
    if (plugin) (*plugin)->Release(plugin);
    printf(", open %x\n", d ? (*d)->open(d, 0) : -1);
    if (found) CFRelease(found);
    if (above) CFRelease(above);
    if (usb) CFRelease(usb);
    IOObjectRelease(device);
    IOObjectRelease(interface);
    IOObjectRelease(service);
    return d;
}

static void press(CGMouseButton button, int down)
{
    CGEventType type = button ? down ? kCGEventRightMouseDown : kCGEventRightMouseUp : down ? kCGEventLeftMouseDown : kCGEventLeftMouseUp;
    CGEventRef e = CGEventCreateMouseEvent(NULL, type, CGPointMake(200, 200), button);
    CGEventPost(kCGHIDEventTap, e);
    CFRelease(e);
    usleep(50000);
}

static int told, target_right;
static void came(void *target, IOReturn result, void *refcon, void *sender)
{
    IOHIDEventStruct e;
    AbsoluteTime now = {0, 0};
    Queue q = refcon;
    target_right = target == &told && sender == refcon;
    while ((*q)->getNextEvent(q, &e, now, 0) == kIOReturnSuccess) told = told * 10 + 1 + (int)e.value;
}

static uint8_t report[64];
static int reports, report_right;
static void report_came(void *target, IOReturn result, void *refcon, void *sender, uint32_t length)
{
    ++reports;
    report_right = target == report && refcon == &reports && result == kIOReturnSuccess && length > 2 && length <= sizeof(report);
}

static int message(mach_port_t port, int wait)
{
    struct { mach_msg_header_t header; char rest[256]; } m;
    kern_return_t r = mach_msg(&m.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof(m), port, wait, MACH_PORT_NULL);
    return r == KERN_SUCCESS;
}

int main(void)
{
    CFMutableDictionaryRef p = NULL;
    Device mouse = open_service("mouse", kHIDUsage_GD_Mouse, &p);
    if (!mouse) return 0;
    IOHIDElementCookie left = find(CFDictionaryGetValue(p, CFSTR(kIOHIDElementKey)), kHIDPage_Button, 1, 0);
    IOHIDElementCookie right = find(CFDictionaryGetValue(p, CFSTR(kIOHIDElementKey)), kHIDPage_Button, 2, 0);
    IOHIDEventStruct e = {0};
    press(kCGMouseButtonLeft, 1);
    IOReturn r = (*mouse)->getElementValue(mouse, left, &e);
    printf("left button %x %d", r, (int)e.value);
    (*mouse)->getElementValue(mouse, right, &e);
    printf(", the other %d", (int)e.value);
    press(kCGMouseButtonLeft, 0);
    (*mouse)->getElementValue(mouse, left, &e);
    printf(", let go %d\n", (int)e.value);

    CFRunLoopSourceRef source = NULL;
    Queue q = (*mouse)->allocQueue(mouse);
    printf("queue: %x", (*q)->create(q, 0, 8));
    printf(" %x", (*q)->createAsyncEventSource(q, &source));
    printf(" the same source %d", source && (*q)->getAsyncEventSource(q) == source);
    CFRunLoopAddSource(CFRunLoopGetCurrent(), source, kCFRunLoopDefaultMode);
    printf(" %x", (*q)->setEventCallout(q, came, &told, q));
    printf(" %x %x\n", (*q)->addElement(q, left, 0), (*q)->start(q));
    press(kCGMouseButtonLeft, 1);
    press(kCGMouseButtonLeft, 0);
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false);
    printf("  the run loop told %d, rightly %d\n", told, target_right);
    CFRunLoopRemoveSource(CFRunLoopGetCurrent(), source, kCFRunLoopDefaultMode);
    (*q)->stop(q);
    (*q)->dispose(q);
    (*q)->Release(q);

    mach_port_t port = MACH_PORT_NULL;
    q = (*mouse)->allocQueue(mouse);
    printf("a queue with a port: %x", (*q)->createAsyncPort(q, &port));
    printf(" %d", port != MACH_PORT_NULL && (*q)->getAsyncPort(q) == port);
    printf(" %x %x %x\n", (*q)->create(q, 0, 8), (*q)->addElement(q, left, 0), (*q)->start(q));
    printf("  a message %d", message(port, 20));
    press(kCGMouseButtonLeft, 1);
    printf(", after a click %d", message(port, 1000));
    AbsoluteTime now = {0, 0};
    r = (*q)->getNextEvent(q, &e, now, 0);
    printf(" with %x %d", r, (int)e.value);
    press(kCGMouseButtonLeft, 0);
    printf(", again %d", message(port, 1000));
    r = (*q)->getNextEvent(q, &e, now, 0);
    printf(" with %x %d", r, (int)e.value);
    r = (*q)->getNextEvent(q, &e, now, 0);
    printf(", then %x\n", r);
    (*q)->stop(q);
    (*q)->Release(q);

    source = NULL;
    r = (*mouse)->createAsyncEventSource(mouse, &source);
    CFRunLoopAddSource(CFRunLoopGetCurrent(), source, kCFRunLoopDefaultMode);
    int size = number(p, CFSTR(kIOHIDMaxInputReportSizeKey));
    printf("reports: %x size %d, %x", r, size > 2 && size <= (int)sizeof(report),
           (*mouse)->setInterruptReportHandlerCallback(mouse, report, sizeof(report), report_came, report, &reports));
    press(kCGMouseButtonRight, 1);
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false);
    printf(", one came %d %d", reports > 0, report_right);
    press(kCGMouseButtonRight, 0);
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false);
    printf(", and another %d\n", reports > 1);
    CFRunLoopRemoveSource(CFRunLoopGetCurrent(), source, kCFRunLoopDefaultMode);
    printf("close %x, value then %x\n", (*mouse)->close(mouse), (*mouse)->getElementValue(mouse, left, &e));
    (*mouse)->Release(mouse);
    CFRelease(p);

    Device keyboard = open_service("keyboard", kHIDUsage_GD_Keyboard, &p);
    if (!keyboard) return 0;
    IOHIDElementCookie light = find(CFDictionaryGetValue(p, CFSTR(kIOHIDElementKey)), kHIDPage_LEDs, kHIDUsage_LED_CapsLock, 1);
    IOHIDElementCookie second = find(CFDictionaryGetValue(p, CFSTR(kIOHIDElementKey)), kHIDPage_LEDs, kHIDUsage_LED_NumLock, 1);
    IOHIDEventStruct on = {kIOHIDElementTypeOutput, light, 1}, off = {kIOHIDElementTypeOutput, light, 0};
    printf("lights %d %d, on %x", light != 0, second != 0, (*keyboard)->setElementValue(keyboard, light, &on, 0, NULL, NULL, NULL));
    r = (*keyboard)->getElementValue(keyboard, light, &e);
    printf(" %x %d", r, (int)e.value);
    printf(", off %x", (*keyboard)->setElementValue(keyboard, light, &off, 0, NULL, NULL, NULL));
    r = (*keyboard)->getElementValue(keyboard, light, &e);
    printf(" %x %d\n", r, (int)e.value);

    Transaction t = (*keyboard)->allocOutputTransaction(keyboard);
    printf("transaction %d", t != NULL);
    printf(" %x %x %x", (*t)->create(t), (*t)->addElement(t, light), (*t)->addElement(t, second));
    printf(" has %d %d", (*t)->hasElement(t, light), (*t)->hasElement(t, second));
    printf(" set %x %x", (*t)->setElementValue(t, light, &on), (*t)->setElementValue(t, second, &on));
    r = (*keyboard)->getElementValue(keyboard, light, &e);
    printf(" before %d", (int)e.value);
    printf(" commit %x", (*t)->commit(t, 1000, NULL, NULL, NULL));
    r = (*keyboard)->getElementValue(keyboard, light, &e);
    printf(" after %d", (int)e.value);
    r = (*keyboard)->getElementValue(keyboard, second, &e);
    printf(" %d", (int)e.value);
    printf(" dispose %x", (*t)->dispose(t));
    printf(" left %d\n", (int)(*t)->Release(t));
    (*keyboard)->close(keyboard);
    (*keyboard)->Release(keyboard);
    return 0;
}
