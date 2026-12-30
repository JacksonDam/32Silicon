#import "carbon_controls.h"
#include "icon_internal.h"

#include "../log.h"

#include <math.h>

void ctl_kinds_register_text(void);
void ctl_kinds_register_views(void);
const struct ctl_kind *ctl_views_kind_for_proc(int16_t proc_id, int16_t *variant);
const struct ctl_kind *ctl_text_kind_for_proc(int16_t proc_id);

CGRect ctl_kind_bounds(struct hiobject *v) { return ctl_bounds(v); }

int ctl_text_font_id(struct hiobject *v, int fallback)
{
    struct cview *cv = ctl_view(v);
    if (!cv) return fallback;
    int16_t flags, font;
    memcpy(&flags, cv->font_style, 2);
    memcpy(&font, cv->font_style + 2, 2);
    if (flags & kControlUseThemeFontIDMask) return font;
    if (flags & kControlUseFontMask) {
        switch (font) {
        case kControlFontBigSystemFont: return kThemeSystemFont;
        case kControlFontSmallSystemFont: return kThemeSmallSystemFont;
        case kControlFontSmallBoldSystemFont: return kThemeSmallEmphasizedSystemFont;
        case kControlFontViewSystemFont: return kThemeViewsFont;
        case kControlFontMiniSystemFont: return kThemeMiniSystemFont;
        default: break;
        }
    }
    switch (ctl_size_of(v)) {
    case kControlSizeSmall: return kThemeSmallSystemFont;
    case kControlSizeMini: return kThemeMiniSystemFont;
    default: return fallback;
    }
}

static void draw_text_in(struct hiobject *v, CGContextRef cg, CFStringRef text, CGRect box, int hflush, int vflush, int font,
                         int truncate, CGColorRef color)
{
    if (!text || !CFStringGetLength(text)) return;
    HIThemeTextInfo info;
    memset(&info, 0, sizeof(info));
    info.version = 0;
    info.state = ctl_theme_state(v);
    if (info.state == kThemeStatePressed) info.state = kThemeStateActive;
    info.fontID = (ThemeFontID)font;
    info.horizontalFlushness = (HIThemeTextHorizontalFlush)hflush;
    info.verticalFlushness = (HIThemeTextVerticalFlush)vflush;
    info.truncationPosition = truncate ? kHIThemeTextTruncationEnd : kHIThemeTextTruncationNone;
    info.truncationMaxLines = truncate ? 1 : 0;
    CGContextSetFillColorWithColor(cg, color);
    HIThemeDrawTextBox(text, &box, &info, cg, kHIThemeOrientationNormal);
}

void ctl_draw_text(struct hiobject *v, CGContextRef cg, CFStringRef text, CGRect box, int hflush, int vflush, int font,
                   int truncate)
{
    CGColorRef color = ctl_text_color(v);
    draw_text_in(v, cg, text, box, hflush, vflush, font, truncate, color);
    CGColorRelease(color);
}

int ctl_text_size(CFStringRef text, int font, double width, double *w, double *h, double *baseline)
{
    *w = *h = *baseline = 0;
    if (!text) return 0;
    HIThemeTextInfo info;
    memset(&info, 0, sizeof(info));
    info.version = 0;
    info.state = kThemeStateActive;
    info.fontID = (ThemeFontID)font;
    info.horizontalFlushness = kHIThemeTextHorizontalFlushLeft;
    info.verticalFlushness = kHIThemeTextVerticalFlushTop;
    CGFloat tw = 0, th = 0, tb = 0;
    if (HIThemeGetTextDimensions(text, width, &info, &tw, &th, &tb) != noErr) return 0;
    *w = tw;
    *h = th;
    *baseline = tb;
    return 1;
}

static ThemeButtonValue button_value(int32_t value)
{
    return value == 1 ? kThemeButtonOn : value == 2 ? kThemeButtonMixed : kThemeButtonOff;
}

enum { SAMPLE_WIDTH = 80, SAMPLE_HEIGHT = 80, SAMPLE_MARGIN = 20 };

