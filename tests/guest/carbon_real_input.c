// framework: Carbon
// sdk: 10.6
/* What the standard handlers make of keys and clicks that come from the system: Return presses the default button,
   a menu's shortcut is chosen once, a double click has two clicks and the right button asks for a contextual menu. */
#include <Carbon/Carbon.h>
#include <stdio.h>

static WindowRef window;

static OSStatus hit(EventHandlerCallRef next, EventRef event, void *name)
{
    printf("%s hit\n", (const char *)name);
    if (!strcmp(name, "OK")) QuitAppModalLoopForWindow(window);
    return noErr;
}

static OSStatus command(EventHandlerCallRef next, EventRef event, void *data)
{
    HICommand c;
    GetEventParameter(event, kEventParamDirectObject, typeHICommand, NULL, sizeof(c), NULL, &c);
    if (c.commandID != 'Good') return eventNotHandledErr;
    printf("command from the menu: %d\n", (c.attributes & kHICommandFromMenu) != 0);
    return noErr;
}

static OSStatus mouse(EventHandlerCallRef next, EventRef event, void *data)
{
    if (GetEventClass(event) == kEventClassMouse) {
        if (!IsShowContextualMenuEvent(event)) return eventNotHandledErr;
        printf("asks for a contextual menu\n");
        return noErr;
    }
    UInt32 clicks = 0;
    GetEventParameter(event, kEventParamClickCount, typeUInt32, NULL, sizeof(clicks), NULL, &clicks);
    printf("content click: clicks %u\n", (unsigned)clicks);
    return noErr;
}

static ControlRef button(HIViewRef content, CFStringRef title, float left, const char *name)
{
    ControlRef control = NULL;
    Rect zero = {0, 0, 50, 50};
    CreatePushButtonControl(window, &zero, title, &control);
    HIViewAddSubview(content, control);
    HIRect frame = {{left, 60}, {80, 20}};
    HIViewSetFrame(control, &frame);
    EventTypeSpec kind = {kEventClassControl, kEventControlHit};
    InstallControlEventHandler(control, NewEventHandlerUPP(hit), 1, &kind, (void *)name, NULL);
    return control;
}

static void ask(const char *what)
{
    printf("%s\n", what);
    Rect bounds = {100, 100, 220, 574};
    CreateNewWindow(kMovableModalWindowClass, kWindowCompositingAttribute | kWindowStandardHandlerAttribute, &bounds, &window);
    HIViewRef content = NULL;
    HIViewFindByID(HIViewGetRoot(window), kHIViewWindowContentID, &content);
    ControlRef ok = button(content, CFSTR("OK"), 380, "OK");
    ControlRef cancel = button(content, CFSTR("Cancel"), 280, "Cancel");
    SetWindowDefaultButton(window, ok);
    SetWindowCancelButton(window, cancel);
    ShowWindow(window);
    SelectWindow(window);
    RunAppModalLoopForWindow(window);
    DisposeWindow(window);
}

static void done(EventLoopTimerRef timer, void *data) { QuitApplicationEventLoop(); }

int main(void)
{
    ask("a question");

    MenuRef menu = NULL;
    CreateNewMenu(200, 0, &menu);
    SetMenuTitleWithCFString(menu, CFSTR("Things"));
    AppendMenuItemTextWithCFString(menu, CFSTR("Good Thing"), 0, 'Good', NULL);
    SetMenuItemCommandKey(menu, 1, false, 'G');
    InsertMenu(menu, 0);
    EventTypeSpec process = {kEventClassCommand, kEventCommandProcess};
    InstallApplicationEventHandler(NewEventHandlerUPP(command), 1, &process, NULL, NULL);

    Rect bounds = {100, 100, 300, 400};
    CreateNewWindow(kDocumentWindowClass, kWindowStandardHandlerAttribute, &bounds, &window);
    EventTypeSpec kinds[] = {{kEventClassMouse, kEventMouseDown},
                             {kEventClassWindow, kEventWindowHandleContentClick}};
    InstallWindowEventHandler(window, NewEventHandlerUPP(mouse), 2, kinds, NULL, NULL);
    ShowWindow(window);
    SelectWindow(window);
    InstallEventLoopTimer(GetMainEventLoop(), 5, 0, NewEventLoopTimerUPP(done), NULL, NULL);
    RunApplicationEventLoop();
    printf("end\n");
    return 0;
}
