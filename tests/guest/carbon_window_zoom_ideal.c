// sdk: 10.6
/* CarbonEvents.h, kEventWindowGetIdealSize: a zoomed window takes the size that the program calls ideal, and the whole screen without an answer. */
#include <Carbon/Carbon.h>
#include <stdio.h>

static Point ideal;
static int answers;
static Rect screen;

static OSStatus on_window(EventHandlerCallRef next, EventRef event, void *data)
{
    HISize size = {0, 0};
    if (GetEventKind(event) == kEventWindowGetIdealSize) {
        printf(" [ideal size]");
        return answers ? SetEventParameter(event, kEventParamDimensions, typeQDPoint, sizeof(ideal), &ideal) : eventNotHandledErr;
    }
    printf(" [standard state%s]", GetEventParameter(event, kEventParamDimensions, typeHISize, NULL, sizeof(size), NULL, &size) ? " without a size" : "");
    if (answers < 2) return eventNotHandledErr;
    HIRect r = {{200, 210}, {size.width / 2, size.height / 2}};
    return SetEventParameter(event, kEventParamBounds, typeHIRect, sizeof(r), &r);
}

static void look(WindowRef w)
{
    Rect r, s, user;
    GetWindowBounds(w, kWindowContentRgn, &r);
    GetWindowBounds(w, kWindowStructureRgn, &s);
    GetWindowIdealUserState(w, &user);
    if (EqualRect(&s, &screen)) printf("   the whole screen");
    else printf("   %d,%d size %d x %d", r.left, r.top, r.right - r.left, r.bottom - r.top);
    printf(", before %d,%d,%d,%d, standard %d\n", user.left, user.top, user.right, user.bottom, IsWindowInStandardState(w, NULL, NULL));
}

static void zoom(const char *what, WindowRef w)
{
    EventRef event;
    CreateEvent(NULL, kEventClassWindow, kEventWindowZoom, 0, 0, &event);
    SetEventParameter(event, kEventParamDirectObject, typeWindowRef, sizeof(w), &w);
    printf("%s:", what);
    printf(" = %d\n", (int)SendEventToEventTarget(event, GetWindowEventTarget(w)));
    ReleaseEvent(event);
    look(w);
}

int main(void)
{
    static const EventTypeSpec events[] = {{kEventClassWindow, kEventWindowGetIdealSize}, {kEventClassWindow, kEventWindowGetIdealStandardState}};
    Rect r = {120, 150, 320, 450};
    WindowRef w;
    setvbuf(stdout, NULL, _IONBF, 0);
    GetAvailableWindowPositioningBounds(GetMainDevice(), &screen);
    CreateNewWindow(kDocumentWindowClass, kWindowStandardDocumentAttributes, &r, &w);
    InstallWindowEventHandler(w, on_window, 2, events, NULL, NULL);
    ShowWindow(w);
    look(w);
    zoom("no answer", w);
    zoom("again", w);
    answers = 1;
    SetPt(&ideal, 500, 400);
    zoom("500 x 400", w);
    zoom("again", w);
    SetPt(&ideal, 100, 50);
    zoom("100 x 50", w);
    MoveWindow(w, 700, 500, false);
    zoom("moved", w);
    zoom("again", w);
    SetPt(&ideal, 16000, 16000);
    zoom("16000 x 16000", w);
    zoom("again", w);
    answers = 2;
    SetPt(&ideal, 600, 300);
    zoom("a place of the program", w);
    zoom("again", w);
    return 0;
}
