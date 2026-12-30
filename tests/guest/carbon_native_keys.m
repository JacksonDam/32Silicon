// sdk: 10.6
// Keys and clicks that come from the keyboard and the mouse, not from the program: Command-Q in a program without menus,
// a menu's Command keys, Return and Escape for a window's default and cancel button, and the details of a double click.
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#import <Cocoa/Cocoa.h>
#include <Carbon/Carbon.h>
#include "carbon_ui_input.h"

static WindowRef window;
static int step, raw_keys;

static void press_with(CGKeyCode code, unichar character, unichar plain, NSUInteger flags)
{
    for (int down = 1; down >= 0; --down) {
        if (ui_real()) {
            CGEventRef e = CGEventCreateKeyboardEvent(NULL, code, down);
            CGEventSetFlags(e, flags);
            CGEventPost(kCGHIDEventTap, e);
            CFRelease(e);
        } else {
            NSString *s = [NSString stringWithCharacters:&character length:1], *t = [NSString stringWithCharacters:&plain length:1];
            [NSApp postEvent:[NSEvent keyEventWithType:down ? NSKeyDown : NSKeyUp location:NSZeroPoint modifierFlags:flags
                                             timestamp:0 windowNumber:0 context:nil characters:s charactersIgnoringModifiers:t
                                             isARepeat:NO keyCode:code]
                     atStart:NO];
        }
    }
}

static void press(CGKeyCode code, unichar character, NSUInteger flags) { press_with(code, character, character, flags); }

static void double_click(float x, float y)
{
    for (int k = 0; k < 4; ++k) {
        if (ui_real()) {
            CGEventRef e = CGEventCreateMouseEvent(NULL, k & 1 ? kCGEventLeftMouseUp : kCGEventLeftMouseDown, CGPointMake(x, y),
                                                   kCGMouseButtonLeft);
            CGEventSetFlags(e, kCGEventFlagMaskShift);
            CGEventSetIntegerValueField(e, kCGMouseEventClickState, k / 2 + 1);
            CGEventPost(kCGHIDEventTap, e);
            CFRelease(e);
        } else {
            [NSApp postEvent:[NSEvent mouseEventWithType:k & 1 ? NSLeftMouseUp : NSLeftMouseDown
                                                location:NSMakePoint(x, CGDisplayBounds(kCGDirectMainDisplay).size.height - y)
                                           modifierFlags:NSShiftKeyMask timestamp:0 windowNumber:0 context:nil eventNumber:0
                                              clickCount:k / 2 + 1 pressure:1]
                     atStart:NO];
        }
    }
}

static OSStatus key(EventHandlerCallRef next, EventRef event, void *data)
{
    ++raw_keys;
    return eventNotHandledErr;
}

static OSStatus command(EventHandlerCallRef next, EventRef event, void *data)
{
    HICommand c;
    GetEventParameter(event, kEventParamDirectObject, typeHICommand, NULL, sizeof(c), NULL, &c);
    printf("command %c%c%c%c\n", (int)(c.commandID >> 24), (int)(c.commandID >> 16 & 255), (int)(c.commandID >> 8 & 255),
           (int)(c.commandID & 255));
    return c.commandID == kHICommandQuit ? eventNotHandledErr : noErr;
}

static OSStatus content(EventHandlerCallRef next, EventRef event, void *data)
{
    UInt32 clicks = 0, modifiers = 0;
    GetEventParameter(event, kEventParamClickCount, typeUInt32, NULL, sizeof(clicks), NULL, &clicks);
    GetEventParameter(event, kEventParamKeyModifiers, typeUInt32, NULL, sizeof(modifiers), NULL, &modifiers);
    printf("content click %d, shift %d\n", (int)clicks, (modifiers & shiftKey) != 0);
    return noErr;
}

static OSStatus quit(EventHandlerCallRef next, EventRef event, void *data)
{
    printf("quit, %d of the keys were not commands\n", raw_keys);
    return CallNextEventHandler(next, event);
}

static void add_item(MenuRef menu, CFStringRef text, UInt32 command, UInt16 key, UInt8 modifiers)
{
    MenuItemIndex item;
    AppendMenuItemTextWithCFString(menu, text, 0, command, &item);
    SetMenuItemCommandKey(menu, item, false, key);
    SetMenuItemModifiers(menu, item, modifiers);
}

