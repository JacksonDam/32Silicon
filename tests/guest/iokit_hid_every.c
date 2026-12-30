// sdk: 10.6
// A program that opens every HID device of the Mac, as many do to find theirs. Other devices with buttons and keys in
// them come before the mouse and the keyboard; what happens still belongs to those two, and happens once.
#include <ApplicationServices/ApplicationServices.h>
#include <IOKit/IOCFPlugIn.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/hid/IOHIDLib.h>
#include <stdio.h>
#include <unistd.h>

typedef IOHIDDeviceInterface122 **Device;
typedef IOHIDQueueInterface **Queue;

enum { BUTTON, SPACE, ACROSS, KINDS, MOST = 64 };

static struct {
    Device device;
    Queue queue;
    int page, usage;
    IOHIDElementCookie cookies[KINDS];
} all[MOST];
static int count;

static int number(CFTypeRef n)
{
    int v = -1;
    if (n && CFGetTypeID(n) == CFNumberGetTypeID()) CFNumberGetValue(n, kCFNumberIntType, &v);
    return v;
}

static IOHIDElementCookie search(CFArrayRef list, int page, int usage)
{
    for (CFIndex k = 0; list && k < CFArrayGetCount(list); ++k) {
        CFDictionaryRef d = CFArrayGetValueAtIndex(list, k);
        if (number(CFDictionaryGetValue(d, CFSTR(kIOHIDElementUsagePageKey))) == page &&
            number(CFDictionaryGetValue(d, CFSTR(kIOHIDElementUsageKey))) == usage &&
            number(CFDictionaryGetValue(d, CFSTR(kIOHIDElementTypeKey))) <= kIOHIDElementTypeInput_ScanCodes)
            return (IOHIDElementCookie)(uintptr_t)number(CFDictionaryGetValue(d, CFSTR(kIOHIDElementCookieKey)));
    }
    return 0;
}

static void open_all(void)
{
    static const int wanted[KINDS][2] = {{kHIDPage_Button, 1}, {kHIDPage_KeyboardOrKeypad, kHIDUsage_KeyboardSpacebar}, {kHIDPage_GenericDesktop, kHIDUsage_GD_X}};
    io_iterator_t list = 0;
    IOServiceGetMatchingServices(kIOMasterPortDefault, IOServiceMatching(kIOHIDDeviceKey), &list);
    for (io_object_t service; count < MOST && (service = IOIteratorNext(list)); IOObjectRelease(service)) {
        IOCFPlugInInterface **plugin = NULL;
        SInt32 score = 0;
        if (IOCreatePlugInInterfaceForService(service, kIOHIDDeviceUserClientTypeID, kIOCFPlugInInterfaceID, &plugin, &score)) continue;
        Device d = NULL;
        (*plugin)->QueryInterface(plugin, CFUUIDGetUUIDBytes(kIOHIDDeviceInterfaceID122), (LPVOID)&d);
        IODestroyPlugInInterface(plugin);
        if ((*d)->open(d, 0)) {
            (*d)->Release(d);
            continue;
        }
        CFArrayRef elements = NULL;
        (*d)->copyMatchingElements(d, NULL, &elements);
        all[count].device = d;
        all[count].page = number(IORegistryEntryCreateCFProperty(service, CFSTR(kIOHIDPrimaryUsagePageKey), NULL, 0));
        all[count].usage = number(IORegistryEntryCreateCFProperty(service, CFSTR(kIOHIDPrimaryUsageKey), NULL, 0));
        Queue q = all[count].queue = (*d)->allocQueue(d);
        (*q)->create(q, 0, 32);
        for (int k = 0; k < KINDS; ++k) {
            all[count].cookies[k] = search(elements, wanted[k][0], wanted[k][1]);
            if (all[count].cookies[k]) (*q)->addElement(q, all[count].cookies[k], 0);
        }
        if (elements) CFRelease(elements);
        (*q)->start(q);
        ++count;
    }
}

static void mouse(CGEventType type, float x, float y)
{
    CGEventRef e = CGEventCreateMouseEvent(NULL, type, CGPointMake(x, y), kCGMouseButtonLeft);
    if (type == kCGEventMouseMoved) CGEventSetIntegerValueField(e, kCGMouseEventDeltaX, 40);
    CGEventPost(kCGHIDEventTap, e);
    CFRelease(e);
    usleep(50000);
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false);
}

static void space(int down)
{
    CGEventRef e = CGEventCreateKeyboardEvent(NULL, 49, down);
    CGEventPost(kCGHIDEventTap, e);
    CFRelease(e);
    usleep(50000);
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false);
}

static int proper(int k, int kind)
{
    return all[k].page == kHIDPage_GenericDesktop && all[k].usage == (kind == SPACE ? kHIDUsage_GD_Keyboard : kHIDUsage_GD_Mouse);
}

