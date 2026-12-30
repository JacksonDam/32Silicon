// sdk: 10.6
#include <Carbon/Carbon.h>
#include <QuickTime/QuickTime.h>
#include <stdio.h>

static void tell(const char *what, OSErr err, short w, short h)
{
    CGDirectDisplayID d = CGMainDisplayID();
    Rect r = (*GetMainDevice())->gdRect;
    printf("%s: err %d, %dx%d", what, err, w, h);
    if (CGDisplayPixelsWide(d) > 1100) printf(", desktop\n");
    else printf(", display %dx%d, device %dx%d\n", (int)CGDisplayPixelsWide(d), (int)CGDisplayPixelsHigh(d), r.right, r.bottom);
}

static void bounds(const char *what, WindowRef window)
{
    Rect r = {-1, -1, -1, -1};
    GetWindowBounds(window, kWindowContentRgn, &r);
    printf("%s: %d,%d %dx%d\n", what, r.left, r.top, r.right - r.left, r.bottom - r.top);
}

int main(void)
{
    EnterMovies();
    WindowRef game;
    Rect r = {100, 100, 700, 900};
    CreateNewWindow(kDocumentWindowClass, kWindowStandardHandlerAttribute, &r, &game);
    ShowWindow(game);

    Ptr state = NULL;
    short w = 800, h = 600;
    OSErr err = BeginFullScreen(&state, NULL, &w, &h, NULL, NULL, fullScreenPreflightSize);
    tell("preflight", err, w, h);
    err = BeginFullScreen(&state, NULL, &w, &h, NULL, NULL, 0);
    tell("begin", err, w, h);
    MoveWindow(game, 0, 0, true);
    SelectWindow(game);
    bounds("moved", game);
    HideWindow(game);
    ShowWindow(game);
    bounds("shown again", game);
    tell("end", EndFullScreen(state, 0), w, h);

    WindowRef full = NULL;
    w = 700, h = 500;
    err = BeginFullScreen(&state, GetMainDevice(), &w, &h, &full, NULL, fullScreenHideCursor | fullScreenCaptureDisplay);
    tell("not a mode", err, w, h);
    bounds("window", full);
    printf("visible %d\n", IsWindowVisible(full));
    printf("captured %d\n", (int)CGDisplayIsCaptured(CGMainDisplayID()));
    tell("end", EndFullScreen(state, 0), w, h);
    printf("captured %d\n", (int)CGDisplayIsCaptured(CGMainDisplayID()));

    w = 640, h = 480;
    err = BeginFullScreen(&state, NULL, &w, &h, NULL, NULL, fullScreenDontSwitchMonitorResolution);
    tell("no switch", err, w, h);
    EndFullScreen(state, 0);
    w = 640, h = 480;
    err = BeginFullScreen(&state, NULL, &w, &h, NULL, NULL, fullScreenAllowEvents);
    printf("events: err %d, the display's size %d\n", err, w == (short)CGDisplayPixelsWide(CGMainDisplayID()) && h == (short)CGDisplayPixelsHigh(CGMainDisplayID()));
    EndFullScreen(state, 0);
    return 0;
}
