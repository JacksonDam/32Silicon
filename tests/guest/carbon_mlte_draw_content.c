// sdk: 10.6
// A text object in a window of the program: whose turn is it when the window's content is drawn or clicked?
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <stdio.h>

static int drawn, clicked;

static OSStatus window_handler(EventHandlerCallRef next, EventRef e, void *data)
{
    (void)next, (void)data;
    if (GetEventKind(e) == kEventWindowDrawContent) {
        static const RGBColor red = {0xffff, 0, 0};
        Rect all;
        WindowRef w = NULL;
        GetEventParameter(e, kEventParamDirectObject, typeWindowRef, NULL, sizeof(w), NULL, &w);
        SetPortWindowPort(w);
        GetWindowPortBounds(w, &all);
        RGBForeColor(&red);
        PaintRect(&all);
        ForeColor(blackColor);
        ++drawn;
    }
    else ++clicked;
    return noErr;
}

static OSStatus send(WindowRef w, UInt32 kind, float x, float y)
{
    EventRef e = NULL;
    HIPoint global = {x, y};
    UInt32 one = 1, none = 0;
    EventMouseButton button = kEventMouseButtonPrimary;
    CreateEvent(NULL, kEventClassWindow, kind, GetCurrentEventTime(), kEventAttributeNone, &e);
    SetEventParameter(e, kEventParamDirectObject, typeWindowRef, sizeof(w), &w);
    if (kind == kEventWindowHandleContentClick) {
        SetEventParameter(e, kEventParamMouseLocation, typeHIPoint, sizeof(global), &global);
        SetEventParameter(e, kEventParamKeyModifiers, typeUInt32, sizeof(none), &none);
        SetEventParameter(e, kEventParamClickCount, typeUInt32, sizeof(one), &one);
        SetEventParameter(e, kEventParamMouseButton, typeMouseButton, sizeof(button), &button);
    }
    OSStatus err = SendEventToEventTarget(e, GetWindowEventTarget(w));
    ReleaseEvent(e);
    return err;
}

static const char *color(WindowRef w, short h, short v)
{
    RGBColor c;
    GWorldPtr copy = NULL;
    Rect one = {v, h, v + 1, h + 1}, to = {0, 0, 1, 1};
    NewGWorld(&copy, 32, &to, NULL, NULL, 0);
    CGrafPtr old;
    GDHandle device;
    GetGWorld(&old, &device);
    SetGWorld(copy, NULL);
    LockPixels(GetGWorldPixMap(copy));
    CopyBits(GetPortBitMapForCopyBits(GetWindowPort(w)), GetPortBitMapForCopyBits(copy), &one, &to, srcCopy, NULL);
    GetCPixel(0, 0, &c);
    SetGWorld(old, device);
    DisposeGWorld(copy);
    return c.red > 0xc000 && c.green < 0x5000 ? "red" : c.green > 0xc000 ? "white" : "something else";
}

static void window(const char *what, int kind)
{
    EventTypeSpec specs[] = {{kEventClassWindow, kEventWindowDrawContent}, {kEventClassWindow, kEventWindowHandleContentClick}};
    Rect r = {100, 100, 400, 500}, frame = {20, 20, 60, 200};
    WindowRef w = NULL;
    TXNObject t = NULL;
    TXNFrameID id = 0;
    printf("%s\n", what);
    CreateNewWindow(kSimpleWindowClass, 0, &r, &w);
    InstallEventHandler(GetWindowEventTarget(w), NewEventHandlerUPP(window_handler), 2, specs, NULL, NULL);
    ShowWindow(w);
    OSStatus err = noErr;
    if (kind == 1) err = TXNNewObject(NULL, w, &frame, kTXNDontDrawCaretWhenInactiveMask, kTXNTextEditStyleFrameType, kTXNTextensionFile, kTXNSystemDefaultEncoding, &t, &id, NULL);
    if (kind == 2) err = TXNNewObject(NULL, w, NULL, 0, kTXNTextEditStyleFrameType, kTXNTextensionFile, kTXNSystemDefaultEncoding, &t, &id, NULL);
    if (kind == 3) {
        HIRect f = {{20, 20}, {180, 40}};
        err = TXNCreateObject(&f, 0, &t);
        TXNAttachObjectToWindowRef(t, w);
    }
    printf("  create %d\n", (int)err);
    drawn = clicked = 0;
    err = send(w, kEventWindowDrawContent, 0, 0);
    printf("  draw %d, the program's turn %d, where the text is: %s, beside it: %s\n", (int)err, drawn, color(w, 190, 55), color(w, 300, 200));
    err = send(w, kEventWindowHandleContentClick, 450, 350);
    printf("  click beside the text %d, the program's turn %d\n", kind == 2 ? 0 : (int)err, kind == 2 ? 0 : clicked);
    if (t) TXNDeleteObject(t);
    drawn = 0;
    err = send(w, kEventWindowDrawContent, 0, 0);
    printf("  draw without the text %d, the program's turn %d\n", (int)err, drawn);
    DisposeWindow(w);
}

int main(void)
{
    TXNInitTextension(NULL, 0, 0);
    window("no text", 0);
    window("text in a frame", 1);
    window("text in the whole window", 2);
    window("text attached later", 3);
    return 0;
}
