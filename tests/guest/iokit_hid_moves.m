// sdk: 10.6
// A mouse opened with IOKit goes as far as the window's events say, once for each move and drag.
#import <Cocoa/Cocoa.h>
#include <IOKit/hid/IOHIDLib.h>
#include <stdio.h>

static int event_x, event_y, hid_x, hid_y, presses, tracking;

static void post(CGEventType type, int dx, int dy)
{
    static CGPoint at = {300, 300};
    at.x += dx;
    at.y += dy;
    CGEventRef e = CGEventCreateMouseEvent(NULL, type, at, kCGMouseButtonLeft);
    CGEventSetIntegerValueField(e, kCGMouseEventDeltaX, dx);
    CGEventSetIntegerValueField(e, kCGMouseEventDeltaY, dy);
    CGEventPost(kCGHIDEventTap, e);
    CFRelease(e);
}

@interface Pad : NSView
@end

@implementation Pad
- (void)mouseMoved:(NSEvent *)e
{
    event_x += (int)[e deltaX];
    event_y += (int)[e deltaY];
}
- (void)mouseDragged:(NSEvent *)e { [self mouseMoved:e]; }
- (void)mouseUp:(NSEvent *)e { ++presses; }
- (void)mouseDown:(NSEvent *)e
{
    ++presses;
    if (!tracking) return;
    post(kCGEventLeftMouseDragged, -9, 8);
    post(kCGEventLeftMouseUp, 0, 0);
    do {
        e = [NSApp nextEventMatchingMask:NSLeftMouseDraggedMask | NSLeftMouseUpMask untilDate:[NSDate dateWithTimeIntervalSinceNow:10]
                                  inMode:NSEventTrackingRunLoopMode dequeue:YES];
        if ([e type] == NSLeftMouseDragged) [self mouseMoved:e];
    } while (e && [e type] != NSLeftMouseUp);
    ++presses;
}
@end

static void came(void *context, IOReturn result, void *sender, IOHIDValueRef value)
{
    IOHIDElementRef e = IOHIDValueGetElement(value);
    if (IOHIDElementGetUsagePage(e) != kHIDPage_GenericDesktop) return;
    if (IOHIDElementGetUsage(e) == kHIDUsage_GD_X) hid_x += (int)IOHIDValueGetIntegerValue(value);
    if (IOHIDElementGetUsage(e) == kHIDUsage_GD_Y) hid_y += (int)IOHIDValueGetIntegerValue(value);
}

static void run(double seconds)
{
    NSDate *end = [NSDate dateWithTimeIntervalSinceNow:seconds];
    NSEvent *e;
    while ((e = [NSApp nextEventMatchingMask:NSAnyEventMask untilDate:end inMode:NSDefaultRunLoopMode dequeue:YES])) [NSApp sendEvent:e];
}

static void moved(const char *what)
{
    for (int k = 0; k < 200 && !((event_x || event_y) && (hid_x || hid_y)); ++k) run(0.05);
    run(0.2);
    printf("%s: the events by %d,%d, the HID mouse by %d,%d\n", what, event_x, event_y, hid_x, hid_y);
    event_x = event_y = hid_x = hid_y = 0;
}

static void pressed(int count)
{
    for (int k = 0; k < 200 && presses < count; ++k) run(0.05);
}

int main(void)
{
    [NSAutoreleasePool new];
    [NSApplication sharedApplication];
    NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(100, 100, 600, 500) styleMask:NSTitledWindowMask
                                                backing:NSBackingStoreBuffered defer:NO];
    Pad *pad = [[Pad alloc] initWithFrame:NSMakeRect(0, 0, 600, 500)];
    [w setContentView:pad];
    [w makeFirstResponder:pad];
    [w setAcceptsMouseMovedEvents:YES];
    [w makeKeyAndOrderFront:nil];
    [NSApp finishLaunching];
    IOHIDManagerRef m = IOHIDManagerCreate(NULL, 0);
    int page = kHIDPage_GenericDesktop, usage = kHIDUsage_GD_Mouse;
    IOHIDManagerSetDeviceMatching(m, (CFDictionaryRef)[NSDictionary dictionaryWithObjectsAndKeys:
        [NSNumber numberWithInt:page], @kIOHIDDeviceUsagePageKey, [NSNumber numberWithInt:usage], @kIOHIDDeviceUsageKey, nil]);
    IOHIDManagerRegisterInputValueCallback(m, came, NULL);
    IOHIDManagerScheduleWithRunLoop(m, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
    printf("open %x\n", IOHIDManagerOpen(m, 0));
    moved("a scripted move");
    post(kCGEventMouseMoved, 5, -3);
    moved("a move");
    for (int k = 0; k < 3; ++k) post(kCGEventMouseMoved, 2, 1);
    moved("three moves");
    post(kCGEventLeftMouseDown, 0, 0);
    pressed(1);
    post(kCGEventLeftMouseDragged, 4, 6);
    moved("a drag");
    post(kCGEventLeftMouseUp, 0, 0);
    pressed(2);
    tracking = 1;
    post(kCGEventLeftMouseDown, 0, 0);
    pressed(4);
    moved("a drag that the view follows");
    return 0;
}
