// sdk: 10.6
// Pictures and icons in controls, read back from the window's pixels in both kinds of windows: every
// shape of a picture control, an image well and a bevel button is drawn, system icons stand upright,
// text placed below a graphic doesn't cover it (Controls.h, "ControlButtonTextPlacement"), a clock's
// field is white, and nothing appears while OpenPicture records (QuickDraw Reference: "OpenPicture
// calls HidePen").
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#pragma clang diagnostic ignored "-Wfour-char-constants"
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <stdlib.h>

enum { W = 320, H = 200 };
static WindowRef window;
static ControlRef root;
static int comp;
static unsigned char now[H][W][4];

static void look(void)
{
    if (comp) HIViewRender(root);
    else DrawControls(window);
    CGrafPtr port;
    GDHandle device;
    GWorldPtr g;
    Rect r = {0, 0, H, W};
    GetGWorld(&port, &device);
    NewGWorld(&g, 32, &r, NULL, NULL, 0);
    LockPixels(GetGWorldPixMap(g));
    SetGWorld(g, NULL);
    ForeColor(blackColor);
    BackColor(whiteColor);
    CopyBits(GetPortBitMapForCopyBits(GetWindowPort(window)), GetPortBitMapForCopyBits(g), &r, &r, srcCopy, NULL);
    for (int y = 0; y < H; ++y)
        memcpy(now[y], GetPixBaseAddr(GetGWorldPixMap(g)) + y * GetPixRowBytes(GetGWorldPixMap(g)), W * 4);
    SetGWorld(port, device);
    DisposeGWorld(g);
}

static const char *name(int x, int y)
{
    const unsigned char *p = now[y][x];
    int r = p[1] > 160, g = p[2] > 100, b = p[3] > 160;
    if (r && g && b) return "light";
    if (r && !g && !b) return "red";
    if (!r && g && !b) return "green";
    if (!r && !g && !b) return "dark";
    return "other";
}

static int light(const unsigned char *p) { return (30 * p[1] + 59 * p[2] + 11 * p[3]) / 100; }

static int inked(int left, int top, int width, int height)
{
    int n = 0;
    for (int y = top; y < top + height; ++y)
        for (int x = left; x < left + width; ++x) n += light(now[y][x]) < 150;
    return n;
}

static int colored(int left, int top, int width, int height)
{
    int n = 0;
    for (int y = top; y < top + height; ++y)
        for (int x = left; x < left + width; ++x) n += abs(now[y][x][1] - now[y][x][3]) > 60;
    return n;
}

static PicHandle record(void)
{
    Rect all = {0, 0, 24, 40}, right = {0, 20, 24, 40};
    RGBColor green = {0, 0x8000, 0}, red = {0xFFFF, 0, 0};
    PicHandle p = OpenPicture(&all);
    RGBForeColor(&green);
    PaintRect(&all);
    RGBForeColor(&red);
    PaintRect(&right);
    ForeColor(blackColor);
    MoveTo(4, 180);
    DrawString((ConstStr255Param) "\011IIIIIIIII");
    ClosePicture();
    return p;
}

static void place(ControlRef c)
{
    if (!comp) return;
    HIViewAddSubview(root, c);
    HIViewSetVisible(c, true);
}

static void run(void)
{
    Rect r = {100, 100, 100 + H, 100 + W};
    ControlRef c;
    CreateNewWindow(kDocumentWindowClass, kWindowStandardHandlerAttribute | (comp ? kWindowCompositingAttribute : 0), &r,
                    &window);
    if (comp) HIViewFindByID(HIViewGetRoot(window), kHIViewWindowContentID, &root);
    else CreateRootControl(window, &root);
    WindowRef w = comp ? NULL : window;
    SetPortWindowPort(window);
    ShowWindow(window);
    SetThemeWindowBackground(window, kThemeBrushDialogBackgroundActive, false);
    GetWindowPortBounds(window, &r);
    if (!comp) EraseRect(&r);
    PicHandle picture = record();
    ControlButtonContentInfo content = {.contentType = kControlContentPictHandle, .u.picture = picture};
    SetRect(&r, 10, 10, 50, 34);
    CreatePictureControl(w, &r, &content, true, &c);
    place(c);
    SetRect(&r, 70, 10, 130, 54);
    CreateImageWellControl(w, &r, &content, &c);
    place(c);
    SetRect(&r, 150, 10, 210, 54);
    CreateBevelButtonControl(w, &r, NULL, kControlBevelButtonNormalBevel, kControlBehaviorPushbutton, &content, 0, 0, 0, &c);
    place(c);

    ControlButtonContentInfo icon = {.contentType = kControlContentIconRef};
    GetIconRef(kOnSystemDisk, kSystemIconsCreator, kAlertCautionIcon, &icon.u.iconRef);
    SetRect(&r, 10, 60, 42, 92);
    CreateIconControl(w, &r, &icon, true, &c);
    place(c);
    SetRect(&r, 70, 60, 150, 130);
    CreateBevelButtonControl(w, &r, CFSTR("IIIII"), kControlBevelButtonNormalBevel, kControlBehaviorPushbutton, &icon, 0, 0, 0,
                             &c);
    printf("place %d\n", (int)SetBevelButtonTextPlacement(c, kControlBevelButtonPlaceBelowGraphic));
    place(c);
    SetRect(&r, 160, 60, 300, 84);
    CreateClockControl(w, &r, kControlClockTypeHourMinuteSecond, kControlClockNoFlags, &c);
    place(c);
    look();
    printf("picture %s %s\n", name(15, 20), name(45, 20));
    printf("image well %s %s\n", name(85, 32), name(115, 32));
    printf("bevel button %s %s\n", name(165, 32), name(195, 32));
    printf("recording draws %d\n", inked(0, 160, 100, 30) > 0);
    int top = colored(10, 62, 32, 9), bottom = colored(10, 79, 32, 9);
    printf("caution icon drawn %d upright %d\n", top + bottom > 60, bottom > top);
    int covered = inked(75, 112, 70, 14);
    printf("text below %d\n", covered > 20);
    printf("text beside the icon %d\n", inked(75, 65, 12, 45) + inked(133, 65, 12, 45) > 0);
    const unsigned char *p = now[63 + 9][160 + 100];
    printf("clock white %d\n", p[1] == 255 && p[2] == 255 && p[3] == 255);
    KillPicture(picture);
    DisposeWindow(window);
}

int main(void)
{
    for (comp = 0; comp < 2; ++comp) {
        printf("%s\n", comp ? "compositing" : "classic");
        run();
    }
    return 0;
}
