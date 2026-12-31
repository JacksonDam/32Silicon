// sdk: 10.6
/* The commands of the standard Window menu work without a line of the program. A window with the standard handler takes those that are for one window. */
#include <Carbon/Carbon.h>
#include <stdio.h>

static struct {
    const char *name;
    WindowRef window;
} all[4];
static int count;

static const char *name(WindowRef w)
{
    for (int k = 0; k < count; ++k)
        if (all[k].window == w) return all[k].name;
    return w ? "?" : "none";
}

static OSStatus on_window(EventHandlerCallRef next, EventRef event, void *data)
{
    static const struct {
        UInt32 kind;
        const char *name;
    } kinds[] = {{kEventWindowZoom, "zoom"}, {kEventWindowZoomed, "zoomed"}, {kEventWindowCollapse, "collapse"}, {kEventWindowCollapsed, "collapsed"}, {kEventWindowBoundsChanged, "bounds"}};
    WindowRef w = NULL;
    GetEventParameter(event, kEventParamDirectObject, typeWindowRef, NULL, sizeof(w), NULL, &w);
    for (int k = 0; k < 5; ++k)
        if (kinds[k].kind == GetEventKind(event)) printf(" [%s %s]", kinds[k].name, name(w));
    return eventNotHandledErr;
}

static OSStatus on_command(EventHandlerCallRef next, EventRef event, void *data)
{
    HICommand c;
    GetEventParameter(event, kEventParamDirectObject, typeHICommand, NULL, sizeof(c), NULL, &c);
    if (c.commandID != kHICommandSelectWindow) printf(" [the program sees it]");
    return eventNotHandledErr;
}

static WindowRef window(const char *title, WindowClass class, WindowAttributes attributes)
{
    static const EventTypeSpec events[] = {{kEventClassWindow, kEventWindowZoom}, {kEventClassWindow, kEventWindowZoomed}, {kEventClassWindow, kEventWindowCollapse},
                                           {kEventClassWindow, kEventWindowCollapsed}, {kEventClassWindow, kEventWindowBoundsChanged}};
    Rect r = {120 + 30 * count, 120 + 30 * count, 220 + 30 * count, 320 + 30 * count};
    WindowRef w = NULL;
    CreateNewWindow(class, attributes, &r, &w);
    all[count].name = title;
    all[count++].window = w;
    InstallWindowEventHandler(w, on_window, 5, events, NULL, NULL);
    ShowWindow(w);
    return w;
}

static void look(void)
{
    printf("\n  ");
    for (WindowRef w = GetFrontWindowOfClass(kAllWindowClasses, false); w; w = GetNextWindowOfClass(w, kAllWindowClasses, false)) {
        Rect r;
        GetWindowBounds(w, kWindowContentRgn, &r);
        printf(" %s%s %d,%d", name(w), IsWindowCollapsed(w) ? " (small)" : "", r.left, r.top);
    }
    printf(", active %s\n", name(ActiveNonFloatingWindow()));
}

static void command(const char *what, UInt32 id)
{
    HICommand c = {0, id};
    printf("%s:", what);
    int err = ProcessHICommand(&c);
    RunCurrentEventLoop(0.3);
    printf(" = %d", err);
    look();
}

int main(void)
{
    static const EventTypeSpec commands[] = {{kEventClassCommand, kEventCommandProcess}};
    WindowAttributes standard = kWindowStandardDocumentAttributes | kWindowStandardHandlerAttribute;
    ProcessSerialNumber me = {0, kCurrentProcess};
    setvbuf(stdout, NULL, _IONBF, 0);
    InstallApplicationEventHandler(on_command, 1, commands, NULL, NULL);
    TransformProcessType(&me, kProcessTransformToForegroundApplication);
    SetFrontProcess(&me);
    WindowRef one = window("one", kDocumentWindowClass, standard);
    window("two", kDocumentWindowClass, standard);
    WindowRef three = window("three", kDocumentWindowClass, kWindowCloseBoxAttribute);
    window("float", kFloatingWindowClass, kWindowCloseBoxAttribute);
    RunCurrentEventLoop(0.5);
    printf("made:");
    look();
    command("the next window", kHICommandRotateWindowsForward);
    command("the next window", kHICommandRotateWindowsForward);
    command("the one before", kHICommandRotateWindowsBackward);
    SelectWindow(one);
    command("zoom", kHICommandZoomWindow);
    command("zoom", kHICommandZoomWindow);
    command("minimize", kHICommandMinimizeWindow);
    command("the next window", kHICommandRotateWindowsForward);
    SelectWindow(three);
    command("zoom without a box", kHICommandZoomWindow);
    command("minimize without a box", kHICommandMinimizeWindow);
    command("minimize all", kHICommandMinimizeAll);
    command("bring all to the front", kHICommandBringAllToFront);
    command("arrange", kHICommandArrangeInFront);
    command("arrange", kHICommandArrangeInFront);
    command("maximize", kHICommandMaximizeWindow);
    return 0;
}