static void sample_button(ThemeButtonKind kind, ThemeDrawState state, uint32_t adornment, int height, uint32_t *pixels)
{
    memset(pixels, 0, SAMPLE_WIDTH * SAMPLE_HEIGHT * 4);
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGContextRef cg = CGBitmapContextCreate(pixels, SAMPLE_WIDTH, SAMPLE_HEIGHT, 8, SAMPLE_WIDTH * 4, space,
                                            (CGBitmapInfo)kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Host);
    CGColorSpaceRelease(space);
    if (!cg) return;
    CGContextTranslateCTM(cg, 0, SAMPLE_HEIGHT);
    CGContextScaleCTM(cg, 1, -1);
    HIThemeButtonDrawInfo info = {.state = state, .kind = kind, .adornment = adornment};
    HIRect r = CGRectMake(SAMPLE_MARGIN, SAMPLE_MARGIN, SAMPLE_WIDTH - 2 * SAMPLE_MARGIN, height), label;
    HIThemeDrawButton(&r, &info, cg, kHIThemeOrientationNormal, &label);
    CGContextRelease(cg);
}

struct overhang {
    int known, side, top, bottom;
};

static struct overhang button_overhang(ThemeButtonKind kind, int height)
{
    static struct overhang cache[6][40];
    static const ThemeButtonKind kinds[6] = {kThemePushButton,  kThemePushButtonSmall,  kThemePushButtonMini,
                                             kThemePopupButton, kThemePopupButtonSmall, kThemePopupButtonMini};
    int k = 0;
    while (k < 5 && kinds[k] != kind) ++k;
    struct overhang o = {1, 0, 0, 0};
    if (height < 1 || height >= 40) return o;
    if (cache[k][height].known) return cache[k][height];
    uint32_t *pixels = malloc(SAMPLE_WIDTH * SAMPLE_HEIGHT * 4);
    sample_button(kind, kThemeStateActive, kThemeAdornmentNone, height, pixels);
    int left = SAMPLE_WIDTH, top = SAMPLE_HEIGHT, bottom = -1;
    for (int y = 0; y < SAMPLE_HEIGHT; ++y) {
        for (int x = 0; x < SAMPLE_WIDTH; ++x) {
            if (pixels[y * SAMPLE_WIDTH + x] >> 24 < 0x10) continue;
            if (x < left) left = x;
            if (y < top) top = y;
            bottom = y + 1;
        }
    }
    free(pixels);
    if (bottom > 0) {
        o.side = left < SAMPLE_MARGIN ? SAMPLE_MARGIN - left : 0;
        o.top = SAMPLE_MARGIN - top;
        o.bottom = bottom - (SAMPLE_MARGIN + height);
    }
    return cache[k][height] = o;
}

static int is_push(ThemeButtonKind kind)
{
    return kind == kThemePushButton || kind == kThemePushButtonSmall || kind == kThemePushButtonMini;
}

static int is_popup(ThemeButtonKind kind)
{
    return kind == kThemePopupButton || kind == kThemePopupButtonSmall || kind == kThemePopupButtonMini;
}

/* The theme's push buttons are a little taller than the controls: rows of the plain middle are left out. */
static void draw_push(CGContextRef cg, CGRect r, const HIThemeButtonDrawInfo *info, HIRect *label)
{
    int height = (int)lround(r.size.height);
    struct overhang o = button_overhang(info->kind, height);
    CGRect inner = CGRectInset(r, o.side, 0);
    if (inner.size.width < 1) inner = r;
    if (o.top <= 0 && o.bottom <= 0) {
        HIThemeDrawButton(&inner, info, cg, kHIThemeOrientationNormal, label);
        return;
    }
    int excess = o.top + o.bottom;
    if (is_popup(info->kind)) {
        inner.origin.y += excess > 1 ? o.top - (int)(excess / 2) : o.top > 0 ? o.top : -o.bottom;
        HIThemeDrawButton(&inner, info, cg, kHIThemeOrientationNormal, label);
        label->origin.y = r.origin.y;
        label->size.height = height - 1;
        return;
    }
    double up = o.top, down = o.bottom;
    if (excess <= 0) up = down = o.top > 0 ? o.top : -o.bottom;
    else down = -down;
    double middle = floor(height / 2.0);
    for (int half = 0; half < 2; ++half) {
        CGRect clip = half ? CGRectMake(r.origin.x, r.origin.y + middle, r.size.width, height - middle)
                           : CGRectMake(r.origin.x, r.origin.y, r.size.width, middle);
        CGContextSaveGState(cg);
        CGContextClipToRect(cg, clip);
        CGContextTranslateCTM(cg, 0, half ? down : up);
        HIThemeDrawButton(&inner, info, cg, kHIThemeOrientationNormal, label);
        CGContextRestoreGState(cg);
    }
    label->origin.y = r.origin.y;
    label->size.height = height - 1;
}

