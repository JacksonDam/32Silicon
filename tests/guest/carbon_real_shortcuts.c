// sdk: 10.6
/* Menu shortcuts with Option, Control and Shift from keys that come from the system, whose characters these change.
   Each runs its command once, in both kinds of event loop. */
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <stdio.h>

static int classic, next;

static OSStatus command(EventHandlerCallRef call, EventRef event, void *data)
{
    HICommand c;
    GetEventParameter(event, kEventParamDirectObject, typeHICommand, NULL, sizeof(c), NULL, &c);
    if (classic) return eventNotHandledErr;
    printf("command %c%c%c%c\n", (char)(c.commandID >> 24), (char)(c.commandID >> 16), (char)(c.commandID >> 8),
           (char)c.commandID);
    if (c.commandID == 'next') QuitApplicationEventLoop();
    return noErr;
}

static void late(EventLoopTimerRef timer, void *data)
{
    printf("too late\n");
    exit(1);
}

int main(void)
{
    static const struct {
        UInt32 command;
        char key;
        UInt8 modifiers;
    } items[] = {{'G   ', 'G', 0},
                 {'optK', 'K', kMenuOptionModifier},
                 {'ctlF', 'F', kMenuControlModifier},
                 {'shfS', 'S', kMenuShiftModifier},
                 {'plus', '+', 0},
                 {'osT ', 'T', kMenuOptionModifier | kMenuShiftModifier},
                 {'excl', '!', 0},
                 {'next', 'J', kMenuOptionModifier}};
    enum { ITEMS = sizeof(items) / sizeof(items[0]) };
    setvbuf(stdout, NULL, _IOLBF, 0);
    MenuRef menu = NULL;
    CreateNewMenu(200, 0, &menu);
    SetMenuTitleWithCFString(menu, CFSTR("Things"));
    for (int k = 0; k < ITEMS; ++k) {
        AppendMenuItemTextWithCFString(menu, CFSTR("Thing"), 0, items[k].command, NULL);
        SetMenuItemCommandKey(menu, k + 1, false, items[k].key);
        SetMenuItemModifiers(menu, k + 1, items[k].modifiers);
    }
    InsertMenu(menu, 0);
    EventTypeSpec process = {kEventClassCommand, kEventCommandProcess};
    InstallApplicationEventHandler(NewEventHandlerUPP(command), 1, &process, NULL, NULL);
    WindowRef window;
    Rect bounds = {100, 100, 300, 400};
    CreateNewWindow(kDocumentWindowClass, kWindowStandardHandlerAttribute, &bounds, &window);
    ShowWindow(window);
    SelectWindow(window);
    InstallEventLoopTimer(GetMainEventLoop(), 25, 0, NewEventLoopTimerUPP(late), NULL, NULL);

    printf("RunApplicationEventLoop\n");
    RunApplicationEventLoop();

    printf("WaitNextEvent\n");
    classic = 1;
    while (!next) {
        EventRecord e;
        if (!WaitNextEvent(everyEvent, &e, 10, NULL) || e.what != keyDown) continue;
        UInt32 item = MenuEvent(&e);
        HiliteMenu(0);
        UInt32 c = 0;
        if (item) GetMenuItemCommandID(menu, LoWord(item), &c);
        printf("character %02x, MenuEvent %08x\n", (unsigned)(e.message & charCodeMask), (unsigned)item);
        next = c == 'next';
    }

    EventRef others = NULL;
    UInt8 character = 0xFA;
    UInt32 code = 4, modifiers = cmdKey | optionKey, hide = 0;
    CreateEvent(NULL, kEventClassKeyboard, kEventRawKeyDown, 0, kEventAttributeUserEvent, &others);
    SetEventParameter(others, kEventParamKeyMacCharCodes, typeChar, 1, &character);
    SetEventParameter(others, kEventParamKeyCode, typeUInt32, 4, &code);
    SetEventParameter(others, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
    MenuRef found = NULL;
    MenuItemIndex index = 0;
    if (IsMenuKeyEvent(NULL, others, kMenuEventQueryOnly, &found, &index)) GetMenuItemCommandID(found, index, &hide);
    printf("Cmd Opt H is Hide Others: %d\n", hide == kHICommandHideOthers);
    return 0;
}
