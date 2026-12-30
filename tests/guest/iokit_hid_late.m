// sdk: 10.6
// framework: Cocoa
/* A program that reads the HID mouse and keyboard while its events wait gets every click and every step once. The program does here
   what a person would: events posted to it are the ones that wait, and CGPostMouseEvent and CGEventPost change what the mouse is. */
#import <Cocoa/Cocoa.h>
#include <IOKit/hid/IOHIDLib.h>
#include <IOKit/hid/IOHIDUsageTables.h>
#include <stdio.h>
#include <unistd.h>

static int quiet, moved, presses, keys;
static IOHIDDeviceRef device;
static IOHIDElementRef element;

static void value(void *context, IOReturn result, void *sender, IOHIDValueRef v)
{
    IOHIDElementRef e = IOHIDValueGetElement(v);
    int page = IOHIDElementGetUsagePage(e), usage = IOHIDElementGetUsage(e), n = (int)IOHIDValueGetIntegerValue(v);
    if (page == kHIDPage_GenericDesktop && usage == kHIDUsage_GD_X) moved += n;
    if (page == kHIDPage_Button && n) ++presses;
    if (page == kHIDPage_KeyboardOrKeypad && n) ++keys;
    if (!quiet && (n || page == kHIDPage_Button)) printf(" %x/%x=%d", page, usage, n);
}

static void mouse(CGEventType type, CGFloat x, int dx)
{
    CGEventRef e = CGEventCreateMouseEvent(NULL, type, CGPointMake(x, 200), kCGMouseButtonLeft);
    CGEventSetTimestamp(e, (CGEventTimestamp)([[NSProcessInfo processInfo] systemUptime] * 1e9));
    CGEventSetIntegerValueField(e, kCGMouseEventDeltaX, dx);
    [NSApp postEvent:[NSEvent eventWithCGEvent:e] atStart:NO];
    CFRelease(e);
}

static void key(NSEventType type)
{
    [NSApp postEvent:[NSEvent keyEventWithType:type location:NSZeroPoint modifierFlags:0
                                     timestamp:[[NSProcessInfo processInfo] systemUptime] windowNumber:0 context:nil characters:@"a"
                   charactersIgnoringModifiers:@"a" isARepeat:NO keyCode:0] atStart:NO];
}

static void pointer(CGFloat x)
{
    CGEventRef e = CGEventCreateMouseEvent(NULL, kCGEventMouseMoved, CGPointMake(x, 200), kCGMouseButtonLeft);
    CGEventSetIntegerValueField(e, kCGMouseEventDeltaX, 0);
    CGEventSetIntegerValueField(e, kCGMouseEventDeltaY, 0);
    CGEventPost(kCGHIDEventTap, e);
    CFRelease(e);
}

static void look(int ms)
{
    IOHIDValueRef v = NULL;
    usleep(ms * 1000);
    IOHIDDeviceGetValue(device, element, &v);
    CFRunLoopRunInMode(CFSTR("values only"), 0.002, false);
}

static void take(void)
{
    while ([NSApp nextEventMatchingMask:NSAnyEventMask untilDate:[NSDate distantPast] inMode:NSDefaultRunLoopMode dequeue:YES]) {}
    CFRunLoopRunInMode(CFSTR("values only"), 0.002, false);
}

static void read_then_take(const char *what)
{
    if (what) printf("%s:", what);
    look(5);
    printf(" |");
    take();
    printf("\n");
}

static void frames(int ms)
{
    quiet = 1;
    moved = presses = keys = 0;
    for (int k = 0; k < 10; ++k) {
        mouse(kCGEventMouseMoved, 200, 10);
        mouse(kCGEventLeftMouseDown, 200, 0);
        mouse(kCGEventLeftMouseUp, 200, 0);
        key(NSKeyDown);
        key(NSKeyUp);
        look(ms);
        take();
    }
    printf("ten pictures of %d ms: moved %d, button presses %d, key presses %d\n", ms, moved, presses, keys);
    quiet = 0;
}