static int is_dark(const HIThemeButtonDrawInfo *info, double height)
{
    if (height >= SAMPLE_HEIGHT - 2 * SAMPLE_MARGIN) height = SAMPLE_HEIGHT - 2 * SAMPLE_MARGIN;
    uint32_t *pixels = malloc(SAMPLE_WIDTH * SAMPLE_HEIGHT * 4);
    sample_button(info->kind, info->state, info->adornment, (int)height, pixels);
    uint32_t p = pixels[(SAMPLE_MARGIN + (int)height / 2) * SAMPLE_WIDTH + SAMPLE_WIDTH / 2];
    free(pixels);
    double light = 0.3 * (p >> 16 & 255) + 0.59 * (p >> 8 & 255) + 0.11 * (p & 255);
    return p >> 24 > 0xF0 && light < 0.7 * 255;
}

void ctl_draw_button(struct hiobject *v, CGContextRef cg, CGRect r, ThemeButtonKind kind, int32_t value, uint32_t adornment,
                     CFStringRef title, int font, CGRect *label_out)
{
    HIThemeButtonDrawInfo info;
    memset(&info, 0, sizeof(info));
    info.version = 0;
    info.state = ctl_theme_state(v);
    info.kind = kind;
    info.value = button_value(value);
    info.adornment = adornment;
    HIRect label = r;
    if (is_push(kind) || is_popup(kind)) draw_push(cg, r, &info, &label);
    else HIThemeDrawButton(&r, &info, cg, kHIThemeOrientationNormal, &label);
    if (label_out) *label_out = label;
    if (title) {
        int center = is_push(kind) || kind == kThemeBevelButton || kind == kThemeSmallBevelButton ||
                     kind == kThemeRoundedBevelButton || kind == kThemeRoundButton;
        int filled = is_push(kind) && (adornment & kThemeAdornmentDefault || info.state == kThemeStatePressed) &&
                     (info.state == kThemeStateActive || info.state == kThemeStatePressed) && is_dark(&info, r.size.height);
        CGColorRef color = filled ? CGColorRetain(CGColorGetConstantColor(kCGColorWhite)) : ctl_text_color(v);
        draw_text_in(v, cg, title, label, center ? kHIThemeTextHorizontalFlushCenter : kHIThemeTextHorizontalFlushLeft,
                     kHIThemeTextVerticalFlushCenter, font, 1, color);
        CGColorRelease(color);
    }
}

struct push_data {
    int is_default;
    int cancel;
    int animating;
    int textured;
    uint16_t alignment;
    uint8_t content[10];
};

static void push_init(struct hiobject *v)
{
    struct cview *cv = ctl_view(v);
    struct push_data *d = calloc(1, sizeof(*d));
    d->animating = 1;
    cv->kd = d;
}

static void push_dispose(struct hiobject *v)
{
    struct cview *cv = v->family;
    struct push_data *d = cv->kd;
    if (d) ctl_content_release(d->content);
    free(d);
    cv->kd = NULL;
}

static void push_classic(struct hiobject *v, int16_t variant)
{
    struct cview *cv = ctl_view(v);
    struct push_data *d = cv->kd;
    int16_t resource = (int16_t)cv->maximum;
    cv->minimum = cv->maximum = cv->value = 0;
    if ((variant & 7) == 6 || (variant & 7) == 7) {
        int16_t type = kControlContentCIconRes;
        memcpy(d->content, &type, 2);
        memcpy(d->content + 2, &resource, 2);
        d->alignment = (variant & 7) == 6 ? kControlPushButtonIconOnLeft : kControlPushButtonIconOnRight;
    }
}

