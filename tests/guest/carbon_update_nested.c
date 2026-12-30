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
    if (EmptyRgn(vis)) printf("%s: nothing visible\n", what);
    else printf("%s: visible %d %d %d %d from the port's corner\n", what, b.left - port.left, b.top - port.top, b.right - port.left, b.bottom - port.top);
    DisposeRgn(vis);
}

static OSStatus draw(EventHandlerCallRef next, EventRef event, void *data)
{
    ++draws;
    visible("handler starts");
    BeginUpdate(window);
    visible("second update");
    Rect port = {0, 0, 200, 300};
    RGBColor blue = {0, 0, 0xffff};
    RGBForeColor(&blue);
    SetOrigin(200, 100);
    Rect all = {100, 200, 300, 500};
    PaintRect(&all);
    EndUpdate(window);
    visible("second update over");
    SetOrigin(0, 0);
    if (draws == 2) PaintRect(&port);
    return noErr;
}

static int dark(int left, int top, int right, int bottom, int blue)
{
    Rect all = {0, 0, 200, 500};
    GWorldPtr world, port;
    GDHandle device;
    NewGWorld(&world, 32, &all, NULL, NULL, 0);
    GetGWorld(&port, &device);
    SetGWorld(world, NULL);
    ForeColor(blackColor);
    BackColor(whiteColor);
    EraseRect(&all);
    PixMapHandle pm = GetGWorldPixMap(world);
    LockPixels(pm);
    CopyBits(GetPortBitMapForCopyBits(GetWindowPort(window)), (const BitMap *)*pm, &all, &all, srcCopy, NULL);
    int n = 0;
    for (int y = top; y < bottom; ++y)
        for (int x = left; x < right; ++x) {
            const UInt8 *p = (const UInt8 *)GetPixBaseAddr(pm) + y * GetPixRowBytes(pm) + x * 4;
            int r = *(const UInt32 *)p >> 16 & 255, b = *(const UInt32 *)p & 255;
            n += r < 128 && (!blue || b > 128);
        }
    UnlockPixels(pm);
    SetGWorld(port, device);
    DisposeGWorld(world);
    return n;
}

static int blue_at(int h, int v) { return dark(h, v, h + 1, v + 1, 1); }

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
    BeginUpdate(window);
    InvalWindowRect(window, &second);
    visible("nothing to update");
    BeginUpdate(window);
    visible("more in a second update");
    EndUpdate(window);
    visible("one over");
    EndUpdate(window);
    visible("both over");
    EndUpdate(window);
    visible("one too many");
    SetOrigin(0, 0);
    DisposeWindow(window);
    return 0;
}
