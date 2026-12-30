// sdk: 10.6
// The same as iokit_hid_moves for the events of a Carbon window.
#include <Carbon/Carbon.h>
#include <IOKit/hid/IOHIDLib.h>
#include <stdio.h>

static int event_x, event_y, hid_x, hid_y;

static void came(void *context, IOReturn result, void *sender, IOHIDValueRef value)
{
    IOHIDElementRef e = IOHIDValueGetElement(value);
    if (IOHIDElementGetUsagePage(e) != kHIDPage_GenericDesktop) return;
    if (IOHIDElementGetUsage(e) == kHIDUsage_GD_X) hid_x += (int)IOHIDValueGetIntegerValue(value);
    if (IOHIDElementGetUsage(e) == kHIDUsage_GD_Y) hid_y += (int)IOHIDValueGetIntegerValue(value);
}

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

static void run(double seconds)
{
    double end = GetCurrentEventTime() + seconds;
    EventRef e;
    while (GetCurrentEventTime() < end) {
        if (ReceiveNextEvent(0, NULL, 0.02, true, &e)) continue;
        HIPoint by = {0, 0};
        if (GetEventClass(e) == kEventClassMouse && (GetEventKind(e) == kEventMouseMoved || GetEventKind(e) == kEventMouseDragged) &&
            !GetEventParameter(e, kEventParamMouseDelta, typeHIPoint, NULL, sizeof(by), NULL, &by)) {
            event_x += (int)by.x;
            event_y += (int)by.y;
        }
        SendEventToEventTarget(e, GetEventDispatcherTarget());
        ReleaseEvent(e);
    }
}

static void moved(const char *what)
{
    for (int k = 0; k < 200 && !((event_x || event_y) && (hid_x || hid_y)); ++k) run(0.05);
    run(0.2);
    printf("%s: the events by %d,%d, the HID mouse by %d,%d\n", what, event_x, event_y, hid_x, hid_y);
    event_x = event_y = hid_x = hid_y = 0;
}

int main(void)
{
    WindowRef w;
    Rect bounds = {100, 100, 600, 700};
    CreateNewWindow(kDocumentWindowClass, kWindowStandardHandlerAttribute, &bounds, &w);
    ShowWindow(w);
    IOHIDManagerRef m = IOHIDManagerCreate(NULL, 0);
    int page = kHIDPage_GenericDesktop, usage = kHIDUsage_GD_Mouse;
    const void *keys[] = {CFSTR(kIOHIDDeviceUsagePageKey), CFSTR(kIOHIDDeviceUsageKey)};
    const void *values[] = {CFNumberCreate(NULL, kCFNumberIntType, &page), CFNumberCreate(NULL, kCFNumberIntType, &usage)};
    IOHIDManagerSetDeviceMatching(m, CFDictionaryCreate(NULL, keys, values, 2, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks));
    IOHIDManagerRegisterInputValueCallback(m, came, NULL);
    IOHIDManagerScheduleWithRunLoop(m, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
    printf("open %x\n", IOHIDManagerOpen(m, 0));
    moved("a scripted move");
    post(kCGEventMouseMoved, 5, -3);
    moved("a move");
    post(kCGEventLeftMouseDown, 0, 0);
    post(kCGEventLeftMouseDragged, 4, 6);
    moved("a drag");
    post(kCGEventLeftMouseUp, 0, 0);
    run(0.1);
    return 0;
}
