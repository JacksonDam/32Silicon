// sdk: 10.6
// A program that reads the event queue itself and also has a handler is told once that it was hidden or shown.
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <stdio.h>

static int queued[2], handled[2];

static OSStatus told(EventHandlerCallRef next, EventRef event, void *context)
{
    ++handled[GetEventKind(event) == kEventAppShown];
    return eventNotHandledErr;
}

static void pump(const char *what)
{
    EventRef event;
    while (ReceiveNextEvent(0, NULL, 0.2, true, &event) == noErr) {
        if (GetEventClass(event) == kEventClassApplication) {
            if (GetEventKind(event) == kEventAppHidden) ++queued[0];
            if (GetEventKind(event) == kEventAppShown) ++queued[1];
        }
        SendEventToEventTarget(event, GetEventDispatcherTarget());
        ReleaseEvent(event);
    }
    printf("%s: hidden %d in the queue, %d handled; shown %d in the queue, %d handled\n", what, queued[0], handled[0], queued[1], handled[1]);
    queued[0] = queued[1] = handled[0] = handled[1] = 0;
}

int main(int argc, char **argv)
{
    static const EventTypeSpec types[] = {{kEventClassApplication, kEventAppHidden}, {kEventClassApplication, kEventAppShown}};
    ProcessSerialNumber mine = {0, kCurrentProcess};
    pump("start");
    InstallApplicationEventHandler(NewEventHandlerUPP(told), 2, types, NULL, NULL);
    for (int k = 0; k < 2; ++k) {
        ShowHideProcess(&mine, false);
        pump("hide");
        ShowHideProcess(&mine, true);
        pump("show");
    }
    return 0;
}
