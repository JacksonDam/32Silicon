// sdk: 10.6
// What standard controls show on the screen, read back from the window's pixels in both kinds of
// windows: a push button has its bottom edge and a readable title; a focused text field shows its
// selection or an insertion point and scrolls to the end of a long text; dragging selects, a double
// click takes the word (Inside Macintosh: Text, "TEClick"; HITextViews.h); a search field has its
// magnifying glass and its cancel button (HISearchField.h).
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <stdlib.h>
#include "carbon_ui_input.h"

enum { W = 320, H = 200 };
static WindowRef window;
static ControlRef root;
static int comp;
static unsigned char now[H][W][4], before[H][W][4];

static void look(void)
{
    if (comp) HIViewRender(root);
    CGrafPtr port, window_port = GetWindowPort(window);
    GDHandle device;
    GWorldPtr g;
    Rect r = {0, 0, H, W};
    GetGWorld(&port, &device);
    NewGWorld(&g, 32, &r, NULL, NULL, 0);
    LockPixels(GetGWorldPixMap(g));
    SetGWorld(g, NULL);
    ForeColor(blackColor);
    BackColor(whiteColor);
    CopyBits(GetPortBitMapForCopyBits(window_port), GetPortBitMapForCopyBits(g), &r, &r, srcCopy, NULL);
    memcpy(before, now, sizeof(now));
    for (int y = 0; y < H; ++y)
        memcpy(now[y], GetPixBaseAddr(GetGWorldPixMap(g)) + y * GetPixRowBytes(GetGWorldPixMap(g)), W * 4);
    SetGWorld(port, device);
    DisposeGWorld(g);
}

static int light(const unsigned char *p) { return (30 * p[1] + 59 * p[2] + 11 * p[3]) / 100; }

static int differ(const Rect *r)
{
    int n = 0;
    for (int y = r->top; y < r->bottom; ++y)
        for (int x = r->left; x < r->right; ++x)
            n += abs(light(now[y][x]) - light(before[y][x])) > 8;
    return n;
}

/* The most changed pixels in one column. */
static int tallest(const Rect *r)
{
    int best = 0;
    for (int x = r->left; x < r->right; ++x) {
        int n = 0;
        for (int y = r->top; y < r->bottom; ++y) n += light(before[y][x]) - light(now[y][x]) > 100;
        if (n > best) best = n;
    }
    return best;
}

static void place(ControlRef c)
{
    if (!comp) return;
    HIViewAddSubview(root, c);
    HIViewSetVisible(c, true);
}

static void select_text(ControlRef c, int start, int end)
{
    ControlEditTextSelectionRec s = {(SInt16)start, (SInt16)end};
    SetControlData(c, 0, kControlEditTextSelectionTag, sizeof(s), &s);
}

static void click(ControlRef c, const Rect *at, int from, int to)
{
    Rect content;
    GetWindowBounds(window, kWindowContentRgn, &content);
    float y = content.top + (at->top + at->bottom) / 2;
    ui_press(content.left + from, y);
    if (to != from) ui_step(kEventMouseDragged, content.left + to, y);
    ui_step(kEventMouseUp, content.left + to, y);
    ui_run();
    Point p = {(short)((at->top + at->bottom) / 2), (short)from};
    if (comp) {
        p.v -= at->top;
        p.h -= at->left;
    }
    HandleControlClick(c, p, 0, (ControlActionUPP)-1);
    ui_end();
}

static void show_selection(const char *name, ControlRef c)
{
    ControlEditTextSelectionRec s = {-1, -1};
    GetControlData(c, 0, kControlEditTextSelectionTag, sizeof(s), &s, NULL);
    printf("%s %d %d\n", name, s.selStart, s.selEnd);
}

static void set_text(ControlRef c, CFStringRef text)
{
    SetControlData(c, 0, kControlEditTextCFStringTag, sizeof(text), &text);
}

