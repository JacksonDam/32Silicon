// sdk: 10.6
// A program that gives its group boxes and tab panes a colour: its handler for
// kEventControlApplyBackground is asked by every control embedded there that draws in a window
// without compositing, and the controls stand on that colour (CarbonEvents.h,
// "kEventClassControl / kEventControlApplyBackground"; Controls.h, "SetUpControlBackground").
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <stdio.h>

static WindowRef window;
static ControlRef inside[3];
static int asked[3], wrong_port, answers = 1;

static OSStatus handler(EventHandlerCallRef call, EventRef event, void *user)
{
    (void)call;
    (void)user;
    ControlRef sub = NULL;
    CGrafPtr port = NULL;
    GetEventParameter(event, kEventParamControlSubControl, typeControlRef, NULL, sizeof(sub), NULL, &sub);
    GetEventParameter(event, kEventParamGrafPort, typeGrafPtr, NULL, sizeof(port), NULL, &port);
    if (port != GetWindowPort(window)) ++wrong_port;
    for (int k = 0; k < 3; ++k) asked[k] |= sub == inside[k];
    if (!answers) return eventNotHandledErr;
    RGBColor red = {0xFFFF, 0, 0};
    CGrafPtr old;
    GDHandle device;
    Pattern white;
    GetGWorld(&old, &device);
    SetPort(port);
    RGBBackColor(&red);
    BackPat(GetQDGlobalsWhite(&white));
    SetGWorld(old, device);
    return noErr;
}

static int red_at(int h, int v)
{
    RGBColor c;
    SetPortWindowPort(window);
    GetCPixel((short)h, (short)v, &c);
    return c.red > 0xE000 && c.green < 0x2000 && c.blue < 0x2000;
}

static void pane_draw(ControlRef c, SInt16 part)
{
    (void)part;
    Rect r;
    GetControlBounds(c, &r);
    SetUpControlBackground(c, 32, true);
    EraseRect(&r);
}

static void fill(const char *name, ControlRef group, int left, int top)
{
    EventTypeSpec type = {kEventClassControl, kEventControlApplyBackground};
    Rect r;
    InstallControlEventHandler(group, handler, 1, &type, NULL, NULL);
    SetRect(&r, left + 20, top + 50, left + 180, top + 68);
    CreateCheckBoxControl(window, &r, CFSTR("Box"), 1, true, &inside[0]);
    SetRect(&r, left + 20, top + 80, left + 180, top + 96);
    CreateStaticTextControl(window, &r, CFSTR("Text"), NULL, &inside[1]);
    SetRect(&r, left + 20, top + 110, left + 180, top + 126);
    CreateUserPaneControl(window, &r, 0, &inside[2]);
    ControlUserPaneDrawUPP draw = NewControlUserPaneDrawUPP(pane_draw);
    SetControlData(inside[2], 0, kControlUserPaneDrawProcTag, sizeof(draw), &draw);
    for (int k = 0; k < 3; ++k) EmbedControl(inside[k], group);
    for (int k = 0; k < 3; ++k) asked[k] = 0;
    wrong_port = 0;
    DrawControls(window);
    printf("%s: asked for check box %d text %d user pane %d, wrong port %d\n", name, asked[0], asked[1], asked[2], wrong_port);
    printf("%s: red behind check box %d text %d user pane %d, beside them %d\n", name, red_at(left + 175, top + 60),
           red_at(left + 175, top + 90), red_at(left + 100, top + 118), red_at(left + 190, top + 60));
    answers = 0;
    Draw1Control(inside[0]);
    printf("%s, not answered: red %d", name, red_at(left + 175, top + 60));
    answers = 1;
    Draw1Control(inside[0]);
    printf(", answered: red %d\n", red_at(left + 175, top + 60));
}

int main(void)
{
    Rect r = {60, 60, 460, 660};
    ControlRef root, c;
    window = NewCWindow(NULL, &r, (ConstStr255Param) "\001w", true, documentProc, (WindowRef)-1, true, 0);
    SetThemeWindowBackground(window, kThemeBrushDialogBackgroundActive, true);
    SetPortWindowPort(window);
    CreateRootControl(window, &root);
    SetRect(&r, 10, 10, 210, 170);
    CreateGroupBoxControl(window, &r, CFSTR("Group"), false, &c);
    fill("group box", c, 10, 10);
    SetRect(&r, 10, 190, 210, 350);
    CreateCheckGroupBoxControl(window, &r, CFSTR("Group"), 1, true, true, &c);
    fill("check group box", c, 10, 190);
    ControlTabEntry tabs[2] = {{NULL, CFSTR("One"), true}, {NULL, CFSTR("Two"), true}};
    SetRect(&r, 230, 10, 430, 170);
    CreateTabsControl(window, &r, kControlTabSizeLarge, kControlTabDirectionNorth, 2, tabs, &c);
    fill("tabs", c, 230, 10);
    return 0;
}
