// sdk: 10.6
// Controls inside a group box or a tab pane stand on that pane's background: what they erase before
// drawing, and what SetUpControlBackground gives a program's drawing (Controls.h,
// "SetUpControlBackground"). A theme brush is the same colour for a window and for a port
// (Appearance.h: SetThemeWindowBackground, SetThemeBackground).
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <stdlib.h>

static WindowRef window;

static RGBColor pixel(int h, int v)
{
    RGBColor c;
    SetPortWindowPort(window);
    GetCPixel((short)h, (short)v, &c);
    return c;
}

static int close_to(RGBColor a, RGBColor b)
{
    return abs((a.red >> 8) - (b.red >> 8)) < 5 && abs((a.green >> 8) - (b.green >> 8)) < 5 &&
           abs((a.blue >> 8) - (b.blue >> 8)) < 5;
}

static void pane_draw(ControlRef c, SInt16 part)
{
    (void)part;
    Rect r;
    GetControlBounds(c, &r);
    SetUpControlBackground(c, 32, true);
    EraseRect(&r);
}

static void fill(const char *name, ControlRef group, int left, int top, int embed)
{
    ControlRef c[4];
    Rect r;
    SetRect(&r, left + 20, top + 50, left + 180, top + 68);
    CreateCheckBoxControl(window, &r, CFSTR("Box"), 1, true, &c[0]);
    SetRect(&r, left + 20, top + 80, left + 180, top + 96);
    CreateStaticTextControl(window, &r, CFSTR("Text"), NULL, &c[1]);
    SetRect(&r, left + 20, top + 110, left + 180, top + 126);
    CreateSliderControl(window, &r, 5, 0, 10, kControlSliderDoesNotPoint, 0, false, NULL, &c[2]);
    SetRect(&r, left + 20, top + 135, left + 180, top + 150);
    CreateUserPaneControl(window, &r, 0, &c[3]);
    ControlUserPaneDrawUPP draw = NewControlUserPaneDrawUPP(pane_draw);
    SetControlData(c[3], 0, kControlUserPaneDrawProcTag, sizeof(draw), &draw);
    for (int k = 0; k < 4 && embed; ++k) EmbedControl(c[k], group);
    DrawControls(window);
    RGBColor pane = pixel(left + 190, top + 60);
    printf("%s: check box %d text %d slider %d drawn by the program %d\n", name, close_to(pixel(left + 175, top + 60), pane),
           close_to(pixel(left + 175, top + 90), pane), close_to(pixel(left + 21, top + 111), pane),
           close_to(pixel(left + 100, top + 142), pane));
    SetControlValue(c[0], 0);
    HiliteControl(c[2], 255);
    printf("%s, drawn again: %d %d\n", name, close_to(pixel(left + 175, top + 60), pane),
           close_to(pixel(left + 21, top + 111), pane));
}

int main(void)
{
    Rect r = {60, 60, 460, 660};
    ControlRef root, c;
    window = NewCWindow(NULL, &r, (ConstStr255Param) "\001w", true, documentProc, (WindowRef)-1, true, 0);
    SetThemeWindowBackground(window, kThemeBrushDialogBackgroundActive, true);
    SetPortWindowPort(window);
    GetWindowPortBounds(window, &r);
    SetThemeBackground(kThemeBrushDialogBackgroundActive, 32, true);
    EraseRect(&r);
    RGBColor port = pixel(300, 380);
    HideWindow(window);
    ShowWindow(window);
    EventRecord e;
    UInt32 end = TickCount() + 30;
    while (TickCount() < end) {
        if (!WaitNextEvent(everyEvent, &e, 1, NULL) || e.what != updateEvt) continue;
        BeginUpdate(window);
        EndUpdate(window);
    }
    printf("brush %d\n", close_to(port, pixel(300, 380)));
    CreateRootControl(window, &root);
    SetRect(&r, 10, 10, 210, 170);
    CreateGroupBoxControl(window, &r, CFSTR("Group"), false, &c);
    fill("group box", c, 10, 10, 1);
    SetRect(&r, 10, 190, 210, 350);
    CreateCheckGroupBoxControl(window, &r, CFSTR("Group"), 1, true, true, &c);
    fill("check group box", c, 10, 190, 1);
    ControlTabEntry tabs[2] = {{NULL, CFSTR("One"), true}, {NULL, CFSTR("Two"), true}};
    SetRect(&r, 230, 10, 430, 170);
    CreateTabsControl(window, &r, kControlTabSizeLarge, kControlTabDirectionNorth, 2, tabs, &c);
    fill("tabs", c, 230, 10, 1);
    return 0;
}