static int value(int k, int kind)
{
    IOHIDEventStruct e = {-1, 0, -1};
    return (*all[k].device)->getElementValue(all[k].device, all[k].cookies[kind], &e) ? -1 : e.value;
}

static void heard(const char *label, int kind)
{
    int right = 0, others = 0;
    for (int k = 0; k < count; ++k) {
        IOHIDEventStruct e;
        AbsoluteTime now = {0, 0};
        while (!(*all[k].queue)->getNextEvent(all[k].queue, &e, now, 0))
            if (proper(k, kind) && e.elementCookie == all[k].cookies[kind]) ++right;
            else ++others;
    }
    printf("%s: %d from the right device, %d from others\n", label, right, others);
}

static int told[2];
static void came(void *context, IOReturn result, void *sender, IOHIDValueRef v)
{
    IOHIDDeviceRef d = IOHIDElementGetDevice(IOHIDValueGetElement(v));
    int usage = number(IOHIDDeviceGetProperty(d, CFSTR(kIOHIDPrimaryUsageKey)));
    ++told[number(IOHIDDeviceGetProperty(d, CFSTR(kIOHIDPrimaryUsagePageKey))) != kHIDPage_GenericDesktop || usage != (intptr_t)context];
}

static CFDictionaryRef part(int page, int usage)
{
    const void *keys[] = {CFSTR(kIOHIDElementUsagePageKey), CFSTR(kIOHIDElementUsageKey)};
    const void *values[] = {CFNumberCreate(NULL, kCFNumberIntType, &page), CFNumberCreate(NULL, kCFNumberIntType, &usage)};
    return CFDictionaryCreate(NULL, keys, values, 2, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
}

int main(void)
{
    open_all();
    mouse(kCGEventLeftMouseDown, 100, 100);
    int right = 0;
    for (int k = 0; k < count; ++k)
        if (proper(k, BUTTON) && all[k].cookies[BUTTON] && value(k, BUTTON) == 1) right = 1;
    printf("the mouse's button is down %d\n", right);
    mouse(kCGEventLeftMouseUp, 100, 100);
    heard("a click", BUTTON);
    mouse(kCGEventMouseMoved, 140, 100);
    heard("a move", ACROSS);
    space(1);
    right = 0;
    for (int k = 0; k < count; ++k)
        if (proper(k, SPACE) && all[k].cookies[SPACE] && value(k, SPACE) == 1) right = 1;
    printf("the keyboard's space bar is down %d\n", right);
    space(0);
    heard("the space bar", SPACE);
    int last = -1;
    for (int k = 0; k < count; ++k) {
        if (!proper(k, SPACE) || !all[k].cookies[SPACE]) continue;
        if (last >= 0) (*all[last].queue)->stop(all[last].queue);
        last = k;
    }
    space(1);
    space(0);
    heard("the space bar, waiting for one keyboard only", SPACE);
    for (int k = 0; k < count; ++k) {
        (*all[k].device)->close(all[k].device);
        (*all[k].device)->Release(all[k].device);
        (*all[k].queue)->Release(all[k].queue);
    }

    IOHIDManagerRef m = IOHIDManagerCreate(NULL, 0);
    IOHIDManagerSetDeviceMatching(m, NULL);
    IOHIDManagerSetInputValueMatching(m, part(kHIDPage_Button, 1));
    IOHIDManagerRegisterInputValueCallback(m, came, (void *)kHIDUsage_GD_Mouse);
    IOHIDManagerScheduleWithRunLoop(m, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
    IOHIDManagerOpen(m, 0);
    mouse(kCGEventLeftMouseDown, 140, 100);
    mouse(kCGEventLeftMouseUp, 140, 100);
    printf("a click through a manager: %d from the right device, %d from others\n", told[0], told[1]);
    IOHIDManagerRegisterInputValueCallback(m, NULL, (void *)kHIDUsage_GD_Mouse);
    IOHIDManagerUnscheduleFromRunLoop(m, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
    IOHIDManagerClose(m, 0);
    told[0] = told[1] = 0;

    const void *devices[MOST];
    CFSetRef set = IOHIDManagerCopyDevices(m);
    int n = set && CFSetGetCount(set) <= MOST ? (int)CFSetGetCount(set) : 0;
    if (n) CFSetGetValues(set, devices);
    CFDictionaryRef bar = part(kHIDPage_KeyboardOrKeypad, kHIDUsage_KeyboardSpacebar);
    for (int k = 0; k < n; ++k) {
        IOHIDDeviceRef d = (IOHIDDeviceRef)devices[k];
        IOHIDDeviceRegisterInputValueCallback(d, came, (void *)kHIDUsage_GD_Keyboard);
        IOHIDDeviceSetInputValueMatching(d, bar);
        IOHIDDeviceScheduleWithRunLoop(d, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
        IOHIDDeviceOpen(d, 0);
    }
    space(1);
    space(0);
    printf("the space bar through devices opened one by one: %d from the right device, %d from others\n", told[0], told[1]);
    return 0;
}