static void add_menu(void)
{
    MenuRef menu;
    CreateNewMenu(300, 0, &menu);
    SetMenuTitleWithCFString(menu, CFSTR("Test"));
    add_item(menu, CFSTR("Look"), 'look', 'K', 0);
    add_item(menu, CFSTR("Join"), 'join', 'J', kMenuOptionModifier);
    add_item(menu, CFSTR("Full Screen"), 'full', 'F', kMenuControlModifier);
    add_item(menu, CFSTR("Help"), 'help', '?', 0);
    add_item(menu, CFSTR("Back"), 'back', kLeftArrowCharCode, 0);
    InsertMenu(menu, 0);
}

/* A classic program finds the item in the event record, whose character is the one that Option gives. */
static void classic_key(void)
{
    UInt32 state = 0, plain = KeyTranslate(NULL, 38, &state);
    state = 0;
    EventRecord e = {keyDown, 38 << 8 | (KeyTranslate(NULL, 38 | cmdKey | optionKey, &state) & 0xFF), 0, {0, 0}, cmdKey | optionKey};
    SetMenuItemCommandKey(GetMenuHandle(300), 2, false, (UInt16)(plain & 0xFF));
    printf("item %d\n", (int)(MenuEvent(&e) & 0xFFFF));
    HiliteMenu(0);
}

static ControlRef add_button(CFStringRef title, short x, UInt32 id)
{
    Rect r = {200, x, 220, x + 80};
    ControlRef button;
    CreatePushButtonControl(window, &r, title, &button);
    SetControlCommandID(button, id);
    return button;
}

static void next_step(EventLoopTimerRef timer, void *data)
{
    switch (step++) {
    case 0:
        double_click(300, 160);
        break;
    case 1:
        SetWindowCancelButton(window, add_button(CFSTR("Cancel"), 20, 'no  '));
        SetWindowDefaultButton(window, add_button(CFSTR("OK"), 120, 'yes '));
        press(36, '\r', 0);
        break;
    case 2:
        press(53, 27, 0);
        break;
    case 3:
        add_menu();
        press(40, 'k', NSCommandKeyMask);
        break;
    case 4:
        press_with(38, 0x2206, 'j', NSCommandKeyMask | NSAlternateKeyMask);
        break;
    case 5:
        press_with(3, 6, 'f', NSCommandKeyMask | NSControlKeyMask);
        break;
    case 6:
        press_with(44, '/', '?', NSCommandKeyMask | NSShiftKeyMask);
        break;
    case 7:
        press(123, NSLeftArrowFunctionKey, NSCommandKeyMask | NSShiftKeyMask);
        press_with(40, 'k', 'K', NSCommandKeyMask | NSShiftKeyMask);
        press(123, NSLeftArrowFunctionKey, NSCommandKeyMask);
        break;
    case 8:
        classic_key();
        DeleteMenu(300);
        press(12, 'q', NSCommandKeyMask);
        break;
    default:
        printf("still running\n");
        QuitApplicationEventLoop();
    }
}

int main(void)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    [NSApplication sharedApplication];
    EventTypeSpec raw = {kEventClassKeyboard, kEventRawKeyDown}, process = {kEventClassCommand, kEventCommandProcess},
                  ends = {kEventClassApplication, kEventAppQuit}, click = {kEventClassWindow, kEventWindowHandleContentClick};
    Rect bounds = {100, 120, 400, 520};
    CreateNewWindow(kDocumentWindowClass, kWindowStandardDocumentAttributes | kWindowStandardHandlerAttribute, &bounds, &window);
    ShowWindow(window);
    SelectWindow(window);
    ui_ready();
    InstallApplicationEventHandler(key, 1, &raw, NULL, NULL);
    InstallWindowEventHandler(window, content, 1, &click, NULL, NULL);
    InstallApplicationEventHandler(command, 1, &process, NULL, NULL);
    InstallApplicationEventHandler(quit, 1, &ends, NULL, NULL);
    EventLoopTimerRef timer;
    InstallEventLoopTimer(GetMainEventLoop(), 0.3, 0.5, next_step, NULL, &timer);
    RunApplicationEventLoop();
    puts("done");
    [pool release];
    return 0;
}
