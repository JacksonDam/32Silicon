// sdk: 10.6
// framework: Carbon
/* A Cocoa program with a Carbon window that asks for its next picture while it draws one, and posts itself an event with each event.
   Its timers and the mouse get their turn all the same. */
#import <Cocoa/Cocoa.h>
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <unistd.h>

static int updates, ticks, posted, presses, ended;
static double began;

static void end(void)
{
    if (ended++) return;
    [NSApp stop:nil];
    [NSApp postEvent:[NSEvent otherEventWithType:NSApplicationDefined location:NSZeroPoint modifierFlags:0 timestamp:0
                                    windowNumber:0 context:nil subtype:1 data1:0 data2:0] atStart:YES];
}

static OSStatus update(EventHandlerCallRef next, EventRef event, void *window)
{
    Rect all = {0, 0, 200, 300};
    ++updates;
    BeginUpdate(window);
    usleep(1000);
    EndUpdate(window);
    if (!ended) InvalWindowRect(window, &all);
    if (GetCurrentEventTime() - began > 15) end();
    return noErr;
}

static void post(void)
{
    EventRef event;
    CreateEvent(NULL, 'Mine', 1, 0, 0, &event);
    PostEventToQueue(GetMainEventQueue(), event, kEventPriorityStandard);
    ReleaseEvent(event);
}

static OSStatus mine(EventHandlerCallRef next, EventRef event, void *data)
{
    if (++posted < 5000 && !ended) post();
    return noErr;
}

static OSStatus press(EventHandlerCallRef next, EventRef event, void *data)
{
    ++presses;
    return CallNextEventHandler(next, event);
}

@interface Clock : NSObject
@end
@implementation Clock
- (void)tick:(NSTimer *)timer
{
    ++ticks;
    if (GetCurrentEventTime() - began > 2) end();
}
@end

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    Rect at = {80, 40, 280, 340}, all = {0, 0, 200, 300};
    WindowRef window;
    EventTypeSpec draw[] = {{kEventClassWindow, kEventWindowUpdate}}, posts[] = {{'Mine', 1}}, mouse[] = {{kEventClassMouse, kEventMouseDown}};
    CreateNewWindow(kDocumentWindowClass, kWindowStandardDocumentAttributes | kWindowStandardHandlerAttribute, &at, &window);
    InstallWindowEventHandler(window, update, 1, draw, window, NULL);
    InstallWindowEventHandler(window, press, 1, mouse, NULL, NULL);
    InstallApplicationEventHandler(mine, 1, posts, NULL, NULL);
    ShowWindow(window);
    InvalWindowRect(window, &all);
    [NSTimer scheduledTimerWithTimeInterval:1 / 60.0 target:[[Clock alloc] init] selector:@selector(tick:) userInfo:nil repeats:YES];
    began = GetCurrentEventTime();
    post();
    [NSApp run];
    printf("ended by the timer %d, the timer came %d\n", GetCurrentEventTime() - began < 10, ticks > 30);
    printf("updates %d, posted events %d, clicks %d\n", updates > 30, posted > 30, presses);
    [pool drain];
    return 0;
}
