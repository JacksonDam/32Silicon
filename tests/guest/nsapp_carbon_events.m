// sdk: 10.6
// framework: Carbon
/* A Cocoa program with a Carbon window: AppKit hands on what comes to the main event queue. */
#import <Cocoa/Cocoa.h>
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <unistd.h>

static int updates, ticks, posted, presses, nested, inside;

static OSStatus update(EventHandlerCallRef next, EventRef event, void *window)
{
    ++updates;
    BeginUpdate(window);
    EndUpdate(window);
    return noErr;
}

static OSStatus mine(EventHandlerCallRef next, EventRef event, void *data)
{
    ++posted;
    return noErr;
}

static OSStatus press(EventHandlerCallRef next, EventRef event, void *data)
{
    ++presses;
    return CallNextEventHandler(next, event);
}

static void post(void)
{
    EventRef event;
    CreateEvent(NULL, 'Mine', 1, 0, 0, &event);
    PostEventToQueue(GetMainEventQueue(), event, kEventPriorityStandard);
    ReleaseEvent(event);
}

static void tick(EventLoopTimerRef timer, void *window)
{
    Rect part = {0, 0, 100, 100};
    if (nested) return;
    if (++ticks <= 20) {
        InvalWindowRect(window, &part);
        post();
        return;
    }
    if (ticks < 60) return;
    int before = posted;
    nested = 1;
    post();
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.2, false);
    inside = posted - before;
    nested = 0;
    RemoveEventLoopTimer(timer);
    [NSApp stop:nil];
    [NSApp postEvent:[NSEvent otherEventWithType:NSApplicationDefined location:NSZeroPoint modifierFlags:0 timestamp:0
                                    windowNumber:0 context:nil subtype:1 data1:0 data2:0] atStart:NO];
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    Rect at = {80, 40, 280, 340};
    WindowRef window;
    EventLoopTimerRef timer;
    EventTypeSpec draw[] = {{kEventClassWindow, kEventWindowUpdate}}, plain[] = {{'Mine', 1}}, mouse[] = {{kEventClassMouse, kEventMouseDown}};
    CreateNewWindow(kDocumentWindowClass, kWindowStandardDocumentAttributes | kWindowStandardHandlerAttribute, &at, &window);
    InstallWindowEventHandler(window, update, 1, draw, window, NULL);
    InstallWindowEventHandler(window, press, 1, mouse, NULL, NULL);
    InstallApplicationEventHandler(mine, 1, plain, NULL, NULL);
    ShowWindow(window);
    InstallEventLoopTimer(GetMainEventLoop(), 0.5, 0.04, NewEventLoopTimerUPP(tick), window, &timer);
    [NSApp run];
    printf("%d timer calls: updates %s, posted events %d\n", 20, updates >= 15 ? "came" : "missing", posted);
    printf("clicks %d\n", presses);
    printf("a run loop of the program takes %d\n", inside);
    [pool drain];
    return 0;
}
