// sdk: 10.6
// The Appearance Manager on QuickDraw ports and the HITheme bridge
// (docs/specs/carbon-controls.md, "Appearance and HITheme on QuickDraw ports", Phase 3). Theme
// pixels are not pinned: drawing is checked only for where it lands. Expected results come from
// documentation:
// - Appearance Manager Reference and its deprecation appendix: GetThemeBrushAsColor and
//   GetThemeTextColor ("On Mac OS X, this parameter is ignored" for the depth and colour device);
//   SetThemeBackground applies a brush to the port's background and returns
//   appearanceBadBrushIndexErr (-30560, themeInvalidBrushErr) for a bad brush; SetThemePen;
//   SetThemeTextColor and appearanceBadTextColorIndexErr (-30563); NormalizeThemeDrawingState
//   ("sets the background of a graphics port to white; the pen of the port to a size of 1 pixel by
//   1 pixel, a pattern mode of patCopy, and a pattern of black; and the text mode of the port to
//   srcOr"); GetThemeDrawingState and SetThemeDrawingState restore the port; GetThemeFont and
//   UseThemeFont; IsAppearanceClient "always returns true in Mac OS X"; IsThemeInColor "always
//   returns true"; IsValidAppearanceFileType "always returns false"; RegisterAppearanceClient and
//   UnregisterAppearanceClient "do nothing"; IterateThemes "does not call the theme iterator
//   callback function"; GetThemeAccentColors "theme accent colors are not supported"
//   (themeHasNoAccentsErr -30564); PlayThemeSound and the drag sounds play nothing;
//   GetThemeTextDimensions; TruncateThemeText; the brush and text colour names (kThemeBrushBlack,
//   kThemeBrushWhite, kThemeTextColorBlack, kThemeTextColorWhite).
// - Quartz 2D Programming Guide: user space has its origin at the lower left, so the bitmap's first
//   row in memory (pixels[0]) is the top one, user-space y 38 to 40 of the 40-pixel context.
// - HITheme.h: HIThemeDrawButton's label rectangle, HIThemeGetTextDimensions, HIThemeBrushCreateCGColor,
//   HIThemeSetFill ("Set the context fill color to that of a theme brush"); CopyThemeIdentifier.
// - docs/specs/quickdraw.md: GWorld pixels (k32ARGBPixelFormat by default), clipping to clipRgn,
//   SetOrigin and local coordinates.
// - Decisions in docs/specs/carbon-controls.md: DrawTheme… draws through host HITheme into the
//   port's pixels, honouring the port's origin and clip and clipped to the call's rectangle; check
//   mark check boxes, proportional thumbs, arrows at the lower right; the menu bar height 22;
//   SetAnimatedThemeCursor as SetThemeCursor.
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include "carbon_controls_check.h"

static GWorldPtr gworld;

static unsigned char *pixel(int h, int v)
{
    PixMapHandle pm = GetGWorldPixMap(gworld);
    unsigned char *base = pm ? (unsigned char *)GetPixBaseAddr(pm) : NULL;
    long row = pm ? (GetPixRowBytes(pm) & 0x3FFF) : 0;
    return base ? base + v * row + h * 4 : NULL;
}

static void fill(void)
{
    Rect all;
    SetRect(&all, 0, 0, 100, 100);
    RGBColor c = {0x1212, 0x3434, 0x5656};
    ClipRect(&all);
    RGBForeColor(&c);
    PenNormal();
    PaintRect(&all);
}

static int is_fill(int h, int v)
{
    unsigned char *p = pixel(h, v);
    return p && p[1] == 0x12 && p[2] == 0x34 && p[3] == 0x56;
}

/* Whether some pixel inside r changed and none outside it did. */
static void check_area(const char *label, const Rect *r)
{
    int inside = 0, outside = 0;
    for (int v = 0; v < 100; ++v)
        for (int h = 0; h < 100; ++h) {
            int in = h >= r->left && h < r->right && v >= r->top && v < r->bottom;
            if (!is_fill(h, v)) {
                if (in) ++inside;
                else ++outside;
            }
        }
    printf("%s: inside changed %d, outside unchanged %d\n", label, inside > 0, outside == 0);
}

static void rgb(const char *label, const RGBColor *c)
{
    printf("%s %04x %04x %04x", label, c->red, c->green, c->blue);
}

static int iterations;
static pascal Boolean iterator(ConstStr255Param name, SInt16 resID, Collection theme, void *data)
{
    (void)name;
    (void)resID;
    (void)theme;
    (void)data;
    ++iterations;
    return true;
}

