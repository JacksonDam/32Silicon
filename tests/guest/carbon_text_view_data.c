// sdk: 10.6
#include <Carbon/Carbon.h>
#include <stdio.h>

static HIViewRef view;
static TXNObject o;

static void show(const char *what, OSStatus status)
{
    char in_object[80] = "none", in_view[80] = "none", in_data[80] = "none";
    CFDataRef data = NULL;
    if (TXNFlattenObjectToCFDataRef(o, kTXNUnicodeTextData, &data) == noErr && data) {
        CFStringRef s = CFStringCreateWithCharacters(NULL, (const UniChar *)CFDataGetBytePtr(data), CFDataGetLength(data) / 2);
        CFStringGetCString(s, in_object, sizeof(in_object), kCFStringEncodingUTF8);
        CFRelease(s);
        CFRelease(data);
    }
    CFStringRef s = HIViewCopyText(view);
    if (s) {
        CFStringGetCString(s, in_view, sizeof(in_view), kCFStringEncodingUTF8);
        CFRelease(s);
    }
    s = NULL;
    if (GetControlData(view, kControlEditTextPart, kControlEditTextCFStringTag, sizeof(s), &s, NULL) == noErr && s) {
        CFStringGetCString(s, in_data, sizeof(in_data), kCFStringEncodingUTF8);
        CFRelease(s);
    }
    printf("%s: %d, object \"%s\", view \"%s\", data \"%s\", size %d\n", what, (int)status, in_object, in_view, in_data, (int)TXNDataSize(o));
}

static void selection(const char *what)
{
    TXNOffset a = 0, b = 0;
    TXNGetSelection(o, &a, &b);
    ControlEditTextSelectionRec r = {-1, -1};
    OSStatus e = GetControlData(view, kControlEditTextPart, kControlEditTextSelectionTag, sizeof(r), &r, NULL);
    printf("%s: object %d %d, data %d: %d %d\n", what, (int)a, (int)b, (int)e, r.selStart, r.selEnd);
}

static int inked(void)
{
    HIRect frame;
    CGImageRef image = NULL;
    if (HIViewCreateOffscreenImage(view, 0, &frame, &image) || !image) return -1;
    size_t w = CGImageGetWidth(image), h = CGImageGetHeight(image);
    unsigned char *pixels = calloc(h, w * 4);
    CGColorSpaceRef rgb = CGColorSpaceCreateDeviceRGB();
    CGContextRef c = CGBitmapContextCreate(pixels, w, h, 8, w * 4, rgb, kCGImageAlphaPremultipliedLast);
    CGContextSetRGBFillColor(c, 1, 1, 1, 1);
    CGContextFillRect(c, CGRectMake(0, 0, w, h));
    CGContextDrawImage(c, CGRectMake(0, 0, w, h), image);
    int n = 0;
    for (size_t k = 0; k < w * h; ++k) n += pixels[k * 4] < 128;
    CGContextRelease(c);
    CGColorSpaceRelease(rgb);
    CGImageRelease(image);
    free(pixels);
    return n > 5;
}

int main(void)
{
    WindowRef window;
    HIViewRef content;
    Rect bounds = {100, 100, 300, 500};
    CreateNewWindow(kDocumentWindowClass, kWindowCompositingAttribute | kWindowStandardHandlerAttribute, &bounds, &window);
    HIViewFindByID(HIViewGetRoot(window), kHIViewWindowContentID, &content);
    HIRect frame = {{10, 10}, {200, 40}};
    printf("made %d\n", (int)HITextViewCreate(&frame, 0, kTXNSingleLineOnlyMask | kTXNDontDrawCaretWhenInactiveMask, &view));
    HIViewAddSubview(content, view);
    HIViewSetVisible(view, true);
    ShowWindow(window);
    o = HITextViewGetTXNObject(view);
    show("empty", 0);
    show("set text", HIViewSetText(view, CFSTR("first")));
    printf("drawn %d\n", inked());
    selection("after it");
    CFStringRef s = CFSTR("second one");
    show("string data", SetControlData(view, kControlEditTextPart, kControlEditTextCFStringTag, sizeof(s), &s));
    selection("after it");
    s = CFSTR("whole");
    show("string data for no part", SetControlData(view, 0, kControlEditTextCFStringTag, sizeof(s), &s));
    show("text data", SetControlData(view, kControlEditTextPart, kControlEditTextTextTag, 5, "third"));
    UniChar text[] = {'f', 'o', 'u', 'r'};
    printf("undo %d\n", TXNCanUndo(o, NULL));
    show("object data", TXNSetData(o, kTXNUnicodeTextData, text, sizeof(text), kTXNStartOffset, kTXNEndOffset));
    printf("undo %d\n", TXNCanUndo(o, NULL));
    TXNClearUndo(o);
    TXNSetSelection(o, 1, 3);
    selection("object selection");
    ControlEditTextSelectionRec r = {0, 2};
    printf("selection data %d\n", (int)SetControlData(view, kControlEditTextPart, kControlEditTextSelectionTag, sizeof(r), &r));
    selection("after it");
    s = CFSTR("XY");
    show("insert", SetControlData(view, kControlEditTextPart, kControlEditTextInsertCFStringRefTag, sizeof(s), &s));
    printf("focus %d\n", (int)SetKeyboardFocus(window, view, kControlFocusNextPart));
    selection("focused");
    TXNSetSelection(o, 1, 3);
    selection("object selection");
    r = (ControlEditTextSelectionRec){0, 2};
    printf("selection data %d\n", (int)SetControlData(view, kControlEditTextPart, kControlEditTextSelectionTag, sizeof(r), &r));
    selection("after it");
    r = (ControlEditTextSelectionRec){1, 32767};
    printf("selection data %d\n", (int)SetControlData(view, kControlEditTextPart, kControlEditTextSelectionTag, sizeof(r), &r));
    selection("after it");
    s = NULL;
    OSStatus e = GetControlData(view, kControlEditTextPart, kControlEditTextInsertCFStringRefTag, sizeof(s), &s, NULL);
    printf("selected text %d, %d long\n", (int)e, s ? (int)CFStringGetLength(s) : -1);
    s = CFSTR("abc");
    show("insert", SetControlData(view, kControlEditTextPart, kControlEditTextInsertCFStringRefTag, sizeof(s), &s));
    selection("after it");
    UInt32 count = 99;
    e = GetControlData(view, kControlEditTextPart, kControlEditTextCharCount, sizeof(count), &count, NULL);
    printf("count %d, %u\n", (int)e, (unsigned)count);
    printf("undo %d\n", TXNCanUndo(o, NULL));
    show("cleared", HIViewSetText(view, CFSTR("")));
    ClearKeyboardFocus(window);
    printf("drawn without focus %d\n", inked());
    static const TXNDataType types[] = {kTXNUnicodeTextData, kTXNTextData};
    for (int k = 0; k < 2; ++k) {
        CFDataRef data = (CFDataRef)1;
        e = TXNFlattenObjectToCFDataRef(o, types[k], &data);
        printf("flattened %d, %d\n", (int)e, data ? CFDataGetLength(data) > 0 : -1);
    }
    selection("after it");
    DisposeWindow(window);
    return 0;
}
