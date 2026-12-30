#include <Carbon/Carbon.h>
#include <stdio.h>

/* A compositing window's content view is sent kEventControlDraw like any other view, before the views in it. */

static const char *order[8];
static int count, with_context, handled = 1;

static OSStatus draw(EventHandlerCallRef call, EventRef event, void *name)
{
    CGContextRef cg = NULL;
    GetEventParameter(event, kEventParamCGContextRef, typeCGContextRef, NULL, sizeof(cg), NULL, &cg);
    if (cg) ++with_context;
    if (count < 8) order[count++] = name;
    return handled ? noErr : eventNotHandledErr;
}

static void show(const char *label, WindowRef w)
{
    count = with_context = 0;
    HIWindowFlush(w);
    printf("%s:", label);
    for (int k = 0; k < count; ++k) printf(" %s", order[k]);
    printf(", %d with a context\n", with_context);
}

int main(void)
{
    static const EventTypeSpec type = {kEventClassControl, kEventControlDraw};
    WindowRef w = NULL;
    Rect bounds = {100, 100, 300, 400}, inside = {20, 20, 80, 120};
    CreateNewWindow(kDocumentWindowClass, kWindowCompositingAttribute | kWindowStandardHandlerAttribute, &bounds, &w);
    HIViewRef content = NULL;
    ControlRef pane = NULL;
    HIViewFindByID(HIViewGetRoot(w), kHIViewWindowContentID, &content);
    CreateUserPaneControl(w, &inside, 0, &pane);
    InstallControlEventHandler(content, NewEventHandlerUPP(draw), 1, &type, "content", NULL);
    InstallControlEventHandler(pane, NewEventHandlerUPP(draw), 1, &type, "pane", NULL);
    ShowWindow(w);
    HIWindowFlush(w);
    show("nothing to do", w);
    HIViewSetNeedsDisplay(content, true);
    show("content", w);
    handled = 0;
    HIViewSetNeedsDisplay(content, true);
    show("not handled", w);
    DisposeWindow(w);
    return 0;
}
