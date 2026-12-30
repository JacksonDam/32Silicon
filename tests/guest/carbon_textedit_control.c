// sdk: 10.6
// The text of an edit text control changed through its TEHandle (ControlDefinitions.h,
// kControlEditTextTEHandleTag) shows at once: Inside Macintosh: Text, ch. 2, TEKey, TEDelete, TECut,
// TEPaste and TEInsert each redraw the text of an active edit record, and TEUpdate draws it. Compared
// with what the control shows when it draws itself.
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <stdio.h>

static WindowRef window;
static ControlRef field;
static TEHandle te;
static const Rect bounds = {20, 20, 40, 220};

static int dark(void)
{
    int n = 0;
    SetPortWindowPort(window);
    for (int y = bounds.top + 3; y < bounds.bottom - 3; ++y) {
        for (int x = bounds.left + 4; x < bounds.right - 4; ++x) {
            RGBColor c;
            GetCPixel((short)x, (short)y, &c);
            n += c.red < 0x8000;
        }
    }
    return n;
}

static void compare(const char *name)
{
    int now = dark();
    Draw1Control(field);
    int then = dark(), caret = 20;
    printf("%s: %d characters, text shows %d, as drawn by the control %d\n", name, (*te)->teLength, now > 2 * caret,
           now - then <= caret && then - now <= caret);
}

static void start(const char *text)
{
    TESetText(text, (long)strlen(text), te);
    TESetSelect(0, 32767, te);
    Draw1Control(field);
}

static void edit(void)
{
    start("MMMMMM");
    TEDelete(te);
    compare("TEDelete");
    TEInsert("MMMM", 4, te);
    compare("TEInsert");
    TEKey('M', te);
    TEKey('M', te);
    compare("TEKey");
    for (int k = 0; k < 6; ++k) TEKey(8, te);
    compare("TEKey, backspace");
    start("MMMMMM");
    TECut(te);
    compare("TECut");
    TEPaste(te);
    compare("TEPaste");
    start("");
    TESetText("MMMMMM", 6, te);
    SetPortWindowPort(window);
    TEUpdate(&bounds, te);
    compare("TEUpdate");
}

int main(void)
{
    Rect r = {60, 60, 460, 660};
    ControlRef root;
    EventRecord e;
    window = NewCWindow(NULL, &r, (ConstStr255Param) "\001w", true, documentProc, (WindowRef)-1, true, 0);
    SetPortWindowPort(window);
    CreateRootControl(window, &root);
    field = NewControl(window, &bounds, (ConstStr255Param) "\000", true, 0, 0, 0, kControlEditTextProc, 0);
    GetControlData(field, 0, kControlEditTextTEHandleTag, sizeof(te), &te, NULL);
    if (!te) {
        printf("no edit record\n");
        return 0;
    }
    for (int k = 0; k < 5; ++k) WaitNextEvent(everyEvent, &e, 1, NULL);
    TEActivate(te);
    printf("without the keyboard focus\n");
    edit();
    SetKeyboardFocus(window, field, kControlFocusNextPart);
    TEActivate(te);
    printf("with the keyboard focus\n");
    edit();
    return 0;
}
