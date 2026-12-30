// sdk: 10.6
// framework: Carbon
/* A program that draws in an event which it posts again each time still hears the mouse and its window's updates. */
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <unistd.h>

static int renders, timers, presses, updates;
static EventTime start;
static WindowRef window;

static void post(void)
{
    EventRef event;
    CreateEvent(NULL, 'Rend', 1, 0, 0, &event);
    PostEventToQueue(GetMainEventQueue(), event, kEventPriorityLow);
    ReleaseEvent(event);
}

static OSStatus render(EventHandlerCallRef next, EventRef event, void *data)
{
    Rect part = {0, 0, 50, 50};
    usleep(5000);
    if (++renders % 20 == 0) InvalWindowRect(window, &part);
    if (GetCurrentEventTime() - start > 3) QuitApplicationEventLoop();
    else post();
    return noErr;
}

static OSStatus press(EventHandlerCallRef next, EventRef event, void *data)
{
    ++presses;
    return noErr;
}

static OSStatus update(EventHandlerCallRef next, EventRef event, void *data)
{
    ++updates;
    BeginUpdate(window);
    EndUpdate(window);
    return noErr;
}

static void tick(EventLoopTimerRef timer, void *data) { ++timers; }

int main(void)
{
    Rect at = {80, 40, 280, 340};
    EventTypeSpec mine[] = {{'Rend', 1}}, mouse[] = {{kEventClassMouse, kEventMouseDown}}, draw[] = {{kEventClassWindow, kEventWindowUpdate}};
    CreateNewWindow(kDocumentWindowClass, kWindowStandardDocumentAttributes | kWindowStandardHandlerAttribute, &at, &window);
    InstallApplicationEventHandler(render, 1, mine, NULL, NULL);
    InstallApplicationEventHandler(press, 1, mouse, NULL, NULL);
    InstallWindowEventHandler(window, update, 1, draw, NULL, NULL);
    ShowWindow(window);
    InstallEventLoopTimer(GetMainEventLoop(), 0.05, 0.1, NewEventLoopTimerUPP(tick), NULL, NULL);
    start = GetCurrentEventTime();
    post();
    RunApplicationEventLoop();
    printf("drew %s, mouse downs %d, updates %s, timers %s\n", renders > 20 ? "often" : "seldom", presses,
           updates >= renders / 20 - 1 && updates ? "came" : "were lost", timers > 10 ? "ran" : "did not run");
    return 0;
}
