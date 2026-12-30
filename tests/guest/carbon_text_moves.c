// sdk: 10.6
#include <Carbon/Carbon.h>
#include <stdio.h>

static WindowRef window;
static TXNObject o;

static void rect(const char *name, const HIRect *r)
{
    printf(" %s %d,%d %dx%d", name, (int)r->origin.x, (int)r->origin.y, (int)r->size.width, (int)r->size.height);
}

static void state(const char *what, int width)
{
    HIRect view = CGRectZero, dest = CGRectZero;
    TXNGetHIRect(o, kTXNViewRectKey, &view);
    TXNGetHIRect(o, kTXNDestinationRectKey, &dest);
    HIPoint start = {-1, -1}, end = {-1, -1};
    TXNOffsetToHIPoint(o, 0, &start);
    TXNOffsetToHIPoint(o, 4, &end);
    printf("%s:", what);
    rect("view", &view);
    printf(" dest %d,%d", (int)dest.origin.x, (int)dest.origin.y);
    if (width) printf(" wide %d", (int)dest.size.width);
    printf(" text from the view %d,%d, wide %d\n", (int)(start.x - view.origin.x), (int)(start.y - view.origin.y), (int)(end.x - start.x) > 10);
}

int main(void)
{
    Rect bounds = {100, 100, 300, 600};
    CreateNewWindow(kDocumentWindowClass, kWindowStandardHandlerAttribute, &bounds, &window);
    ShowWindow(window);
    SetPortWindowPort(window);
    TXNFrameID frame = 0;
    OSStatus e = TXNNewObject(NULL, NULL, &(Rect){0, 0, 24, 82}, kTXNDontDrawCaretWhenInactiveMask | kTXNSingleLineOnlyMask, kTXNTextEditStyleFrameType,
                              kTXNTextensionFile, kTXNSystemDefaultEncoding, &o, &frame, 0);
    printf("made %d\n", (int)e);
    TXNAttachObjectToWindow(o, (GWorldPtr)GetWindowPort(window), true);
    UniChar text[] = {'1', '0', '0', '%'};
    TXNSetData(o, kTXNUnicodeTextData, text, sizeof(text), kTXNStartOffset, kTXNEndOffset);
    state("at the start", 0);
    TXNSetFrameBounds(o, 5, 5, 18, 77, frame);
    state("frame moved a little", 0);
    TXNSetFrameBounds(o, 105, 305, 118, 377, frame);
    state("frame moved away", 0);
    TXNSetSelection(o, 0, 0);
    TXNShowSelection(o, true);
    state("selection shown", 0);
    TXNResizeFrame(o, 82, 24, frame);
    state("frame resized", 0);
    TXNSetFrameBounds(o, 105, 305, 118, 377, frame);
    state("frame set again", 0);
    TXNSetFrameBounds(o, 5, 5, 18, 77, frame);
    state("frame moved back", 0);
    TXNDeleteObject(o);

    static const struct { const char *name; TXNFrameOptions options; } kinds[] = {
        {"plain", 0}, {"wraps", kTXNAlwaysWrapAtViewEdgeMask}, {"vertical bar", kTXNWantVScrollBarMask}, {"wraps with bar", kTXNAlwaysWrapAtViewEdgeMask | kTXNWantVScrollBarMask}};
    for (int k = 0; k < 4; ++k) {
        TXNNewObject(NULL, NULL, &(Rect){0, 0, 100, 200}, kinds[k].options, kTXNTextEditStyleFrameType, kTXNTextensionFile, kTXNSystemDefaultEncoding, &o,
                     &frame, 0);
        TXNAttachObjectToWindow(o, (GWorldPtr)GetWindowPort(window), true);
        TXNSetData(o, kTXNUnicodeTextData, text, sizeof(text), kTXNStartOffset, kTXNEndOffset);
        printf("%s\n", kinds[k].name);
        state("  made", 1);
        TXNSetFrameBounds(o, 10, 20, 60, 120, frame);
        state("  bounds", 1);
        TXNResizeFrame(o, 300, 150, frame);
        state("  resized", 1);
        TXNSetFrameBounds(o, 30, 50, 80, 170, frame);
        state("  bounds again", 1);
        TXNDeleteObject(o);
    }
    DisposeWindow(window);
    return 0;
}
