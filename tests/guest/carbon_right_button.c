// framework: Carbon
// sdk: 10.6
/* The left and the right button of the mouse in a window's content. */
#include <Carbon/Carbon.h>
#include <stdio.h>

static OSStatus mouse(EventHandlerCallRef next, EventRef event, void *window)
{
    EventMouseButton button = 0;
    HIPoint at = {0, 0};
    UInt32 clicks = 0;
    WindowRef in = NULL;
    GetEventParameter(event, kEventParamMouseButton, typeMouseButton, NULL, sizeof(button), NULL, &button);
    GetEventParameter(event, kEventParamMouseLocation, typeHIPoint, NULL, sizeof(at), NULL, &at);
    GetEventParameter(event, kEventParamClickCount, typeUInt32, NULL, sizeof(clicks), NULL, &clicks);
    int part = FindWindow((Point){(short)at.y, (short)at.x}, &in);
    int up = GetEventKind(event) == kEventMouseUp;
    printf("button %d %s at %g,%g, clicks %u, in content of the window: %d\n", button, up ? "up" : "down", at.x, at.y,
           (unsigned)clicks, part == inContent && in == window);
    if (button == kEventMouseButtonSecondary && up) QuitApplicationEventLoop();
    return noErr;
}

int main(void)
{
    WindowRef window = NULL;
    Rect bounds = {100, 100, 300, 400};
    CreateNewWindow(kDocumentWindowClass, kWindowStandardHandlerAttribute, &bounds, &window);
    EventTypeSpec kinds[] = {{kEventClassMouse, kEventMouseDown}, {kEventClassMouse, kEventMouseUp}};
    InstallWindowEventHandler(window, NewEventHandlerUPP(mouse), 2, kinds, window, NULL);
    ShowWindow(window);
    RunApplicationEventLoop();
    printf("end\n");
    return 0;
}
