// sdk: 10.6
// The port that is current while a view of a compositing window draws starts at the corner of the window, as the
// coordinates of HIViewConvertPoint without a view do (HIView.h: "window-relative"), and drawing through it, through
// QuickDraw or a context on it, lands in the view. MLTE's TXNRecalcTextLayout asks such a window's view to draw again
// and leaves no update region behind, which BeginUpdate would never empty.
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <stdio.h>

static WindowRef window;
static HIViewRef pane;
static int draws;

static OSStatus draw(EventHandlerCallRef call, EventRef event, void *data)
{
    CGrafPtr port;
    Rect bounds, inner;
    HIPoint corner = {0, 0};
    ++draws;
    GetPort(&port);
    GetPortBounds(port, &bounds);
    HIViewConvertPoint(&corner, pane, NULL);
    GetWindowBounds(window, kWindowContentRgn, &inner);
    printf("the port starts at the window's corner %d %d\n", bounds.left == -corner.x, bounds.top == -corner.y);
    int height = bounds.bottom - bounds.top;
    printf("and reaches to the end of the content %d %d\n", bounds.right - bounds.left >= inner.right - inner.left,
           height > inner.bottom - inner.top);
    Rect box = {5, 5, 15, 15};
    RGBColor red = {0xffff, 0, 0};
    RGBForeColor(&red);
    PaintRect(&box);
    SetOrigin(-corner.x, -corner.y);
    RgnHandle clip = NewRgn();
    SetRectRgn(clip, 20, 5, 30, 15);
    SetClip(clip);
    Rect wide = {0, 0, 50, 70};
    RGBColor green = {0, 0xffff, 0};
    RGBForeColor(&green);
    PaintRect(&wide);
    CGContextRef context;
    if (QDBeginCGContext(port, &context) == noErr) {
        GetPortBounds(port, &bounds);
        SetRectRgn(clip, 35, 5, 45, 15);
        ClipCGContextToRegion(context, &bounds, clip);
        CGContextSetRGBFillColor(context, 0, 0, 1, 1);
        CGContextFillRect(context, CGRectMake(0, height - 50, 70, 50));
        QDEndCGContext(port, &context);
    }
    DisposeRgn(clip);
    return noErr;
}

static void pixel(const char *what, int h, int v)
{
    RGBColor c = {1, 1, 1};
    SetPortWindowPort(window);
    GetCPixel(h, v, &c);
    int red = c.red >> 8, green = c.green >> 8, blue = c.blue >> 8;
    printf("%s %s\n", what, red > 200 && green < 90 && blue < 90 ? "red"
                            : green > 200 && red < 130 && blue < 90 ? "green"
                            : blue > 200 && red < 90 && green < 90 ? "blue" : "nothing");
}

static void waiting(const char *what)
{
    RgnHandle update = NewRgn();
    GetWindowRegion(window, kWindowUpdateRgn, update);
    printf("%s: update region %s", what, EmptyRgn(update) ? "empty" : "not empty");
    printf(", views wait %d\n", HIViewGetNeedsDisplay(HIViewGetRoot(window)));
    DisposeRgn(update);
}

int main(void)
{
    Rect bounds = {100, 100, 300, 400}, at = {30, 40, 80, 110};
    CreateNewWindow(kDocumentWindowClass, kWindowCompositingAttribute | kWindowStandardHandlerAttribute, &bounds, &window);
    CreateUserPaneControl(window, &at, 0, &pane);
    EventTypeSpec type = {kEventClassControl, kEventControlDraw};
    InstallEventHandler(GetControlEventTarget(pane), NewEventHandlerUPP(draw), 1, &type, NULL, NULL);
    ShowWindow(window);
    HIViewRender(pane);
    printf("draws %d\n", draws);
    pixel("QuickDraw", 50, 40);
    pixel("QuickDraw after the origin moved", 65, 40);
    pixel("beside the clip", 72, 40);
    pixel("a context", 80, 40);
    pixel("below the clip", 80, 60);

    TXNObject text;
    TXNFrameID frame;
    TXNNewObject(NULL, window, &at, 0, kTXNTextEditStyleFrameType, kTXNTextensionFile, kTXNSystemDefaultEncoding, &text, &frame, NULL);
    HIViewRender(HIViewGetRoot(window));
    waiting("before");
    TXNRecalcTextLayout(text);
    waiting("after");
    return 0;
}
