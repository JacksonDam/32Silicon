// sdk: 10.6
// Windows of a group that moves together, placed from the event that says another of them is about to change
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <stdio.h>

static WindowRef a, b;
static WindowGroupRef group;
static WindowGroupAttributes attributes;
static int how;

static void together(int on)
{
    WindowGroupAttributes which = on == 2 ? attributes : kWindowGroupAttrMoveTogether;
    ChangeWindowGroupAttributes(group, on ? which : 0, on ? 0 : which);
}

static void set(WindowRef w, int x, int y, int width, int height)
{
    Rect r = {y, x, y + height, x + width};
    SetWindowBounds(w, kWindowContentRgn, &r);
}

static void where(const char *when)
{
    Rect p, q;
    Point at = {0, 0};
    GetWindowBounds(a, kWindowContentRgn, &p);
    GetWindowBounds(b, kWindowContentRgn, &q);
    SetPortWindowPort(b);
    LocalToGlobal(&at);
    printf("  %-22s a %d,%d %dx%d  b %d,%d %dx%d, truly %d,%d\n", when, p.left, p.top, p.right - p.left, p.bottom - p.top, q.left, q.top,
           q.right - q.left, q.bottom - q.top, at.h, at.v);
}

static OSStatus heard(EventHandlerCallRef next, EventRef e, void *data)
{
    WindowRef w = NULL;
    UInt32 told = 0;
    Rect now = {0};
    if (!how) return eventNotHandledErr;
    GetEventParameter(e, kEventParamDirectObject, typeWindowRef, NULL, sizeof(w), NULL, &w);
    GetEventParameter(e, kEventParamAttributes, typeUInt32, NULL, sizeof(told), NULL, &told);
    GetEventParameter(e, kEventParamCurrentBounds, typeQDRectangle, NULL, sizeof(now), NULL, &now);
    int changing = GetEventKind(e) == kEventWindowBoundsChanging;
    if (w == b) {
        if (!changing) printf("  b changed %x to %d,%d\n", (unsigned)told & 0x1f, now.left, now.top);
        return eventNotHandledErr;
    }
    if (changing && how == 2) set(b, 150, 300, 260, 80);
    if (changing && how >= 3 && how <= 6) together(0);
    if (changing && how == 3) set(b, 150, 300, 260, 80);
    if (changing && how == 4) set(b, 200, 320, 200, 80);
    if (changing && how >= 3 && how <= 5) together(1);
    if (changing && how == 7) together(1);
    if (!changing && how == 8) together(0), set(b, 150, 300, 260, 80), together(1);
    return eventNotHandledErr;
}

static void attempt(const char *what, int k)
{
    how = 0;
    together(0);
    set(a, 200, 200, 200, 100);
    set(b, 200, 320, 200, 80);
    RunCurrentEventLoop(0.2);
    if (k != 7) together(1);
    printf("%s\n", what);
    how = k;
    set(a, 100, 150, 300, 110);
    where("at once");
    RunCurrentEventLoop(0.25);
    where("after the event loop");
}

static void try_all(const char *what, WindowClass class, WindowAttributes kind, WindowGroupAttributes more)
{
    static const EventTypeSpec types[] = {{kEventClassWindow, kEventWindowBoundsChanging}, {kEventClassWindow, kEventWindowBoundsChanged}};
    Rect r = {200, 200, 300, 400}, s = {320, 200, 400, 400};
    printf("== %s\n", what);
    attributes = more;
    CreateWindowGroup(more, &group);
    SetWindowGroupParent(group, GetWindowGroupOfClass(kDocumentWindowClass));
    CreateNewWindow(class, kind, &r, &a);
    CreateNewWindow(class, kind, &s, &b);
    SetWindowGroup(a, group);
    SetWindowGroup(b, group);
    ShowWindow(a);
    ShowWindow(b);
    InstallWindowEventHandler(a, heard, 2, types, NULL, NULL);
    InstallWindowEventHandler(b, heard, 2, types, NULL, NULL);
    attempt("nothing done", 1);
    attempt("b set", 2);
    attempt("b set, not together meanwhile", 3);
    attempt("b set to where it is, not together meanwhile", 4);
    attempt("not together for a moment", 5);
    attempt("no longer together", 6);
    attempt("together from then on", 7);
    attempt("b set from the event after, not together meanwhile", 8);
    DisposeWindow(a);
    DisposeWindow(b);
}

int main(void)
{
    try_all("without a frame", kSimpleWindowClass, 0, 0);
    try_all("compositing", kSimpleWindowClass, kWindowCompositingAttribute, 0);
    try_all("compositing, a group with more in common", kSimpleWindowClass, kWindowCompositingAttribute,
            kWindowGroupAttrLayerTogether | kWindowGroupAttrSharedActivation | kWindowGroupAttrHideOnCollapse | kWindowGroupAttrFixedLevel);
    try_all("with a frame", kDocumentWindowClass, 0, 0);
    return 0;
}
