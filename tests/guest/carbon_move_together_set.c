// sdk: 10.6
// Windows of a group that moves together, placed by the program while they still have to follow another
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <stdio.h>

static WindowRef a, b, c;
static WindowGroupRef group;
static int places; /* how the handler of a's events places b */

static void where(const char *what)
{
    Rect p, q, r;
    GetWindowBounds(a, kWindowContentRgn, &p);
    GetWindowBounds(b, kWindowContentRgn, &q);
    GetWindowBounds(c, kWindowContentRgn, &r);
    printf("%-44s a %d,%d %dx%d  b %d,%d %dx%d  c %d,%d\n", what, p.left, p.top, p.right - p.left, p.bottom - p.top, q.left, q.top,
           q.right - q.left, q.bottom - q.top, r.left, r.top);
}

static void set(WindowRef w, int x, int y, int width, int height)
{
    Rect r = {y, x, y + height, x + width};
    SetWindowBounds(w, kWindowContentRgn, &r);
}

static void together(int on)
{
    ChangeWindowGroupAttributes(group, on ? kWindowGroupAttrMoveTogether : 0, on ? 0 : kWindowGroupAttrMoveTogether);
}

static void start(void)
{
    places = 0;
    together(0);
    set(a, 200, 200, 200, 100);
    set(b, 200, 320, 200, 80);
    set(c, 420, 200, 100, 200);
    RunCurrentEventLoop(0.2);
    together(1);
}

static void done(const char *what)
{
    where(what);
    RunCurrentEventLoop(0.3);
    where("  after the event loop");
}

static OSStatus changed(EventHandlerCallRef next, EventRef e, void *data)
{
    if (!places) return eventNotHandledErr;
    if (places == 2) together(0);
    set(b, 100, 250, 300, 80);
    set(c, 400, 100, 100, 230);
    if (places == 2) together(1);
    return eventNotHandledErr;
}

static void try_all(WindowClass class)
{
    static const EventTypeSpec types[] = {{kEventClassWindow, kEventWindowBoundsChanged}};
    Rect r = {200, 200, 300, 400}, s = {320, 200, 400, 400}, t = {200, 420, 400, 520};
    CreateWindowGroup(0, &group);
    SetWindowGroupParent(group, GetWindowGroupOfClass(kDocumentWindowClass));
    CreateNewWindow(class, 0, &r, &a);
    CreateNewWindow(class, 0, &s, &b);
    CreateNewWindow(class, 0, &t, &c);
    SetWindowGroup(a, group);
    SetWindowGroup(b, group);
    SetWindowGroup(c, group);
    ShowWindow(a);
    ShowWindow(b);
    ShowWindow(c);
    InstallWindowEventHandler(a, changed, 1, types, NULL, NULL);
    start();
    where("start");
    set(a, 100, 150, 300, 100);
    done("a set");
    start();
    set(a, 100, 150, 300, 100);
    together(0);
    done("a set, no longer together");
    start();
    set(a, 100, 150, 300, 100);
    together(0);
    set(b, 100, 250, 300, 80);
    set(c, 400, 100, 100, 230);
    done("a set, then b and c, no longer together");
    start();
    set(a, 100, 150, 300, 100);
    together(0);
    set(b, 100, 250, 300, 80);
    set(c, 400, 100, 100, 230);
    together(1);
    done("the same, and together again");
    start();
    set(a, 100, 150, 300, 100);
    together(0);
    set(b, 200, 320, 200, 80);
    together(1);
    done("a set, b where it still was");
    start();
    set(a, 100, 150, 300, 100);
    set(b, 100, 250, 300, 80);
    done("a set, then b, together");
    start();
    places = 1;
    set(a, 100, 150, 300, 100);
    done("b and c set from a's event, together");
    start();
    places = 2;
    set(a, 100, 150, 300, 100);
    done("b and c set from a's event, not together");
    DisposeWindow(a);
    DisposeWindow(b);
    DisposeWindow(c);
}

int main(void)
{
    printf("without a frame\n");
    try_all(kSimpleWindowClass);
    printf("with a frame\n");
    try_all(kDocumentWindowClass);
    return 0;
}