static void push_draw(struct hiobject *v, CGContextRef cg, int16_t part)
{
    (void)part;
    struct cview *cv = ctl_view(v);
    struct push_data *d = cv->kd;
    int16_t size = ctl_size_of(v);
    ThemeButtonKind kind = size == kControlSizeSmall ? kThemePushButtonSmall
                         : size == kControlSizeMini  ? kThemePushButtonMini
                                                     : kThemePushButton;
    uint32_t adornment = d && d->is_default ? kThemeAdornmentDefault : kThemeAdornmentNone;
    ctl_draw_button(v, cg, ctl_bounds(v), kind, 0, adornment, cv->title, ctl_text_font_id(v, kThemePushButtonFont), NULL);
    int16_t type = 0;
    uint32_t ref = 0;
    if (d) {
        memcpy(&type, d->content, 2);
        memcpy(&ref, d->content + 2, 4);
    }
    CGRect b = ctl_bounds(v);
    double side = b.size.height - 4 < 16 ? b.size.height - 4 : 16;
    if (type && ref && side > 0) {
        int right = d->alignment == kControlPushButtonIconOnRight;
        double x = right ? CGRectGetMaxX(b) - 4 - side : b.origin.x + 4;
        icon_content_draw(cg, CGRectMake(x, b.origin.y + floor((b.size.height - side) / 2), side, side), type, ref, kAlignNone,
                          ctl_theme_state(v) == kThemeStateActive || ctl_theme_state(v) == kThemeStatePressed ? kTransformNone : kTransformDisabled, 1);
    }
}

static int16_t whole_part(struct hiobject *v, CGPoint p, int16_t part)
{
    return CGRectContainsPoint(ctl_bounds(v), p) ? part : kControlNoPart;
}

static int16_t push_hit(struct hiobject *v, CGPoint p) { return whole_part(v, p, kControlButtonPart); }

static int whole_rect(struct hiobject *v, int16_t part, int16_t want, CGRect *r)
{
    if (part != want) return 0;
    *r = ctl_bounds(v);
    return 1;
}

static int push_part(struct hiobject *v, int16_t part, CGRect *r) { return whole_rect(v, part, kControlButtonPart, r); }

static int32_t push_data_tag(struct hiobject *v, struct ctl_data_req *r)
{
    struct cview *cv = ctl_view(v);
    struct push_data *d = cv->kd;
    int32_t status;
    switch (r->tag) {
    case kControlPushButtonDefaultTag:
        status = ctl_data_bool(r, &d->is_default);
        if (!r->get && status == noErr) ctl_changed(v, 0);
        return status;
    case kControlPushButtonCancelTag: return ctl_data_bool(r, &d->cancel);
    case kControlPushButtonAnimatingTag: return ctl_data_bool(r, &d->animating);
    case kControlPushButtonIsTexturedTag: return ctl_data_bool(r, &d->textured);
    case kControlPushButtonIconAlignmentTag: return ctl_data_fixed(r, &d->alignment, 2);
    case kControlPushButtonContentTag:
        status = ctl_data_content(r, d->content, 0);
        if (!r->get && status == noErr) ctl_changed(v, 0);
        return status;
    default: return eventNotHandledErr;
    }
}

void ctl_show_default(uint32_t button, int on)
{
    struct hiobject *v = ctl_live(button);
    struct cview *cv = v ? ctl_view(v) : NULL;
    if (!cv || !cv->kind || cv->kind->code != kControlKindPushButton) return;
    struct push_data *d = cv->kd;
    if (!d->is_default == !on) return;
    d->is_default = on;
    ctl_changed(v, 0);
}

static int32_t optimal_for_title(struct hiobject *v, uint32_t event, int font, double pad, double height)
{
    struct cview *cv = ctl_view(v);
    double w = 0, h = 0, b = 0;
    ctl_text_size(cv->title, font, 0, &w, &h, &b);
    int16_t q[4];
    ctl_rect_to_qd(cv->frame, q);
    q[3] = (int16_t)(q[1] + ceil(w + pad));
    q[2] = (int16_t)(q[0] + height);
    int16_t baseline = (int16_t)lround(-(height - h) / 2 + b);
    carbon_event_set_param(event, kEventParamControlOptimalBounds, typeQDRectangle, 8, q);
    carbon_event_set_param(event, kEventParamControlOptimalBaselineOffset, typeSInt16, 2, &baseline);
    return noErr;
}

static int32_t push_handle(struct hiobject *v, uint32_t event, uint32_t kind)
{
    if (kind == kEventControlGetOptimalBounds) {
        int16_t size = ctl_size_of(v);
        return optimal_for_title(v, event, ctl_text_font_id(v, kThemePushButtonFont), 28,
                                 size == kControlSizeSmall ? 17 : size == kControlSizeMini ? 14 : 20);
    }
    return eventNotHandledErr;
}

