#import "carbon_controls.h"

#include "fonts.h"
#include "../log.h"

#include <math.h>

enum { appearanceBadBrushIndex = -30560, appearanceBadTextColorIndex = -30563 };

extern OSStatus GetThemeBrushAsColor(ThemeBrush brush, SInt16 depth, Boolean color, RGBColor *out);
extern OSStatus GetThemeTextColor(ThemeTextColor text, SInt16 depth, Boolean color, RGBColor *out);
extern OSStatus GetThemeTextShadowOutset(ThemeFontID font, ThemeDrawState state, Rect *out);
extern OSStatus TruncateThemeText(CFMutableStringRef string, ThemeFontID font, ThemeDrawState state, SInt16 width, SInt16 where,
                                  Boolean *truncated);

struct ctl_port_state *ctl_port_save(uint32_t port);

static float gf(uint32_t a)
{
    float f;
    memcpy(&f, g2h(a), 4);
    return f;
}

static void pf(uint32_t a, double v)
{
    float f = (float)v;
    memcpy(g2h(a), &f, 4);
}

static HIRect hirect_in(uint32_t a)
{
    if (!a) return CGRectZero;
    return CGRectMake(gf(a), gf(a + 4), gf(a + 8), gf(a + 12));
}

static void hirect_out(uint32_t a, HIRect r)
{
    if (!a) return;
    pf(a, r.origin.x);
    pf(a + 4, r.origin.y);
    pf(a + 8, r.size.width);
    pf(a + 12, r.size.height);
}

static HIPoint hipoint_in(uint32_t a) { return a ? CGPointMake(gf(a), gf(a + 4)) : CGPointZero; }

static void qd_rect_in(uint32_t a, int16_t r[4])
{
    for (int k = 0; k < 4; ++k) r[k] = a ? (int16_t)gr16(a + 2 * (uint32_t)k) : 0;
}

static void qd_rect_out(uint32_t a, const int16_t r[4])
{
    if (!a) return;
    for (int k = 0; k < 4; ++k) gw16(a + 2 * (uint32_t)k, (uint16_t)r[k]);
}

static HIRect rect_hi(const int16_t r[4]) { return CGRectMake(r[1], r[0], r[3] - r[1], r[2] - r[0]); }

static CGContextRef context_arg(uint32_t ref)
{
    CFTypeRef o = s32_cf_from_guest(ref);
    return o && CFGetTypeID(o) == CGContextGetTypeID() ? (CGContextRef)o : NULL;
}

static uint32_t u32(uint32_t a, uint32_t off) { return gr32(a + off); }
static uint16_t u16(uint32_t a, uint32_t off) { return gr16(a + off); }
static uint8_t u8(uint32_t a, uint32_t off) { return gr8(a + off); }

static HIThemeButtonDrawInfo button_info(uint32_t a)
{
    HIThemeButtonDrawInfo i;
    memset(&i, 0, sizeof(i));
    if (!a) return i;
    i.version = u32(a, 0);
    i.state = u32(a, 4);
    i.kind = u16(a, 8);
    i.value = u16(a, 10);
    i.adornment = u16(a, 12);
    double start, current;
    memcpy(&start, g2h(a + 14), 8);
    memcpy(&current, g2h(a + 22), 8);
    i.animation.time.start = start;
    i.animation.time.current = current;
    return i;
}

static HIThemeTrackDrawInfo track_info(uint32_t a)
{
    HIThemeTrackDrawInfo i;
    memset(&i, 0, sizeof(i));
    if (!a) return i;
    i.version = u32(a, 0);
    i.kind = u16(a, 4);
    i.bounds = hirect_in(a + 6);
    i.min = (SInt32)u32(a, 22);
    i.max = (SInt32)u32(a, 26);
    i.value = (SInt32)u32(a, 30);
    i.reserved = u32(a, 34);
    i.attributes = u16(a, 38);
    i.enableState = u8(a, 40);
    i.filler1 = u8(a, 41);
    i.trackInfo.scrollbar.viewsize = (SInt32)u32(a, 42);
    i.trackInfo.scrollbar.pressState = u8(a, 46);
    if (i.kind != kThemeMediumScrollBar && i.kind != kThemeSmallScrollBar && i.kind != kThemeMiniScrollBar) {
        i.trackInfo.slider.thumbDir = u8(a, 42);
        i.trackInfo.slider.pressState = u8(a, 43);
    }
    return i;
}

static HIThemeTextInfo text_info(uint32_t a)
{
    HIThemeTextInfo i;
    memset(&i, 0, sizeof(i));
    if (!a) return i;
    i.version = u32(a, 0);
    i.state = u32(a, 4);
    i.fontID = u16(a, 8);
    i.horizontalFlushness = u32(a, 10);
    i.verticalFlushness = u32(a, 14);
    i.options = u32(a, 18);
    i.truncationPosition = u32(a, 22);
    i.truncationMaxLines = u32(a, 26);
    i.truncationHappened = u8(a, 30);
    if (i.version >= 1) i.font = (CTFontRef)s32_cf_from_guest(u32(a, 32));
    return i;
}

static HIThemeTabDrawInfo tab_info(uint32_t a)
{
    HIThemeTabDrawInfo i;
    memset(&i, 0, sizeof(i));
    if (!a) return i;
    i.version = u32(a, 0);
    i.style = u16(a, 4);
    i.direction = u16(a, 6);
    i.size = u32(a, 8);
    i.adornment = u32(a, 12);
    if (i.version >= 1) {
        i.kind = u32(a, 16);
        i.position = u32(a, 20);
    }
    return i;
}

static HIThemeTabPaneDrawInfo tab_pane_info(uint32_t a)
{
    HIThemeTabPaneDrawInfo i;
    memset(&i, 0, sizeof(i));
    if (!a) return i;
    i.version = u32(a, 0);
    i.state = u32(a, 4);
    i.direction = u16(a, 8);
    i.size = u32(a, 10);
    if (i.version >= 1) {
        i.kind = u32(a, 14);
        i.adornment = u32(a, 18);
    }
    return i;
}

static HIThemeMenuDrawInfo menu_info(uint32_t a)
{
    HIThemeMenuDrawInfo i;
    memset(&i, 0, sizeof(i));
    if (!a) return i;
    i.version = u32(a, 0);
    i.menuType = u16(a, 4);
    i.reserved1 = u32(a, 6);
    i.reserved2 = gf(a + 10);
    i.menuDirection = u32(a, 14);
    i.reserved3 = gf(a + 18);
    i.reserved4 = gf(a + 22);
    return i;
}

static HIThemeMenuItemDrawInfo menu_item_info(uint32_t a)
{
    HIThemeMenuItemDrawInfo i;
    memset(&i, 0, sizeof(i));
    if (!a) return i;
    i.version = u32(a, 0);
    i.itemType = u16(a, 4);
    i.state = u16(a, 6);
    return i;
}

static HIThemeWindowDrawInfo window_info(uint32_t a)
{
    HIThemeWindowDrawInfo i;
    memset(&i, 0, sizeof(i));
    if (!a) return i;
    i.version = u32(a, 0);
    i.state = u32(a, 4);
    i.windowType = u16(a, 8);
    i.attributes = u32(a, 10);
    i.titleHeight = gf(a + 14);
    i.titleWidth = gf(a + 18);
    return i;
}

static HIThemeWindowWidgetDrawInfo widget_info(uint32_t a)
{
    HIThemeWindowWidgetDrawInfo i;
    memset(&i, 0, sizeof(i));
    if (!a) return i;
    i.version = u32(a, 0);
    i.widgetState = u32(a, 4);
    i.widgetType = u16(a, 8);
    i.windowState = u32(a, 10);
    i.windowType = u16(a, 14);
    i.attributes = u32(a, 16);
    i.titleHeight = gf(a + 20);
    i.titleWidth = gf(a + 24);
    return i;
}

static HIScrollBarTrackInfo scroll_info(uint32_t a)
{
    HIScrollBarTrackInfo i;
    memset(&i, 0, sizeof(i));
    if (!a) return i;
    i.version = u32(a, 0);
    i.enableState = u8(a, 4);
    i.pressState = u8(a, 5);
    i.viewsize = gf(a + 6);
    return i;
}

static uint32_t shape_out(uint32_t slot, HIShapeRef shape)
{
    if (slot) gw32(slot, shape ? s32_cf_to_guest(shape) : 0);
    return 0;
}

/* macOS 27 calls the backgrounds of dialogs white here, and draws them grey */
static OSStatus brush_color(ThemeBrush brush, SInt16 depth, Boolean color, RGBColor *rgb)
{
    OSStatus err = GetThemeBrushAsColor(brush, depth, color, rgb);
    CGColorRef drawn = NULL;
    if (err != noErr || (rgb->red & rgb->green & rgb->blue) != 0xFFFF || HIThemeBrushCreateCGColor(brush, &drawn) != noErr || !drawn) return err;
    if (!CGColorGetPattern(drawn) && CGColorGetAlpha(drawn) > 0) {
        uint8_t p[4] = {0};
        CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
        CGContextRef context = CGBitmapContextCreate(p, 1, 1, 8, 4, space, (CGBitmapInfo)kCGImageAlphaNoneSkipLast);
        CGColorRef opaque = CGColorCreateCopyWithAlpha(drawn, 1);
        if (context && opaque) {
            CGContextSetFillColorWithColor(context, opaque);
            CGContextFillRect(context, CGRectMake(0, 0, 1, 1));
            rgb->red = (uint16_t)(p[0] * 257);
            rgb->green = (uint16_t)(p[1] * 257);
            rgb->blue = (uint16_t)(p[2] * 257);
        }
        CGColorRelease(opaque);
        CGContextRelease(context);
        CGColorSpaceRelease(space);
    }
    CGColorRelease(drawn);
    return err;
}

BRIDGE(b_GetThemeBrushAsColor)
{
    RGBColor rgb = {0, 0, 0};
    OSStatus err = brush_color((ThemeBrush)(int16_t)A(c, 0), (SInt16)A(c, 1), (uint8_t)A(c, 2), &rgb);
    if (A(c, 3) && err == noErr) {
        gw16(A(c, 3), rgb.red);
        gw16(A(c, 3) + 2, rgb.green);
        gw16(A(c, 3) + 4, rgb.blue);
    }
    R32(c, (uint32_t)err);
}

BRIDGE(b_GetThemeTextColor)
{
    RGBColor rgb = {0, 0, 0};
    OSStatus err = GetThemeTextColor((ThemeTextColor)(int16_t)A(c, 0), (SInt16)A(c, 1), (uint8_t)A(c, 2), &rgb);
    if (A(c, 3) && err == noErr) {
        gw16(A(c, 3), rgb.red);
        gw16(A(c, 3) + 2, rgb.green);
        gw16(A(c, 3) + 4, rgb.blue);
    }
    R32(c, (uint32_t)err);
}

BRIDGE(b_GetThemeTextShadowOutset)
{
    Rect r = {0, 0, 0, 0};
    OSStatus err = GetThemeTextShadowOutset((ThemeFontID)A(c, 0), A(c, 1), &r);
    int16_t q[4] = {r.top, r.left, r.bottom, r.right};
    qd_rect_out(A(c, 2), q);
    R32(c, (uint32_t)err);
}

static CTFontRef theme_font(uint32_t id, uint32_t port);

static Boolean truncate_port_text(CFMutableStringRef s, int width, int where)
{
    CTFontRef font = theme_font(kThemeCurrentPortFont, ctl_current_port());
    if (!font) return false;
    CFStringRef key = kCTFontAttributeName, dots = CFSTR("\u2026");
    CFDictionaryRef style = CFDictionaryCreate(NULL, (const void **)&key, (const void **)&font, 1, &kCFTypeDictionaryKeyCallBacks,
                                               &kCFTypeDictionaryValueCallBacks);
    CFIndex length = CFStringGetLength(s), keep = length;
    CFMutableStringRef best = NULL;
    for (;; --keep) {
        CFMutableStringRef t = CFStringCreateMutableCopy(NULL, 0, s);
        if (keep < length) {
            CFIndex front = where == 0x4000 /* truncMiddle */ ? (keep + 1) / 2 : keep;
            CFStringReplace(t, CFRangeMake(front, length - keep), dots);
        }
        CFAttributedStringRef a = CFAttributedStringCreate(NULL, t, style);
        CTLineRef line = CTLineCreateWithAttributedString(a);
        int fits = ceil(CTLineGetTypographicBounds(line, NULL, NULL, NULL)) <= width;
        CFRelease(line);
        CFRelease(a);
        if (fits || !keep) {
            best = t;
            break;
        }
        CFRelease(t);
    }
    if (keep < length) CFStringReplaceAll(s, best);
    CFRelease(best);
    CFRelease(style);
    CFRelease(font);
    return keep < length;
}

BRIDGE(b_TruncateThemeText)
{
    CFTypeRef s = s32_cf_from_guest(A(c, 0));
    if (!s || CFGetTypeID(s) != CFStringGetTypeID()) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    Boolean truncated = false;
    OSStatus err = noErr;
    if ((uint16_t)A(c, 1) == kThemeCurrentPortFont)
        truncated = truncate_port_text((CFMutableStringRef)s, (int16_t)A(c, 3), (int16_t)A(c, 4));
    else
        err = TruncateThemeText((CFMutableStringRef)s, (ThemeFontID)A(c, 1), A(c, 2), (SInt16)A(c, 3), (SInt16)A(c, 4), &truncated);
    if (A(c, 5)) gw8(A(c, 5), truncated);
    R32(c, (uint32_t)err);
}

BRIDGE(b_GetThemeMetric)
{
    SInt32 value = 0;
    OSStatus err = GetThemeMetric(A(c, 0), &value);
    if (A(c, 1)) gw32(A(c, 1), (uint32_t)value);
    R32(c, (uint32_t)err);
}

