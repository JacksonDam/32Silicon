// sdk: 10.6
/* Which items a key press fits when Shift, Option or Control is held: the item's key is what the key alone types, with all
   the modifiers, or the character they make, without the ones it takes. An item that names them all goes first. */
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <stdio.h>

static const struct {
    const char *name;
    UInt32 modifiers;
    UInt8 code, character;
} presses[] = {{"Cmd K", cmdKey, 40, 'k'},
               {"Cmd Opt K", cmdKey | optionKey, 40, 0xFB},
               {"Cmd Ctrl F", cmdKey | controlKey, 3, 6},
               {"Cmd Shift S", cmdKey | shiftKey, 1, 's'},
               {"Cmd Opt Shift T", cmdKey | optionKey | shiftKey, 17, 0xFF},
               {"Cmd Opt H", cmdKey | optionKey, 4, 0xFA},
               {"Cmd =", cmdKey, 24, '='},
               {"Cmd Shift =", cmdKey | shiftKey, 24, '='},
               {"Cmd Shift 1", cmdKey | shiftKey, 18, '1'},
               {"Shift =", shiftKey, 24, '+'},
               {"Cmd A that types k", cmdKey, 0, 'k'}};
enum { PRESSES = sizeof(presses) / sizeof(presses[0]) };
static const UInt8 keys[] = {'K', 'F', 'S', 'T', 'H', 'A', '=', '+', '1', '!', 0xFB};

static MenuRef menu, other;

static EventRef press(int k)
{
    EventRef event = NULL;
    UInt32 code = presses[k].code;
    CreateEvent(NULL, kEventClassKeyboard, kEventRawKeyDown, 0, kEventAttributeUserEvent, &event);
    SetEventParameter(event, kEventParamKeyMacCharCodes, typeChar, 1, &presses[k].character);
    SetEventParameter(event, kEventParamKeyCode, typeUInt32, 4, &code);
    SetEventParameter(event, kEventParamKeyModifiers, typeUInt32, 4, &presses[k].modifiers);
    return event;
}

static void set_key(MenuRef m, UInt8 key, UInt8 modifiers)
{
    SetMenuItemCommandKey(m, 1, false, key);
    SetMenuItemModifiers(m, 1, modifiers);
}

static void first(int k, UInt8 key, UInt8 modifiers, UInt8 other_key, UInt8 other_modifiers)
{
    MenuRef found = NULL;
    MenuItemIndex item = 0;
    set_key(menu, key, modifiers);
    set_key(other, other_key, other_modifiers);
    EventRef event = press(k);
    int is = IsMenuKeyEvent(NULL, event, kMenuEventQueryOnly, &found, &item);
    printf("%s with %c/%d left, %c/%d right: %s\n", presses[k].name, key, modifiers, other_key, other_modifiers,
           !is ? "none" : found == menu ? "left" : "right");
    ReleaseEvent(event);
}

int main(void)
{
#ifndef NATIVE
    KeyboardLayoutRef us = NULL;
    KLGetKeyboardLayoutWithName(CFSTR("U.S."), &us);
    if (us) KLSetCurrentKeyboardLayout(us);
#endif
    CreateNewMenu(200, 0, &menu);
    AppendMenuItemTextWithCFString(menu, CFSTR("Left"), 0, 'left', NULL);
    CreateNewMenu(201, 0, &other);
    AppendMenuItemTextWithCFString(other, CFSTR("Right"), 0, 'rght', NULL);
    InsertMenu(menu, 0);

    for (int k = 0; k < PRESSES; ++k) {
        EventRef event = press(k);
        EventRecord record = {keyDown, (UInt32)presses[k].code << 8 | presses[k].character, 0, {0, 0},
                              (EventModifiers)presses[k].modifiers};
        int differ = 0;
        printf("%s:", presses[k].name);
        for (unsigned i = 0; i < sizeof(keys); ++i) {
            for (int m = 0; m < 16; ++m) {
                set_key(menu, keys[i], m);
                int is = IsMenuKeyEvent(menu, event, kMenuEventQueryOnly, NULL, NULL);
                if (is != (HiWord(MenuEvent(&record)) == 200)) differ = 1;
                if (!is) continue;
                printf(" ");
                if (!(m & kMenuNoCommandModifier)) printf("Cmd ");
                if (m & kMenuShiftModifier) printf("Shift ");
                if (m & kMenuOptionModifier) printf("Opt ");
                if (m & kMenuControlModifier) printf("Ctrl ");
                if (keys[i] < 0x80) printf("%c,", keys[i]);
                else printf("%02x,", keys[i]);
            }
        }
        printf("%s\n", differ ? " MenuEvent differs" : "");
        ReleaseEvent(event);
    }

    InsertMenu(other, 0);
    first(0, 'K', 0, 'K', 0);
    first(7, '+', 0, '=', kMenuShiftModifier);
    first(7, '=', kMenuShiftModifier, '+', 0);
    first(7, '+', kMenuShiftModifier, '+', 0);
    first(8, '1', 0, '!', 0);
    return 0;
}
