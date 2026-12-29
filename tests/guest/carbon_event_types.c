// sdk: 10.6
// framework: Carbon
// Parameters of events read as another type than they were set with.
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <string.h>

static EventRef event;

static void rectangle(float x, float y, float width, float height)
{
    HIRect from = {{x, y}, {width, height}};
    HIPoint at = {x, y};
    Rect r = {9, 9, 9, 9};
    Point p = {9, 9};
    SetEventParameter(event, 'rect', typeHIRect, sizeof(from), &from);
    SetEventParameter(event, 'pnt ', typeHIPoint, sizeof(at), &at);
    int one = GetEventParameter(event, 'rect', typeQDRectangle, NULL, sizeof(r), NULL, &r);
    int two = GetEventParameter(event, 'pnt ', typeQDPoint, NULL, sizeof(p), NULL, &p);
    printf("%d %d,%d,%d,%d  %d %d,%d\n", one, r.top, r.left, r.bottom, r.right, two, p.v, p.h);
}

static OSStatus resized(EventHandlerCallRef next, EventRef changed, void *data)
{
    HIRect was = {{0}}, now = {{0}};
    EventParamType type = 0;
    ByteCount size = 0;
    GetEventParameter(changed, kEventParamPreviousBounds, typeHIRect, NULL, sizeof(was), NULL, &was);
    GetEventParameter(changed, kEventParamCurrentBounds, typeHIRect, &type, sizeof(now), &size, &now);
    printf("%s from %.0fx%.0f to %.0fx%.0f type %d size %d\n", GetEventKind(changed) == kEventWindowBoundsChanged ? "changed" : "changing",
           was.size.width, was.size.height, now.size.width, now.size.height, type == typeHIRect, (int)size);
    if (GetEventKind(changed) == kEventWindowBoundsChanging && now.size.height > 300) {
        now.size.height = 300;
        SetEventParameter(changed, kEventParamCurrentBounds, typeHIRect, sizeof(now), &now);
        return noErr;
    }
    return eventNotHandledErr;
}

int main(void)
{
    CreateEvent(NULL, 'mine', 1, 0, 0, &event);
    rectangle(1.5f, 2.5f, 10, 10);
    rectangle(-1.5f, -2.6f, 100.5f, 50.4f);
    rectangle(0.9f, 0.2f, 10.2f, 10.9f);

    SInt16 small = -3;
    float real = 2.7f;
    double wide = -3.6;
    Boolean yes = true;
    SInt32 whole = 0;
    ByteCount size = 0;
    SetEventParameter(event, 'smal', typeSInt16, sizeof(small), &small);
    SetEventParameter(event, 'real', typeIEEE32BitFloatingPoint, sizeof(real), &real);
    SetEventParameter(event, 'wide', typeIEEE64BitFloatingPoint, sizeof(wide), &wide);
    SetEventParameter(event, 'yes ', typeBoolean, sizeof(yes), &yes);
    GetEventParameter(event, 'smal', typeSInt32, NULL, sizeof(whole), &size, &whole);
    printf("short as long %d size %d\n", (int)whole, (int)size);
    GetEventParameter(event, 'real', typeSInt32, NULL, sizeof(whole), NULL, &whole);
    printf("float as long %d\n", (int)whole);
    GetEventParameter(event, 'wide', typeIEEE32BitFloatingPoint, NULL, sizeof(real), &size, &real);
    printf("double as float %.1f size %d\n", real, (int)size);
    GetEventParameter(event, 'yes ', typeSInt32, NULL, sizeof(whole), &size, &whole);
    printf("true as long %d size %d\n", (int)whole, (int)size);
    ReleaseEvent(event);

    Rect first = {100, 100, 200, 400};
    WindowRef window = NULL;
    static const EventTypeSpec kinds[] = {{kEventClassWindow, kEventWindowBoundsChanging}, {kEventClassWindow, kEventWindowBoundsChanged}};
    CreateNewWindow(kDocumentWindowClass, kWindowStandardHandlerAttribute, &first, &window);
    InstallWindowEventHandler(window, resized, 2, kinds, NULL, NULL);
    HIRect place = {{100, 100}, {320, 250}};
    HIWindowSetBounds(window, kWindowContentRgn, kHICoordSpaceScreenPixel, &place);
    SizeWindow(window, 330, 500, true);
    GetWindowBounds(window, kWindowContentRgn, &first);
    printf("in the end %dx%d\n", first.right - first.left, first.bottom - first.top);
    DisposeWindow(window);
    return 0;
}