BRIDGE(b_GetThemeMenuItemExtra)
{
    SInt16 h = 0, w = 0;
    OSStatus err = GetThemeMenuItemExtra((ThemeMenuItemType)A(c, 0), &h, &w);
    if (A(c, 1)) gw16(A(c, 1), (uint16_t)h);
    if (A(c, 2)) gw16(A(c, 2), (uint16_t)w);
    R32(c, (uint32_t)err);
}

BRIDGE(b_GetThemeMenuSeparatorHeight)
{
    SInt16 h = 0;
    OSStatus err = GetThemeMenuSeparatorHeight(&h);
    if (A(c, 0)) gw16(A(c, 0), (uint16_t)h);
    R32(c, (uint32_t)err);
}

BRIDGE(b_GetThemeMenuTitleExtra)
{
    SInt16 w = 0;
    OSStatus err = GetThemeMenuTitleExtra(&w, (uint8_t)A(c, 1));
    if (A(c, 0)) gw16(A(c, 0), (uint16_t)w);
    R32(c, (uint32_t)err);
}

BRIDGE(b_HIThemeBrushCreateCGColor)
{
    CGColorRef color = NULL;
    OSStatus err = HIThemeBrushCreateCGColor((ThemeBrush)(int16_t)A(c, 0), &color);
    if (A(c, 1)) gw32(A(c, 1), color ? s32_cf_to_guest(color) : 0);
    R32(c, (uint32_t)err);
}

BRIDGE(b_HIThemeGetTextColorForThemeBrush)
{
    ThemeTextColor color = 0;
    OSStatus err = HIThemeGetTextColorForThemeBrush((ThemeBrush)(int16_t)A(c, 0), (uint8_t)A(c, 1), &color);
    if (A(c, 2)) gw16(A(c, 2), (uint16_t)color);
    R32(c, (uint32_t)err);
}

BRIDGE(b_HIThemeGetUIFontType) { R32(c, (uint32_t)HIThemeGetUIFontType((ThemeFontID)A(c, 0))); }

BRIDGE(b_HIThemeSetFill)
{
    CGContextRef cg = context_arg(A(c, 2));
    R32(c, (uint32_t)(cg ? HIThemeSetFill((ThemeBrush)(int16_t)A(c, 0), NULL, cg, A(c, 3)) : paramErr));
}

BRIDGE(b_HIThemeSetStroke)
{
    CGContextRef cg = context_arg(A(c, 2));
    R32(c, (uint32_t)(cg ? HIThemeSetStroke((ThemeBrush)(int16_t)A(c, 0), NULL, cg, A(c, 3)) : paramErr));
}

BRIDGE(b_HIThemeSetTextFill)
{
    CGContextRef cg = context_arg(A(c, 2));
    R32(c, (uint32_t)(cg ? HIThemeSetTextFill((ThemeTextColor)(int16_t)A(c, 0), NULL, cg, A(c, 3)) : paramErr));
}

BRIDGE(b_HIThemeBeginFocus)
{
    CGContextRef cg = context_arg(A(c, 0));
    R32(c, (uint32_t)(cg ? HIThemeBeginFocus(cg, A(c, 1), NULL) : paramErr));
}

BRIDGE(b_HIThemeEndFocus)
{
    CGContextRef cg = context_arg(A(c, 0));
    R32(c, (uint32_t)(cg ? HIThemeEndFocus(cg) : paramErr));
}

#define SIMPLE_INFO(T, var, a, ...)                                                                                     \
    T var;                                                                                                              \
    memset(&var, 0, sizeof(var));                                                                                       \
    if (a) {                                                                                                            \
        __VA_ARGS__                                                                                                     \
    }

BRIDGE(b_HIThemeApplyBackground)
{
    HIRect r = hirect_in(A(c, 0));
    SIMPLE_INFO(HIThemeBackgroundDrawInfo, i, A(c, 1), i.version = u32(A(c, 1), 0); i.state = u32(A(c, 1), 4);
                i.kind = u32(A(c, 1), 8);)
    CGContextRef cg = context_arg(A(c, 2));
    R32(c, (uint32_t)(cg ? HIThemeApplyBackground(&r, &i, cg, A(c, 3)) : paramErr));
}

BRIDGE(b_HIThemeDrawBackground)
{
    HIRect r = hirect_in(A(c, 0));
    SIMPLE_INFO(HIThemeBackgroundDrawInfo, i, A(c, 1), i.version = u32(A(c, 1), 0); i.state = u32(A(c, 1), 4);
                i.kind = u32(A(c, 1), 8);)
    CGContextRef cg = context_arg(A(c, 2));
    R32(c, (uint32_t)(cg ? HIThemeDrawBackground(&r, &i, cg, A(c, 3)) : paramErr));
}

BRIDGE(b_HIThemeDrawButton)
{
    HIRect r = hirect_in(A(c, 0)), label = CGRectZero;
    HIThemeButtonDrawInfo i = button_info(A(c, 1));
    CGContextRef cg = context_arg(A(c, 2));
    OSStatus err = cg ? HIThemeDrawButton(&r, &i, cg, A(c, 3), &label) : paramErr;
    hirect_out(A(c, 4), label);
    R32(c, (uint32_t)err);
}

BRIDGE(b_HIThemeGetButtonBackgroundBounds)
{
    HIRect r = hirect_in(A(c, 0)), out = CGRectZero;
    HIThemeButtonDrawInfo i = button_info(A(c, 1));
    OSStatus err = HIThemeGetButtonBackgroundBounds(&r, &i, &out);
    hirect_out(A(c, 2), out);
    R32(c, (uint32_t)err);
}

BRIDGE(b_HIThemeGetButtonContentBounds)
{
    HIRect r = hirect_in(A(c, 0)), out = CGRectZero;
    HIThemeButtonDrawInfo i = button_info(A(c, 1));
    OSStatus err = HIThemeGetButtonContentBounds(&r, &i, &out);
    hirect_out(A(c, 2), out);
    R32(c, (uint32_t)err);
}

BRIDGE(b_HIThemeGetButtonShape)
{
    HIRect r = hirect_in(A(c, 0));
    HIThemeButtonDrawInfo i = button_info(A(c, 1));
    HIShapeRef shape = NULL;
    OSStatus err = HIThemeGetButtonShape(&r, &i, &shape);
    shape_out(A(c, 2), shape);
    R32(c, (uint32_t)err);
}

BRIDGE(b_HIThemeDrawGenericWell)
{
    HIRect r = hirect_in(A(c, 0));
    HIThemeButtonDrawInfo i = button_info(A(c, 1));
    CGContextRef cg = context_arg(A(c, 2));
    R32(c, (uint32_t)(cg ? HIThemeDrawGenericWell(&r, &i, cg, A(c, 3)) : paramErr));
}

BRIDGE(b_HIThemeDrawChasingArrows)
{
    HIRect r = hirect_in(A(c, 0));
    SIMPLE_INFO(HIThemeChasingArrowsDrawInfo, i, A(c, 1), i.version = u32(A(c, 1), 0); i.state = u32(A(c, 1), 4);
                i.index = u32(A(c, 1), 8);)
    CGContextRef cg = context_arg(A(c, 2));
    R32(c, (uint32_t)(cg ? HIThemeDrawChasingArrows(&r, &i, cg, A(c, 3)) : paramErr));
}

BRIDGE(b_HIThemeDrawFrame)
{
    HIRect r = hirect_in(A(c, 0));
    SIMPLE_INFO(HIThemeFrameDrawInfo, i, A(c, 1), i.version = u32(A(c, 1), 0); i.kind = u32(A(c, 1), 4);
                i.state = u32(A(c, 1), 8); i.isFocused = u8(A(c, 1), 12);)
    CGContextRef cg = context_arg(A(c, 2));
    R32(c, (uint32_t)(cg ? HIThemeDrawFrame(&r, &i, cg, A(c, 3)) : paramErr));
}

BRIDGE(b_HIThemeDrawGrabber)
{
    HIRect r = hirect_in(A(c, 0));
    SIMPLE_INFO(HIThemeGrabberDrawInfo, i, A(c, 1), i.version = u32(A(c, 1), 0); i.state = u32(A(c, 1), 4);)
    CGContextRef cg = context_arg(A(c, 2));
    R32(c, (uint32_t)(cg ? HIThemeDrawGrabber(&r, &i, cg, A(c, 3)) : paramErr));
}

BRIDGE(b_HIThemeDrawGroupBox)
{
    HIRect r = hirect_in(A(c, 0));
    SIMPLE_INFO(HIThemeGroupBoxDrawInfo, i, A(c, 1), i.version = u32(A(c, 1), 0); i.state = u32(A(c, 1), 4);
                i.kind = u32(A(c, 1), 8);)
    CGContextRef cg = context_arg(A(c, 2));
    R32(c, (uint32_t)(cg ? HIThemeDrawGroupBox(&r, &i, cg, A(c, 3)) : paramErr));
}

BRIDGE(b_HIThemeDrawHeader)
{
    HIRect r = hirect_in(A(c, 0));
    SIMPLE_INFO(HIThemeHeaderDrawInfo, i, A(c, 1), i.version = u32(A(c, 1), 0); i.state = u32(A(c, 1), 4);
                i.kind = u32(A(c, 1), 8);)
    CGContextRef cg = context_arg(A(c, 2));
    R32(c, (uint32_t)(cg ? HIThemeDrawHeader(&r, &i, cg, A(c, 3)) : paramErr));
}

BRIDGE(b_HIThemeDrawPaneSplitter)
{
    HIRect r = hirect_in(A(c, 0));
    SIMPLE_INFO(HIThemeSplitterDrawInfo, i, A(c, 1), i.version = u32(A(c, 1), 0); i.state = u32(A(c, 1), 4);
                i.adornment = u32(A(c, 1), 8);)
    CGContextRef cg = context_arg(A(c, 2));
    R32(c, (uint32_t)(cg ? HIThemeDrawPaneSplitter(&r, &i, cg, A(c, 3)) : paramErr));
}

BRIDGE(b_HIThemeDrawPlacard)
{
    HIRect r = hirect_in(A(c, 0));
    SIMPLE_INFO(HIThemePlacardDrawInfo, i, A(c, 1), i.version = u32(A(c, 1), 0); i.state = u32(A(c, 1), 4);)
    CGContextRef cg = context_arg(A(c, 2));
    R32(c, (uint32_t)(cg ? HIThemeDrawPlacard(&r, &i, cg, A(c, 3)) : paramErr));
}

OSStatus ctl_draw_popup_arrow(const HIRect *r, const HIThemePopupArrowDrawInfo *info, CGContextRef cg, HIThemeOrientation up)
{
    static const CGFloat wide[] = {3, 5, 7, 9}, deep[] = {3, 4, 5, 7};
    if (info->size > kThemeArrow9pt || info->orientation > kThemeArrowUp) return paramErr;
    if (info->size != kThemeArrow9pt && info->state != kThemeStatePressed) return HIThemeDrawPopupArrow(r, info, cg, up);
    CGFloat w = wide[info->size], d = deep[info->size];
    CGPoint p[3] = {{0, 0}, {w, 0}, {w / 2, d}};
    int across = info->orientation == kThemeArrowRight || info->orientation == kThemeArrowLeft;
    CGContextSaveGState(cg);
    CGContextBeginPath(cg);
    for (int k = 0; k < 3; ++k) {
        CGFloat y = info->orientation == kThemeArrowUp || info->orientation == kThemeArrowLeft ? d - p[k].y : p[k].y;
        CGPoint at = across ? CGPointMake(y, p[k].x) : CGPointMake(p[k].x, y);
        at.y = up == kHIThemeOrientationInverted ? CGRectGetMaxY(*r) - at.y : r->origin.y + at.y;
        at.x += r->origin.x;
        if (k) CGContextAddLineToPoint(cg, at.x, at.y);
        else CGContextMoveToPoint(cg, at.x, at.y);
    }
    CGContextClosePath(cg);
    CGContextSetGrayFillColor(cg, info->state == kThemeStateInactive || info->state == kThemeStateUnavailable ? 0.65 : 0.3, 1);
    CGContextFillPath(cg);
    CGContextRestoreGState(cg);
    return noErr;
}

BRIDGE(b_HIThemeDrawPopupArrow)
{
    HIRect r = hirect_in(A(c, 0));
    SIMPLE_INFO(HIThemePopupArrowDrawInfo, i, A(c, 1), i.version = u32(A(c, 1), 0); i.state = u32(A(c, 1), 4);
                i.orientation = u16(A(c, 1), 8); i.size = u16(A(c, 1), 10);)
    CGContextRef cg = context_arg(A(c, 2));
    R32(c, (uint32_t)(cg ? ctl_draw_popup_arrow(&r, &i, cg, A(c, 3)) : paramErr));
}

BRIDGE(b_HIThemeDrawSeparator)
{
    HIRect r = hirect_in(A(c, 0));
    SIMPLE_INFO(HIThemeSeparatorDrawInfo, i, A(c, 1), i.version = u32(A(c, 1), 0); i.state = u32(A(c, 1), 4);)
    CGContextRef cg = context_arg(A(c, 2));
    R32(c, (uint32_t)(cg ? HIThemeDrawSeparator(&r, &i, cg, A(c, 3)) : paramErr));
}

BRIDGE(b_HIThemeDrawTickMark)
{
    HIRect r = hirect_in(A(c, 0));
    SIMPLE_INFO(HIThemeTickMarkDrawInfo, i, A(c, 1), i.version = u32(A(c, 1), 0); i.state = u32(A(c, 1), 4);)
    CGContextRef cg = context_arg(A(c, 2));
    R32(c, (uint32_t)(cg ? HIThemeDrawTickMark(&r, &i, cg, A(c, 3)) : paramErr));
}

BRIDGE(b_HIThemeDrawSegment)
{
    HIRect r = hirect_in(A(c, 0));
    SIMPLE_INFO(HIThemeSegmentDrawInfo, i, A(c, 1), i.version = u32(A(c, 1), 0); i.state = u32(A(c, 1), 4);
                i.value = u16(A(c, 1), 8); i.size = u32(A(c, 1), 10); i.kind = u32(A(c, 1), 14);
                i.position = u32(A(c, 1), 18); i.adornment = u32(A(c, 1), 22);)
    CGContextRef cg = context_arg(A(c, 2));
    R32(c, (uint32_t)(cg ? HIThemeDrawSegment(&r, &i, cg, A(c, 3)) : paramErr));
}

