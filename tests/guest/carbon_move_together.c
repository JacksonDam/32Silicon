// sdk: 10.6
// Windows of a group that moves together, and which calls take the others along
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <stdio.h>

static WindowRef a, b, other;

static void where(const char *what)
{
    Rect p, q, r;
    GetWindowBounds(a, kWindowContentRgn, &p);
    GetWindowBounds(b, kWindowContentRgn, &q);
    GetWindowBounds(other, kWindowContentRgn, &r);
    printf("%-34s a %d,%d %dx%d  b %d,%d %dx%d  other %d,%d\n", what, p.left, p.top, p.right - p.left, p.bottom - p.top, q.left,
           q.top, q.right - q.left, q.bottom - q.top, r.left, r.top);
}

static OSStatus changed(EventHandlerCallRef next, EventRef e, void *data)
{
    UInt32 attributes = 0;
    WindowRef w = NULL;
    GetEventParameter(e, kEventParamDirectObject, typeWindowRef, NULL, sizeof(w), NULL, &w);
    GetEventParameter(e, kEventParamAttributes, typeUInt32, NULL, sizeof(attributes), NULL, &attributes);
    printf("  %s %s, attributes %x\n", w == a ? "a" : "b", GetEventKind(e) == kEventWindowBoundsChanging ? "changing" : "changed",
           (unsigned)attributes & 0x1f);
    return eventNotHandledErr;
}

int main(void)
{
    static const EventTypeSpec types[] = {{kEventClassWindow, kEventWindowBoundsChanging}, {kEventClassWindow, kEventWindowBoundsChanged}};
    Rect r = {200, 200, 300, 400}, s = {320, 200, 400, 400}, t = {500, 200, 600, 400};
    WindowGroupRef group;
    CreateWindowGroup(0, &group);
    SetWindowGroupParent(group, GetWindowGroupOfClass(kDocumentWindowClass));
    CreateNewWindow(kSimpleWindowClass, 0, &r, &a);
    CreateNewWindow(kSimpleWindowClass, 0, &s, &b);
    CreateNewWindow(kSimpleWindowClass, 0, &t, &other);
    SetWindowGroup(a, group);
    SetWindowGroup(b, group);
    ShowWindow(a);
    ShowWindow(b);
    ShowWindow(other);
    where("made");
    MoveWindow(a, 210, 210, false);
    where("a moved without the attribute");
    ChangeWindowGroupAttributes(group, kWindowGroupAttrMoveTogether, 0);
    InstallWindowEventHandler(a, changed, 2, types, NULL, NULL);
    InstallWindowEventHandler(b, changed, 2, types, NULL, NULL);
    MoveWindow(a, 230, 240, false);
    RunCurrentEventLoop(0.2);
    where("a moved");
    MoveWindowStructure(b, 300, 300);
    RunCurrentEventLoop(0.2);
    where("b moved by its structure");
    Rect n = {250, 250, 400, 500};
    SetWindowBounds(a, kWindowContentRgn, &n);
    RunCurrentEventLoop(0.2);
    where("bounds of a set");
    SizeWindow(a, 220, 120, false);
    RunCurrentEventLoop(0.2);
    where("size of a set");
    HideWindow(b);
    MoveWindow(a, 260, 260, false);
    RunCurrentEventLoop(0.2);
    where("a moved while b is hidden");
    return 0;
}
