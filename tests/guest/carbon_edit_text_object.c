// sdk: 10.6
#include <Carbon/Carbon.h>
#include <stdio.h>

static HIViewRef view;
static TXNObject o;

static void show(const char *what, OSStatus status)
{
    char in_object[80] = "none", in_view[80] = "none";
    CFDataRef data = NULL;
    if (o && TXNFlattenObjectToCFDataRef(o, kTXNUnicodeTextData, &data) == noErr && data) {
        CFStringRef s = CFStringCreateWithBytes(NULL, CFDataGetBytePtr(data), CFDataGetLength(data), kCFStringEncodingUTF16, true);
        CFStringGetCString(s, in_object, sizeof(in_object), kCFStringEncodingUTF8);
        CFRelease(s);
        CFRelease(data);
    }
    CFStringRef s = HIViewCopyText(view);
    if (s) {
        CFStringGetCString(s, in_view, sizeof(in_view), kCFStringEncodingUTF8);
        CFRelease(s);
    }
    printf("%s: %d, object \"%s\", view \"%s\", size %d\n", what, (int)status, in_object, in_view, o ? (int)TXNDataSize(o) : -1);
}

static void selection(const char *what)
{
    TXNOffset a = 0, b = 0;
    if (o) TXNGetSelection(o, &a, &b);
    ControlEditTextSelectionRec r = {-1, -1};
    OSStatus e = GetControlData(view, kControlEditTextPart, kControlEditTextSelectionTag, sizeof(r), &r, NULL);
    printf("%s: object %d %d, data %d: %d %d\n", what, (int)a, (int)b, (int)e, r.selStart, r.selEnd);
}

static void counts(const char *what)
{
    static ItemCount before;
    ItemCount text = 0;
    TXNGetActionChangeCount(o, kTXNTextInputCountMask, &text);
    printf("%s: %d more, undo %d\n", what, (int)(text - before), TXNCanUndo(o, NULL));
    before = text;
}

static void key(UniChar ch, UInt32 code)
{
    EventRef e;
    char mac = (char)ch;
    UInt32 modifiers = 0;
    CreateEvent(NULL, kEventClassKeyboard, kEventRawKeyDown, GetCurrentEventTime(), kEventAttributeUserEvent, &e);
    SetEventParameter(e, kEventParamKeyMacCharCodes, typeChar, 1, &mac);
    SetEventParameter(e, kEventParamKeyUnicodes, typeUnicodeText, sizeof(ch), &ch);
    SetEventParameter(e, kEventParamKeyCode, typeUInt32, sizeof(code), &code);
    SetEventParameter(e, kEventParamKeyModifiers, typeUInt32, sizeof(modifiers), &modifiers);
    SendEventToEventTarget(e, GetControlEventTarget(view));
    ReleaseEvent(e);
}

int main(void)
{
    WindowRef window;
    HIViewRef content;
    Rect bounds = {100, 100, 300, 500};
    CreateNewWindow(kDocumentWindowClass, kWindowCompositingAttribute | kWindowStandardHandlerAttribute, &bounds, &window);
    HIViewFindByID(HIViewGetRoot(window), kHIViewWindowContentID, &content);
    Rect r = {20, 20, 40, 220};
    printf("made %d\n", (int)CreateEditUnicodeTextControl(window, &r, CFSTR("text"), false, NULL, &view));
    o = HITextViewGetTXNObject(view);
    printf("object %d, the same again %d\n", o != NULL, HITextViewGetTXNObject(view) == o);
    HIViewAddSubview(content, view);
    HIViewSetVisible(view, true);
    ShowWindow(window);
    show("start", 0);
    selection("start");
    show("set text", HIViewSetText(view, CFSTR("first")));
    UniChar text[] = {'f', 'o', 'u', 'r'};
    show("object data", TXNSetData(o, kTXNUnicodeTextData, text, sizeof(text), kTXNStartOffset, kTXNEndOffset));
    printf("undo %d\n", TXNCanUndo(o, NULL));
    printf("focus %d\n", (int)SetKeyboardFocus(window, view, kControlFocusNextPart));
    selection("focused");
    TXNSetSelection(o, 1, 3);
    selection("object selection");
    ControlEditTextSelectionRec s = {0, 2};
    SetControlData(view, kControlEditTextPart, kControlEditTextSelectionTag, sizeof(s), &s);
    selection("selection data");
    TXNSelectAll(o);
    selection("all");
    TXNClearActionChangeCount(o, kTXNAllCountMask);
    counts("before keys");
    key('2', kVK_ANSI_2);
    show("key", 0);
    selection("after it");
    counts("after it");
    key('0', kVK_ANSI_0);
    show("another", 0);
    counts("after it");
    key(kReturnCharCode, kVK_Return);
    show("return", 0);
    counts("after it");
    TXNClearUndo(o);
    counts("undo cleared");
    TXNSetData(o, kTXNUnicodeTextData, text, sizeof(text), kTXNStartOffset, kTXNEndOffset);
    counts("data set");
    HIRect view_rect = {{0, 0}, {0, 0}}, dest = {{0, 0}, {0, 0}};
    TXNGetHIRect(o, kTXNViewRectKey, &view_rect);
    TXNGetHIRect(o, kTXNDestinationRectKey, &dest);
    printf("view %g,%g %gx%g dest %g,%g\n", view_rect.origin.x, view_rect.origin.y, view_rect.size.width, view_rect.size.height, dest.origin.x,
           dest.origin.y);
    TXNControlTag tags[] = {kTXNJustificationTag, kTXNWordWrapStateTag, kTXNIOPrivilegesTag, kTXNMarginsTag};
    for (int k = 0; k < 4; ++k) {
        TXNMargins m = {0, 0, 0, 0};
        TXNControlData d = {0};
        if (k == 3) d.marginsPtr = &m;
        OSStatus e = TXNGetTXNObjectControls(o, 1, &tags[k], &d);
        if (k == 3) printf("margins %d: %d %d %d %d\n", (int)e, m.topMargin, m.leftMargin, m.bottomMargin, m.rightMargin);
        else printf("control %d: %u\n", (int)e, (unsigned)d.uValue);
    }
    DisposeControl(view);
    DisposeWindow(window);
    return 0;
}