BRIDGE(b_HIThemeDrawScrollBarDelimiters)
{
    HIRect r = hirect_in(A(c, 0));
    SIMPLE_INFO(HIThemeScrollBarDelimitersDrawInfo, i, A(c, 1), i.version = u32(A(c, 1), 0); i.state = u32(A(c, 1), 4);
                i.windowType = u16(A(c, 1), 8); i.attributes = u32(A(c, 1), 10);)
    CGContextRef cg = context_arg(A(c, 2));
    R32(c, (uint32_t)(cg ? HIThemeDrawScrollBarDelimiters(&r, &i, cg, A(c, 3)) : paramErr));
}

BRIDGE(b_HIThemeDrawFocusRect)
{
    HIRect r = hirect_in(A(c, 0));
    CGContextRef cg = context_arg(A(c, 2));
    R32(c, (uint32_t)(cg ? HIThemeDrawFocusRect(&r, (uint8_t)A(c, 1), cg, A(c, 3)) : paramErr));
}

static HIThemeGrowBoxDrawInfo grow_info(uint32_t a)
{
    HIThemeGrowBoxDrawInfo i;
    memset(&i, 0, sizeof(i));
    if (!a) return i;
    i.version = u32(a, 0);
    i.state = u32(a, 4);
    i.kind = u32(a, 8);
    i.direction = u16(a, 12);
    i.size = u32(a, 14);
    return i;
}

BRIDGE(b_HIThemeDrawGrowBox)
{
    HIPoint o = hipoint_in(A(c, 0));
    HIThemeGrowBoxDrawInfo i = grow_info(A(c, 1));
    CGContextRef cg = context_arg(A(c, 2));
    R32(c, (uint32_t)(cg ? HIThemeDrawGrowBox(&o, &i, cg, A(c, 3)) : paramErr));
}

BRIDGE(b_HIThemeGetGrowBoxBounds)
{
    HIPoint o = hipoint_in(A(c, 0));
    HIThemeGrowBoxDrawInfo i = grow_info(A(c, 1));
    HIRect out = CGRectZero;
    OSStatus err = HIThemeGetGrowBoxBounds(&o, &i, &out);
    hirect_out(A(c, 2), out);
    R32(c, (uint32_t)err);
}

BRIDGE(b_HIThemeDrawMenuBackground)
{
    HIRect r = hirect_in(A(c, 0));
    HIThemeMenuDrawInfo i = menu_info(A(c, 1));
    CGContextRef cg = context_arg(A(c, 2));
    R32(c, (uint32_t)(!A(c, 0) || !A(c, 1) ? paramErr : cg ? HIThemeDrawMenuBackground(&r, &i, cg, A(c, 3)) : noErr));
}

BRIDGE(b_HIThemeGetMenuBackgroundShape)
{
    HIRect r = hirect_in(A(c, 0));
    HIThemeMenuDrawInfo i = menu_info(A(c, 1));
    HIShapeRef shape = NULL;
    OSStatus err = HIThemeGetMenuBackgroundShape(&r, &i, &shape);
    shape_out(A(c, 2), shape);
    R32(c, (uint32_t)err);
}

BRIDGE(b_HIThemeDrawMenuBarBackground)
{
    HIRect r = hirect_in(A(c, 0));
    SIMPLE_INFO(HIThemeMenuBarDrawInfo, i, A(c, 1), i.version = u32(A(c, 1), 0); i.state = u16(A(c, 1), 4);
                i.attributes = u32(A(c, 1), 6);)
    CGContextRef cg = context_arg(A(c, 2));
    R32(c, (uint32_t)(cg ? HIThemeDrawMenuBarBackground(&r, &i, cg, A(c, 3)) : paramErr));
}

BRIDGE(b_HIThemeDrawMenuItem)
{
    HIRect menu = hirect_in(A(c, 0)), item = hirect_in(A(c, 1)), content = CGRectZero;
    HIThemeMenuItemDrawInfo i = menu_item_info(A(c, 2));
    CGContextRef cg = context_arg(A(c, 3));
    OSStatus err = cg ? HIThemeDrawMenuItem(&menu, &item, &i, cg, A(c, 4), &content) : paramErr;
    hirect_out(A(c, 5), content);
    R32(c, (uint32_t)err);
}

BRIDGE(b_HIThemeDrawMenuSeparator)
{
    HIRect menu = hirect_in(A(c, 0)), item = hirect_in(A(c, 1));
    HIThemeMenuItemDrawInfo i = menu_item_info(A(c, 2));
    CGContextRef cg = context_arg(A(c, 3));
    R32(c, (uint32_t)(cg ? HIThemeDrawMenuSeparator(&menu, &item, &i, cg, A(c, 4)) : paramErr));
}

BRIDGE(b_HIThemeDrawMenuTitle)
{
    HIRect bar = hirect_in(A(c, 0)), title = hirect_in(A(c, 1)), label = CGRectZero;
    SIMPLE_INFO(HIThemeMenuTitleDrawInfo, i, A(c, 2), i.version = u32(A(c, 2), 0); i.state = u16(A(c, 2), 4);
                i.attributes = u32(A(c, 2), 6); i.condensedTitleExtra = gf(A(c, 2) + 10);)
    CGContextRef cg = context_arg(A(c, 3));
    OSStatus err = cg ? HIThemeDrawMenuTitle(&bar, &title, &i, cg, A(c, 4), &label) : paramErr;
    hirect_out(A(c, 5), label);
    R32(c, (uint32_t)err);
}

BRIDGE(b_HIThemeDrawTab)
{
    HIRect r = hirect_in(A(c, 0)), label = CGRectZero;
    HIThemeTabDrawInfo i = tab_info(A(c, 1));
    CGContextRef cg = context_arg(A(c, 2));
    OSStatus err = cg ? HIThemeDrawTab(&r, &i, cg, A(c, 3), &label) : paramErr;
    hirect_out(A(c, 4), label);
    R32(c, (uint32_t)err);
}

BRIDGE(b_HIThemeDrawTabPane)
{
    HIRect r = hirect_in(A(c, 0));
    HIThemeTabPaneDrawInfo i = tab_pane_info(A(c, 1));
    CGContextRef cg = context_arg(A(c, 2));
    R32(c, (uint32_t)(cg ? HIThemeDrawTabPane(&r, &i, cg, A(c, 3)) : paramErr));
}

BRIDGE(b_HIThemeGetTabShape)
{
    HIRect r = hirect_in(A(c, 0));
    HIThemeTabDrawInfo i = tab_info(A(c, 1));
    HIShapeRef shape = NULL;
    OSStatus err = HIThemeGetTabShape(&r, &i, &shape);
    shape_out(A(c, 2), shape);
    R32(c, (uint32_t)err);
}

BRIDGE(b_HIThemeGetTabDrawShape)
{
    HIRect r = hirect_in(A(c, 0));
    HIThemeTabDrawInfo i = tab_info(A(c, 1));
    HIShapeRef shape = NULL;
    OSStatus err = HIThemeGetTabDrawShape(&r, &i, &shape);
    shape_out(A(c, 2), shape);
    R32(c, (uint32_t)err);
}

BRIDGE(b_HIThemeGetTabPaneDrawShape)
{
    HIRect r = hirect_in(A(c, 0));
    HIShapeRef shape = NULL;
    OSStatus err = HIThemeGetTabPaneDrawShape(&r, (ThemeTabDirection)A(c, 1), A(c, 2), &shape);
    shape_out(A(c, 3), shape);
    R32(c, (uint32_t)err);
}

BRIDGE(b_HIThemeGetTabPaneContentShape)
{
    HIRect r = hirect_in(A(c, 0));
    HIShapeRef shape = NULL;
    OSStatus err = HIThemeGetTabPaneContentShape(&r, (ThemeTabDirection)A(c, 1), A(c, 2), &shape);
    shape_out(A(c, 3), shape);
    R32(c, (uint32_t)err);
}

BRIDGE(b_HIThemeDrawTextBox)
{
    CFTypeRef s = s32_cf_from_guest(A(c, 0));
    HIRect r = hirect_in(A(c, 1));
    HIThemeTextInfo i = text_info(A(c, 2));
    CGContextRef cg = context_arg(A(c, 3));
    OSStatus err = cg && s ? HIThemeDrawTextBox(s, &r, &i, cg, A(c, 4)) : paramErr;
    if (!err && i.truncationPosition != kHIThemeTextTruncationNone) {
        HIThemeTextInfo measured = i;
        CGFloat w = 0, h = 0, b = 0;
        if (HIThemeGetTextDimensions(s, r.size.width, &measured, &w, &h, &b) == noErr)
            i.truncationHappened = measured.truncationHappened;
    }
    if (A(c, 2)) gw8(A(c, 2) + 30, i.truncationHappened);
    R32(c, (uint32_t)err);
}

BRIDGE(b_HIThemeGetTextDimensions)
{
    CFTypeRef s = s32_cf_from_guest(A(c, 0));
    HIThemeTextInfo i = text_info(A(c, 2));
    CGFloat w = 0, h = 0, b = 0;
    OSStatus err = s ? HIThemeGetTextDimensions(s, AF(c, 1), &i, &w, &h, &b) : paramErr;
    if (A(c, 3)) pf(A(c, 3), w);
    if (A(c, 4)) pf(A(c, 4), h);
    if (A(c, 5)) pf(A(c, 5), b);
    if (A(c, 2)) gw8(A(c, 2) + 30, i.truncationHappened);
    R32(c, (uint32_t)err);
}

BRIDGE(b_HIThemeDrawTrack)
{
    HIThemeTrackDrawInfo i = track_info(A(c, 0));
    HIRect ghost = hirect_in(A(c, 1));
    CGContextRef cg = context_arg(A(c, 2));
    R32(c, (uint32_t)(cg ? HIThemeDrawTrack(&i, A(c, 1) ? &ghost : NULL, cg, A(c, 3)) : paramErr));
}

BRIDGE(b_HIThemeDrawTrackTickMarks)
{
    HIThemeTrackDrawInfo i = track_info(A(c, 0));
    CGContextRef cg = context_arg(A(c, 2));
    R32(c, (uint32_t)(cg ? HIThemeDrawTrackTickMarks(&i, A(c, 1), cg, A(c, 3)) : paramErr));
}

BRIDGE(b_HIThemeGetTrackBounds)
{
    HIThemeTrackDrawInfo i = track_info(A(c, 0));
    HIRect out = CGRectZero;
    OSStatus err = HIThemeGetTrackBounds(&i, &out);
    hirect_out(A(c, 1), out);
    R32(c, (uint32_t)err);
}

BRIDGE(b_HIThemeGetTrackDragRect)
{
    HIThemeTrackDrawInfo i = track_info(A(c, 0));
    HIRect out = CGRectZero;
    OSStatus err = HIThemeGetTrackDragRect(&i, &out);
    hirect_out(A(c, 1), out);
    R32(c, (uint32_t)err);
}

BRIDGE(b_HIThemeGetTrackLiveValue)
{
    HIThemeTrackDrawInfo i = track_info(A(c, 0));
    SInt32 value = 0;
    OSStatus err = HIThemeGetTrackLiveValue(&i, AF(c, 1), &value);
    if (A(c, 2)) gw32(A(c, 2), (uint32_t)value);
    R32(c, (uint32_t)err);
}

BRIDGE(b_HIThemeGetTrackPartBounds)
{
    HIThemeTrackDrawInfo i = track_info(A(c, 0));
    HIRect out = CGRectZero;
    OSStatus err = HIThemeGetTrackPartBounds(&i, (ControlPartCode)A(c, 1), &out);
    hirect_out(A(c, 2), out);
    R32(c, (uint32_t)err);
}

BRIDGE(b_HIThemeGetTrackParts)
{
    HIThemeTrackDrawInfo i = track_info(A(c, 0));
    UInt32 n = 0, max = A(c, 2);
    ControlPartCode *parts = calloc(max ? max : 1, sizeof(*parts));
    OSStatus err = HIThemeGetTrackParts(&i, &n, max, A(c, 3) ? parts : NULL);
    if (A(c, 1)) gw32(A(c, 1), n);
    for (UInt32 k = 0; A(c, 3) && k < n && k < max; ++k) gw16(A(c, 3) + 2 * k, (uint16_t)parts[k]);
    free(parts);
    R32(c, (uint32_t)err);
}

BRIDGE(b_HIThemeGetTrackThumbPositionFromBounds)
{
    HIThemeTrackDrawInfo i = track_info(A(c, 0));
    HIRect r = hirect_in(A(c, 1));
    CGFloat pos = 0;
    OSStatus err = HIThemeGetTrackThumbPositionFromBounds(&i, &r, &pos);
    if (A(c, 2)) pf(A(c, 2), pos);
    R32(c, (uint32_t)err);
}

BRIDGE(b_HIThemeGetTrackThumbPositionFromOffset)
{
    HIThemeTrackDrawInfo i = track_info(A(c, 0));
    HIPoint p = hipoint_in(A(c, 1));
    CGFloat pos = 0;
    OSStatus err = HIThemeGetTrackThumbPositionFromOffset(&i, &p, &pos);
    if (A(c, 2)) pf(A(c, 2), pos);
    R32(c, (uint32_t)err);
}

BRIDGE(b_HIThemeGetTrackThumbShape)
{
    HIThemeTrackDrawInfo i = track_info(A(c, 0));
    HIShapeRef shape = NULL;
    OSStatus err = HIThemeGetTrackThumbShape(&i, &shape);
    shape_out(A(c, 1), shape);
    R32(c, (uint32_t)err);
}

