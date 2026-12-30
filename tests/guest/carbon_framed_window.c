// sdk: 10.6
// A window whose frame is a view of the program (kWindowDefHIView), and what a view may take in.
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <stdio.h>

static HIViewFrameMetrics around = {20, 5, 6, 7};
static int metrics_asked, frame_drawn, content_drawn, content_moved, destructed;
static int say_features = 1;
static HIViewRef the_content;

static OSStatus view_handler(EventHandlerCallRef next, EventRef e, void *data)
{
    HIViewRef view = data;
    UInt32 class = GetEventClass(e), kind = GetEventKind(e);
    if (class == kEventClassHIObject) {
        if (kind == kEventHIObjectConstruct) {
            GetEventParameter(e, kEventParamHIObjectInstance, typeHIObjectRef, NULL, sizeof(view), NULL, &view);
            return SetEventParameter(e, kEventParamHIObjectInstance, typeVoidPtr, sizeof(view), &view);
        }
        if (kind == kEventHIObjectInitialize) return CallNextEventHandler(next, e);
        ++destructed;
        return eventNotHandledErr;
    }
    switch (kind) {
    case kEventControlInitialize: {
        OSStatus err = CallNextEventHandler(next, e);
        UInt32 features = 0xdead;
        OSStatus got = GetEventParameter(e, kEventParamControlFeatures, typeUInt32, NULL, sizeof(features), NULL, &features);
        printf("  inherited initialize %d, features %d %x\n", (int)err, (int)got, (unsigned)features);
        if (say_features) {
            features = kControlSupportsEmbedding;
            SetEventParameter(e, kEventParamControlFeatures, typeUInt32, sizeof(features), &features);
        }
        return noErr;
    }
    case kEventControlGetFrameMetrics:
        ++metrics_asked;
        SetEventParameter(e, kEventParamControlFrameMetrics, typeControlFrameMetrics, sizeof(around), &around);
        return noErr;
    case kEventControlBoundsChanged: {
        HIRect r;
        HIViewGetBounds(view, &r);
        r.origin.x += around.left;
        r.origin.y += around.top;
        r.size.width -= around.left + around.right;
        r.size.height -= around.top + around.bottom;
        if (view != the_content && the_content && HIViewGetSuperview(the_content) == view) HIViewSetFrame(the_content, &r);
        else if (view == the_content) ++content_moved;
        return noErr;
    }
    case kEventControlDraw:
        if (view == the_content) ++content_drawn;
        else ++frame_drawn;
        return noErr;
    }
    return eventNotHandledErr;
}

static HIViewRef make(CFStringRef class)
{
    HIObjectRef o = NULL;
    OSStatus err = HIObjectCreate(class, NULL, &o);
    if (err) printf("  create %d\n", (int)err);
    return (HIViewRef)o;
}

static void bounds(const char *what, WindowRef w)
{
    Rect s, c;
    GetWindowBounds(w, kWindowStructureRgn, &s);
    GetWindowBounds(w, kWindowContentRgn, &c);
    printf("%s: structure %d,%d %dx%d content %d,%d %dx%d\n", what, s.left, s.top, s.right - s.left, s.bottom - s.top,
           c.left, c.top, c.right - c.left, c.bottom - c.top);
}

static void view_frame(const char *what, HIViewRef v)
{
    HIRect r;
    HIViewGetFrame(v, &r);
    printf("%s: %.0f,%.0f %.0fx%.0f\n", what, r.origin.x, r.origin.y, r.size.width, r.size.height);
}

int main(void)
{
    EventTypeSpec all[] = {{kEventClassHIObject, kEventHIObjectConstruct}, {kEventClassHIObject, kEventHIObjectInitialize},
                           {kEventClassHIObject, kEventHIObjectDestruct}, {kEventClassControl, kEventControlInitialize},
                           {kEventClassControl, kEventControlGetFrameMetrics}, {kEventClassControl, kEventControlBoundsChanged},
                           {kEventClassControl, kEventControlDraw}};
    HIObjectRegisterSubclass(CFSTR("com.example.s32.view"), kHIViewClassID, 0, NewEventHandlerUPP(view_handler), 7, all, NULL, NULL);

    printf("views\n");
    HIViewRef frame = make(CFSTR("com.example.s32.view"));
    HIViewRef content = make(CFSTR("com.example.s32.view"));
    say_features = 0;
    HIViewRef closed = make(CFSTR("com.example.s32.view")), child = make(CFSTR("com.example.s32.view"));
    OSStatus err = HIViewAddSubview(closed, child);
    printf("a subview in a view that does not say it takes any: %d, inside %d\n", (int)err, HIViewGetSuperview(child) == closed);
    HIViewSetVisible(content, true);
    HIViewSetID(content, kHIViewWindowContentID);
    printf("content into the frame %d\n", (int)HIViewAddSubview(frame, content));
    printf("no window yet: %d %d\n", GetControlOwner(frame) == NULL, GetControlOwner(content) == NULL);
    the_content = content;

    WindowDefSpec spec = {kWindowDefHIView};
    spec.u.rootView = frame;
    Rect r = {100, 200, 300, 500};
    WindowRef w = NULL;
    err = CreateCustomWindow(&spec, kSimpleWindowClass, kWindowCompositingAttribute | kWindowStandardHandlerAttribute, &r, &w);
    printf("window %d %d, metrics asked %d\n", (int)err, w != NULL, metrics_asked > 0);
    if (!w) return 1;
    printf("owner of the frame %d, of the content %d\n", GetControlOwner(frame) == w, GetControlOwner(content) == w);
    HIViewRef found = NULL;
    printf("root is the frame %d\n", HIViewGetRoot(w) == frame);
    err = HIViewFindByID(HIViewGetRoot(w), kHIViewWindowContentID, &found);
    printf("content by ID %d %d\n", (int)err, found == content);
    bounds("created", w);
    view_frame("frame view", frame);
    view_frame("content view", content);

    Rect larger = {100, 200, 400, 700};
    printf("set content bounds %d\n", (int)SetWindowBounds(w, kWindowContentRgn, &larger));
    bounds("larger", w);
    view_frame("frame view", frame);
    view_frame("content view", content);
    printf("set structure bounds %d\n", (int)SetWindowBounds(w, kWindowStructureRgn, &r));
    bounds("as structure", w);
    view_frame("content view", content);

    frame_drawn = content_drawn = 0;
    ShowWindow(w);
    HIWindowFlush(w);
    HIViewSetNeedsDisplay(frame, true);
    HIViewSetNeedsDisplay(content, true);
    HIWindowFlush(w);
    printf("drawn: frame %d, content %d\n", frame_drawn > 0, content_drawn > 0);
    int before = destructed;
    CFRetain(frame);
    DisposeWindow(w);
    printf("after the window: frame's count %ld, destructed %d\n", (long)CFGetRetainCount(frame), destructed - before);
    return 0;
}
