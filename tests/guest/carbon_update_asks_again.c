// sdk: 10.6
// framework: Carbon
/* A window that asks for its next picture while it draws one. Updates come after everything else, so timers and the mouse get their turn. */
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <unistd.h>

static int updates, ticks, presses;
static double began;

static OSStatus update(EventHandlerCallRef next, EventRef event, void *window)
{
    Rect all = {0, 0, 200, 300};
    ++updates;
    BeginUpdate(window);
    usleep(1000);
    EndUpdate(window);
    InvalWindowRect(window, &all);
    if (GetCurrentEventTime() - began > 15) QuitApplicationEventLoop();
    return noErr;
}

static OSStatus press(EventHandlerCallRef next, EventRef event, void *data)
{
    ++presses;
    return CallNextEventHandler(next, event);
}

static void tick(EventLoopTimerRef timer, void *data)
{
    ++ticks;
    if (GetCurrentEventTime() - began > 2) QuitApplicationEventLoop();
}

int main(void)
{
    Rect at = {80, 40, 280, 340}, all = {0, 0, 200, 300};
    WindowRef window;
    EventTypeSpec draw[] = {{kEventClassWindow, kEventWindowUpdate}}, mouse[] = {{kEventClassMouse, kEventMouseDown}};
    CreateNewWindow(kDocumentWindowClass, kWindowStandardDocumentAttributes | kWindowStandardHandlerAttribute, &at, &window);
    InstallWindowEventHandler(window, update, 1, draw, window, NULL);
    InstallWindowEventHandler(window, press, 1, mouse, NULL, NULL);
    ShowWindow(window);
    InvalWindowRect(window, &all);
    InstallEventLoopTimer(GetMainEventLoop(), 1 / 60.0, 1 / 60.0, NewEventLoopTimerUPP(tick), NULL, NULL);
    began = GetCurrentEventTime();
    RunApplicationEventLoop();
    printf("ended by the timer %d, the timer came %d\n", GetCurrentEventTime() - began < 10, ticks > 30);
    printf("updates %d, clicks %d\n", updates > 30, presses);
    return 0;
}
