// sdk: 10.6
// The menu bar of a Mac with a camera in its display lies above what a program is told of the display. All calls that
// say where it ends have to agree, or a program leaves a gap below it and puts its windows in different places.
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <stdio.h>

static WindowRef w;

static int part(int h, int v)
{
    Point at = {v, h};
    WindowRef found = NULL;
    return FindWindow(at, &found);
}

static void place(const char *what)
{
    Rect content, frame;
    GetWindowBounds(w, kWindowContentRgn, &content);
    GetWindowBounds(w, kWindowStructureRgn, &frame);
    printf("%s: frame %d,%d, content %d,%d %dx%d\n", what, frame.left, frame.top, content.left, content.top, content.right - content.left,
           content.bottom - content.top);
}

int main(void)
{
    Rect room, gray, r = {100, 100, 300, 500};
    GetAvailableWindowPositioningBounds(GetMainDevice(), &room);
    GetRegionBounds(GetGrayRgn(), &gray);
    printf("menu bar %d, room from %d, desktop from %d\n", GetMBarHeight(), room.top, gray.top);
    CreateNewWindow(kDocumentWindowClass, kWindowStandardDocumentAttributes | kWindowStandardHandlerAttribute, &r, &w);
    ShowWindow(w);
    MoveWindowStructure(w, 100, GetMBarHeight());
    place("below the menu bar");
    printf("its title is found as %d\n", part(300, GetMBarHeight() + 4));
    Point ideal = {400, 600};
    ZoomWindowIdeal(w, inZoomOut, &ideal);
    place("zoomed");
    ConstrainWindowToScreen(w, kWindowStructureRgn, kWindowConstrainMoveRegardlessOfFit, NULL, NULL);
    place("constrained");
    HideMenuBar();
    GetAvailableWindowPositioningBounds(GetMainDevice(), &room);
    printf("hidden: menu bar %d, room from %d\n", GetMBarHeight(), room.top);
    ShowMenuBar();
    return 0;
}
