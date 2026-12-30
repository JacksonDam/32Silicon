// sdk: 10.6
// A program that is in front before its event loop runs is still told once that it was opened.
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <stdio.h>

static int opened, active;

static OSErr open_application(const AppleEvent *event, AppleEvent *reply, long refcon)
{
    printf("opened, refcon %ld\n", refcon);
    ++opened;
    return noErr;
}

static OSStatus activated(EventHandlerCallRef next, EventRef event, void *context)
{
    ++active;
    return eventNotHandledErr;
}

static void enough(EventLoopTimerRef timer, void *context)
{
    QuitApplicationEventLoop();
}

int main(int argc, char **argv)
{
    AEInstallEventHandler(kCoreEventClass, kAEOpenApplication, NewAEEventHandlerUPP(open_application), 7, false);
    EventTypeSpec type = {kEventClassApplication, kEventAppActivated};
    InstallApplicationEventHandler(NewEventHandlerUPP(activated), 1, &type, NULL, NULL);
    /* the activation comes while the program is still starting, as it does when a message is shown first */
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 1, false);
    for (int k = 0; k < 2; ++k) {
        InstallEventLoopTimer(GetMainEventLoop(), 0.3, 0, NewEventLoopTimerUPP(enough), NULL, NULL);
        RunApplicationEventLoop();
        printf("loop %d: opened %d, active %d\n", k, opened, active > 0);
    }
    return 0;
}
