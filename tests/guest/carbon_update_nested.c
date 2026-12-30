// sdk: 10.6
#include <Carbon/Carbon.h>
#include <stdio.h>

static WindowRef window;
static int draws;

static void visible(const char *what)
{
    RgnHandle vis = NewRgn();
    Rect b, port;
    GetPortVisibleRegion(GetWindowPort(window), vis);
    GetRegionBounds(vis, &b);
    GetPortBounds(GetWindowPort(window), &port);
    printf("%s: visible %d %d %d %d from the port's corner\n", what, b.left - port.left, b.top - port.top, b.right - port.left, b.bottom - port.top);
    DisposeRgn(vis);
}

static OSStatus draw(EventHandlerCallRef next, EventRef event, void *data)
{
    ++draws;
    visible("handler starts");
    BeginUpdate(window);
    visible("second update");
    RGBColor blue = {0, 0, 0xffff};
    RGBForeColor(&blue);
    SetOrigin(200, 100);
    Rect all = {100, 200, 300, 500};
    PaintRect(&all);
    EndUpdate(window);
    visible("second update over");
    SetOrigin(0, 0);
    return noErr;
}

static int blue_at(int h, int v)
{
    RGBColor c;
    SetPortWindowPort(window);
    GetCPixel(h, v, &c);
    return c.blue > 0xc000 && c.red < 0x4000;
}

static void update(const Rect *r)
{
    InvalWindowRect(window, r);
    EventRef event;
    EventTypeSpec kind = {kEventClassWindow, kEventWindowUpdate};
    if (ReceiveNextEvent(1, &kind, 1, true, &event) == noErr) {
        SendEventToEventTarget(event, GetEventDispatcherTarget());
        ReleaseEvent(event);
    }
}

int main(void)
{
    Rect bounds = {100, 100, 300, 400}, first = {10, 20, 50, 80}, second = {100, 150, 140, 250};
    CreateNewWindow(kDocumentWindowClass, kWindowStandardHandlerAttribute, &bounds, &window);
    ShowWindow(window);
    EventTypeSpec kind = {kEventClassWindow, kEventWindowUpdate};
    EventRef event;
    while (ReceiveNextEvent(1, &kind, 0.05, true, &event) == noErr) {
        SendEventToEventTarget(event, GetEventDispatcherTarget());
        ReleaseEvent(event);
    }
    EventTypeSpec content = {kEventClassWindow, kEventWindowDrawContent};
    InstallWindowEventHandler(window, NewEventHandlerUPP(draw), 1, &content, NULL, NULL);
    SetPortWindowPort(window);
    visible("before");
    update(&first);
    visible("after");
    printf("draws %d, inside %d, outside %d\n", draws, blue_at(30, 30), blue_at(200, 120));
    update(&second);
    visible("after another");
    printf("draws %d, inside %d, outside %d\n", draws, blue_at(200, 120), blue_at(290, 190));

    SetPortWindowPort(window);
    InvalWindowRect(window, &first);
    BeginUpdate(window);
    SetOrigin(40, 60);
    visible("moved during the update");
    EndUpdate(window);
    visible("restored");
    SetOrigin(0, 0);
    DisposeWindow(window);
    return 0;
}