BRIDGE(b_HIThemeHitTestTrack)
{
    HIThemeTrackDrawInfo i = track_info(A(c, 0));
    HIPoint p = hipoint_in(A(c, 1));
    ControlPartCode part = 0;
    Boolean hit = HIThemeHitTestTrack(&i, &p, &part);
    if (A(c, 2)) gw16(A(c, 2), (uint16_t)part);
    R32(c, hit);
}

BRIDGE(b_HIThemeGetScrollBarTrackRect)
{
    HIRect r = hirect_in(A(c, 0)), out = CGRectZero;
    HIScrollBarTrackInfo i = scroll_info(A(c, 1));
    OSStatus err = HIThemeGetScrollBarTrackRect(&r, &i, (uint8_t)A(c, 2), &out);
    hirect_out(A(c, 3), out);
    R32(c, (uint32_t)err);
}

BRIDGE(b_HIThemeHitTestScrollBarArrows)
{
    HIRect r = hirect_in(A(c, 0)), track = CGRectZero;
    HIScrollBarTrackInfo i = scroll_info(A(c, 1));
    HIPoint p = hipoint_in(A(c, 3));
    ControlPartCode part = 0;
    Boolean hit = HIThemeHitTestScrollBarArrows(&r, &i, (uint8_t)A(c, 2), &p, &track, &part);
    hirect_out(A(c, 4), track);
    if (A(c, 5)) gw16(A(c, 5), (uint16_t)part);
    R32(c, hit);
}

BRIDGE(b_HIThemeDrawWindowFrame)
{
    HIRect r = hirect_in(A(c, 0)), title = CGRectZero;
    HIThemeWindowDrawInfo i = window_info(A(c, 1));
    CGContextRef cg = context_arg(A(c, 2));
    OSStatus err = cg ? HIThemeDrawWindowFrame(&r, &i, cg, A(c, 3), &title) : paramErr;
    hirect_out(A(c, 4), title);
    R32(c, (uint32_t)err);
}

BRIDGE(b_HIThemeDrawTitleBarWidget)
{
    HIRect r = hirect_in(A(c, 0));
    HIThemeWindowWidgetDrawInfo i = widget_info(A(c, 1));
    CGContextRef cg = context_arg(A(c, 2));
    R32(c, (uint32_t)(cg ? HIThemeDrawTitleBarWidget(&r, &i, cg, A(c, 3)) : paramErr));
}

BRIDGE(b_HIThemeGetWindowShape)
{
    HIRect r = hirect_in(A(c, 0));
    HIThemeWindowDrawInfo i = window_info(A(c, 1));
    HIShapeRef shape = NULL;
    OSStatus err = HIThemeGetWindowShape(&r, &i, (WindowRegionCode)A(c, 2), &shape);
    shape_out(A(c, 3), shape);
    R32(c, (uint32_t)err);
}

BRIDGE(b_HIThemeGetWindowRegionHit)
{
    HIRect r = hirect_in(A(c, 0));
    HIThemeWindowDrawInfo i = window_info(A(c, 1));
    HIPoint p = hipoint_in(A(c, 2));
    WindowRegionCode code = 0;
    Boolean hit = HIThemeGetWindowRegionHit(&r, &i, &p, &code);
    if (A(c, 3)) gw16(A(c, 3), (uint16_t)code);
    R32(c, hit);
}

struct port_draw {
    struct ctl_cg cg;
    uint32_t port;
};

static CGContextRef begin_port(struct port_draw *d, const int16_t r[4], int outset)
{
    d->port = ctl_current_port();
    if (!r) return ctl_cg_begin(&d->cg, d->port, NULL, 1);
    struct qrgn *clip = wm_rgn_new();
    int16_t q[4] = {(int16_t)(r[0] - outset), (int16_t)(r[1] - outset), (int16_t)(r[2] + outset), (int16_t)(r[3] + outset)};
    wm_rgn_rect(clip, q);
    CGContextRef cg = ctl_cg_begin(&d->cg, d->port, clip, 1);
    wm_rgn_free(clip);
    return cg;
}

static void end_port(struct port_draw *d)
{
    if (d->cg.cg) ctl_cg_end(&d->cg);
}

static void call_erase(uint32_t proc, const int16_t r[4], uint32_t data)
{
    if (!proc) return;
    uint32_t rect = gmemdup(r, 8);
    uint32_t args[4] = {rect, data, 32, 1};
    cpu_call(proc, args, 4);
    gfree(rect);
}

static int32_t metric(ThemeMetric m)
{
    SInt32 v = 0;
    GetThemeMetric(m, &v);
    return v;
}

static void draw_simple(struct gcall *c, int outset, void (^draw)(CGContextRef cg, HIRect r))
{
    int16_t r[4];
    qd_rect_in(A(c, 0), r);
    struct port_draw d;
    CGContextRef cg = begin_port(&d, r, outset);
    if (cg) draw(cg, rect_hi(r));
    end_port(&d);
    R32(c, noErr);
}

BRIDGE(b_DrawThemePlacard)
{
    uint32_t state = A(c, 1);
    draw_simple(c, 0, ^(CGContextRef cg, HIRect r) {
        HIThemePlacardDrawInfo i = {0, state};
        HIThemeDrawPlacard(&r, &i, cg, kHIThemeOrientationNormal);
    });
}

BRIDGE(b_DrawThemeWindowHeader)
{
    uint32_t state = A(c, 1);
    draw_simple(c, 0, ^(CGContextRef cg, HIRect r) {
        HIThemeHeaderDrawInfo i = {0, state, kHIThemeHeaderKindWindow};
        HIThemeDrawHeader(&r, &i, cg, kHIThemeOrientationNormal);
    });
}

BRIDGE(b_DrawThemeWindowListViewHeader)
{
    uint32_t state = A(c, 1);
    draw_simple(c, 0, ^(CGContextRef cg, HIRect r) {
        HIThemeHeaderDrawInfo i = {0, state, kHIThemeHeaderKindList};
        HIThemeDrawHeader(&r, &i, cg, kHIThemeOrientationNormal);
    });
}

BRIDGE(b_DrawThemeEditTextFrame)
{
    uint32_t state = A(c, 1);
    draw_simple(c, metric(kThemeMetricEditTextFrameOutset), ^(CGContextRef cg, HIRect r) {
        HIThemeFrameDrawInfo i = {0, kHIThemeFrameTextFieldSquare, state, false};
        HIThemeDrawFrame(&r, &i, cg, kHIThemeOrientationNormal);
    });
}

BRIDGE(b_DrawThemeListBoxFrame)
{
    uint32_t state = A(c, 1);
    draw_simple(c, metric(kThemeMetricListBoxFrameOutset), ^(CGContextRef cg, HIRect r) {
        HIThemeFrameDrawInfo i = {0, kHIThemeFrameListBox, state, false};
        HIThemeDrawFrame(&r, &i, cg, kHIThemeOrientationNormal);
    });
}

BRIDGE(b_DrawThemeFocusRect)
{
    if (!(uint8_t)A(c, 1)) {
        R32(c, noErr);
        return;
    }
    draw_simple(c, metric(kThemeMetricFocusRectOutset), ^(CGContextRef cg, HIRect r) {
        HIThemeDrawFocusRect(&r, true, cg, kHIThemeOrientationNormal);
    });
}

BRIDGE(b_DrawThemeFocusRegion)
{
    if (!(uint8_t)A(c, 1) || !A(c, 0)) {
        R32(c, noErr);
        return;
    }
    struct qrgn *rgn = wm_rgn_new();
    wm_rgn_read(A(c, 0), rgn);
    int16_t b[4];
    wm_rgn_bounds(rgn, b);
    struct port_draw d;
    CGContextRef cg = begin_port(&d, b, metric(kThemeMetricFocusRectOutset));
    if (cg) {
        int16_t (*rects)[4] = NULL;
        int n = wm_rgn_rects(rgn, &rects);
        HIThemeBeginFocus(cg, kHIThemeFocusRingOnly, NULL);
        CGContextBeginPath(cg);
        for (int k = 0; k < n; ++k) CGContextAddRect(cg, rect_hi(rects[k]));
        CGContextSetRGBStrokeColor(cg, 0, 0, 0, 1);
        CGContextStrokePath(cg);
        HIThemeEndFocus(cg);
        free(rects);
    }
    end_port(&d);
    wm_rgn_free(rgn);
    R32(c, noErr);
}

BRIDGE(b_DrawThemePrimaryGroup)
{
    uint32_t state = A(c, 1);
    draw_simple(c, 0, ^(CGContextRef cg, HIRect r) {
        HIThemeGroupBoxDrawInfo i = {0, state, kHIThemeGroupBoxKindPrimary};
        HIThemeDrawGroupBox(&r, &i, cg, kHIThemeOrientationNormal);
    });
}

BRIDGE(b_DrawThemeSecondaryGroup)
{
    uint32_t state = A(c, 1);
    draw_simple(c, 0, ^(CGContextRef cg, HIRect r) {
        HIThemeGroupBoxDrawInfo i = {0, state, kHIThemeGroupBoxKindSecondary};
        HIThemeDrawGroupBox(&r, &i, cg, kHIThemeOrientationNormal);
    });
}

BRIDGE(b_DrawThemeModelessDialogFrame)
{
    uint32_t state = A(c, 1);
    draw_simple(c, 0, ^(CGContextRef cg, HIRect r) {
        HIThemeGroupBoxDrawInfo i = {0, state, kHIThemeGroupBoxKindSecondary};
        HIThemeDrawGroupBox(&r, &i, cg, kHIThemeOrientationNormal);
    });
}

BRIDGE(b_DrawThemeSeparator)
{
    uint32_t state = A(c, 1);
    draw_simple(c, 0, ^(CGContextRef cg, HIRect r) {
        HIThemeSeparatorDrawInfo i = {0, state};
        HIThemeDrawSeparator(&r, &i, cg, kHIThemeOrientationNormal);
    });
}

BRIDGE(b_DrawThemeGenericWell)
{
    uint32_t state = A(c, 1);
    uint8_t fill = (uint8_t)A(c, 2);
    draw_simple(c, 0, ^(CGContextRef cg, HIRect r) {
        HIThemeButtonDrawInfo i;
        memset(&i, 0, sizeof(i));
        i.state = state;
        i.kind = kThemeBevelButton;
        i.value = fill ? kThemeButtonOn : kThemeButtonOff;
        HIThemeDrawGenericWell(&r, &i, cg, kHIThemeOrientationNormal);
    });
}

BRIDGE(b_DrawThemeTickMark)
{
    uint32_t state = A(c, 1);
    draw_simple(c, 0, ^(CGContextRef cg, HIRect r) {
        HIThemeTickMarkDrawInfo i = {0, state};
        HIThemeDrawTickMark(&r, &i, cg, kHIThemeOrientationNormal);
    });
}

BRIDGE(b_DrawThemeTabPane)
{
    uint32_t state = A(c, 1);
    draw_simple(c, 0, ^(CGContextRef cg, HIRect r) {
        HIThemeTabPaneDrawInfo i;
        memset(&i, 0, sizeof(i));
        i.state = state;
        i.direction = kThemeTabNorth;
        i.size = kHIThemeTabSizeNormal;
        HIThemeDrawTabPane(&r, &i, cg, kHIThemeOrientationNormal);
    });
}

BRIDGE(b_DrawThemeChasingArrows)
{
    int16_t r[4];
    qd_rect_in(A(c, 0), r);
    call_erase(A(c, 3), r, A(c, 4));
    uint32_t index = A(c, 1), state = A(c, 2);
    struct port_draw d;
    CGContextRef cg = begin_port(&d, r, 0);
    if (cg) {
        HIRect hr = rect_hi(r);
        HIThemeChasingArrowsDrawInfo i = {0, state, index};
        HIThemeDrawChasingArrows(&hr, &i, cg, kHIThemeOrientationNormal);
    }
    end_port(&d);
    R32(c, noErr);
}

BRIDGE(b_DrawThemePopupArrow)
{
    int16_t r[4];
    qd_rect_in(A(c, 0), r);
    call_erase(A(c, 4), r, A(c, 5));
    struct port_draw d;
    CGContextRef cg = begin_port(&d, r, 0);
    if (cg) {
        HIRect hr = rect_hi(r);
        HIThemePopupArrowDrawInfo i = {0, A(c, 3), (ThemeArrowOrientation)A(c, 1), (ThemePopupArrowSize)A(c, 2)};
        ctl_draw_popup_arrow(&hr, &i, cg, kHIThemeOrientationNormal);
    }
    end_port(&d);
    R32(c, noErr);
}

static void grow_draw(struct gcall *c, int none)
{
    CGPoint o = CGPointMake((int16_t)(A(c, 0) >> 16), (int16_t)(A(c, 0) & 0xFFFF));
    HIThemeGrowBoxDrawInfo i;
    memset(&i, 0, sizeof(i));
    i.state = A(c, 3);
    i.kind = none ? kHIThemeGrowBoxKindNone : kHIThemeGrowBoxKindNormal;
    i.direction = (ThemeGrowDirection)A(c, 1);
    i.size = (uint8_t)A(c, 2) ? kHIThemeGrowBoxSizeSmall : kHIThemeGrowBoxSizeNormal;
    struct port_draw d;
    CGContextRef cg = begin_port(&d, NULL, 0);
    if (cg) HIThemeDrawGrowBox(&o, &i, cg, kHIThemeOrientationNormal);
    end_port(&d);
    R32(c, noErr);
}

BRIDGE(b_DrawThemeStandaloneGrowBox) { grow_draw(c, 0); }
BRIDGE(b_DrawThemeStandaloneNoGrowBox) { grow_draw(c, 1); }

