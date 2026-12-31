// sdk: 10.6
/* Blades of Avernum takes the items out of a dialog, gives it another size, and draws its content itself in the update that its
   filter gets, then calls DrawDialog. */
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <stdio.h>

static GWorldPtr tile, look;
static int updates, idle, draws;

static void pixel(const char *label, DialogRef d, short x, short y)
{
    Rect from = {y, x, (short)(y + 4), (short)(x + 4)}, to = {0, 0, 4, 4};
    RGBColor c = {1, 1, 1};
    GDHandle device;
    CGrafPtr port;
    GetGWorld(&port, &device);
    SetGWorld(look, NULL);
    CopyBits(GetPortBitMapForCopyBits(GetDialogPort(d)), GetPortBitMapForCopyBits(look), &from, &to, srcCopy, NULL);
    GetCPixel(1, 1, &c);
    SetGWorld(port, device);
    printf("  %s %s", label, c.red > 0x8000 && c.green > 0x8000 && c.blue > 0x8000 ? "light" : c.red > 0x8000 ? "red" : c.blue > 0x8000 ? "blue" : "dark");
}

static void draw(DialogRef d)
{
    Rect from = {0, 0, 32, 32}, to = {40, 140, 72, 172}, r = {100, 140, 132, 172}, v;
    RGBColor blue = {0, 0, 0xffff}, black = {0, 0, 0};
    RgnHandle visible = NewRgn();
    GetPortVisibleRegion(GetDialogPort(d), visible);
    GetRegionBounds(visible, &v);
    DisposeRgn(visible);
    printf("  items drawn before the update: %s\n", draws ? "yes" : "no");
    printf("  visible in the update %d %d %d %d\n", v.top, v.left, v.bottom, v.right);
    GrafPtr saved;
    GetPort(&saved);
    SetPort(GetWindowPort(GetDialogWindow(d)));
    CopyBits(GetPortBitMapForCopyBits(tile), GetPortBitMapForCopyBits(GetDialogPort(d)), &from, &to, srcCopy, NULL);
    RGBForeColor(&blue);
    PaintRect(&r);
    RGBForeColor(&black);
    SetPort(saved);
}

static pascal void user(DialogRef d, DialogItemIndex item) { ++draws; }

static pascal Boolean filter(DialogRef d, EventRecord *e, DialogItemIndex *hit)
{
    if (e->what == updateEvt && (WindowRef)(uintptr_t)e->message == GetDialogWindow(d)) {
        ++updates;
        BeginUpdate(GetDialogWindow(d));
        draw(d);
        EndUpdate(GetDialogWindow(d));
        DrawDialog(d);
        return false;
    }
    if (e->what == nullEvent && ++idle > 4) {
        *hit = 7;
        return true;
    }
    return false;
}

static void one(const char *what, int items, int keep, int visible, int modal)
{
    Rect bounds = {200, 200, 400, 500};
    Handle list = NewHandleClear(2 + (items ? items : 1) * 14);
    *(short *)*list = (short)(items - 1);
    for (int k = 0; k < items; ++k) {
        unsigned char *p = (unsigned char *)*list + 2 + k * 14;
        short rect[4] = {(short)(10 + 30 * k), 10, (short)(30 + 30 * k), 100};
        memcpy(p + 4, rect, 8);
        p[12] = kUserDialogItem;
    }
    updates = idle = draws = 0;
    printf("%s\n", what);
    DialogRef d = NewColorDialog(NULL, &bounds, "\p", visible, dBoxProc, (WindowRef)-1, false, 0, list);
    for (int k = 1; k <= items; ++k) {
        DialogItemType type;
        Handle h;
        Rect r;
        GetDialogItem(d, k, &type, &h, &r);
        SetDialogItem(d, k, type, (Handle)NewUserItemUPP(user), &r);
    }
    if (items > keep) ShortenDITL(d, items - keep);
    if (!visible) {
        SizeWindow(GetDialogWindow(d), 433, 229, false);
        ShowWindow(GetDialogWindow(d));
    }
    SetPort(GetDialogPort(d));
    BackColor(whiteColor);
    DialogItemIndex hit = 0;
    if (modal) ModalDialog(NewModalFilterUPP(filter), &hit);
    else {
        EventRecord e;
        for (int k = 0; k < 40 && idle < 4; ++k) {
            WaitNextEvent(everyEvent, &e, 1, NULL);
            filter(d, &e, &hit);
        }
    }
    printf("  %d updates, items drawn: %s\n", updates, draws ? "yes" : "no");
    pixel("copied", d, 150, 50);
    pixel("painted", d, 150, 110);
    pixel("between", d, 150, 90);
    printf("\n");
    DisposeDialog(d);
}

static int contents;

static pascal OSStatus draws_content(EventHandlerCallRef next, EventRef event, void *answer)
{
    ++contents;
    return (OSStatus)(long)answer;
}