static const struct ctl_kind push_kind = {
    .code = kControlKindPushButton,
    .class_id = "com.apple.HIPushButton",
    .features = F_FOCUS | F_DATA | F_CALC_BEST,
    .sizes = SIZE_NORMAL | SIZE_SMALL | SIZE_MINI | SIZE_AUTO,
    .has_text = 1,
    .init = push_init,
    .classic = push_classic,
    .dispose = push_dispose,
    .draw = push_draw,
    .hit = push_hit,
    .part_rect = push_part,
    .data = push_data_tag,
    .handle = push_handle,
};

static void check_draw(struct hiobject *v, CGContextRef cg, int16_t part)
{
    (void)part;
    struct cview *cv = ctl_view(v);
    int16_t size = ctl_size_of(v);
    int radio = cv->kind->code == kControlKindRadioButton;
    ThemeButtonKind kind;
    if (radio) kind = size == kControlSizeSmall ? kThemeSmallRadioButton : size == kControlSizeMini ? kThemeMiniRadioButton
                                                                                                   : kThemeRadioButton;
    else kind = size == kControlSizeSmall ? kThemeSmallCheckBox : size == kControlSizeMini ? kThemeMiniCheckBox : kThemeCheckBox;
    ctl_draw_button(v, cg, ctl_bounds(v), kind, cv->value, kThemeAdornmentNone, cv->title,
                    ctl_text_font_id(v, kThemeSystemFont), NULL);
}

static int16_t check_hit(struct hiobject *v, CGPoint p) { return whole_part(v, p, kControlCheckBoxPart); }

static int check_part(struct hiobject *v, int16_t part, CGRect *r) { return whole_rect(v, part, kControlCheckBoxPart, r); }

static void check_classic(struct hiobject *v, int16_t variant)
{
    struct cview *cv = ctl_view(v);
    if ((variant & 7) == 3 || (variant & 7) == 4) cv->features |= F_AUTO_TOGGLE;
}

static int32_t check_handle(struct hiobject *v, uint32_t event, uint32_t kind)
{
    if (kind == kEventControlGetOptimalBounds) {
        int16_t size = ctl_size_of(v);
        return optimal_for_title(v, event, ctl_text_font_id(v, kThemeSystemFont), 22,
                                 size == kControlSizeSmall ? 14 : size == kControlSizeMini ? 12 : 18);
    }
    return eventNotHandledErr;
}

static const struct ctl_kind check_kind = {
    .code = kControlKindCheckBox,
    .class_id = "com.apple.HICheckBox",
    .features = F_FOCUS | F_DATA | F_CALC_BEST,
    .sizes = SIZE_NORMAL | SIZE_SMALL | SIZE_MINI | SIZE_AUTO,
    .has_text = 1,
    .classic = check_classic,
    .draw = check_draw,
    .hit = check_hit,
    .part_rect = check_part,
    .handle = check_handle,
};

static const struct ctl_kind radio_kind = {
    .code = kControlKindRadioButton,
    .class_id = "com.apple.HIRadioButton",
    .features = F_FOCUS | F_DATA | F_CALC_BEST | F_RADIO,
    .sizes = SIZE_NORMAL | SIZE_SMALL | SIZE_MINI | SIZE_AUTO,
    .has_text = 1,
    .classic = check_classic,
    .draw = check_draw,
    .hit = check_hit,
    .part_rect = check_part,
    .handle = check_handle,
};

struct bar_geometry {
    int vertical;
    int usable;
    double thickness;
    CGRect up, down, track, thumb, page_up, page_down;
};

static struct bar_geometry bar_layout(struct hiobject *v, int32_t value)
{
    struct cview *cv = ctl_view(v);
    struct bar_geometry g;
    memset(&g, 0, sizeof(g));
    CGRect b = ctl_bounds(v);
    g.vertical = b.size.height > b.size.width;
    double length = g.vertical ? b.size.height : b.size.width;
    g.thickness = g.vertical ? b.size.width : b.size.height;
    double t = g.thickness;
    double arrows = t * 2 <= length ? t : length / 2;
    double track = length - 2 * arrows;
    if (track < 0) track = 0;
    double range = (double)cv->maximum - cv->minimum;
    g.usable = cv->maximum > cv->minimum && cv->enabled;
    g.usable = cv->maximum > cv->minimum;
    double thumb = range + cv->view_size > 0 ? track * cv->view_size / (range + cv->view_size) : 0;
    if (thumb < 2 * t) thumb = 2 * t;
    if (thumb > track) thumb = track;
    double position = range > 0 ? (track - thumb) * ((double)value - cv->minimum) / range : 0;
    if (position < 0) position = 0;
    if (position > track - thumb) position = track - thumb;
    double x = b.origin.x, y = b.origin.y;
    if (g.vertical) {
        g.track = CGRectMake(x, y, t, track);
        g.up = CGRectMake(x, y + track, t, arrows);
        g.down = CGRectMake(x, y + track + arrows, t, arrows);
        g.thumb = CGRectMake(x, y + position, t, thumb);
        g.page_up = CGRectMake(x, y, t, position);
        g.page_down = CGRectMake(x, y + position + thumb, t, track - position - thumb);
    } else {
        g.track = CGRectMake(x, y, track, t);
        g.up = CGRectMake(x + track, y, arrows, t);
        g.down = CGRectMake(x + track + arrows, y, arrows, t);
        g.thumb = CGRectMake(x + position, y, thumb, t);
        g.page_up = CGRectMake(x, y, position, t);
        g.page_down = CGRectMake(x + position + thumb, y, track - position - thumb, t);
    }
    return g;
}

