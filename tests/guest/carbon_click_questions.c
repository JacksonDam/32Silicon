// sdk: 10.6
// What the questions before a click on a window behind another tell the program, and which windows are asked
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <stdio.h>

static WindowRef front, back;
static ControlRef button;

static OSStatus asked(EventHandlerCallRef next, EventRef e, void *data)
{
    static const struct {
        const char *name;
        EventParamName param;
    } params[] = {{"direct object", kEventParamDirectObject}, {"mouse location", kEventParamMouseLocation}, {"modifiers", kEventParamKeyModifiers},
                  {"window part", kEventParamWindowPartCode}, {"window def part", kEventParamWindowDefPart}, {"control", kEventParamControlRef},
                  {"event", kEventParamEventRef}, {"window", kEventParamWindowRef}, {"click activation", kEventParamClickActivation}};
    if (GetEventClass(e) == kEventClassMouse) {
        printf("  pressed\n");
        return data ? noErr : CallNextEventHandler(next, e);
    }
    /* choosing a window asks as well, without an event */
    EventRef about;
    if (GetEventKind(e) == kEventWindowGetClickModality && GetEventParameter(e, kEventParamEventRef, typeEventRef, NULL, sizeof(about), NULL, &about))
        return CallNextEventHandler(next, e);
    if (GetEventKind(e) == kEventWindowGetClickModality && GetEventKind(about) == kEventMouseUp) return CallNextEventHandler(next, e);
    printf("  %s\n", GetEventKind(e) == kEventWindowGetClickActivation ? "how does it activate" : "may it be clicked");
    for (size_t k = 0; k < sizeof(params) / sizeof(params[0]); ++k) {
        EventParamType type = 0;
        ByteCount size = 0;
        UInt32 v[4] = {0, 0, 0, 0};
        if (GetEventParameter(e, params[k].param, typeWildCard, &type, 0, &size, NULL) || size > sizeof(v)) continue;
        GetEventParameter(e, params[k].param, type, NULL, size, NULL, v);
        if (type == typeControlRef && (ControlRef)v[0] != button) continue;
        printf("    %s: '%c%c%c%c' of %d", params[k].name, (char)(type >> 24), (char)(type >> 16), (char)(type >> 8), (char)type, (int)size);
        if (type == typeWindowRef) printf(" %s", (WindowRef)v[0] == back ? "the clicked window" : (WindowRef)v[0] == front ? "the front window" : "?");
        else if (type == typeControlRef) printf(" %s", (ControlRef)v[0] == button ? "the button" : "?");
        else if (type == typeQDPoint) printf(" %d,%d", ((Point *)v)->h, ((Point *)v)->v);
        else if (type == typeEventRef) printf(" kind %d", (int)GetEventKind((EventRef)v[0]));
        else if (size == 2) printf(" %d", *(SInt16 *)v);
        else if (size == 4) printf(" %x", (unsigned)v[0]);
        printf("\n");
    }
    OSStatus r = CallNextEventHandler(next, e);
    UInt32 result = 0;
    if (!GetEventParameter(e, kEventParamClickActivation, typeClickActivationResult, NULL, 4, NULL, &result)) printf("    answer %d\n", (int)result);
    return r;
}

static void click(const char *what, float x, float y, UInt32 modifiers)
{
    printf("%s\n", what);
    CGEventRef cg = CGEventCreateMouseEvent(NULL, kCGEventLeftMouseDown, CGPointMake(x, y), 0);
    CGEventSetFlags(cg, modifiers & cmdKey ? kCGEventFlagMaskCommand : modifiers & shiftKey ? kCGEventFlagMaskShift : 0);
    CGEventPost(kCGHIDEventTap, cg);
    CGEventSetType(cg, kCGEventLeftMouseUp);
    CGEventPost(kCGHIDEventTap, cg);
    for (int k = 0; k < 20; ++k) {
        EventRef got;
        if (ReceiveNextEvent(0, NULL, 0.05, true, &got)) continue;
        SendEventToEventTarget(got, GetEventDispatcherTarget());
        ReleaseEvent(got);
    }
    printf("  in front: %s\n", FrontNonFloatingWindow() == back ? "the clicked window" : "the front window");
    SelectWindow(front);
}

int main(void)
{
    static const EventTypeSpec types[] = {{kEventClassWindow, kEventWindowGetClickActivation}, {kEventClassWindow, kEventWindowGetClickModality},
                                          {kEventClassMouse, kEventMouseDown}};
    Rect r = {200, 200, 400, 500}, s = {220, 600, 420, 900}, b = {20, 20, 40, 120};
    ProcessSerialNumber me = {0, kCurrentProcess};
    TransformProcessType(&me, kProcessTransformToForegroundApplication);
    SetFrontProcess(&me);
    CreateNewWindow(kDocumentWindowClass, kWindowStandardDocumentAttributes | kWindowStandardHandlerAttribute, &s, &front);
    ShowWindow(front);
    for (int k = 0; k < 3; ++k) {
        CreateNewWindow(kDocumentWindowClass, kWindowStandardDocumentAttributes | (k == 1 ? 0 : kWindowStandardHandlerAttribute), &r, &back);
        CreatePushButtonControl(back, &b, CFSTR("Button"), &button);
        ShowWindow(back);
        RunCurrentEventLoop(0.5);
        SelectWindow(front);
        InstallWindowEventHandler(back, asked, 3, types, k == 2 ? &front : NULL, NULL);
        printf("- %s\n", k == 0 ? "with the standard handler" : k == 1 ? "without the standard handler" : "press taken by the program");
        click("in the content", 400, 350, 0);
        click("on the button, with the command key", 250, 230, cmdKey);
        click("on the title bar", 400, 190, shiftKey);
        DisposeWindow(back);
    }
    return 0;
}