static void run(void)
{
    Rect bounds = {100, 100, 100 + H, 100 + W};
    CreateNewWindow(kDocumentWindowClass, kWindowStandardHandlerAttribute | (comp ? kWindowCompositingAttribute : 0), &bounds,
                    &window);
    SetThemeWindowBackground(window, kThemeBrushDialogBackgroundActive, false);
    if (comp) HIViewFindByID(HIViewGetRoot(window), kHIViewWindowContentID, &root);
    else CreateRootControl(window, &root);

    ControlRef play, quit, field, search;
    Rect pr = {10, 10, 30, 90}, qr = {10, 110, 30, 190}, fr = {50, 10, 68, 130}, sr = {90, 10, 112, 160};
    CreatePushButtonControl(comp ? NULL : window, &pr, CFSTR("MMM"), &play);
    Boolean yes = true;
    SetControlData(play, 0, kControlPushButtonDefaultTag, sizeof(yes), &yes);
    place(play);
    CreatePushButtonControl(comp ? NULL : window, &qr, CFSTR("Quit"), &quit);
    place(quit);
    CreateEditUnicodeTextControl(comp ? NULL : window, &fr, CFSTR("one two six"), false, NULL, &field);
    place(field);
    HIRect hr = {{0, 0}, {150, 22}};
    HISearchFieldCreate(&hr, kHISearchFieldAttributesSearchIcon | kHISearchFieldAttributesCancel, NULL, NULL, &search);
    HIViewAddSubview(root, search);
    HIViewPlaceInSuperviewAt(search, sr.left, sr.top);
    HIViewSetVisible(search, true);
    ShowWindow(window);
    ActivateWindow(window, true);
    if (!comp) DrawControls(window);
    look();

    int fill = light(now[(qr.top + qr.bottom) / 2][qr.left + 10]), edge = light(now[qr.bottom - 1][(qr.left + qr.right) / 2]);
    printf("bottom edge drawn %d\n", abs(fill - edge) > 20);
    unsigned char *blue = now[pr.top + 9][pr.left + 10];
    int brightest = 0, darkest = 255;
    for (int y = pr.top + 5; y < pr.bottom - 5; ++y) {
        for (int x = pr.left + 20; x < pr.right - 20; ++x) {
            int l = light(now[y][x]);
            if (l > brightest) brightest = l;
            if (l < darkest) darkest = l;
        }
    }
    printf("title readable %d\n", blue[3] - blue[1] > 100 ? brightest > 230 : brightest - darkest > 100);

    Rect inside = {(short)(fr.top + 2), (short)(fr.left + 3), (short)(fr.bottom - 2), (short)(fr.right - 3)};
    SetKeyboardFocus(window, field, kControlFocusNextPart);
    show_selection("focus selects", field);
    look();
    printf("selection shown %d\n", differ(&inside) > 200);
    select_text(field, 11, 11);
    look();
    select_text(field, 0, 0);
    look();
    printf("insertion point shown %d\n", tallest(&inside) >= 8);

    set_text(field, CFSTR("a name that is much too long for this field"));
    select_text(field, 43, 43);
    look();
    set_text(field, CFSTR("a name that is much too long for this field, and more"));
    select_text(field, 53, 53);
    look();
    printf("scrolls to the end %d\n", differ(&inside) > 40);

    set_text(field, CFSTR("one two six"));
    select_text(field, 0, 0);
    click(field, &fr, fr.left + 3, fr.right - 2);
    show_selection("dragged", field);
    click(field, &fr, fr.left + 3, fr.left + 3);
    show_selection("clicked", field);
    click(field, &fr, fr.left + 3, fr.left + 3);
    show_selection("clicked twice", field);

    Rect left = {sr.top, sr.left, sr.bottom, (short)(sr.left + 20)}, right = {sr.top, (short)(sr.right - 20), sr.bottom, sr.right};
    int dark = 0;
    for (int y = left.top + 4; y < left.bottom - 4; ++y)
        for (int x = left.left + 4; x < left.right; ++x) dark += light(now[y][x]) < 180;
    look();
    HIViewSetText(search, CFSTR("found"));
    look();
    printf("magnifying glass %d cancel button %d\n", dark > 8, differ(&right) > 20);
    DisposeWindow(window);
}

int main(void)
{
    ui_ready();
    for (comp = 0; comp < 2; ++comp) {
        printf("%s\n", comp ? "compositing" : "not compositing");
        run();
    }
    return 0;
}
