// sdk: 10.6
// The bounds of a window's port follow its origin, whichever call asks for them
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <stdio.h>

static void show(const char *what, WindowRef w)
{
    Rect a, b, c;
    GetPortBounds(GetWindowPort(w), &a);
    Rect *back = GetWindowPortBounds(w, &b);
    GetWindowBounds(w, kWindowContentRgn, &c);
    Point p = {0, 0};
    LocalToGlobal(&p);
    printf("%s: port %d,%d %dx%d window's port %d,%d %dx%d (%d) content %d,%d 0,0 is at %d,%d\n", what, a.left, a.top,
           a.right - a.left, a.bottom - a.top, b.left, b.top, b.right - b.left, b.bottom - b.top, back == &b, c.left, c.top, p.h, p.v);
}

int main(void)
{
    Rect r = {100, 120, 300, 420};
    WindowRef w = NULL;
    CreateNewWindow(kSimpleWindowClass, 0, &r, &w);
    SetPortWindowPort(w);
    show("new", w);
    SetOrigin(1395, 1576);
    show("moved origin", w);
    ShowWindow(w);
    show("shown", w);
    SizeWindow(w, 200, 150, false);
    show("smaller", w);
    MoveWindow(w, 40, 60, false);
    show("elsewhere", w);
    Rect clip = {1580, 1400, 1700, 1500};
    ClipRect(&clip);
    Rect old;
    GetWindowPortBounds(w, &old);
    SetOrigin(0, 0);
    SetOrigin(old.left, old.top);
    RgnHandle visible = NewRgn(), drawn = NewRgn();
    GetPortVisibleRegion(GetWindowPort(w), visible);
    GetClip(drawn);
    SectRgn(visible, drawn, drawn);
    GetRegionBounds(drawn, &r);
    printf("still drawn after putting the origin back: %d,%d %dx%d\n", r.left, r.top, r.right - r.left, r.bottom - r.top);
    DisposeWindow(w);
    return 0;
}