struct bar_data {
    int arrows;
    CGRect drag_thumb;
};

static void bar_init(struct hiobject *v)
{
    struct cview *cv = ctl_view(v);
    struct bar_data *d = calloc(1, sizeof(*d));
    d->arrows = 1;
    cv->kd = d;
    cv->features |= F_GHOST;
}

static void bar_dispose(struct hiobject *v)
{
    struct cview *cv = v->family;
    free(cv->kd);
    cv->kd = NULL;
}

static void bar_classic(struct hiobject *v, int16_t variant)
{
    struct cview *cv = ctl_view(v);
    if (variant == 2) {
        cv->features |= F_LIVE;
        cv->features &= ~(uint32_t)F_GHOST;
    }
}

static int bar_part(struct hiobject *v, int16_t part, CGRect *r)
{
    struct cview *cv = ctl_view(v);
    struct bar_geometry g = bar_layout(v, cv->value);
    if (!g.usable) return 0;
    switch (part) {
    case kControlUpButtonPart: *r = g.up; return 1;
    case kControlDownButtonPart: *r = g.down; return 1;
    case kControlPageUpPart: *r = g.page_up; return g.page_up.size.width > 0 && g.page_up.size.height > 0;
    case kControlPageDownPart: *r = g.page_down; return g.page_down.size.width > 0 && g.page_down.size.height > 0;
    case kControlIndicatorPart: *r = g.thumb; return 1;
    default: return 0;
    }
}

static int16_t bar_hit(struct hiobject *v, CGPoint p)
{
    static const int16_t parts[] = {kControlIndicatorPart, kControlUpButtonPart, kControlDownButtonPart, kControlPageUpPart,
                                    kControlPageDownPart};
    for (size_t k = 0; k < sizeof(parts) / sizeof(parts[0]); ++k) {
        CGRect r;
        if (bar_part(v, parts[k], &r) && CGRectContainsPoint(r, p)) return parts[k];
    }
    return kControlNoPart;
}

static void draw_arrow_button(struct hiobject *v, CGContextRef cg, CGRect r, int direction, int pressed)
{
    HIThemeButtonDrawInfo info;
    memset(&info, 0, sizeof(info));
    info.state = pressed ? kThemeStatePressed : ctl_theme_state(v);
    if (info.state == kThemeStatePressed && !pressed) info.state = kThemeStateActive;
    info.kind = kThemeSmallBevelButton;
    info.value = kThemeButtonOff;
    info.adornment = kThemeAdornmentNone;
    HIRect label;
    HIThemeDrawButton(&r, &info, cg, kHIThemeOrientationNormal, &label);
    HIThemePopupArrowDrawInfo arrow;
    memset(&arrow, 0, sizeof(arrow));
    arrow.state = info.state == kThemeStatePressed ? kThemeStateActive : info.state;
    arrow.orientation = (ThemeArrowOrientation)direction;
    arrow.size = kThemeArrow7pt;
    HIRect inner = CGRectInset(r, r.size.width / 4, r.size.height / 4);
    ctl_draw_popup_arrow(&inner, &arrow, cg, kHIThemeOrientationNormal);
}