static void warps(void)
{
    printf("the program moves the pointer:");
    for (int k = 0; k < 6; ++k) {
        CGWarpMouseCursorPosition(CGPointMake(k & 1 ? 300 : 100, 200));
        look(5);
    }
    printf("\na person moves it by 7, and the program puts it back:");
    for (int k = 0; k < 4; ++k) {
        pointer(307);
        CGWarpMouseCursorPosition(CGPointMake(300, 200));
        look(5);
    }
    printf("\n");
}

static void find(IOHIDManagerRef m)
{
    CFSetRef all = IOHIDManagerCopyDevices(m);
    const void *devices[2] = {NULL};
    if (CFSetGetCount(all) == 2) CFSetGetValues(all, devices);
    for (int k = 0; k < 2; ++k) {
        if (devices[k] && IOHIDDeviceConformsTo((IOHIDDeviceRef)devices[k], kHIDPage_GenericDesktop, kHIDUsage_GD_Mouse)) device = (IOHIDDeviceRef)devices[k];
    }
    CFArrayRef elements = device ? IOHIDDeviceCopyMatchingElements(device, NULL, 0) : NULL;
    for (CFIndex k = 0; elements && k < CFArrayGetCount(elements); ++k) {
        IOHIDElementRef e = (IOHIDElementRef)CFArrayGetValueAtIndex(elements, k);
        if (IOHIDElementGetUsagePage(e) == kHIDPage_Button && IOHIDElementGetUsage(e) == 1) element = e;
    }
}

int main(void)
{
    [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    int page = kHIDPage_GenericDesktop, usages[] = {kHIDUsage_GD_Mouse, kHIDUsage_GD_Keyboard};
    CFMutableArrayRef kinds = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    for (int k = 0; k < 2; ++k) {
        const void *names[] = {CFSTR(kIOHIDDeviceUsagePageKey), CFSTR(kIOHIDDeviceUsageKey)};
        const void *values[] = {CFNumberCreate(NULL, kCFNumberIntType, &page), CFNumberCreate(NULL, kCFNumberIntType, &usages[k])};
        CFArrayAppendValue(kinds, CFDictionaryCreate(NULL, names, values, 2, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks));
    }
    IOHIDManagerRef m = IOHIDManagerCreate(NULL, 0);
    IOHIDManagerSetDeviceMatchingMultiple(m, kinds);
    IOHIDManagerRegisterInputValueCallback(m, value, NULL);
    IOHIDManagerScheduleWithRunLoop(m, CFRunLoopGetCurrent(), CFSTR("values only"));
    printf("open %x\n", IOHIDManagerOpen(m, 0));
    find(m);
    if (!element) return 1;

    frames(10);
    frames(80);

    pointer(200);
    look(80);
    mouse(kCGEventLeftMouseDown, 200, 0);
    mouse(kCGEventLeftMouseUp, 200, 0);
    mouse(kCGEventLeftMouseDown, 200, 0);
    CGPostMouseEvent(CGPointMake(200, 200), FALSE, 1, TRUE);
    read_then_take("down, up and down again, and the program looks while the button is down");
    look(80);
    mouse(kCGEventLeftMouseUp, 200, 0);
    CGPostMouseEvent(CGPointMake(200, 200), FALSE, 1, FALSE);
    read_then_take("up");
    look(80);
    mouse(kCGEventMouseMoved, 260, 60);
    pointer(260);
    read_then_take("a move by 60");
    look(80);
    mouse(kCGEventMouseMoved, 300, 60);
    pointer(300);
    read_then_take("a move by 60, but the screen ends after 40");
    look(80);
    printf("there and back by 20:");
    mouse(kCGEventMouseMoved, 320, 20);
    pointer(320);
    look(5);
    mouse(kCGEventMouseMoved, 300, -20);
    pointer(300);
    read_then_take(NULL);

    look(80);
    warps();
    take();
    printf("events after a warp:");
    CGWarpMouseCursorPosition(CGPointMake(100, 200));
    mouse(kCGEventMouseMoved, 105, -195);
    mouse(kCGEventMouseMoved, 109, 4);
    take();
    printf("\n");
    return 0;
}
