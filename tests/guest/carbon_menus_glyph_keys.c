// sdk: 10.6
/* Which key presses choose a menu item that has a glyph but no key and no key code. */
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <stdio.h>

static const struct {
    const char *name;
    SInt16 glyph;
    UInt8 code, character;
    UniChar unicode;
} keys[] = {{"F1", 0x6F, 122, 0x10, 0x10},       {"F2", 0x70, 120, 0x10, 0x10},  {"F9", 0x77, 101, 0x10, 0x10},
            {"F12", 0x7A, 111, 0x10, 0x10},      {"F9 as U+F70C", 0x77, 101, 0x10, 0xF70C},
            {"Return", 0x0B, 36, 13, 13},        {"Enter", 0x04, 76, 3, 3},      {"Delete", 0x17, 51, 8, 8},
            {"Forward Delete", 0x0A, 117, 127, 127}, {"Tab", 0x02, 48, 9, 9},    {"Space", 0x09, 49, ' ', ' '},
            {"Escape", 0x1B, 53, 27, 27},        {"Left", 0x64, 123, 28, 28},    {"Right", 0x65, 124, 29, 29},
            {"Up", 0x68, 126, 30, 30},           {"Down", 0x6A, 125, 31, 31},    {"Page Up", 0x62, 116, 11, 11},
            {"Page Down", 0x6B, 121, 12, 12},    {"Home", 0x66, 115, 1, 1},      {"End", 0x69, 119, 4, 4},
            {"Help", 0x67, 114, 5, 5}};
enum { KEYS = sizeof(keys) / sizeof(keys[0]) };

static MenuRef menu;

static int fits_event(UInt32 code, UInt8 character, UniChar unicode, UInt32 modifiers)
{
    MenuRef found = NULL;
    MenuItemIndex item = 0;
    EventRef event = NULL;
    CreateEvent(NULL, kEventClassKeyboard, kEventRawKeyDown, 0, kEventAttributeUserEvent, &event);
    SetEventParameter(event, kEventParamKeyMacCharCodes, typeChar, 1, &character);
    SetEventParameter(event, kEventParamKeyUnicodes, typeUnicodeText, 2, &unicode);
    SetEventParameter(event, kEventParamKeyCode, typeUInt32, 4, &code);
    SetEventParameter(event, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
    int is = IsMenuKeyEvent(menu, event, kMenuEventQueryOnly, &found, &item);
    ReleaseEvent(event);
    return is ? item : 0;
}

static int fits(int k, UInt32 modifiers) { return fits_event(keys[k].code, keys[k].character, keys[k].unicode, modifiers); }

static void item(SInt16 glyph, UInt8 modifiers)
{
    SetMenuItemModifiers(menu, 1, modifiers);
    SetMenuItemCommandKey(menu, 1, false, 0);
    SetMenuItemKeyGlyph(menu, 1, glyph);
}

int main(void)
{
    CreateNewMenu(200, 0, &menu);
    AppendMenuItemTextWithCFString(menu, CFSTR("Item"), 0, 'item', NULL);
    for (int k = 0; k < KEYS; ++k) {
        item(keys[k].glyph, kMenuNoCommandModifier);
        int plain = fits(k, 0);
        item(keys[k].glyph, kMenuNoCommandModifier | kMenuOptionModifier);
        int option = fits(k, optionKey);
        item(keys[k].glyph, 0);
        int command = fits(k, cmdKey), other = 0;
        item(keys[k].glyph, kMenuNoCommandModifier);
        for (int n = 0; n < KEYS; ++n)
            if (keys[n].glyph != keys[k].glyph && fits(n, 0)) ++other;
        int code = fits_event(keys[k].code, 'x', 'x', 0), character = fits_event(7, keys[k].character, keys[k].unicode, 0);
        printf("%s: alone %d, with Option %d, with Command %d, other keys %d", keys[k].name, plain, option, command, other);
        if (keys[k].code != 114 && keys[k].code != 117) printf(", key code only %d, character only %d", code, character);
        printf("\n");
    }
    SetMenuItemModifiers(menu, 1, kMenuNoCommandModifier);
    SetMenuItemKeyGlyph(menu, 1, 0);
    SetMenuItemCommandKey(menu, 1, true, 101);
    printf("key code of F9: F9 %d, F1 %d\n", fits(2, 0), fits(0, 0));
    return 0;
}