static void bar_draw(struct hiobject *v, CGContextRef cg, int16_t part)
{
    (void)part;
    struct cview *cv = ctl_view(v);
    struct bar_data *d = cv->kd;
    struct bar_geometry g = bar_layout(v, cv->value);
    HIThemeTrackDrawInfo info;
    memset(&info, 0, sizeof(info));
    info.version = 0;
    info.kind = ctl_size_of(v) == kControlSizeSmall ? kThemeSmallScrollBar : kThemeMediumScrollBar;
    info.bounds = g.track;
    info.min = cv->minimum;
    info.max = cv->maximum > cv->minimum ? cv->maximum : cv->minimum;
    info.value = cv->value;
    info.attributes = (g.vertical ? 0 : kThemeTrackHorizontal) | kThemeTrackShowThumb;
    info.enableState = !g.usable || !ctl_eff_enabled(v) ? kThemeTrackDisabled
                     : !ctl_eff_active(v)              ? kThemeTrackInactive
                                                       : kThemeTrackActive;
    info.trackInfo.scrollbar.viewsize = cv->view_size;
    info.trackInfo.scrollbar.pressState = 0;
    HIThemeDrawTrack(&info, NULL, cg, kHIThemeOrientationNormal);
    if (d && d->arrows && g.up.size.width > 0) {
        draw_arrow_button(v, cg, g.up, g.vertical ? kThemeArrowUp : kThemeArrowLeft, cv->hilite == kControlUpButtonPart);
        draw_arrow_button(v, cg, g.down, g.vertical ? kThemeArrowDown : kThemeArrowRight, cv->hilite == kControlDownButtonPart);
    }
}

static int32_t bar_value_at(struct hiobject *v, CGRect thumb)
{
    struct cview *cv = ctl_view(v);
    struct bar_geometry g = bar_layout(v, cv->value);
    double travel = g.vertical ? g.track.size.height - thumb.size.height : g.track.size.width - thumb.size.width;
    double offset = g.vertical ? thumb.origin.y - g.track.origin.y : thumb.origin.x - g.track.origin.x;
    if (travel <= 0) return cv->minimum;
    double value = cv->minimum + ((double)cv->maximum - cv->minimum) * offset / travel;
    return (int32_t)lround(value);
}

static struct bar_data *bar_of(struct hiobject *v) { return ((struct cview *)v->family)->kd; }

int32_t ctl_track_constraint(struct hiobject *v, uint32_t event, CGRect track, CGRect thumb, int vertical)
{
    CGPoint o = ctl_local_to_event(v, track.origin);
    int16_t limit[4];
    ctl_rect_to_qd(CGRectMake(o.x, o.y, track.size.width, track.size.height), limit);
    int16_t slop[4] = {-32767, -32767, 32767, 32767};
    uint16_t axis = vertical ? vAxisOnly : hAxisOnly;
    uint8_t rec[18];
    memcpy(rec, limit, 8);
    memcpy(rec + 8, slop, 8);
    memcpy(rec + 16, &axis, 2);
    carbon_event_set_param(event, kEventParamControlIndicatorDragConstraint, typeIndicatorDragConstraint, 18, rec);
    (void)thumb;
    return noErr;
}

static int32_t bar_handle(struct hiobject *v, uint32_t event, uint32_t kind)
{
    struct cview *cv = ctl_view(v);
    switch (kind) {
    case kEventControlGetActionProcPart: {
        int16_t part = 0;
        carbon_event_get_param(event, kEventParamControlPart, typeControlPartCode, 2, &part);
        uint8_t repeats = part == kControlUpButtonPart || part == kControlDownButtonPart || part == kControlPageUpPart ||
                          part == kControlPageDownPart;
        carbon_event_set_param(event, kEventParamControlPartAutoRepeats, typeBoolean, 1, &repeats);
        return noErr;
    }
    case kEventControlGetIndicatorDragConstraint: {
        struct bar_geometry g = bar_layout(v, cv->value);
        bar_of(v)->drag_thumb = g.thumb;
        return ctl_track_constraint(v, event, g.track, g.thumb, g.vertical);
    }
    case kEventControlIndicatorMoved:
    case kEventControlGhostingFinished: {
        int16_t q[2] = {0, 0};
        carbon_event_get_param(event, kEventParamControlIndicatorOffset, typeQDPoint, 4, q);
        CGRect thumb = CGRectOffset(bar_of(v)->drag_thumb, q[1], q[0]);
        ctl_set_value(v, bar_value_at(v, thumb));
        return noErr;
    }
    case kEventControlGetOptimalBounds: {
        SInt32 width = 15;
        GetThemeMetric(kThemeMetricScrollBarWidth, &width);
        int16_t r[4];
        ctl_rect_to_qd(cv->frame, r);
        if (cv->frame.size.height > cv->frame.size.width) r[3] = (int16_t)(r[1] + width);
        else r[2] = (int16_t)(r[0] + width);
        int16_t baseline = 0;
        carbon_event_set_param(event, kEventParamControlOptimalBounds, typeQDRectangle, 8, r);
        carbon_event_set_param(event, kEventParamControlOptimalBaselineOffset, typeSInt16, 2, &baseline);
        return noErr;
    }
    default: return eventNotHandledErr;
    }
}

