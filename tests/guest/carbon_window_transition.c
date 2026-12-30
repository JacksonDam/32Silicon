#include <Carbon/Carbon.h>
#include <stdio.h>

static const char *name(UInt32 action)
{
    static const char *names[] = {"?", "show", "hide", "move", "resize"};
    return names[action <= 4 ? action : 0];
}

static OSStatus handler(EventHandlerCallRef next, EventRef event, void *data)
{
    WindowRef window = NULL;
    WindowTransitionAction action = 0;
    WindowTransitionEffect effect = 0;
    void *user = (void *)1;
    int started = GetEventKind(event) == kEventWindowTransitionStarted;
    GetEventParameter(event, kEventParamDirectObject, typeWindowRef, NULL, sizeof(window), NULL, &window);
    OSStatus a = GetEventParameter(event, kEventParamWindowTransitionAction, typeWindowTransitionAction, NULL, sizeof(action), NULL, &action);
    OSStatus e = GetEventParameter(event, kEventParamWindowTransitionEffect, typeWindowTransitionEffect, NULL, sizeof(effect), NULL, &effect);
    OSStatus u = GetEventParameter(event, kEventParamUserData, typeVoidPtr, NULL, sizeof(user), NULL, &user);
    printf("  %s: action %d %s, effect %d %d, user data %d %d, visible %d\n", started ? "started" : "completed",
           (int)a, name(action), (int)e, (int)effect, (int)u, (int)(size_t)user, IsWindowVisible(window));
    if (!started && action == kWindowHideTransitionAction) ReleaseWindow(window);
    return eventNotHandledErr;
}

static void stop(EventLoopTimerRef timer, void *data) { QuitApplicationEventLoop(); }

int main(void)
{
    Rect r = {100, 100, 300, 400};
    EventTypeSpec types[] = {{kEventClassWindow, kEventWindowTransitionStarted}, {kEventClassWindow, kEventWindowTransitionCompleted}};
    WindowRef first = NULL, second = NULL;
    CreateNewWindow(kDocumentWindowClass, kWindowStandardDocumentAttributes | kWindowStandardHandlerAttribute, &r, &first);
    CreateNewWindow(kDocumentWindowClass, kWindowStandardDocumentAttributes | kWindowStandardHandlerAttribute, &r, &second);
    InstallWindowEventHandler(first, handler, 2, types, NULL, NULL);
    InstallWindowEventHandler(second, handler, 2, types, NULL, NULL);
    TransitionWindowOptions options = {0, 0.01, NULL, (void *)77};
    printf("show the first\n");
    TransitionWindow(first, kWindowZoomTransitionEffect, kWindowShowTransitionAction, NULL);
    printf("hide the first, later\n");
    TransitionWindowWithOptions(first, kWindowFadeTransitionEffect, kWindowHideTransitionAction, NULL, true, &options);
    printf("show the second, later\n");
    TransitionWindowWithOptions(second, kWindowFadeTransitionEffect, kWindowShowTransitionAction, NULL, true, &options);
    InstallEventLoopTimer(GetMainEventLoop(), 1.5, 0, stop, NULL, NULL);
    RunApplicationEventLoop();
    printf("first %d, second %d\n", IsValidWindowPtr(first), IsValidWindowPtr(second));
    return 0;
}
