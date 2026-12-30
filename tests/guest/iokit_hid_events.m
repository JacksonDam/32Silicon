// sdk: 10.6
// framework: Cocoa
/* What the program's events say comes from the HID mouse and keyboard as well, once for each press, when the program takes the
   event. The events here are posted by the program, in place of a person's. */
#import <Cocoa/Cocoa.h>
#include <IOKit/hid/IOHIDLib.h>
#include <IOKit/hid/IOHIDUsageTables.h>
#include <stdio.h>

static void value(void *context, IOReturn result, void *sender, IOHIDValueRef v)
{
    IOHIDElementRef e = IOHIDValueGetElement(v);
    printf(" %x/%x=%d", (int)IOHIDElementGetUsagePage(e), (int)IOHIDElementGetUsage(e), (int)IOHIDValueGetIntegerValue(v));
}

static void mouse(CGEventType type, CGMouseButton button, int dx, int dy)
{
    CGEventRef e = CGEventCreateMouseEvent(NULL, type, CGPointMake(200, 200), button);
    CGEventSetTimestamp(e, (CGEventTimestamp)([[NSProcessInfo processInfo] systemUptime] * 1e9));
    CGEventSetIntegerValueField(e, kCGMouseEventDeltaX, dx);
    CGEventSetIntegerValueField(e, kCGMouseEventDeltaY, dy);
    [NSApp postEvent:[NSEvent eventWithCGEvent:e] atStart:NO];
    CFRelease(e);
}

static void wheel(int by)
{
    CGEventRef e = CGEventCreateScrollWheelEvent(NULL, kCGScrollEventUnitLine, 1, by);
    [NSApp postEvent:[NSEvent eventWithCGEvent:e] atStart:NO];
    CFRelease(e);
}

static void key(NSEventType type, int code, unsigned flags, double ago)
{
    [NSApp postEvent:[NSEvent keyEventWithType:type location:NSZeroPoint modifierFlags:flags
                                     timestamp:[[NSProcessInfo processInfo] systemUptime] - ago windowNumber:0 context:nil characters:@"a"
                   charactersIgnoringModifiers:@"a" isARepeat:NO keyCode:code] atStart:NO];
}

static void show(const char *what)
{
    printf("%s:", what);
    CFRunLoopRunInMode(CFSTR("values only"), 0.02, false);
    printf(" |");
    while ([NSApp nextEventMatchingMask:NSAnyEventMask untilDate:[NSDate distantPast] inMode:NSDefaultRunLoopMode dequeue:YES]) {}
    CFRunLoopRunInMode(CFSTR("values only"), 0.02, false);
    printf("\n");
}

int main(void)
{
    [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    int page = kHIDPage_GenericDesktop, usages[] = {kHIDUsage_GD_Mouse, kHIDUsage_GD_Keyboard};
    CFMutableArrayRef kinds = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    for (int k = 0; k < 2; ++k) {
        const void *keys[] = {CFSTR(kIOHIDDeviceUsagePageKey), CFSTR(kIOHIDDeviceUsageKey)};
        const void *values[] = {CFNumberCreate(NULL, kCFNumberIntType, &page), CFNumberCreate(NULL, kCFNumberIntType, &usages[k])};
        CFArrayAppendValue(kinds, CFDictionaryCreate(NULL, keys, values, 2, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks));
    }
    IOHIDManagerRef m = IOHIDManagerCreate(NULL, 0);
    IOHIDManagerSetDeviceMatchingMultiple(m, kinds);
    IOHIDManagerRegisterInputValueCallback(m, value, NULL);
    IOHIDManagerScheduleWithRunLoop(m, CFRunLoopGetCurrent(), CFSTR("values only"));
    printf("open %x\n", IOHIDManagerOpen(m, 0));

    show("nothing");
    mouse(kCGEventLeftMouseDown, kCGMouseButtonLeft, 0, 0);
    show("left down");
    mouse(kCGEventLeftMouseDragged, kCGMouseButtonLeft, 5, -3);
    show("a drag");
    mouse(kCGEventLeftMouseUp, kCGMouseButtonLeft, 0, 0);
    mouse(kCGEventRightMouseDown, kCGMouseButtonRight, 0, 0);
    mouse(kCGEventRightMouseUp, kCGMouseButtonRight, 0, 0);
    show("left up, right down and up");
    mouse(kCGEventMouseMoved, kCGMouseButtonLeft, -40, 300);
    show("a move");
    mouse(kCGEventOtherMouseDown, 3, 0, 0);
    mouse(kCGEventOtherMouseUp, 3, 0, 0);
    show("the fourth button");
    wheel(2);
    show("the wheel");
    key(NSKeyDown, 0, 0, 0);
    key(NSKeyDown, 0, 0, 0);
    show("A down, twice");
    key(NSFlagsChanged, 56, NSShiftKeyMask | 2, 0);
    key(NSKeyUp, 0, 0, 0);
    key(NSFlagsChanged, 56, 0, 0);
    show("shift down, A up, shift up");
    mouse(kCGEventLeftMouseDown, kCGMouseButtonLeft, 0, 0);
    show("left down");
    mouse(kCGEventLeftMouseUp, kCGMouseButtonLeft, 0, 0);
    [NSApp discardEventsMatchingMask:NSAnyEventMask beforeEvent:nil];
    show("left up, but the program throws the event away");
    return 0;
}