BRIDGE(b_GetThemeStandaloneGrowBoxBounds)
{
    CGPoint o = CGPointMake((int16_t)(A(c, 0) >> 16), (int16_t)(A(c, 0) & 0xFFFF));
    HIThemeGrowBoxDrawInfo i;
    memset(&i, 0, sizeof(i));
    i.state = kThemeStateActive;
    i.kind = kHIThemeGrowBoxKindNormal;
    i.direction = (ThemeGrowDirection)A(c, 1);
    i.size = (uint8_t)A(c, 2) ? kHIThemeGrowBoxSizeSmall : kHIThemeGrowBoxSizeNormal;
    HIRect bounds = CGRectZero;
    OSStatus err = HIThemeGetGrowBoxBounds(&o, &i, &bounds);
    int16_t r[4];
    ctl_rect_to_qd(bounds, r);
    qd_rect_out(A(c, 3), r);
    R32(c, (uint32_t)err);
}

static HIThemeButtonDrawInfo classic_button(uint32_t kind, uint32_t info)
{
    HIThemeButtonDrawInfo i;
    memset(&i, 0, sizeof(i));
    i.kind = (ThemeButtonKind)kind;
    if (info) {
        i.state = gr32(info);
        i.value = gr16(info + 4);
        i.adornment = gr16(info + 6);
    }
    return i;
}

BRIDGE(b_DrawThemeButton)
{
    int16_t r[4];
    qd_rect_in(A(c, 0), r);
    if (A(c, 3) && A(c, 2) && !memcmp(g2h(A(c, 2)), g2h(A(c, 3)), 8)) {
        R32(c, noErr);
        return;
    }
    call_erase(A(c, 4), r, A(c, 6));
    HIThemeButtonDrawInfo i = classic_button((uint16_t)A(c, 1), A(c, 2));
    HIRect label = CGRectZero, hr = rect_hi(r);
    struct port_draw d;
    CGContextRef cg = begin_port(&d, r, 4);
    if (cg) HIThemeDrawButton(&hr, &i, cg, kHIThemeOrientationNormal, &label);
    end_port(&d);
    if (A(c, 5)) {
        int16_t q[4];
        ctl_rect_to_qd(label, q);
        uint32_t port = ctl_current_port();
        struct ctl_port_state *saved = ctl_port_save(port);
        struct qrgn *clip = wm_rgn_new();
        wm_rgn_rect(clip, q);
        ctl_port_clip_to(port, clip);
        wm_rgn_free(clip);
        uint32_t rect = gmemdup(q, 8);
        uint32_t args[6] = {rect, (uint16_t)A(c, 1), A(c, 2), A(c, 6), 32, 1};
        cpu_call(A(c, 5), args, 6);
        gfree(rect);
        ctl_port_restore(saved, port);
        ctl_port_state_free(saved);
    }
    R32(c, noErr);
}

BRIDGE(b_GetThemeButtonRegion)
{
    int16_t r[4];
    qd_rect_in(A(c, 0), r);
    HIThemeButtonDrawInfo i = classic_button((uint16_t)A(c, 1), A(c, 2));
    HIRect hr = rect_hi(r), out = CGRectZero;
    OSStatus err = HIThemeGetButtonBackgroundBounds(&hr, &i, &out);
    int16_t q[4];
    ctl_rect_to_qd(out, q);
    struct qrgn *rgn = wm_rgn_new();
    wm_rgn_rect(rgn, q);
    if (A(c, 3)) wm_rgn_write(A(c, 3), rgn);
    wm_rgn_free(rgn);
    R32(c, (uint32_t)err);
}

static void button_bounds(struct gcall *c, int content)
{
    int16_t r[4];
    qd_rect_in(A(c, 0), r);
    HIThemeButtonDrawInfo i = classic_button((uint16_t)A(c, 1), A(c, 2));
    HIRect hr = rect_hi(r), out = CGRectZero;
    OSStatus err = content ? HIThemeGetButtonContentBounds(&hr, &i, &out) : HIThemeGetButtonBackgroundBounds(&hr, &i, &out);
    int16_t q[4];
    ctl_rect_to_qd(out, q);
    qd_rect_out(A(c, 3), q);
    R32(c, (uint32_t)err);
}

BRIDGE(b_GetThemeButtonContentBounds) { button_bounds(c, 1); }
BRIDGE(b_GetThemeButtonBackgroundBounds) { button_bounds(c, 0); }

static HIThemeTrackDrawInfo classic_track(uint32_t a)
{
    HIThemeTrackDrawInfo i;
    memset(&i, 0, sizeof(i));
    if (!a) return i;
    i.kind = gr16(a);
    int16_t r[4];
    qd_rect_in(a + 2, r);
    i.bounds = rect_hi(r);
    i.min = (SInt32)gr32(a + 10);
    i.max = (SInt32)gr32(a + 14);
    i.value = (SInt32)gr32(a + 18);
    i.reserved = gr32(a + 22);
    i.attributes = gr16(a + 26);
    i.enableState = gr8(a + 28);
    i.filler1 = gr8(a + 29);
    i.trackInfo.scrollbar.viewsize = (SInt32)gr32(a + 30);
    i.trackInfo.scrollbar.pressState = gr8(a + 34);
    if (i.kind != kThemeMediumScrollBar && i.kind != kThemeSmallScrollBar && i.kind != kThemeMiniScrollBar) {
        i.trackInfo.slider.thumbDir = gr8(a + 30);
        i.trackInfo.slider.pressState = gr8(a + 31);
    }
    return i;
}

BRIDGE(b_DrawThemeTrack)
{
    HIThemeTrackDrawInfo i = classic_track(A(c, 0));
    int16_t r[4];
    ctl_rect_to_qd(i.bounds, r);
    call_erase(A(c, 2), r, A(c, 3));
    HIRect ghost = CGRectZero;
    if (A(c, 1)) {
        struct qrgn *g = wm_rgn_new();
        wm_rgn_read(A(c, 1), g);
        int16_t b[4];
        wm_rgn_bounds(g, b);
        ghost = rect_hi(b);
        wm_rgn_free(g);
    }
    struct port_draw d;
    CGContextRef cg = begin_port(&d, r, 0);
    if (cg) HIThemeDrawTrack(&i, A(c, 1) ? &ghost : NULL, cg, kHIThemeOrientationNormal);
    end_port(&d);
    R32(c, noErr);
}

BRIDGE(b_DrawThemeTrackTickMarks)
{
    HIThemeTrackDrawInfo i = classic_track(A(c, 0));
    int16_t r[4];
    ctl_rect_to_qd(i.bounds, r);
    call_erase(A(c, 2), r, A(c, 3));
    struct port_draw d;
    CGContextRef cg = begin_port(&d, r, 4);
    if (cg) HIThemeDrawTrackTickMarks(&i, A(c, 1), cg, kHIThemeOrientationNormal);
    end_port(&d);
    R32(c, noErr);
}

BRIDGE(b_HitTestThemeTrack)
{
    HIThemeTrackDrawInfo i = classic_track(A(c, 0));
    HIPoint p = CGPointMake((int16_t)(A(c, 1) >> 16), (int16_t)(A(c, 1) & 0xFFFF));
    ControlPartCode part = 0;
    Boolean hit = HIThemeHitTestTrack(&i, &p, &part);
    if (A(c, 2)) gw16(A(c, 2), (uint16_t)part);
    R32(c, hit);
}

static void track_rect(struct gcall *c, int drag)
{
    HIThemeTrackDrawInfo i = classic_track(A(c, 0));
    HIRect out = CGRectZero;
    OSStatus err = drag ? HIThemeGetTrackDragRect(&i, &out) : HIThemeGetTrackBounds(&i, &out);
    int16_t q[4];
    ctl_rect_to_qd(out, q);
    qd_rect_out(A(c, 1), q);
    R32(c, (uint32_t)err);
}

BRIDGE(b_GetThemeTrackBounds) { track_rect(c, 0); }
BRIDGE(b_GetThemeTrackDragRect) { track_rect(c, 1); }

BRIDGE(b_GetThemeTrackThumbRgn)
{
    HIThemeTrackDrawInfo i = classic_track(A(c, 0));
    HIShapeRef shape = NULL;
    OSStatus err = HIThemeGetTrackThumbShape(&i, &shape);
    if (shape && A(c, 1)) {
        HIRect b;
        HIShapeGetBounds(shape, &b);
        int16_t q[4];
        ctl_rect_to_qd(b, q);
        struct qrgn *rgn = wm_rgn_new();
        wm_rgn_rect(rgn, q);
        wm_rgn_write(A(c, 1), rgn);
        wm_rgn_free(rgn);
    }
    if (shape) CFRelease(shape);
    R32(c, (uint32_t)err);
}

BRIDGE(b_GetThemeTrackThumbPositionFromOffset)
{
    HIThemeTrackDrawInfo i = classic_track(A(c, 0));
    HIPoint p = CGPointMake((int16_t)(A(c, 1) >> 16), (int16_t)(A(c, 1) & 0xFFFF));
    CGFloat pos = 0;
    OSStatus err = HIThemeGetTrackThumbPositionFromOffset(&i, &p, &pos);
    if (A(c, 2)) gw32(A(c, 2), (uint32_t)(int32_t)lround(pos));
    R32(c, (uint32_t)err);
}

BRIDGE(b_GetThemeTrackThumbPositionFromRegion)
{
    HIThemeTrackDrawInfo i = classic_track(A(c, 0));
    struct qrgn *rgn = wm_rgn_new();
    if (A(c, 1)) wm_rgn_read(A(c, 1), rgn);
    int16_t b[4];
    wm_rgn_bounds(rgn, b);
    wm_rgn_free(rgn);
    HIRect r = rect_hi(b);
    CGFloat pos = 0;
    OSStatus err = HIThemeGetTrackThumbPositionFromBounds(&i, &r, &pos);
    if (A(c, 2)) gw32(A(c, 2), (uint32_t)(int32_t)lround(pos));
    R32(c, (uint32_t)err);
}

BRIDGE(b_GetThemeTrackLiveValue)
{
    HIThemeTrackDrawInfo i = classic_track(A(c, 0));
    SInt32 value = 0;
    OSStatus err = HIThemeGetTrackLiveValue(&i, (CGFloat)(int32_t)A(c, 1), &value);
    if (A(c, 2)) gw32(A(c, 2), (uint32_t)value);
    R32(c, (uint32_t)err);
}

static HIScrollBarTrackInfo classic_scroll(uint32_t enable, uint32_t press)
{
    HIScrollBarTrackInfo i;
    memset(&i, 0, sizeof(i));
    i.enableState = (ThemeTrackEnableState)enable;
    i.pressState = (ThemeTrackPressState)press;
    return i;
}

BRIDGE(b_GetThemeScrollBarTrackRect)
{
    int16_t r[4];
    qd_rect_in(A(c, 0), r);
    HIScrollBarTrackInfo i = classic_scroll((uint8_t)A(c, 1), (uint8_t)A(c, 2));
    HIRect hr = rect_hi(r), out = CGRectZero;
    OSStatus err = HIThemeGetScrollBarTrackRect(&hr, &i, (uint8_t)A(c, 3), &out);
    int16_t q[4];
    ctl_rect_to_qd(out, q);
    qd_rect_out(A(c, 4), q);
    R32(c, (uint32_t)err);
}

BRIDGE(b_DrawThemeScrollBarArrows)
{
    int16_t r[4];
    qd_rect_in(A(c, 0), r);
    HIScrollBarTrackInfo si = classic_scroll((uint8_t)A(c, 1), (uint8_t)A(c, 2));
    HIRect hr = rect_hi(r), track = CGRectZero;
    HIThemeGetScrollBarTrackRect(&hr, &si, (uint8_t)A(c, 3), &track);
    int16_t q[4];
    ctl_rect_to_qd(track, q);
    qd_rect_out(A(c, 4), q);
    HIThemeTrackDrawInfo i;
    memset(&i, 0, sizeof(i));
    i.kind = kThemeMediumScrollBar;
    i.bounds = hr;
    i.attributes = (uint8_t)A(c, 3) ? kThemeTrackHorizontal : 0;
    i.enableState = (uint8_t)A(c, 1);
    i.trackInfo.scrollbar.pressState = (uint8_t)A(c, 2);
    struct port_draw d;
    CGContextRef cg = begin_port(&d, r, 0);
    if (cg) {
        CGContextSaveGState(cg);
        HIRect whole = hr;
        CGRect parts[2];
        int n = 0;
        if ((uint8_t)A(c, 3)) {
            if (track.origin.x > whole.origin.x) parts[n++] = CGRectMake(whole.origin.x, whole.origin.y, track.origin.x - whole.origin.x, whole.size.height);
            if (CGRectGetMaxX(track) < CGRectGetMaxX(whole))
                parts[n++] = CGRectMake(CGRectGetMaxX(track), whole.origin.y, CGRectGetMaxX(whole) - CGRectGetMaxX(track), whole.size.height);
        } else {
            if (track.origin.y > whole.origin.y) parts[n++] = CGRectMake(whole.origin.x, whole.origin.y, whole.size.width, track.origin.y - whole.origin.y);
            if (CGRectGetMaxY(track) < CGRectGetMaxY(whole))
                parts[n++] = CGRectMake(whole.origin.x, CGRectGetMaxY(track), whole.size.width, CGRectGetMaxY(whole) - CGRectGetMaxY(track));
        }
        if (n) {
            CGContextClipToRects(cg, parts, (size_t)n);
            HIThemeDrawTrack(&i, NULL, cg, kHIThemeOrientationNormal);
        }
        CGContextRestoreGState(cg);
    }
    end_port(&d);
    R32(c, noErr);
}

BRIDGE(b_HitTestThemeScrollBarArrows)
{
    int16_t r[4];
    qd_rect_in(A(c, 0), r);
    HIScrollBarTrackInfo i = classic_scroll((uint8_t)A(c, 1), (uint8_t)A(c, 2));
    HIRect hr = rect_hi(r), track = CGRectZero;
    HIPoint p = CGPointMake((int16_t)(A(c, 4) >> 16), (int16_t)(A(c, 4) & 0xFFFF));
    ControlPartCode part = 0;
    Boolean hit = HIThemeHitTestScrollBarArrows(&hr, &i, (uint8_t)A(c, 3), &p, &track, &part);
    int16_t q[4];
    ctl_rect_to_qd(track, q);
    qd_rect_out(A(c, 5), q);
    if (A(c, 6)) gw16(A(c, 6), (uint16_t)part);
    R32(c, hit);
}

