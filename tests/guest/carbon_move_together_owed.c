// sdk: 10.6
// A window that still has to follow another of its group and is moved or sized by the program before that
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <stdio.h>

static WindowRef a, b;
static int telling;

static void show(const char *what, const Rect *r) { printf(" %s %d,%d %dx%d", what, r->left, r->top, r->right - r->left, r->bottom - r->top); }

static void where(const char *when)
{
    Rect p, q;
    GetWindowBounds(a, kWindowContentRgn, &p);
    GetWindowBounds(b, kWindowContentRgn, &q);
    printf("  %-22s", when);
    show("a", &p);
    show(" b", &q);
    Point at = {0, 0};
    SetPortWindowPort(b);
    LocalToGlobal(&at);
    Rect region;
    RgnHandle rgn = NewRgn();
    GetWindowRegion(b, kWindowContentRgn, rgn);
    GetRegionBounds(rgn, &region);
    DisposeRgn(rgn);
    printf("  port %d,%d region %d,%d\n", at.h, at.v, region.left, region.top);
}

static OSStatus heard(EventHandlerCallRef next, EventRef e, void *data)
{
    WindowRef w = NULL;
    UInt32 attributes = 0;
    Rect before = {0}, now = {0};
    if (!telling) return eventNotHandledErr;
    GetEventParameter(e, kEventParamDirectObject, typeWindowRef, NULL, sizeof(w), NULL, &w);
    GetEventParameter(e, kEventParamAttributes, typeUInt32, NULL, sizeof(attributes), NULL, &attributes);
    GetEventParameter(e, kEventParamPreviousBounds, typeQDRectangle, NULL, sizeof(before), NULL, &before);
    GetEventParameter(e, kEventParamCurrentBounds, typeQDRectangle, NULL, sizeof(now), NULL, &now);
    printf("  %s %s %x", w == a ? "a" : "b", GetEventKind(e) == kEventWindowBoundsChanging ? "changing" : "changed", (unsigned)attributes & 0x1f);
    show("from", &before);
    show("to", &now);
    printf("\n");
    return eventNotHandledErr;
}

static void set(WindowRef w, int x, int y, int width, int height)
{
    Rect r = {y, x, y + height, x + width};
    SetWindowBounds(w, kWindowContentRgn, &r);
}

static void attempt(const char *what, int how)
{
    WindowGroupRef g = GetWindowGroup(a);
    telling = 0;
    ChangeWindowGroupAttributes(g, 0, kWindowGroupAttrMoveTogether);
    set(a, 200, 200, 200, 100);
    set(b, 200, 320, 200, 80);
    RunCurrentEventLoop(0.2);
    ChangeWindowGroupAttributes(g, kWindowGroupAttrMoveTogether, 0);
    printf("%s\n", what);
    set(a, 100, 150, 200, 100);
    telling = 1;
    switch (how) {
    case 1: set(b, 200, 320, 200, 80); break;
    case 2: set(b, 100, 270, 200, 80); break;
    case 3: set(b, 300, 400, 200, 80); break;
    case 4: SizeWindow(b, 250, 90, false); break;
    case 5: MoveWindow(b, 200, 320, false); break;
    case 6: MoveWindow(b, 300, 400, false); break;
    case 7: set(a, 90, 140, 200, 100); break;
    case 8: HideWindow(b); ShowWindow(b); break;
    case 9: SelectWindow(b); break;
    case 10: BringToFront(b); break;
    }
    where("at once");
    RunCurrentEventLoop(0.25);
    where("after the event loop");
}

int main(void)
{
    static const EventTypeSpec types[] = {{kEventClassWindow, kEventWindowBoundsChanging}, {kEventClassWindow, kEventWindowBoundsChanged}};
    for (int framed = 0; framed < 2; ++framed) {
        Rect r = {200, 200, 300, 400}, s = {320, 200, 400, 400};
        WindowGroupRef g;
        printf("== %s\n", framed ? "with a frame" : "without a frame");
        CreateWindowGroup(0, &g);
        SetWindowGroupParent(g, GetWindowGroupOfClass(kDocumentWindowClass));
        CreateNewWindow(framed ? kDocumentWindowClass : kSimpleWindowClass, 0, &r, &a);
        CreateNewWindow(framed ? kDocumentWindowClass : kSimpleWindowClass, 0, &s, &b);
        SetWindowGroup(a, g);
        SetWindowGroup(b, g);
        ShowWindow(a);
        ShowWindow(b);
        InstallWindowEventHandler(a, heard, 2, types, NULL, NULL);
        InstallWindowEventHandler(b, heard, 2, types, NULL, NULL);
        attempt("nothing else", 0);
        attempt("b set to where it seems to be", 1);
        attempt("b set to where it goes", 2);
        attempt("b set elsewhere", 3);
        attempt("b sized", 4);
        attempt("b moved to where it seems to be", 5);
        attempt("b moved elsewhere", 6);
        attempt("a set again", 7);
        attempt("b hidden and shown", 8);
        attempt("b selected", 9);
        attempt("b brought to the front", 10);
        DisposeWindow(a);
        DisposeWindow(b);
    }
    return 0;
}