int main(void)
{
    SInt32 metric = 0;
    OSStatus err = GetThemeMetric(kThemeMetricScrollBarWidth, &metric);
    printf("scroll bar width positive %d\n", err == noErr && metric > 0);
    RGBColor black = {1, 1, 1}, white = {0, 0, 0}, c8, c32;
    GetThemeBrushAsColor(kThemeBrushBlack, 32, true, &black);
    GetThemeBrushAsColor(kThemeBrushWhite, 32, true, &white);
    rgb("black brush", &black);
    rgb(", white brush", &white);
    printf("\n");
    GetThemeTextColor(kThemeTextColorBlack, 32, true, &black);
    GetThemeTextColor(kThemeTextColorWhite, 32, true, &white);
    rgb("black text", &black);
    rgb(", white text", &white);
    printf("\n");
    memset(&c8, 0, sizeof(c8));
    memset(&c32, 0xFF, sizeof(c32));
    GetThemeBrushAsColor(kThemeBrushDialogBackgroundActive, 8, false, &c8);
    GetThemeBrushAsColor(kThemeBrushDialogBackgroundActive, 32, true, &c32);
    printf("depth ignored %d\n", c8.red == c32.red && c8.green == c32.green && c8.blue == c32.blue);

    Rect bounds;
    SetRect(&bounds, 0, 0, 100, 100);
    err = NewGWorld(&gworld, 32, &bounds, NULL, NULL, 0);
    printf("gworld %d\n", (int)err);
    SetGWorld(gworld, NULL);
    RGBColor got;
    SetThemeBackground(kThemeBrushWhite, 32, true);
    GetBackColor(&got);
    rgb("theme background", &got);
    SetThemePen(kThemeBrushBlack, 32, true);
    GetForeColor(&got);
    rgb(", theme pen", &got);
    SetThemeTextColor(kThemeTextColorWhite, 32, true);
    GetForeColor(&got);
    rgb(", theme text colour", &got);
    printf("\n");
    printf("bad brush %d, bad text colour %d\n", (int)SetThemeBackground(9999, 32, true),
           (int)SetThemeTextColor(9999, 32, true));
    RGBColor red = {0xFFFF, 0, 0};
    PenSize(3, 3);
    PenMode(patXor);
    RGBBackColor(&red);
    TextMode(srcCopy);
    NormalizeThemeDrawingState();
    PenState pen;
    GetPenState(&pen);
    GetBackColor(&got);
    printf("normalized: pen %d %d mode %d, ", pen.pnSize.h, pen.pnSize.v, pen.pnMode);
    rgb("back", &got);
    printf(", text mode %d\n", GetPortTextMode(gworld));
    ThemeDrawingState state = NULL;
    GetThemeDrawingState(&state);
    PenSize(5, 5);
    RGBForeColor(&red);
    SetThemeDrawingState(state, true);
    GetPenState(&pen);
    GetForeColor(&got);
    printf("state restored: pen %d %d, ", pen.pnSize.h, pen.pnSize.v);
    rgb("fore", &got);
    printf("\n");

    Str255 name;
    SInt16 size = 0;
    Style style = 0;
    name[0] = 0;
    err = GetThemeFont(kThemeSystemFont, smSystemScript, name, &size, &style);
    printf("system font: result %d, named %d, size positive %d\n", (int)err, name[0] > 0, size > 0);
    SInt16 small = 0;
    GetThemeFont(kThemeSmallSystemFont, smSystemScript, name, &small, &style);
    UseThemeFont(kThemeSmallSystemFont, smSystemScript);
    printf("small system font size in the port %d\n", small > 0 && GetPortTextSize(gworld) == small);

    ProcessSerialNumber psn = {0, kCurrentProcess};
    printf("appearance client %d, in colour %d, valid file type %d\n", IsAppearanceClient(&psn), IsThemeInColor(8, false),
           IsValidAppearanceFileType('thme'));
    err = IterateThemes(NewThemeIteratorUPP(iterator), NULL);
    printf("register %d, unregister %d, iterate %d with %d calls\n", (int)RegisterAppearanceClient(),
           (int)UnregisterAppearanceClient(), (int)err, iterations);
    CTabHandle accents = (CTabHandle)1;
    err = GetThemeAccentColors(&accents);
    printf("accent colours %d, NULL %d\n", (int)err, accents == NULL);
    printf("sounds %d %d %d\n", (int)PlayThemeSound(kThemeSoundButtonPress),
           (int)BeginThemeDragSound(kThemeSoundDragTargetHilite), (int)EndThemeDragSound());
    ThemeCheckBoxStyle check_style = 99;
    ThemeScrollBarThumbStyle thumb = 99;
    ThemeScrollBarArrowStyle arrows = 99;
    GetThemeCheckBoxStyle(&check_style);
    GetThemeScrollBarThumbStyle(&thumb);
    GetThemeScrollBarArrowStyle(&arrows);
    printf("check box style %d, thumb style %d, arrow style %d\n", check_style, thumb, arrows);
    SInt16 bar = 0;
    GetThemeMenuBarHeight(&bar);
    printf("menu bar height %d\n", bar);

    Rect r;
    SetRect(&r, 20, 20, 80, 80);
    fill();
    DrawThemePlacard(&r, kThemeStateActive);
    check_area("placard", &r);
    fill();
    Rect clip;
    SetRect(&clip, 20, 20, 50, 50);
    ClipRect(&clip);
    DrawThemePlacard(&r, kThemeStateActive);
    check_area("clipped placard", &clip);
    fill();
    SetOrigin(10, 10);
    Rect local;
    SetRect(&local, 30, 30, 60, 60);
    DrawThemePlacard(&local, kThemeStateActive);
    SetOrigin(0, 0);
    Rect landed;
    SetRect(&landed, 20, 20, 50, 50);
    check_area("after SetOrigin 10 10, a placard at 30 30 60 60", &landed);
    fill();
    ForeColor(blackColor);
    Rect box;
    SetRect(&box, 10, 10, 90, 40);
    DrawThemeTextBox(CFSTR("Hi"), kThemeSystemFont, kThemeStateActive, false, &box, teFlushLeft, NULL);
    check_area("text box", &box);
    Point dims = {0, 0};
    SInt16 baseline = 0;
    GetThemeTextDimensions(CFSTR("Hello"), kThemeSystemFont, kThemeStateActive, false, &dims, &baseline);
    printf("text dimensions positive %d\n", dims.h > 0 && dims.v > 0);
    CFMutableStringRef longer = CFStringCreateMutableCopy(NULL, 0, CFSTR("This is a rather long string"));
    Boolean truncated = false;
    TruncateThemeText(longer, kThemeSystemFont, kThemeStateActive, 40, truncEnd, &truncated);
    printf("truncated %d, shorter %d\n", truncated, longer && CFStringGetLength(longer) < 28);
    if (longer) CFRelease(longer);

    unsigned char pixels[120 * 40 * 4];
    memset(pixels, 0, sizeof(pixels));
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGContextRef context = CGBitmapContextCreate(pixels, 120, 40, 8, 480, space, kCGImageAlphaPremultipliedFirst);
    HIThemeButtonDrawInfo info;
    memset(&info, 0, sizeof(info));
    info.version = 0;
    info.state = kThemeStateActive;
    info.kind = kThemePushButton;
    info.value = kThemeButtonOff;
    info.adornment = kThemeAdornmentNone;
    HIRect button = CGRectMake(10, 10, 100, 20), label = CGRectZero;
    err = HIThemeDrawButton(&button, &info, context, kHIThemeOrientationInverted, &label);
    printf("button drawn %d, label inside %d\n", (int)err, CGRectContainsRect(button, label) && label.size.width > 0);
    HIThemeTextInfo text;
    memset(&text, 0, sizeof(text));
    text.version = 0;
    text.state = kThemeStateActive;
    text.fontID = kThemeSystemFont;
    text.horizontalFlushness = kHIThemeTextHorizontalFlushLeft;
    text.verticalFlushness = kHIThemeTextVerticalFlushTop;
    text.truncationPosition = kHIThemeTextTruncationNone;
    CGFloat tw = 0, th = 0, tb = 0;
    HIThemeGetTextDimensions(CFSTR("Hello"), 0, &text, &tw, &th, &tb);
    printf("HITheme text dimensions positive %d\n", tw > 0 && th > 0);
    CGColorRef color = NULL;
    HIThemeBrushCreateCGColor(kThemeBrushWhite, &color);
    const CGFloat *components = color ? CGColorGetComponents(color) : NULL;
    size_t ncomponents = color ? CGColorGetNumberOfComponents(color) : 0;
    int is_white = components != NULL && ncomponents >= 2;
    for (size_t k = 0; is_white && k + 1 < ncomponents; ++k) is_white = components[k] > 0.99;
    printf("white brush colour is white %d\n", is_white);
    HIThemeSetFill(kThemeBrushBlack, NULL, context, kHIThemeOrientationNormal);
    CGContextFillRect(context, CGRectMake(0, 38, 2, 2));
    printf("set fill black: pixel black %d\n", pixels[0] == 0xFF && pixels[1] == 0 && pixels[2] == 0 && pixels[3] == 0);
    CFStringRef identifier = NULL;
    CopyThemeIdentifier(&identifier);
    printf("theme identifier is an appearance %d\n",
           identifier && CFStringHasPrefix(identifier, CFSTR("com.apple.theme.appearance")));
    printf("cursors %d %d\n", (int)SetThemeCursor(kThemeArrowCursor), (int)SetAnimatedThemeCursor(kThemeWatchCursor, 1));
    return 0;
}
