// sdk: 10.6
// framework: Carbon
/* A window that only a timer asks to draw again is drawn each time, without any other event. */
#include <Carbon/Carbon.h>
#include <stdio.h>

enum { TICKS = 20 };
static int ticks, updates, contents, views, seen;
static WindowRef plain, simple, composited;
static HIViewRef view;
static Boolean done;

static OSStatus window_event(EventHandlerCallRef next, EventRef event, void *data)
{
    WindowRef window = data;
    if (GetEventKind(event) == kEventWindowDrawContent) {
        ++contents;
        return noErr;
    }
    ++updates;
    BeginUpdate(window);
    EndUpdate(window);
    return noErr;
}

static OSStatus view_event(EventHandlerCallRef next, EventRef event, void *data)
{
    ++views;
    return noErr;
}

static void tick(EventLoopTimerRef timer, void *data)
{
    Rect part = {10, 10, 60, 60};
    if (ticks++ >= TICKS) {
        RemoveEventLoopTimer(timer);
        done = true;
        QuitApplicationEventLoop();
        return;
    }
    InvalWindowRect(plain, &part);
    if (simple) InvalWindowRect(simple, &part);
    if (view) HIViewSetNeedsDisplay(view, true);
}

static void begin(void)
{
    ticks = updates = contents = views = seen = 0;
    done = false;
    InstallEventLoopTimer(GetMainEventLoop(), 0.4, 0.04, NewEventLoopTimerUPP(tick), NULL, NULL);
}

static const char *each(int count) { return count >= TICKS - 2 && count <= TICKS + 4 ? "each time" : count ? "sometimes" : "never"; }

int main(void)
{
    Rect at = {80, 40, 280, 340};
    HIRect frame = {{20, 20}, {100, 80}};
    ControlRef root;
    EventTypeSpec update[] = {{kEventClassWindow, kEventWindowUpdate}}, content[] = {{kEventClassWindow, kEventWindowDrawContent}};
    EventTypeSpec draw[] = {{kEventClassControl, kEventControlDraw}};
    WindowAttributes attributes = kWindowStandardDocumentAttributes | kWindowStandardHandlerAttribute;

    CreateNewWindow(kDocumentWindowClass, attributes, &at, &plain);
    InstallWindowEventHandler(plain, window_event, 1, update, plain, NULL);
    ShowWindow(plain);
    OffsetRect(&at, 320, 0);
    CreateNewWindow(kDocumentWindowClass, attributes, &at, &simple);
    InstallWindowEventHandler(simple, window_event, 1, content, simple, NULL);
    ShowWindow(simple);
    OffsetRect(&at, 0, 220);
    CreateNewWindow(kDocumentWindowClass, attributes | kWindowCompositingAttribute, &at, &composited);
    HIViewFindByID(HIViewGetRoot(composited), kHIViewWindowContentID, &root);
    HIObjectCreate(CFSTR("com.apple.HIView"), NULL, (HIObjectRef *)&view);
    if (!view) CreateUserPaneControl(NULL, &at, kControlSupportsEmbedding, &view);
    HIViewAddSubview(root, view);
    HIViewSetFrame(view, &frame);
    HIViewSetVisible(view, true);
    InstallControlEventHandler(view, view_event, 1, draw, view, NULL);
    ShowWindow(composited);

    begin();
    RunApplicationEventLoop();
    printf("RunApplicationEventLoop: update %s, content %s, view %s\n", each(updates), each(contents), each(views));

    HideWindow(simple);
    simple = NULL;
    begin();
    while (!done) {
        EventRecord event;
        if (!WaitNextEvent(everyEvent, &event, 600, NULL) || event.what != updateEvt) continue;
        if ((WindowRef)event.message == plain) ++seen;
        BeginUpdate((WindowRef)event.message);
        EndUpdate((WindowRef)event.message);
    }
    printf("WaitNextEvent: updateEvt %s\n", each(seen + updates));

    begin();
    while (!done) {
        EventRef event;
        if (ReceiveNextEvent(0, NULL, 10, true, &event)) continue;
        SendEventToEventTarget(event, GetEventDispatcherTarget());
        ReleaseEvent(event);
    }
    printf("ReceiveNextEvent: update %s, view %s\n", each(updates), each(views));
    return 0;
}