static void window(const char *what, WindowAttributes attributes, int handler, OSStatus answer)
{
    Rect bounds = {200, 200, 400, 500};
    EventTypeSpec type = {kEventClassWindow, kEventWindowDrawContent};
    WindowRef w = NULL;
    EventRecord e;
    int n = 0, quiet = 0;
    contents = 0;
    CreateNewWindow(kDocumentWindowClass, attributes, &bounds, &w);
    if (handler) InstallWindowEventHandler(w, NewEventHandlerUPP(draws_content), 1, &type, (void *)(long)answer, NULL);
    ShowWindow(w);
    int before = contents;
    for (int k = 0; k < 40 && quiet < 4; ++k) {
        WaitNextEvent(everyEvent, &e, 1, NULL);
        if (e.what == nullEvent) ++quiet;
        if (e.what != updateEvt || (WindowRef)(uintptr_t)e.message != w) continue;
        ++n;
        BeginUpdate(w);
        EndUpdate(w);
    }
    printf("%s\n  asked to draw: %d before it was shown, %d after; update events %d\n", what, before, contents - before, n);
    DisposeWindow(w);
}

static int asked[3];

static pascal OSStatus watches(EventHandlerCallRef next, EventRef event, void *data)
{
    ++asked[GetEventKind(event)];
    return eventNotHandledErr;
}

static pascal void stops(EventLoopTimerRef timer, void *data) { QuitApplicationEventLoop(); }

static void looped(const char *what, int kind)
{
    Rect bounds = {200, 200, 400, 500};
    EventTypeSpec types[2] = {{kEventClassWindow, kEventWindowUpdate}, {kEventClassWindow, kEventWindowDrawContent}};
    Handle list = NewHandleClear(16);
    short rect[4] = {10, 10, 30, 100};
    memcpy((unsigned char *)*list + 6, rect, 8);
    ((unsigned char *)*list)[14] = kUserDialogItem;
    draws = 0;
    asked[1] = asked[2] = 0;
    DialogRef d = NewColorDialog(NULL, &bounds, "\p", false, dBoxProc, (WindowRef)-1, false, 0, list);
    Rect r;
    DialogItemType type;
    Handle h;
    GetDialogItem(d, 1, &type, &h, &r);
    SetDialogItem(d, 1, type, (Handle)NewUserItemUPP(user), &r);
    if (kind == 1) InstallWindowEventHandler(GetDialogWindow(d), NewEventHandlerUPP(watches), 2, types, NULL, NULL);
    if (kind == 2) InstallStandardEventHandler(GetWindowEventTarget(GetDialogWindow(d)));
    ShowWindow(GetDialogWindow(d));
    int before = draws;
    EventLoopTimerRef timer;
    InstallEventLoopTimer(GetMainEventLoop(), 0.5, 0, NewEventLoopTimerUPP(stops), NULL, &timer);
    RunApplicationEventLoop();
    printf("%s\n  item drawn before %s, after %s", what, before ? "yes" : "no", draws > before ? "yes" : "no");
    if (kind == 1) printf(", asked for an update %d, to draw %d", asked[1], asked[2]);
    printf("\n");
    DisposeDialog(d);
}

int main(void)
{
    Rect small = {0, 0, 32, 32};
    RGBColor red = {0xffff, 0, 0};
    GDHandle device;
    CGrafPtr port;
    setvbuf(stdout, NULL, _IONBF, 0);
    InitCursor();
    NewGWorld(&tile, 32, &small, NULL, NULL, 0);
    GetGWorld(&port, &device);
    NewGWorld(&look, 32, &small, NULL, NULL, 0);
    SetGWorld(tile, NULL);
    RGBForeColor(&red);
    PaintRect(&small);
    SetGWorld(port, device);
    one("items taken out, shown later, ModalDialog", 2, 0, false, 1);
    one("two items, shown later, ModalDialog", 2, 2, false, 1);
    one("made visible, ModalDialog", 2, 2, true, 1);
    one("two items, shown later, WaitNextEvent", 2, 2, false, 0);
    one("made visible, WaitNextEvent", 2, 2, true, 0);
    window("window", kWindowCloseBoxAttribute, 0, 0);
    window("window that draws its content", kWindowCloseBoxAttribute, 1, noErr);
    window("window that looks on", kWindowCloseBoxAttribute, 1, eventNotHandledErr);
    window("standard window", kWindowCloseBoxAttribute | kWindowStandardHandlerAttribute, 0, 0);
    window("standard window that draws its content", kWindowCloseBoxAttribute | kWindowStandardHandlerAttribute, 1, noErr);
    window("standard window that looks on", kWindowCloseBoxAttribute | kWindowStandardHandlerAttribute, 1, eventNotHandledErr);
    looped("dialog in RunApplicationEventLoop", 0);
    looped("the same with a handler that looks on", 1);
    looped("the same with the standard handler", 2);
    return 0;
}
