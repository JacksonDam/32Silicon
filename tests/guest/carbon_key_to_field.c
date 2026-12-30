// sdk: 10.6
#include <Carbon/Carbon.h>
#include <stdio.h>

static HIViewRef view;
static int depth;

static const char *text(void)
{
    static char buffer[80];
    CFStringRef s = HIViewCopyText(view);
    buffer[0] = 0;
    if (s) {
        CFStringGetCString(s, buffer, sizeof(buffer), kCFStringEncodingUTF8);
        CFRelease(s);
    }
    for (char *p = buffer; *p; ++p)
        if (*p == '\r') *p = '|';
    return buffer;
}

static OSStatus watch(EventHandlerCallRef next, EventRef event, void *where)
{
    char class[5] = "";
    UInt32 c = CFSwapInt32HostToBig(GetEventClass(event));
    memcpy(class, &c, 4);
    printf("%*s%s: %s %u\n", 2 + 2 * depth, "", (const char *)where, class, (unsigned)GetEventKind(event));
    ++depth;
    OSStatus e = CallNextEventHandler(next, event);
    --depth;
    printf("%*s%s: %d, \"%s\"\n", 2 + 2 * depth, "", (const char *)where, (int)e, text());
    return e;
}

static EventRef key(UInt32 kind, UniChar ch, UInt32 code)
{
    EventRef e;
    char mac = (char)ch;
    UInt32 modifiers = 0;
    CreateEvent(NULL, kEventClassKeyboard, kind, GetCurrentEventTime(), kEventAttributeUserEvent, &e);
    SetEventParameter(e, kEventParamKeyMacCharCodes, typeChar, 1, &mac);
    SetEventParameter(e, kEventParamKeyUnicodes, typeUnicodeText, sizeof(ch), &ch);
    SetEventParameter(e, kEventParamKeyCode, typeUInt32, sizeof(code), &code);
    SetEventParameter(e, kEventParamKeyModifiers, typeUInt32, sizeof(modifiers), &modifiers);
    return e;
}

static void send(const char *what, EventRef e, EventTargetRef target, OptionBits options)
{
    printf("%s\n", what);
    OSStatus status = SendEventToEventTargetWithOptions(e, target, options);
    printf("%s: %d, \"%s\"\n", what, (int)status, text());
    ReleaseEvent(e);
}

int main(void)
{
    static const EventTypeSpec types[] = {{kEventClassKeyboard, kEventRawKeyDown},
                                          {kEventClassKeyboard, kEventRawKeyRepeat},
                                          {kEventClassKeyboard, kEventRawKeyUp},
                                          {kEventClassTextInput, kEventTextInputUnicodeForKeyEvent},
                                          {kEventClassTextInput, kEventTextInputUnicodeText}};
    WindowRef window;
    HIViewRef content;
    Rect bounds = {100, 100, 300, 500}, r = {20, 20, 40, 220};
    CreateNewWindow(kDocumentWindowClass, kWindowCompositingAttribute | kWindowStandardHandlerAttribute, &bounds, &window);
    HIViewFindByID(HIViewGetRoot(window), kHIViewWindowContentID, &content);
    CreateEditUnicodeTextControl(window, &r, CFSTR("a"), false, NULL, &view);
    HIViewAddSubview(content, view);
    HIViewSetVisible(view, true);
    InstallEventHandler(GetControlEventTarget(view), watch, 5, types, "field", NULL);
    InstallEventHandler(GetWindowEventTarget(window), watch, 5, types, "window", NULL);
    InstallEventHandler(GetApplicationEventTarget(), watch, 5, types, "application", NULL);
    ShowWindow(window);
    SetKeyboardFocus(window, view, kControlFocusNextPart);
    send("focused", key(kEventRawKeyDown, '1', kVK_ANSI_1), GetControlEventTarget(view), 0);
    send("field alone", key(kEventRawKeyDown, '2', kVK_ANSI_2), GetControlEventTarget(view), kEventTargetDontPropagate);
    send("repeat", key(kEventRawKeyRepeat, '3', kVK_ANSI_3), GetControlEventTarget(view), 0);
    send("up", key(kEventRawKeyUp, '3', kVK_ANSI_3), GetControlEventTarget(view), 0);
    send("window", key(kEventRawKeyDown, '4', kVK_ANSI_4), GetWindowEventTarget(window), 0);
    send("application", key(kEventRawKeyDown, '5', kVK_ANSI_5), GetApplicationEventTarget(), 0);
    send("delete", key(kEventRawKeyDown, kBackspaceCharCode, kVK_Delete), GetControlEventTarget(view), 0);
    DisposeWindow(window);
    return 0;
}