BRIDGE(b_DrawThemeScrollBarDelimiters)
{
    int16_t r[4];
    qd_rect_in(A(c, 1), r);
    HIRect hr = rect_hi(r);
    HIThemeScrollBarDelimitersDrawInfo i = {0, A(c, 2), (ThemeWindowType)A(c, 0), A(c, 3)};
    struct port_draw d;
    CGContextRef cg = begin_port(&d, r, 0);
    if (cg) HIThemeDrawScrollBarDelimiters(&hr, &i, cg, kHIThemeOrientationNormal);
    end_port(&d);
    R32(c, noErr);
}

static HIThemeWindowDrawInfo classic_window(uint32_t flavor, uint32_t state, uint32_t metrics, uint32_t attributes)
{
    HIThemeWindowDrawInfo i;
    memset(&i, 0, sizeof(i));
    i.state = state;
    i.windowType = (ThemeWindowType)flavor;
    i.attributes = attributes;
    if (metrics) {
        i.titleHeight = (int16_t)gr16(metrics + 2);
        i.titleWidth = (int16_t)gr16(metrics + 4);
    }
    return i;
}

BRIDGE(b_DrawThemeWindowFrame)
{
    int16_t r[4];
    qd_rect_in(A(c, 1), r);
    HIRect hr = rect_hi(r), title = CGRectZero;
    HIThemeWindowDrawInfo i = classic_window(A(c, 0), A(c, 2), A(c, 3), A(c, 4));
    struct port_draw d;
    CGContextRef cg = begin_port(&d, NULL, 0);
    if (cg) HIThemeDrawWindowFrame(&hr, &i, cg, kHIThemeOrientationNormal, &title);
    end_port(&d);
    if (A(c, 5)) {
        int16_t t[4];
        ctl_rect_to_qd(title, t);
        uint32_t rect = gmemdup(t, 8);
        uint32_t args[4] = {rect, 32, 1, A(c, 6)};
        cpu_call(A(c, 5), args, 4);
        gfree(rect);
    }
    R32(c, noErr);
}

BRIDGE(b_DrawThemeTitleBarWidget)
{
    int16_t r[4];
    qd_rect_in(A(c, 1), r);
    HIRect hr = rect_hi(r);
    HIThemeWindowWidgetDrawInfo i;
    memset(&i, 0, sizeof(i));
    i.widgetState = A(c, 2);
    i.windowState = A(c, 2);
    i.widgetType = (ThemeTitleBarWidget)A(c, 5);
    i.windowType = (ThemeWindowType)A(c, 0);
    i.attributes = A(c, 4);
    if (A(c, 3)) {
        i.titleHeight = (int16_t)gr16(A(c, 3) + 2);
        i.titleWidth = (int16_t)gr16(A(c, 3) + 4);
    }
    struct port_draw d;
    CGContextRef cg = begin_port(&d, NULL, 0);
    if (cg) HIThemeDrawTitleBarWidget(&hr, &i, cg, kHIThemeOrientationNormal);
    end_port(&d);
    R32(c, noErr);
}

BRIDGE(b_GetThemeWindowRegion)
{
    int16_t r[4];
    qd_rect_in(A(c, 1), r);
    HIRect hr = rect_hi(r);
    HIThemeWindowDrawInfo i = classic_window(A(c, 0), A(c, 2), A(c, 3), A(c, 4));
    HIShapeRef shape = NULL;
    OSStatus err = HIThemeGetWindowShape(&hr, &i, (WindowRegionCode)A(c, 5), &shape);
    struct qrgn *rgn = wm_rgn_new();
    if (shape) {
        HIRect b;
        HIShapeGetBounds(shape, &b);
        int16_t q[4];
        ctl_rect_to_qd(b, q);
        wm_rgn_rect(rgn, q);
        CFRelease(shape);
    }
    if (A(c, 6)) wm_rgn_write(A(c, 6), rgn);
    wm_rgn_free(rgn);
    R32(c, (uint32_t)err);
}

BRIDGE(b_GetThemeWindowRegionHit)
{
    int16_t r[4];
    qd_rect_in(A(c, 1), r);
    HIRect hr = rect_hi(r);
    HIThemeWindowDrawInfo i = classic_window(A(c, 0), A(c, 2), A(c, 3), A(c, 4));
    HIPoint p = CGPointMake((int16_t)(A(c, 5) >> 16), (int16_t)(A(c, 5) & 0xFFFF));
    WindowRegionCode code = 0;
    Boolean hit = HIThemeGetWindowRegionHit(&hr, &i, &p, &code);
    if (A(c, 6)) gw16(A(c, 6), (uint16_t)code);
    R32(c, hit);
}

BRIDGE(b_DrawThemeMenuBackground)
{
    int16_t r[4];
    qd_rect_in(A(c, 0), r);
    HIRect hr = rect_hi(r);
    HIThemeMenuDrawInfo i;
    memset(&i, 0, sizeof(i));
    i.menuType = (ThemeMenuType)A(c, 1);
    struct port_draw d;
    CGContextRef cg = begin_port(&d, NULL, 0);
    if (cg) HIThemeDrawMenuBackground(&hr, &i, cg, kHIThemeOrientationNormal);
    end_port(&d);
    R32(c, noErr);
}

BRIDGE(b_GetThemeMenuBackgroundRegion)
{
    int16_t r[4];
    qd_rect_in(A(c, 0), r);
    HIRect hr = rect_hi(r);
    HIThemeMenuDrawInfo i;
    memset(&i, 0, sizeof(i));
    i.menuType = (ThemeMenuType)A(c, 1);
    HIShapeRef shape = NULL;
    OSStatus err = HIThemeGetMenuBackgroundShape(&hr, &i, &shape);
    struct qrgn *rgn = wm_rgn_new();
    if (shape) {
        HIRect b;
        HIShapeGetBounds(shape, &b);
        int16_t q[4];
        ctl_rect_to_qd(b, q);
        wm_rgn_rect(rgn, q);
        CFRelease(shape);
    }
    if (A(c, 2)) wm_rgn_write(A(c, 2), rgn);
    wm_rgn_free(rgn);
    R32(c, (uint32_t)err);
}

BRIDGE(b_DrawThemeMenuBarBackground)
{
    int16_t r[4];
    qd_rect_in(A(c, 0), r);
    HIRect hr = rect_hi(r);
    HIThemeMenuBarDrawInfo i = {0, (ThemeMenuBarState)A(c, 1), A(c, 2)};
    struct port_draw d;
    CGContextRef cg = begin_port(&d, NULL, 0);
    if (cg) HIThemeDrawMenuBarBackground(&hr, &i, cg, kHIThemeOrientationNormal);
    end_port(&d);
    R32(c, noErr);
}

BRIDGE(b_DrawThemeMenuItem)
{
    int16_t m[4], it[4];
    qd_rect_in(A(c, 0), m);
    qd_rect_in(A(c, 1), it);
    HIRect hm = rect_hi(m), hi = rect_hi(it), content = CGRectZero;
    HIThemeMenuItemDrawInfo i = {0, (ThemeMenuItemType)A(c, 5), (ThemeMenuState)A(c, 4)};
    struct port_draw d;
    CGContextRef cg = begin_port(&d, NULL, 0);
    if (cg) HIThemeDrawMenuItem(&hm, &hi, &i, cg, kHIThemeOrientationNormal, &content);
    end_port(&d);
    if (A(c, 6)) {
        int16_t q[4];
        ctl_rect_to_qd(content, q);
        uint32_t rect = gmemdup(q, 8);
        uint32_t args[4] = {rect, 32, 1, A(c, 7)};
        cpu_call(A(c, 6), args, 4);
        gfree(rect);
    }
    R32(c, noErr);
}

BRIDGE(b_DrawThemeMenuSeparator)
{
    int16_t r[4];
    qd_rect_in(A(c, 0), r);
    HIRect hr = rect_hi(r);
    HIThemeMenuItemDrawInfo i = {0, kThemeMenuItemPlain, kThemeMenuActive};
    struct port_draw d;
    CGContextRef cg = begin_port(&d, NULL, 0);
    if (cg) HIThemeDrawMenuSeparator(&hr, &hr, &i, cg, kHIThemeOrientationNormal);
    end_port(&d);
    R32(c, noErr);
}

BRIDGE(b_DrawThemeMenuTitle)
{
    int16_t b[4], t[4];
    qd_rect_in(A(c, 0), b);
    qd_rect_in(A(c, 1), t);
    HIRect hb = rect_hi(b), ht = rect_hi(t), label = CGRectZero;
    HIThemeMenuTitleDrawInfo i;
    memset(&i, 0, sizeof(i));
    i.state = (ThemeMenuState)A(c, 2);
    i.attributes = A(c, 3);
    struct port_draw d;
    CGContextRef cg = begin_port(&d, NULL, 0);
    if (cg) HIThemeDrawMenuTitle(&hb, &ht, &i, cg, kHIThemeOrientationNormal, &label);
    end_port(&d);
    if (A(c, 4)) {
        int16_t q[4];
        ctl_rect_to_qd(label, q);
        uint32_t rect = gmemdup(q, 8);
        uint32_t args[4] = {rect, 32, 1, A(c, 5)};
        cpu_call(A(c, 4), args, 4);
        gfree(rect);
    }
    R32(c, noErr);
}

BRIDGE(b_DrawThemeTab)
{
    int16_t r[4];
    qd_rect_in(A(c, 0), r);
    HIRect hr = rect_hi(r), label = CGRectZero;
    HIThemeTabDrawInfo i;
    memset(&i, 0, sizeof(i));
    i.style = (ThemeTabStyle)A(c, 1);
    i.direction = (ThemeTabDirection)A(c, 2);
    i.size = kHIThemeTabSizeNormal;
    struct port_draw d;
    CGContextRef cg = begin_port(&d, r, 0);
    if (cg) HIThemeDrawTab(&hr, &i, cg, kHIThemeOrientationNormal, &label);
    end_port(&d);
    if (A(c, 3)) {
        int16_t q[4];
        ctl_rect_to_qd(label, q);
        uint32_t rect = gmemdup(q, 8);
        uint32_t args[6] = {rect, A(c, 1), A(c, 2), 32, 1, A(c, 4)};
        cpu_call(A(c, 3), args, 6);
        gfree(rect);
    }
    R32(c, noErr);
}

BRIDGE(b_GetThemeTabRegion)
{
    int16_t r[4];
    qd_rect_in(A(c, 0), r);
    HIRect hr = rect_hi(r);
    HIThemeTabDrawInfo i;
    memset(&i, 0, sizeof(i));
    i.style = (ThemeTabStyle)A(c, 1);
    i.direction = (ThemeTabDirection)A(c, 2);
    i.size = kHIThemeTabSizeNormal;
    HIShapeRef shape = NULL;
    OSStatus err = HIThemeGetTabShape(&hr, &i, &shape);
    struct qrgn *rgn = wm_rgn_new();
    if (shape) {
        HIRect b;
        HIShapeGetBounds(shape, &b);
        int16_t q[4];
        ctl_rect_to_qd(b, q);
        wm_rgn_rect(rgn, q);
        CFRelease(shape);
    }
    if (A(c, 3)) wm_rgn_write(A(c, 3), rgn);
    wm_rgn_free(rgn);
    R32(c, (uint32_t)err);
}

static void port_font(uint32_t port, int16_t *font, int16_t *size, int16_t *face)
{
    ctl_port_text(port, font, face, size, NULL);
}

static CTFontRef theme_font(uint32_t id, uint32_t port)
{
    if (id == kThemeCurrentPortFont) {
        int16_t font = 0, size = 12, face = 0;
        port_font(port, &font, &size, &face);
        uint8_t name[256] = {0};
        uint32_t g = gcalloc(1, 256);
        uint32_t args[2] = {(uint32_t)(int32_t)font, g};
        int ok = 0;
        ctl_guest_call("_GetFontName", args, 2, &ok);
        memcpy(name, g2h(g), 256);
        gfree(g);
        CFStringRef family = name[0] ? ctl_mac_roman(name + 1, name[0]) : CFSTR("Lucida Grande");
        CTFontRef f = s32_font_named(family, size > 0 ? size : s32_font_default_size(), NULL);
        if (name[0]) CFRelease(family);
        CTFontSymbolicTraits traits = (face & bold ? kCTFontBoldTrait : 0) | (face & italic ? kCTFontItalicTrait : 0);
        CTFontRef styled = f && traits ? CTFontCreateCopyWithSymbolicTraits(f, 0, NULL, traits, traits) : NULL;
        if (!styled) return f;
        CFRelease(f);
        return styled;
    }
    return CTFontCreateUIFontForLanguage(HIThemeGetUIFontType((ThemeFontID)id), 0, NULL);
}

static int16_t font_style_of(CTFontRef f)
{
    CTFontSymbolicTraits t = CTFontGetSymbolicTraits(f);
    int16_t s = 0;
    if (t & kCTFontBoldTrait) s |= bold;
    if (t & kCTFontItalicTrait) s |= italic;
    return s;
}

static int known_font(uint32_t id)
{
    return id <= kThemeLabelFont || (id >= kThemeMenuTitleFont && id <= kThemeMiniSystemFont) || id == kThemeCurrentPortFont;
}