static int32_t bar_data_tag(struct hiobject *v, struct ctl_data_req *r)
{
    if (r->tag != kControlScrollBarShowsArrowsTag) return eventNotHandledErr;
    int32_t status = ctl_data_bool(r, &bar_of(v)->arrows);
    if (!r->get && status == noErr) ctl_changed(v, 0);
    return status;
}

static const struct ctl_kind bar_kind = {
    .code = kControlKindScrollBar,
    .class_id = "com.apple.HIScrollBar",
    .features = F_FOCUS | F_DATA,
    .sizes = SIZE_NORMAL | SIZE_SMALL | SIZE_AUTO,
    .indicator = kControlIndicatorPart,
    .init = bar_init,
    .classic = bar_classic,
    .dispose = bar_dispose,
    .draw = bar_draw,
    .hit = bar_hit,
    .part_rect = bar_part,
    .data = bar_data_tag,
    .handle = bar_handle,
};

static void pane_classic(struct hiobject *v, int16_t variant)
{
    (void)variant;
    struct cview *cv = ctl_view(v);
    cv->features = (uint32_t)(uint16_t)cv->value;
    cv->value = 0;
}

const struct ctl_kind ctl_kind_user_pane = {
    .code = kControlKindUserPane,
    .class_id = "com.apple.HIUserPane",
    .features = 0,
    .classic = pane_classic,
};

void ctl_classic_init(struct hiobject *v, int16_t variant)
{
    struct cview *cv = ctl_view(v);
    if (cv && cv->kind && cv->kind->classic) cv->kind->classic(v, variant);
}

void ctl_new_control_kind(int16_t proc_id, const struct ctl_kind **kind, int16_t *variant)
{
    *kind = NULL;
    *variant = (int16_t)(proc_id & 15);
    int16_t id = proc_id;
    if (id >= 0 && id <= 15) {
        int base = id & 7;
        if (base == 0) id = (int16_t)(kControlPushButtonProc | (id & 8));
        else if (base == 1) id = (int16_t)(kControlCheckBoxProc | (id & 8));
        else if (base == 2) id = (int16_t)(kControlRadioButtonProc | (id & 8));
        else return;
    } else if (id >= 16 && id <= 31) {
        id = kControlScrollBarProc;
    } else if (id >= 1008 && id <= 1023) {
        id = (int16_t)(kControlPopupButtonProc + (id - 1008));
    }
    *variant = (int16_t)(id & 15);
    switch (id >> 4) {
    case kControlPushButtonProc >> 4:
        switch (id & 7) {
        case 0:
        case 6:
        case 7: *kind = &push_kind; break;
        case 1:
        case 3: *kind = &check_kind; break;
        case 2:
        case 4: *kind = &radio_kind; break;
        default: break;
        }
        return;
    case kControlScrollBarProc >> 4:
        if ((id & 15) == 0 || (id & 15) == 2) *kind = &bar_kind;
        return;
    case kControlUserPaneProc >> 4:
        if ((id & 15) == 0) *kind = &ctl_kind_user_pane;
        return;
    default:
        *kind = ctl_text_kind_for_proc(id);
        if (!*kind) *kind = ctl_views_kind_for_proc(id, variant);
        return;
    }
}

__attribute__((weak)) const struct ctl_kind *ctl_views_kind_for_proc(int16_t proc_id, int16_t *variant)
{
    (void)proc_id;
    (void)variant;
    return NULL;
}

__attribute__((weak)) void ctl_kinds_register_views(void) {}

void ctl_kinds_init(void)
{
    ctl_register_kind(&push_kind);
    ctl_register_kind(&check_kind);
    ctl_register_kind(&radio_kind);
    ctl_register_kind(&bar_kind);
    ctl_register_kind(&ctl_kind_user_pane);
    ctl_kinds_register_text();
    ctl_kinds_register_views();
}
