// sdk: 10.6
// framework: Carbon
/* A program that waits rests, also when a window has an update that this wait does not take. */
#include <Carbon/Carbon.h>
#include <stdio.h>

static WindowRef window;
static int passes, updates, nested;
static const Rect part = {10, 10, 60, 60};

static void pass(CFRunLoopObserverRef observer, CFRunLoopActivity activity, void *info) { ++passes; }

static void begin(void)
{
    InvalWindowRect(window, &part);
    passes = 0;
}

static const char *rested(void) { return passes < 100 ? "rests" : "goes round and round"; }

static void drain(void)
{
    EventRef event;
    while (ReceiveNextEvent(0, NULL, 0.1, true, &event) == noErr) {
        SendEventToEventTarget(event, GetEventDispatcherTarget());
        ReleaseEvent(event);
    }
}

static OSStatus update(EventHandlerCallRef next, EventRef event, void *data)
{
    ++updates;
    BeginUpdate(window);
    EndUpdate(window);
    return noErr;
}

static void ask(EventLoopTimerRef timer, void *data) { InvalWindowRect(window, &part); }

static void leave(EventLoopTimerRef timer, void *data) { QuitApplicationEventLoop(); }

static void wait_inside(EventLoopTimerRef timer, void *data)
{
    int before = updates;
    begin();
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.5, false);
    printf("a run loop in a timer %s, %d updates in it\n", rested(), updates - before);
    nested = updates;
    InstallEventLoopTimer(GetMainEventLoop(), 0.3, 0, NewEventLoopTimerUPP(leave), NULL, NULL);
}

static const char *kind(OSStatus status, EventRef event)
{
    if (status == eventLoopTimedOutErr) return "nothing";
    return status == noErr && GetEventClass(event) == kEventClassWindow && GetEventKind(event) == kEventWindowUpdate ? "the update" : "something else";
}

int main(void)
{
    Rect at = {80, 40, 280, 340};
    EventRef event = NULL, same = NULL;
    EventRecord record;
    EventTypeSpec draw[] = {{kEventClassWindow, kEventWindowUpdate}}, mouse[] = {{kEventClassMouse, kEventMouseDown}};
    Point point;
    MouseTrackingResult result;
    CreateNewWindow(kDocumentWindowClass, kWindowStandardDocumentAttributes | kWindowStandardHandlerAttribute, &at, &window);
    InstallWindowEventHandler(window, update, 1, draw, NULL, NULL);
    ShowWindow(window);
    drain();
    CFRunLoopAddObserver(CFRunLoopGetMain(), CFRunLoopObserverCreate(NULL, kCFRunLoopBeforeWaiting, true, 0, pass, NULL), kCFRunLoopCommonModes);

    begin();
    RunCurrentEventLoop(0.5);
    printf("RunCurrentEventLoop %s\n", rested());
    begin();
    TrackMouseLocationWithOptions(NULL, 0, 0.5, &point, NULL, &result);
    printf("TrackMouseLocationWithOptions %s\n", rested());
    begin();
    OSStatus status = ReceiveNextEvent(1, mouse, 0.5, true, &event);
    printf("ReceiveNextEvent for the mouse %s, gets %s\n", rested(), kind(status, event));
    begin();
    WaitNextEvent(mDownMask, &record, 30, NULL);
    printf("WaitNextEvent for the mouse %s\n", rested());
    drain();

    begin();
    status = ReceiveNextEvent(0, NULL, 0.5, false, &event);
    printf("ReceiveNextEvent that leaves the event %s, gets %s\n", rested(), kind(status, event));
    status = ReceiveNextEvent(0, NULL, 0, true, &same);
    printf("the next one gets %s\n", status == noErr && same == event ? "the same" : kind(status, same));
    if (same) ReleaseEvent(same);
    BeginUpdate(window);
    EndUpdate(window);
    drain();
    InstallEventLoopTimer(GetMainEventLoop(), 0.1, 0, NewEventLoopTimerUPP(ask), NULL, NULL);
    status = ReceiveNextEvent(0, NULL, 10, false, &event);
    printf("asked by a timer, it gets %s\n", kind(status, event));
    drain();

    InstallEventLoopTimer(GetMainEventLoop(), 0.1, 0, NewEventLoopTimerUPP(wait_inside), NULL, NULL);
    RunApplicationEventLoop();
    printf("%d after it\n", updates - nested);
    return 0;
}