BRIDGE(b_GetThemeFont)
{
    uint32_t id = (uint16_t)A(c, 0);
    if (!known_font(id)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    CTFontRef f = theme_font(id, ctl_current_port());
    if (!f) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    CFStringRef family = CTFontCopyFamilyName(f);
    uint8_t p[256];
    ctl_pstring(family, p);
    if (family) CFRelease(family);
    if (A(c, 2)) memcpy(AP(c, 2), p, (size_t)p[0] + 1);
    if (A(c, 3)) gw16(A(c, 3), (uint16_t)lround(CTFontGetSize(f)));
    if (A(c, 4)) gw8(A(c, 4), (uint8_t)font_style_of(f));
    CFRelease(f);
    R32(c, noErr);
}

BRIDGE(b_UseThemeFont)
{
    uint32_t id = (uint16_t)A(c, 0);
    if (!known_font(id)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (id == kThemeCurrentPortFont) {
        R32(c, noErr);
        return;
    }
    uint32_t port = ctl_current_port();
    CTFontRef f = theme_font(id, port);
    if (!f) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    CFStringRef family = CTFontCopyFamilyName(f);
    uint8_t p[256];
    ctl_pstring(family, p);
    if (family) CFRelease(family);
    uint32_t name = gmemdup(p, 256), num = gcalloc(1, 2);
    uint32_t args[2] = {name, num};
    int ok = 0;
    ctl_guest_call("_GetFNum", args, 2, &ok);
    int16_t number = ok ? (int16_t)gr16(num) : 0;
    gfree(name);
    gfree(num);
    ctl_port_set_text(port, number, font_style_of(f), (int16_t)lround(CTFontGetSize(f)), -1);
    CFRelease(f);
    R32(c, noErr);
}

BRIDGE(b_DrawThemeTextBox)
{
    CFTypeRef s = s32_cf_from_guest(A(c, 0));
    int16_t r[4];
    qd_rect_in(A(c, 4), r);
    if (!s) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    HIThemeTextInfo i;
    memset(&i, 0, sizeof(i));
    uint32_t id = (uint16_t)A(c, 1);
    i.version = id == kThemeCurrentPortFont ? 1 : 0;
    i.state = A(c, 2);
    i.fontID = (ThemeFontID)(id == kThemeCurrentPortFont ? kThemeSpecifiedFont : id);
    int16_t just = (int16_t)A(c, 5);
    i.horizontalFlushness = just == teFlushRight || just == teJustRight ? kHIThemeTextHorizontalFlushRight
                          : just == teCenter || just == teJustCenter  ? kHIThemeTextHorizontalFlushCenter
                                                                      : kHIThemeTextHorizontalFlushLeft;
    i.verticalFlushness = kHIThemeTextVerticalFlushTop;
    i.truncationMaxLines = (uint8_t)A(c, 3) ? 0 : 1;
    CTFontRef font = NULL;
    if (id == kThemeCurrentPortFont) {
        font = theme_font(id, ctl_current_port());
        i.font = font;
    }
    HIRect hr = rect_hi(r);
    CGContextRef given = context_arg(A(c, 6));
    if (given) {
        HIThemeDrawTextBox(s, &hr, &i, given, kHIThemeOrientationNormal);
    } else {
        struct port_draw d;
        CGContextRef cg = begin_port(&d, r, 0);
        if (cg) {
            HIThemeSetTextFill(i.state == kThemeStateActive || i.state == kThemeStatePressed ? kThemeTextColorDialogActive
                                                                                            : kThemeTextColorDialogInactive,
                               NULL, cg, kHIThemeOrientationNormal);
            HIThemeDrawTextBox(s, &hr, &i, cg, kHIThemeOrientationNormal);
        }
        end_port(&d);
    }
    if (font) CFRelease(font);
    R32(c, noErr);
}

BRIDGE(b_GetThemeTextDimensions)
{
    CFTypeRef s = s32_cf_from_guest(A(c, 0));
    if (!s || !A(c, 4)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    HIThemeTextInfo i;
    memset(&i, 0, sizeof(i));
    uint32_t id = (uint16_t)A(c, 1);
    CTFontRef font = NULL;
    i.version = id == kThemeCurrentPortFont ? 1 : 0;
    i.state = A(c, 2);
    i.fontID = (ThemeFontID)(id == kThemeCurrentPortFont ? kThemeSpecifiedFont : id);
    if (id == kThemeCurrentPortFont) {
        font = theme_font(id, ctl_current_port());
        i.font = font;
    }
    i.horizontalFlushness = kHIThemeTextHorizontalFlushLeft;
    i.verticalFlushness = kHIThemeTextVerticalFlushTop;
    int wrap = (uint8_t)A(c, 3);
    CGFloat width = wrap ? (int16_t)gr16(A(c, 4) + 2) : 0, w = 0, h = 0, b = 0;
    OSStatus err = HIThemeGetTextDimensions(s, width, &i, &w, &h, &b);
    gw16(A(c, 4), (uint16_t)(int16_t)ceil(h));
    gw16(A(c, 4) + 2, (uint16_t)(int16_t)ceil(w));
    if (A(c, 5)) gw16(A(c, 5), (uint16_t)(int16_t)lround(-fabs(b)));
    if (font) CFRelease(font);
    R32(c, (uint32_t)err);
}

int ctl_theme_brush_rgb(int16_t brush, uint16_t rgb[3])
{
    RGBColor color;
    if (brush_color(brush, 32, true, &color) != noErr) return 0;
    rgb[0] = color.red;
    rgb[1] = color.green;
    rgb[2] = color.blue;
    return 1;
}

int ctl_theme_brush_exists(int16_t brush)
{
    uint16_t rgb[3];
    return ctl_theme_brush_rgb(brush, rgb);
}

static void add_theme_item(uint32_t collection, uint32_t tag, const void *bytes, int32_t size)
{
    int ok = 0;
    uint32_t data = gmemdup(bytes, (size_t)size), args[5] = {collection, tag, 0, (uint32_t)size, data};
    ctl_guest_call("_AddCollectionItem", args, 5, &ok);
    gfree(data);
}

BRIDGE(b_GetTheme)
{
    uint32_t collection = A(c, 0);
    if (!collection) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    RGBColor highlight = {0, 0, 0};
    GetThemeBrushAsColor(kThemeBrushPrimaryHighlightColor, 32, true, &highlight);
    static const uint16_t blue[3] = {0x7e00, 0xad00, 0xd900}, one = 1;
    add_theme_item(collection, kThemeNameTag, "\4Aqua", 5);
    add_theme_item(collection, kThemeVariantNameTag, "\4Blue", 5);
    add_theme_item(collection, kThemeVariantBaseTintTag, blue, 6);
    add_theme_item(collection, kThemeHighlightColorTag, &highlight, 6);
    add_theme_item(collection, kThemeScrollBarArrowStyleTag, &one, 2);
    add_theme_item(collection, kThemeScrollBarThumbStyleTag, &one, 2);
    add_theme_item(collection, 'coll', "", 1);
    R32(c, noErr);
}

BRIDGE(b_SetThemeBackground)
{
    uint16_t rgb[3];
    if (!ctl_theme_brush_rgb((int16_t)A(c, 0), rgb)) {
        R32(c, (uint32_t)appearanceBadBrushIndex);
        return;
    }
    ctl_port_set_bk(ctl_current_port(), rgb);
    R32(c, noErr);
}

BRIDGE(b_SetThemePen)
{
    uint16_t rgb[3];
    if (!ctl_theme_brush_rgb((int16_t)A(c, 0), rgb)) {
        R32(c, (uint32_t)appearanceBadBrushIndex);
        return;
    }
    uint32_t port = ctl_current_port();
    ctl_port_set_fg(port, rgb);
    ctl_port_set_pen_black(port);
    R32(c, noErr);
}

BRIDGE(b_SetThemeTextColor)
{
    RGBColor color;
    if (GetThemeTextColor((ThemeTextColor)(int16_t)A(c, 0), 32, true, &color) != noErr) {
        R32(c, (uint32_t)appearanceBadTextColorIndex);
        return;
    }
    uint16_t rgb[3] = {color.red, color.green, color.blue};
    ctl_port_set_fg(ctl_current_port(), rgb);
    R32(c, noErr);
}

static int tile_size(int v)
{
    int n = 8;
    while (n < v && n < 512) n <<= 1;
    return n;
}

BRIDGE(b_ApplyThemeBackground)
{
    int16_t r[4];
    qd_rect_in(A(c, 1), r);
    int w = r[3] - r[1], h = r[2] - r[0];
    uint32_t port = ctl_current_port();
    if (w <= 0 || h <= 0 || !ctl_port_valid(port)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    int tw = tile_size(w), th = tile_size(h);
    uint32_t pixels = 0, pp = ctl_tile_pixpat(tw, th, &pixels);
    if (!pp) {
        R32(c, (uint32_t)memFullErr);
        return;
    }
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGContextRef cg = CGBitmapContextCreate(g2h(pixels), (size_t)tw, (size_t)th, 8, (size_t)tw * 4, space,
                                            (CGBitmapInfo)kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Big);
    CGColorSpaceRelease(space);
    uint16_t bk[3];
    ctl_port_bk(port, bk);
    OSStatus err = paramErr;
    double sum[3] = {0, 0, 0};
    if (cg) {
        CGContextTranslateCTM(cg, 0, th);
        CGContextScaleCTM(cg, 1, -1);
        CGContextSetRGBFillColor(cg, bk[0] / 65535.0, bk[1] / 65535.0, bk[2] / 65535.0, 1);
        CGContextFillRect(cg, CGRectMake(0, 0, tw, th));
        int16_t origin[2];
        ctl_port_pattern_origin(port, origin);
        int sx = ((r[1] + origin[0]) % tw + tw) % tw, sy = ((r[0] + origin[1]) % th + th) % th;
        HIThemeBackgroundDrawInfo i = {0, A(c, 2), A(c, 0)};
        for (int dy = 0; dy < 2; ++dy)
            for (int dx = 0; dx < 2; ++dx) {
                HIRect at = CGRectMake(sx - dx * tw, sy - dy * th, w, h);
                OSStatus e = HIThemeDrawBackground(&at, &i, cg, kHIThemeOrientationNormal);
                if (!dx && !dy) err = e;
            }
        CGContextRelease(cg);
        const uint8_t *p = g2h(pixels);
        for (int k = 0; k < tw * th; ++k)
            for (int j = 0; j < 3; ++j) sum[j] += p[4 * k + 1 + j];
    }
    if (err != noErr) {
        ctl_port_set_bk_pixpat(0, pp, bk);
        R32(c, (uint32_t)err);
        return;
    }
    uint16_t rgb[3];
    for (int j = 0; j < 3; ++j) rgb[j] = (uint16_t)lround(sum[j] / (tw * th) * 257);
    ctl_port_set_bk_pixpat(port, pp, rgb);
    R32(c, noErr);
}

BRIDGE(b_NormalizeThemeDrawingState)
{
    ctl_port_normalize(ctl_current_port());
    R32(c, noErr);
}

enum { STATE_MAGIC = 0x54445354 };

struct drawing_state {
    uint32_t magic;
    struct ctl_port_state *state;
};

BRIDGE(b_GetThemeDrawingState)
{
    struct drawing_state *d = calloc(1, sizeof(*d));
    d->magic = STATE_MAGIC;
    d->state = ctl_port_save(ctl_current_port());
    if (A(c, 0)) gw32(A(c, 0), handle_for_opaque(d));
    R32(c, noErr);
}

static struct drawing_state *state_for(uint32_t ref)
{
    struct drawing_state *d = handle_is(ref) ? handle_host(ref) : NULL;
    return d && d->magic == STATE_MAGIC ? d : NULL;
}

static void dispose_state(uint32_t ref, struct drawing_state *d)
{
    ctl_port_state_free(d->state);
    d->magic = 0;
    handle_drop(ref);
    free(d);
}

BRIDGE(b_SetThemeDrawingState)
{
    struct drawing_state *d = state_for(A(c, 0));
    if (!d) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint32_t port = ctl_current_port();
    struct qrgn *clip = wm_rgn_new();
    ctl_port_get_clip(port, clip);
    ctl_port_restore(d->state, port);
    ctl_port_set_clip(port, clip);
    wm_rgn_free(clip);
    if ((uint8_t)A(c, 1)) dispose_state(A(c, 0), d);
    R32(c, noErr);
}

BRIDGE(b_DisposeThemeDrawingState)
{
    struct drawing_state *d = state_for(A(c, 0));
    if (!d) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    dispose_state(A(c, 0), d);
    R32(c, noErr);
}

BRIDGE(b_GetThemeCheckBoxStyle)
{
    if (A(c, 0)) gw16(A(c, 0), kThemeCheckBoxCheckMark);
    R32(c, noErr);
}

BRIDGE(b_GetThemeScrollBarArrowStyle)
{
    if (A(c, 0)) gw16(A(c, 0), kThemeScrollBarArrowsLowerRight);
    R32(c, noErr);
}

BRIDGE(b_GetThemeScrollBarThumbStyle)
{
    if (A(c, 0)) gw16(A(c, 0), kThemeScrollBarThumbProportional);
    R32(c, noErr);
}

BRIDGE(b_GetThemeMenuBarHeight)
{
    if (A(c, 0)) gw16(A(c, 0), 22);
    R32(c, noErr);
}

BRIDGE(b_SetAnimatedThemeCursor)
{
    uint32_t cursor = A(c, 0);
    int ok = 0;
    R32(c, ctl_guest_call("_SetThemeCursor", &cursor, 1, &ok));
}

BRIDGE(b_NoErr) { R32(c, noErr); }
BRIDGE(b_True) { R32(c, 1); }
BRIDGE(b_False) { R32(c, 0); }

BRIDGE(b_GetThemeAccentColors)
{
    R32(c, (uint32_t)appearanceThemeHasNoAccents);
}

static const struct bridge_def defs[] = {
    BFN("_GetThemeBrushAsColor", b_GetThemeBrushAsColor),
    BFN("_GetThemeTextColor", b_GetThemeTextColor),
    BFN("_GetThemeTextShadowOutset", b_GetThemeTextShadowOutset),
    BFN("_TruncateThemeText", b_TruncateThemeText),
    BFN("_GetThemeMetric", b_GetThemeMetric),
    BFN("_GetThemeMenuItemExtra", b_GetThemeMenuItemExtra),
    BFN("_GetThemeMenuSeparatorHeight", b_GetThemeMenuSeparatorHeight),
    BFN("_GetThemeMenuTitleExtra", b_GetThemeMenuTitleExtra),
    BFN("_HIThemeBrushCreateCGColor", b_HIThemeBrushCreateCGColor),
    BFN("_HIThemeGetTextColorForThemeBrush", b_HIThemeGetTextColorForThemeBrush),
    BFN("_HIThemeGetUIFontType", b_HIThemeGetUIFontType),
    BFN("_HIThemeSetFill", b_HIThemeSetFill),
    BFN("_HIThemeSetStroke", b_HIThemeSetStroke),
    BFN("_HIThemeSetTextFill", b_HIThemeSetTextFill),
    BFN("_HIThemeBeginFocus", b_HIThemeBeginFocus),
    BFN("_HIThemeEndFocus", b_HIThemeEndFocus),
    BFN("_HIThemeApplyBackground", b_HIThemeApplyBackground),
    BFN("_HIThemeDrawBackground", b_HIThemeDrawBackground),
    BFN("_HIThemeDrawButton", b_HIThemeDrawButton),
    BFN("_HIThemeGetButtonBackgroundBounds", b_HIThemeGetButtonBackgroundBounds),
    BFN("_HIThemeGetButtonContentBounds", b_HIThemeGetButtonContentBounds),
    BFN("_HIThemeGetButtonShape", b_HIThemeGetButtonShape),
    BFN("_HIThemeDrawGenericWell", b_HIThemeDrawGenericWell),
    BFN("_HIThemeDrawChasingArrows", b_HIThemeDrawChasingArrows),
    BFN("_HIThemeDrawFrame", b_HIThemeDrawFrame),
    BFN("_HIThemeDrawGrabber", b_HIThemeDrawGrabber),
    BFN("_HIThemeDrawGroupBox", b_HIThemeDrawGroupBox),
    BFN("_HIThemeDrawHeader", b_HIThemeDrawHeader),
    BFN("_HIThemeDrawPaneSplitter", b_HIThemeDrawPaneSplitter),
    BFN("_HIThemeDrawPlacard", b_HIThemeDrawPlacard),
    BFN("_HIThemeDrawPopupArrow", b_HIThemeDrawPopupArrow),
    BFN("_HIThemeDrawSeparator", b_HIThemeDrawSeparator),
    BFN("_HIThemeDrawTickMark", b_HIThemeDrawTickMark),
    BFN("_HIThemeDrawSegment", b_HIThemeDrawSegment),
    BFN("_HIThemeDrawScrollBarDelimiters", b_HIThemeDrawScrollBarDelimiters),
    BFN("_HIThemeDrawFocusRect", b_HIThemeDrawFocusRect),
    BFN("_HIThemeDrawGrowBox", b_HIThemeDrawGrowBox),
    BFN("_HIThemeGetGrowBoxBounds", b_HIThemeGetGrowBoxBounds),
    BFN("_HIThemeDrawMenuBackground", b_HIThemeDrawMenuBackground),
    BFN("_HIThemeGetMenuBackgroundShape", b_HIThemeGetMenuBackgroundShape),
    BFN("_HIThemeDrawMenuBarBackground", b_HIThemeDrawMenuBarBackground),
    BFN("_HIThemeDrawMenuItem", b_HIThemeDrawMenuItem),
    BFN("_HIThemeDrawMenuSeparator", b_HIThemeDrawMenuSeparator),
    BFN("_HIThemeDrawMenuTitle", b_HIThemeDrawMenuTitle),
    BFN("_HIThemeDrawTab", b_HIThemeDrawTab),
    BFN("_HIThemeDrawTabPane", b_HIThemeDrawTabPane),
    BFN("_HIThemeGetTabShape", b_HIThemeGetTabShape),
    BFN("_HIThemeGetTabDrawShape", b_HIThemeGetTabDrawShape),
    BFN("_HIThemeGetTabPaneDrawShape", b_HIThemeGetTabPaneDrawShape),
    BFN("_HIThemeGetTabPaneContentShape", b_HIThemeGetTabPaneContentShape),
    BFN("_HIThemeDrawTextBox", b_HIThemeDrawTextBox),
    BFN("_HIThemeGetTextDimensions", b_HIThemeGetTextDimensions),
    BFN("_HIThemeDrawTrack", b_HIThemeDrawTrack),
    BFN("_HIThemeDrawTrackTickMarks", b_HIThemeDrawTrackTickMarks),
    BFN("_HIThemeGetTrackBounds", b_HIThemeGetTrackBounds),
    BFN("_HIThemeGetTrackDragRect", b_HIThemeGetTrackDragRect),
    BFN("_HIThemeGetTrackLiveValue", b_HIThemeGetTrackLiveValue),
    BFN("_HIThemeGetTrackPartBounds", b_HIThemeGetTrackPartBounds),
    BFN("_HIThemeGetTrackParts", b_HIThemeGetTrackParts),
    BFN("_HIThemeGetTrackThumbPositionFromBounds", b_HIThemeGetTrackThumbPositionFromBounds),
    BFN("_HIThemeGetTrackThumbPositionFromOffset", b_HIThemeGetTrackThumbPositionFromOffset),
    BFN("_HIThemeGetTrackThumbShape", b_HIThemeGetTrackThumbShape),
    BFN("_HIThemeHitTestTrack", b_HIThemeHitTestTrack),
    BFN("_HIThemeGetScrollBarTrackRect", b_HIThemeGetScrollBarTrackRect),
    BFN("_HIThemeHitTestScrollBarArrows", b_HIThemeHitTestScrollBarArrows),
    BFN("_HIThemeDrawWindowFrame", b_HIThemeDrawWindowFrame),
    BFN("_HIThemeDrawTitleBarWidget", b_HIThemeDrawTitleBarWidget),
    BFN("_HIThemeGetWindowShape", b_HIThemeGetWindowShape),
    BFN("_HIThemeGetWindowRegionHit", b_HIThemeGetWindowRegionHit),
    BFN("_DrawThemeButton", b_DrawThemeButton),
    BFN("_DrawThemeChasingArrows", b_DrawThemeChasingArrows),
    BFN("_DrawThemeEditTextFrame", b_DrawThemeEditTextFrame),
    BFN("_DrawThemeFocusRect", b_DrawThemeFocusRect),
    BFN("_DrawThemeFocusRegion", b_DrawThemeFocusRegion),
    BFN("_DrawThemeGenericWell", b_DrawThemeGenericWell),
    BFN("_DrawThemeListBoxFrame", b_DrawThemeListBoxFrame),
    BFN("_DrawThemeMenuBackground", b_DrawThemeMenuBackground),
    BFN("_DrawThemeMenuBarBackground", b_DrawThemeMenuBarBackground),
    BFN("_DrawThemeMenuItem", b_DrawThemeMenuItem),
    BFN("_DrawThemeMenuSeparator", b_DrawThemeMenuSeparator),
    BFN("_DrawThemeMenuTitle", b_DrawThemeMenuTitle),
    BFN("_DrawThemeModelessDialogFrame", b_DrawThemeModelessDialogFrame),
    BFN("_DrawThemePlacard", b_DrawThemePlacard),
    BFN("_DrawThemePopupArrow", b_DrawThemePopupArrow),
    BFN("_DrawThemePrimaryGroup", b_DrawThemePrimaryGroup),
    BFN("_DrawThemeScrollBarArrows", b_DrawThemeScrollBarArrows),
    BFN("_DrawThemeScrollBarDelimiters", b_DrawThemeScrollBarDelimiters),
    BFN("_DrawThemeSecondaryGroup", b_DrawThemeSecondaryGroup),
    BFN("_DrawThemeSeparator", b_DrawThemeSeparator),
    BFN("_DrawThemeStandaloneGrowBox", b_DrawThemeStandaloneGrowBox),
    BFN("_DrawThemeStandaloneNoGrowBox", b_DrawThemeStandaloneNoGrowBox),
    BFN("_DrawThemeTab", b_DrawThemeTab),
    BFN("_DrawThemeTabPane", b_DrawThemeTabPane),
    BFN("_DrawThemeTextBox", b_DrawThemeTextBox),
    BFN("_DrawThemeTickMark", b_DrawThemeTickMark),
    BFN("_DrawThemeTitleBarWidget", b_DrawThemeTitleBarWidget),
    BFN("_DrawThemeTrack", b_DrawThemeTrack),
    BFN("_DrawThemeTrackTickMarks", b_DrawThemeTrackTickMarks),
    BFN("_DrawThemeWindowFrame", b_DrawThemeWindowFrame),
    BFN("_DrawThemeWindowHeader", b_DrawThemeWindowHeader),
    BFN("_DrawThemeWindowListViewHeader", b_DrawThemeWindowListViewHeader),
    BFN("_GetThemeButtonBackgroundBounds", b_GetThemeButtonBackgroundBounds),
    BFN("_GetThemeButtonContentBounds", b_GetThemeButtonContentBounds),
    BFN("_GetThemeButtonRegion", b_GetThemeButtonRegion),
    BFN("_GetThemeMenuBackgroundRegion", b_GetThemeMenuBackgroundRegion),
    BFN("_GetThemeScrollBarTrackRect", b_GetThemeScrollBarTrackRect),
    BFN("_GetThemeStandaloneGrowBoxBounds", b_GetThemeStandaloneGrowBoxBounds),
    BFN("_GetThemeTabRegion", b_GetThemeTabRegion),
    BFN("_GetThemeTextDimensions", b_GetThemeTextDimensions),
    BFN("_GetThemeTrackBounds", b_GetThemeTrackBounds),
    BFN("_GetThemeTrackDragRect", b_GetThemeTrackDragRect),
    BFN("_GetThemeTrackLiveValue", b_GetThemeTrackLiveValue),
    BFN("_GetThemeTrackThumbPositionFromOffset", b_GetThemeTrackThumbPositionFromOffset),
    BFN("_GetThemeTrackThumbPositionFromRegion", b_GetThemeTrackThumbPositionFromRegion),
    BFN("_GetThemeTrackThumbRgn", b_GetThemeTrackThumbRgn),
    BFN("_GetThemeWindowRegion", b_GetThemeWindowRegion),
    BFN("_GetThemeWindowRegionHit", b_GetThemeWindowRegionHit),
    BFN("_HitTestThemeScrollBarArrows", b_HitTestThemeScrollBarArrows),
    BFN("_HitTestThemeTrack", b_HitTestThemeTrack),
    BFN("_ApplyThemeBackground", b_ApplyThemeBackground),
    BFN("_SetThemeBackground", b_SetThemeBackground),
    BFN("_SetThemePen", b_SetThemePen),
    BFN("_SetThemeTextColor", b_SetThemeTextColor),
    BFN("_UseThemeFont", b_UseThemeFont),
    BFN("_GetThemeFont", b_GetThemeFont),
    BFN("_GetThemeDrawingState", b_GetThemeDrawingState),
    BFN("_SetThemeDrawingState", b_SetThemeDrawingState),
    BFN("_DisposeThemeDrawingState", b_DisposeThemeDrawingState),
    BFN("_NormalizeThemeDrawingState", b_NormalizeThemeDrawingState),
    BFN("_GetThemeCheckBoxStyle", b_GetThemeCheckBoxStyle),
    BFN("_GetThemeScrollBarArrowStyle", b_GetThemeScrollBarArrowStyle),
    BFN("_GetThemeScrollBarThumbStyle", b_GetThemeScrollBarThumbStyle),
    BFN("_GetThemeMenuBarHeight", b_GetThemeMenuBarHeight),
    BFN("_SetAnimatedThemeCursor", b_SetAnimatedThemeCursor),
    BFN("_RegisterAppearanceClient", b_NoErr),
    BFN("_UnregisterAppearanceClient", b_NoErr),
    BFN("_SetTheme", b_NoErr),
    BFN("_GetTheme", b_GetTheme),
    BFN("_IterateThemes", b_NoErr),
    BFN("_IsValidAppearanceFileType", b_False),
    BFN("_GetThemeAccentColors", b_GetThemeAccentColors),
    BFN("_PlayThemeSound", b_NoErr),
    BFN("_BeginThemeDragSound", b_NoErr),
    BFN("_EndThemeDragSound", b_NoErr),
    BFN("_IsAppearanceClient", b_True),
    BFN("_IsThemeInColor", b_True),
    BFN("_NewMenuItemDrawingUPP", bridge_upp_new),
    BFN("_DisposeMenuItemDrawingUPP", bridge_upp_dispose),
    BFN("_InvokeMenuItemDrawingUPP", bridge_upp_invoke4),
    BFN("_NewMenuTitleDrawingUPP", bridge_upp_new),
    BFN("_DisposeMenuTitleDrawingUPP", bridge_upp_dispose),
    BFN("_InvokeMenuTitleDrawingUPP", bridge_upp_invoke4),
    BFN("_NewThemeButtonDrawUPP", bridge_upp_new),
    BFN("_DisposeThemeButtonDrawUPP", bridge_upp_dispose),
    BFN("_InvokeThemeButtonDrawUPP", bridge_upp_invoke6),
    BFN("_NewThemeEraseUPP", bridge_upp_new),
    BFN("_DisposeThemeEraseUPP", bridge_upp_dispose),
    BFN("_InvokeThemeEraseUPP", bridge_upp_invoke4),
    BFN("_NewThemeIteratorUPP", bridge_upp_new),
    BFN("_DisposeThemeIteratorUPP", bridge_upp_dispose),
    BFN("_InvokeThemeIteratorUPP", bridge_upp_invoke4),
    BFN("_NewThemeTabTitleDrawUPP", bridge_upp_new),
    BFN("_DisposeThemeTabTitleDrawUPP", bridge_upp_dispose),
    BFN("_InvokeThemeTabTitleDrawUPP", bridge_upp_invoke6),
    BFN("_NewWindowTitleDrawingUPP", bridge_upp_new),
    BFN("_DisposeWindowTitleDrawingUPP", bridge_upp_dispose),
    BFN("_InvokeWindowTitleDrawingUPP", bridge_upp_invoke4),
};

void bridge_carbon_appearance_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
