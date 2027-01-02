#import "carbon_controls.h"
#include "image_data.h"
#include "objc_internal.h"

#include "../log.h"

#include <dlfcn.h>
#include <math.h>

static struct cview *cvw(struct hiobject *v) { return ctl_view(v); }

static CFStringRef string_arg(uint32_t ref)
{
    CFTypeRef s = s32_cf_from_guest(ref);
    return s && CFGetTypeID(s) == CFStringGetTypeID() ? s : NULL;
}

static struct hiobject *kind_arg(struct gcall *c, unsigned i, uint32_t code)
{
    struct hiobject *v = ctl_live(A(c, i));
    return v && ctl_is_kind(v, code) ? v : NULL;
}

static float gfloat(uint32_t a)
{
    float f;
    memcpy(&f, g2h(a), 4);
    return f;
}

static CGRect hirect_arg(uint32_t a)
{
    if (!a) return CGRectZero;
    return CGRectMake(gfloat(a), gfloat(a + 4), gfloat(a + 8), gfloat(a + 12));
}

static void get_part_param(uint32_t event, int16_t *part) { carbon_event_get_param(event, kEventParamControlPart, typeControlPartCode, 2, part); }
static void set_part_param(uint32_t event, int16_t part) { carbon_event_set_param(event, kEventParamControlPart, typeControlPartCode, 2, &part); }

static int event_local(uint32_t event, struct hiobject *v, CGPoint *local)
{
    float f[2];
    if (!carbon_event_get_param(event, kEventParamMouseLocation, typeHIPoint, 8, f)) return 0;
    *local = ctl_event_to_local(v, CGPointMake(f[0], f[1]));
    return 1;
}

static CGPoint track_local(struct hiobject *v, const struct track_event *e)
{
    struct cwindow *w = ctl_window(v);
    return ctl_event_to_local(v, ctl_window_to_event(v, ctl_global_to_window(w, e->h, e->v)));
}

static void arrow_button(struct hiobject *v, CGContextRef cg, CGRect r, int direction, int pressed)
{
    HIThemeButtonDrawInfo info;
    memset(&info, 0, sizeof(info));
    info.state = pressed ? kThemeStatePressed : ctl_theme_state(v) == kThemeStatePressed ? kThemeStateActive : ctl_theme_state(v);
    info.kind = kThemeBevelButtonSmall;
    info.value = kThemeButtonOff;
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

struct scroll_data {
    uint32_t options;
    int auto_hide;
    struct hiobject *content;
    CGSize image, view, line;
    CGPoint origin;
    int axis;
    int16_t pressed;
};

static struct scroll_data *scroll_of(struct hiobject *v) { return ((struct cview *)v->family)->kd; }

enum { BAR = 15 };

static int scroll_has(struct hiobject *v, int vertical)
{
    struct scroll_data *d = scroll_of(v);
    if (!(d->options & (vertical ? kHIScrollViewOptionsVertScroll : kHIScrollViewOptionsHorizScroll))) return 0;
    if (d->auto_hide && (vertical ? d->image.height <= d->view.height : d->image.width <= d->view.width)) return 0;
    return 1;
}

static CGRect scroll_bar(struct hiobject *v, int vertical)
{
    CGRect b = ctl_bounds(v);
    int other = scroll_has(v, !vertical) || (scroll_of(v)->options & kHIScrollViewOptionsAllowGrow);
    if (vertical) return CGRectMake(CGRectGetMaxX(b) - BAR, b.origin.y, BAR, b.size.height - (other ? BAR : 0));
    return CGRectMake(b.origin.x, CGRectGetMaxY(b) - BAR, b.size.width - (other ? BAR : 0), BAR);
}

struct scroll_geometry {
    CGRect up, down, track, thumb, page_up, page_down;
};

static struct scroll_geometry scroll_layout(struct hiobject *v, int vertical)
{
    struct scroll_data *d = scroll_of(v);
    struct scroll_geometry g;
    memset(&g, 0, sizeof(g));
    CGRect b = scroll_bar(v, vertical);
    double length = vertical ? b.size.height : b.size.width, arrows = BAR * 2 <= length ? BAR : length / 2;
    double track = fmax(0, length - 2 * arrows);
    double image = vertical ? d->image.height : d->image.width, view = vertical ? d->view.height : d->view.width;
    double origin = vertical ? d->origin.y : d->origin.x;
    double thumb = image > 0 ? track * fmin(1, view / image) : track;
    if (thumb < 2 * BAR) thumb = 2 * BAR;
    if (thumb > track) thumb = track;
    double range = image - view, position = range > 0 ? (track - thumb) * origin / range : 0;
    position = fmax(0, fmin(track - thumb, position));
    double x = b.origin.x, y = b.origin.y;
    if (vertical) {
        g.track = CGRectMake(x, y, BAR, track);
        g.up = CGRectMake(x, y + track, BAR, arrows);
        g.down = CGRectMake(x, y + track + arrows, BAR, arrows);
        g.thumb = CGRectMake(x, y + position, BAR, thumb);
        g.page_up = CGRectMake(x, y, BAR, position);
        g.page_down = CGRectMake(x, y + position + thumb, BAR, track - position - thumb);
    } else {
        g.track = CGRectMake(x, y, track, BAR);
        g.up = CGRectMake(x + track, y, arrows, BAR);
        g.down = CGRectMake(x + track + arrows, y, arrows, BAR);
        g.thumb = CGRectMake(x + position, y, thumb, BAR);
        g.page_up = CGRectMake(x, y, position, BAR);
        g.page_down = CGRectMake(x + position + thumb, y, track - position - thumb, BAR);
    }
    return g;
}

static CGRect scroll_content_rect(struct hiobject *v)
{
    CGRect b = ctl_bounds(v);
    if (scroll_has(v, 1)) b.size.width -= BAR;
    if (scroll_has(v, 0)) b.size.height -= BAR;
    if (b.size.width < 0) b.size.width = 0;
    if (b.size.height < 0) b.size.height = 0;
    return b;
}

static void scroll_get_info(struct hiobject *v)
{
    struct scroll_data *d = scroll_of(v);
    if (!d->content || !ctl_view(d->content)) return;
    uint32_t event = carbon_event_create(kEventClassScrollable, kEventScrollableGetInfo, nil);
    float image[2] = {0, 0}, view[2] = {0, 0}, line[2] = {10, 10}, origin[2] = {0, 0};
    if (ctl_send(event, d->content) == noErr) {
        carbon_event_get_param(event, kEventParamImageSize, typeHISize, 8, image);
        carbon_event_get_param(event, kEventParamViewSize, typeHISize, 8, view);
        carbon_event_get_param(event, kEventParamLineSize, typeHISize, 8, line);
        carbon_event_get_param(event, kEventParamOrigin, typeHIPoint, 8, origin);
    }
    carbon_event_release(event);
    d->image = CGSizeMake(image[0], image[1]);
    d->view = CGSizeMake(view[0], view[1]);
    d->line = CGSizeMake(line[0], line[1]);
    d->origin = CGPointMake(origin[0], origin[1]);
    ctl_changed(v, 0);
}

static void scroll_layout_content(struct hiobject *v)
{
    struct scroll_data *d = scroll_of(v);
    if (!d->content || !ctl_view(d->content)) return;
    CGRect r = scroll_content_rect(v);
    if (ctl_noncomp_space(v)) r = CGRectOffset(r, cvw(v)->frame.origin.x, cvw(v)->frame.origin.y);
    ctl_set_frame(d->content, r);
}

static CGPoint scroll_pin(struct hiobject *v, CGPoint p)
{
    struct scroll_data *d = scroll_of(v);
    double mx = fmax(0, d->image.width - d->view.width), my = fmax(0, d->image.height - d->view.height);
    return CGPointMake(fmax(0, fmin(mx, p.x)), fmax(0, fmin(my, p.y)));
}

static int scroll_to(struct hiobject *v, CGPoint p)
{
    struct scroll_data *d = scroll_of(v);
    p = scroll_pin(v, p);
    if (!d->content || (p.x == d->origin.x && p.y == d->origin.y)) return 0;
    uint32_t event = carbon_event_create(kEventClassScrollable, kEventScrollableScrollTo, nil);
    float f[2] = {(float)p.x, (float)p.y};
    carbon_event_set_param(event, kEventParamOrigin, typeHIPoint, 8, f);
    ctl_send(event, d->content);
    carbon_event_release(event);
    if (!ctl_view(v)) return 1;
    d->origin = p;
    ctl_changed(v, 0);
    return 1;
}

static CGPoint scroll_target(struct hiobject *v, uint32_t action)
{
    struct scroll_data *d = scroll_of(v);
    CGPoint p = d->origin;
    if (action & kHIScrollViewScrollToTop) p.y = 0;
    if (action & kHIScrollViewScrollToBottom) p.y = d->image.height;
    if (action & kHIScrollViewScrollToLeft) p.x = 0;
    if (action & kHIScrollViewScrollToRight) p.x = d->image.width;
    if (action & kHIScrollViewPageUp) p.y -= d->view.height - d->line.height;
    if (action & kHIScrollViewPageDown) p.y += d->view.height - d->line.height;
    if (action & kHIScrollViewPageLeft) p.x -= d->view.width - d->line.width;
    if (action & kHIScrollViewPageRight) p.x += d->view.width - d->line.width;
    return scroll_pin(v, p);
}

static void scroll_init(struct hiobject *v)
{
    struct scroll_data *d = calloc(1, sizeof(*d));
    d->line = CGSizeMake(10, 10);
    cvw(v)->kd = d;
}

static void scroll_dispose(struct hiobject *v)
{
    struct cview *cv = v->family;
    free(cv->kd);
    cv->kd = NULL;
}

static int16_t scroll_part_at(struct hiobject *v, CGPoint p, int *axis)
{
    for (int vertical = 1; vertical >= 0; --vertical) {
        if (!scroll_has(v, vertical) || !CGRectContainsPoint(scroll_bar(v, vertical), p)) continue;
        struct scroll_geometry g = scroll_layout(v, vertical);
        *axis = vertical;
        if (CGRectContainsPoint(g.thumb, p)) return kControlIndicatorPart;
        if (CGRectContainsPoint(g.up, p)) return kControlUpButtonPart;
        if (CGRectContainsPoint(g.down, p)) return kControlDownButtonPart;
        if (CGRectContainsPoint(g.page_up, p)) return kControlPageUpPart;
        if (CGRectContainsPoint(g.page_down, p)) return kControlPageDownPart;
        return kControlNoPart;
    }
    return kControlNoPart;
}

static int16_t scroll_hit(struct hiobject *v, CGPoint p)
{
    int axis = 1;
    return scroll_part_at(v, p, &axis);
}

static void scroll_draw(struct hiobject *v, CGContextRef cg, int16_t part)
{
    (void)part;
    struct scroll_data *d = scroll_of(v);
    for (int vertical = 1; vertical >= 0; --vertical) {
        if (!scroll_has(v, vertical)) continue;
        struct scroll_geometry g = scroll_layout(v, vertical);
        double image = vertical ? d->image.height : d->image.width, view = vertical ? d->view.height : d->view.width;
        HIThemeTrackDrawInfo info;
        memset(&info, 0, sizeof(info));
        info.kind = kThemeMediumScrollBar;
        info.bounds = g.track;
        info.min = 0;
        info.max = (SInt32)fmax(0, image - view);
        info.value = (SInt32)(vertical ? d->origin.y : d->origin.x);
        info.attributes = (vertical ? 0 : kThemeTrackHorizontal) | kThemeTrackShowThumb;
        info.enableState = info.max <= 0 || !ctl_eff_enabled(v) ? kThemeTrackDisabled : !ctl_eff_active(v) ? kThemeTrackInactive
                                                                                                            : kThemeTrackActive;
        info.trackInfo.scrollbar.viewsize = (SInt32)view;
        HIThemeDrawTrack(&info, NULL, cg, kHIThemeOrientationNormal);
        int pressed_here = d->axis == vertical;
        arrow_button(v, cg, g.up, vertical ? kThemeArrowUp : kThemeArrowLeft, pressed_here && d->pressed == kControlUpButtonPart);
        arrow_button(v, cg, g.down, vertical ? kThemeArrowDown : kThemeArrowRight, pressed_here && d->pressed == kControlDownButtonPart);
    }
}

static CGPoint scroll_step(struct hiobject *v, int vertical, int16_t part)
{
    struct scroll_data *d = scroll_of(v);
    CGPoint p = d->origin;
    double line = vertical ? d->line.height : d->line.width, page = vertical ? d->view.height : d->view.width;
    double delta = part == kControlUpButtonPart ? -line : part == kControlDownButtonPart ? line : part == kControlPageUpPart ? -page : page;
    if (vertical) p.y += delta;
    else p.x += delta;
    return p;
}

static int16_t scroll_track(struct hiobject *v, CGPoint start)
{
    struct scroll_data *d = scroll_of(v);
    int vertical = 1;
    int16_t part = scroll_part_at(v, start, &vertical);
    if (!part) return 0;
    hiobject_retain(v);
    d->axis = vertical;
    if (part == kControlIndicatorPart) {
        struct scroll_geometry g = scroll_layout(v, vertical);
        CGPoint begin = d->origin;
        double image = vertical ? d->image.height : d->image.width, view = vertical ? d->view.height : d->view.width;
        double travel = (vertical ? g.track.size.height - g.thumb.size.height : g.track.size.width - g.thumb.size.width);
        for (;;) {
            struct track_event e;
            int kind = carbon_track_next(1, -1, 0, 0, &e);
            if (!ctl_view(v)) break;
            CGPoint p = track_local(v, &e);
            double moved = vertical ? p.y - start.y : p.x - start.x;
            double offset = travel > 0 ? moved * (image - view) / travel : 0;
            CGPoint to = begin;
            if (vertical) to.y += offset;
            else to.x += offset;
            scroll_to(v, to);
            if (kind == TRACK_UP || kind == TRACK_RELEASED) break;
        }
    } else {
        d->pressed = part;
        ctl_changed(v, 0);
        scroll_to(v, scroll_step(v, vertical, part));
        double next = CFAbsoluteTimeGetCurrent() + 0.25;
        int inside = 1;
        for (;;) {
            if (!ctl_view(v)) break;
            double timeout = inside ? fmax(0, next - CFAbsoluteTimeGetCurrent()) : -1;
            struct track_event e;
            int kind = carbon_track_next(1, timeout, 0, 0, &e);
            if (!ctl_view(v)) break;
            if (kind == TRACK_TIMEOUT) {
                if (carbon_input_state()->buttons & 1) scroll_to(v, scroll_step(v, vertical, part));
                next = CFAbsoluteTimeGetCurrent() + 1.0 / 15;
                continue;
            }
            int axis = vertical;
            inside = scroll_part_at(v, track_local(v, &e), &axis) == part && axis == vertical;
            if (kind == TRACK_UP || kind == TRACK_RELEASED) break;
        }
        if (ctl_view(v)) {
            d->pressed = 0;
            ctl_changed(v, 0);
        }
    }
    hiobject_release(v);
    return part;
}

static void scroll_changed(struct hiobject *v, int what)
{
    struct cview *cv = cvw(v);
    struct scroll_data *d = scroll_of(v);
    if (what == CHANGE_SUBVIEWS) {
        int present = 0;
        for (int k = 0; k < cv->nsubviews; ++k)
            if (cv->subviews[k] == d->content) present = 1;
        if (!present) d->content = NULL;
        if (!d->content && cv->nsubviews > 0) {
            d->content = cv->subviews[0];
            scroll_layout_content(v);
            scroll_get_info(v);
        }
    } else if (what == CHANGE_FRAME) {
        scroll_layout_content(v);
        scroll_get_info(v);
    }
}

static int32_t scroll_handle(struct hiobject *v, uint32_t event, uint32_t kind)
{
    uint32_t cls = carbon_event_class(event);
    if (cls == kEventClassScrollable && kind == kEventScrollableInfoChanged) {
        scroll_get_info(v);
        scroll_layout_content(v);
        return noErr;
    }
    if (cls != kEventClassControl) return eventNotHandledErr;
    if (kind == kEventControlTrack) {
        CGPoint p;
        if (!event_local(event, v, &p)) return eventNotHandledErr;
        set_part_param(event, scroll_track(v, p));
        return noErr;
    }
    return eventNotHandledErr;
}

static const struct ctl_kind scroll_kind = {
    .code = kControlKindHIScrollView,
    .class_id = "com.apple.HIScrollView",
    .features = F_FOCUS | F_DATA | F_EMBED,
    .sizes = SIZE_NORMAL | SIZE_SMALL,
    .init = scroll_init,
    .dispose = scroll_dispose,
    .draw = scroll_draw,
    .hit = scroll_hit,
    .changed = scroll_changed,
    .handle = scroll_handle,
};

BRIDGE(b_HIScrollViewCreate)
{
    uint32_t options = A(c, 0);
    if (A(c, 1)) gw32(A(c, 1), 0);
    if (!A(c, 1) || !(options & (kHIScrollViewOptionsVertScroll | kHIScrollViewOptionsHorizScroll)) ||
        (options & ~(uint32_t)kHIScrollViewValidOptions)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    struct hiobject *v = ctl_new(&scroll_kind, NULL, 0);
    scroll_of(v)->options = options;
    gw32(A(c, 1), v->ref);
    R32(c, noErr);
}

BRIDGE(b_HIScrollViewSetScrollBarAutoHide)
{
    struct hiobject *v = kind_arg(c, 0, kControlKindHIScrollView);
    if (!v) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    scroll_of(v)->auto_hide = (uint8_t)A(c, 1);
    scroll_layout_content(v);
    ctl_changed(v, 0);
    R32(c, noErr);
}

BRIDGE(b_HIScrollViewGetScrollBarAutoHide)
{
    struct hiobject *v = kind_arg(c, 0, kControlKindHIScrollView);
    R32(c, v ? (uint32_t)(scroll_of(v)->auto_hide != 0) : 0);
}

BRIDGE(b_HIScrollViewNavigate)
{
    struct hiobject *v = kind_arg(c, 0, kControlKindHIScrollView);
    if (!v) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    scroll_to(v, scroll_target(v, A(c, 1)));
    R32(c, noErr);
}

BRIDGE(b_HIScrollViewCanNavigate)
{
    struct hiobject *v = kind_arg(c, 0, kControlKindHIScrollView);
    if (!v) {
        R32(c, 0);
        return;
    }
    struct scroll_data *d = scroll_of(v);
    CGPoint to = scroll_target(v, A(c, 1));
    R32(c, d->content && (to.x != d->origin.x || to.y != d->origin.y));
}

struct segment {
    uint32_t behavior;
    uint32_t attributes;
    int32_t value;
    int enabled;
    uint32_t command;
    CFStringRef label;
    uint8_t image[10];
    double width;
    int auto_width;
};

struct segments_data {
    uint32_t n;
    struct segment *s;
};

static struct segments_data *segments_of(struct hiobject *v) { return ((struct cview *)v->family)->kd; }

static void seg_init(struct hiobject *v) { cvw(v)->kd = calloc(1, sizeof(struct segments_data)); }

static void seg_resize(struct hiobject *v, uint32_t n)
{
    struct segments_data *d = segments_of(v);
    for (uint32_t k = n; k < d->n; ++k) {
        if (d->s[k].label) CFRelease(d->s[k].label);
        ctl_content_release(d->s[k].image);
    }
    d->s = realloc(d->s, (size_t)(n ? n : 1) * sizeof(*d->s));
    for (uint32_t k = d->n; k < n; ++k) {
        memset(&d->s[k], 0, sizeof(d->s[k]));
        d->s[k].behavior = kHISegmentBehaviorMomentary;
        d->s[k].enabled = 1;
        d->s[k].auto_width = 1;
    }
    d->n = n;
}

static void seg_dispose(struct hiobject *v)
{
    struct cview *cv = v->family;
    if (cv->kd) {
        seg_resize(v, 0);
        free(segments_of(v)->s);
    }
    free(cv->kd);
    cv->kd = NULL;
}

static double seg_width(struct hiobject *v, struct segment *s)
{
    if (!s->auto_width) return s->width + 16;
    double w = 0, h = 0, b = 0;
    if (s->label) ctl_text_size(s->label, ctl_text_font_id(v, kThemeSmallSystemFont), 0, &w, &h, &b);
    int16_t type;
    uint32_t ref;
    memcpy(&type, s->image, 2);
    memcpy(&ref, s->image + 2, 4);
    if ((type == kHIViewContentCGImageRef) && ref) {
        CFTypeRef o = s32_cf_from_guest(ref);
        if (o && CFGetTypeID(o) == CGImageGetTypeID()) w += CGImageGetWidth((CGImageRef)o) + (s->label ? 4 : 0);
    }
    return ceil(w) + 16;
}

static CGRect seg_rect(struct hiobject *v, uint32_t index)
{
    struct segments_data *d = segments_of(v);
    CGRect b = ctl_bounds(v);
    double x = b.origin.x;
    for (uint32_t k = 1; k < index && k <= d->n; ++k) x += seg_width(v, &d->s[k - 1]);
    double w = index >= 1 && index <= d->n ? seg_width(v, &d->s[index - 1]) : 0;
    return CGRectMake(x, b.origin.y, w, b.size.height);
}

static int seg_part(struct hiobject *v, int16_t part, CGRect *r)
{
    if (part < 1 || (uint32_t)part > segments_of(v)->n) return 0;
    *r = seg_rect(v, (uint32_t)part);
    return 1;
}

static int16_t seg_hit(struct hiobject *v, CGPoint p)
{
    struct segments_data *d = segments_of(v);
    for (uint32_t k = 1; k <= d->n; ++k)
        if (CGRectContainsPoint(seg_rect(v, k), p)) return d->s[k - 1].enabled ? (int16_t)k : 0;
    return 0;
}

static void seg_draw(struct hiobject *v, CGContextRef cg, int16_t part)
{
    (void)part;
    struct cview *cv = cvw(v);
    struct segments_data *d = segments_of(v);
    int16_t size = ctl_size_of(v);
    int font = ctl_text_font_id(v, kThemeSmallSystemFont);
    for (uint32_t k = 1; k <= d->n; ++k) {
        struct segment *s = &d->s[k - 1];
        HIThemeSegmentDrawInfo info;
        memset(&info, 0, sizeof(info));
        info.state = !s->enabled ? kThemeStateUnavailable : cv->hilite == (int16_t)k ? kThemeStatePressed : ctl_theme_state(v);
        info.value = s->value ? kThemeButtonOn : kThemeButtonOff;
        info.size = size == kControlSizeSmall ? kHIThemeSegmentSizeSmall : size == kControlSizeMini ? kHIThemeSegmentSizeMini
                                                                                                    : kHIThemeSegmentSizeNormal;
        info.kind = kHIThemeSegmentKindNormal;
        info.position = d->n == 1 ? kHIThemeSegmentPositionOnly : k == 1 ? kHIThemeSegmentPositionFirst : k == d->n ? kHIThemeSegmentPositionLast
                                                                                                                       : kHIThemeSegmentPositionMiddle;
        info.adornment = (k > 1 ? kHIThemeSegmentAdornmentLeadingSeparator : 0) | (k < d->n ? kHIThemeSegmentAdornmentTrailingSeparator : 0);
        CGRect r = seg_rect(v, k);
        HIThemeDrawSegment(&r, &info, cg, kHIThemeOrientationNormal);
        int16_t type;
        uint32_t ref;
        memcpy(&type, s->image, 2);
        memcpy(&ref, s->image + 2, 4);
        CGRect inner = CGRectInset(r, 8, 0);
        if (type == kHIViewContentCGImageRef && ref) {
            CFTypeRef o = s32_cf_from_guest(ref);
            if (o && CFGetTypeID(o) == CGImageGetTypeID()) {
                CGImageRef image = (CGImageRef)o;
                double w = CGImageGetWidth(image), h = CGImageGetHeight(image);
                CGRect at = CGRectMake(inner.origin.x, r.origin.y + (r.size.height - h) / 2, w, h);
                if (!s->label) at.origin.x = r.origin.x + (r.size.width - w) / 2;
                CGContextSaveGState(cg);
                CGContextTranslateCTM(cg, at.origin.x, at.origin.y + h);
                CGContextScaleCTM(cg, 1, -1);
                s32_draw_image(cg, CGRectMake(0, 0, w, h), image);
                CGContextRestoreGState(cg);
                inner.origin.x += w + 4;
                inner.size.width -= w + 4;
            }
        }
        if (s->label) ctl_draw_text(v, cg, s->label, inner, kHIThemeTextHorizontalFlushCenter, kHIThemeTextVerticalFlushCenter, font, 1);
    }
}

static void seg_apply_value(struct hiobject *v, int32_t value)
{
    struct segments_data *d = segments_of(v);
    for (uint32_t k = 1; k <= d->n; ++k)
        if (d->s[k - 1].behavior == kHISegmentBehaviorRadio) d->s[k - 1].value = (int32_t)k == value ? 1 : 0;
}

static void seg_changed(struct hiobject *v, int what)
{
    if (what == CHANGE_VALUE) seg_apply_value(v, cvw(v)->value);
}

static int32_t seg_handle(struct hiobject *v, uint32_t event, uint32_t kind)
{
    struct segments_data *d = segments_of(v);
    struct cview *cv = cvw(v);
    if (kind == KIND_UNHANDLED_HIT) {
        int16_t part = 0;
        get_part_param(event, &part);
        uint32_t modifiers = 0;
        carbon_event_get_param(event, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
        if (part < 1 || (uint32_t)part > d->n || !d->s[part - 1].command) return eventNotHandledErr;
        uint32_t saved = cv->attributes;
        if (d->s[part - 1].attributes & kHISegmentSendCmdToUserFocus) cv->attributes |= kHIViewAttributeSendCommandToUserFocus;
        ctl_send_command(v, d->s[part - 1].command, modifiers);
        if ((cv = cvw(v))) cv->attributes = saved;
        return noErr;
    }
    if (carbon_event_class(event) != kEventClassControl) return eventNotHandledErr;
    if (kind == kEventControlTrack) {
        CGPoint p;
        if (!event_local(event, v, &p)) return eventNotHandledErr;
        float f[2];
        carbon_event_get_param(event, kEventParamMouseLocation, typeHIPoint, 8, f);
        uint32_t modifiers = 0, action = 0;
        carbon_event_get_param(event, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
        carbon_event_get_param(event, kEventParamControlAction, typeControlActionUPP, 4, &action);
        int16_t part = ctl_standard_track(v, CGPointMake(f[0], f[1]), modifiers, action);
        if (part >= 1 && (uint32_t)part <= segments_of(v)->n && ctl_view(v)) {
            d = segments_of(v);
            struct segment *s = &d->s[part - 1];
            switch (s->behavior) {
            case kHISegmentBehaviorRadio:
                seg_apply_value(v, part);
                ctl_set_value(v, part);
                break;
            case kHISegmentBehaviorToggles: s->value = !s->value; break;
            case kHISegmentBehaviorSticky: s->value = 1; break;
            default: break;
            }
            ctl_changed(v, 0);
        }
        set_part_param(event, part);
        return noErr;
    }
    if (kind == kEventControlGetOptimalBounds) {
        CGRect r = seg_rect(v, d->n);
        int16_t q[4];
        ctl_rect_to_qd(cv->frame, q);
        q[3] = (int16_t)(q[1] + ceil(CGRectGetMaxX(r) - ctl_bounds(v).origin.x));
        q[2] = (int16_t)(q[0] + 24);
        int16_t baseline = 16;
        carbon_event_set_param(event, kEventParamControlOptimalBounds, typeQDRectangle, 8, q);
        carbon_event_set_param(event, kEventParamControlOptimalBaselineOffset, typeSInt16, 2, &baseline);
        return noErr;
    }
    return eventNotHandledErr;
}

static int32_t seg_data(struct hiobject *v, struct ctl_data_req *r)
{
    struct segments_data *d = segments_of(v);
    if (r->tag != kControlContentTag || r->part < 1 || (uint32_t)r->part > d->n) return eventNotHandledErr;
    int32_t status = ctl_data_content(r, d->s[r->part - 1].image, 1);
    if (!r->get && status == noErr) ctl_changed(v, 0);
    return status;
}

static const struct ctl_kind seg_kind = {
    .code = kHISegmentedViewKind,
    .class_id = "com.apple.HISegmentedView",
    .features = F_FOCUS | F_DATA,
    .sizes = SIZE_NORMAL | SIZE_SMALL | SIZE_MINI,
    .has_text = 1,
    .init = seg_init,
    .dispose = seg_dispose,
    .draw = seg_draw,
    .hit = seg_hit,
    .part_rect = seg_part,
    .data = seg_data,
    .changed = seg_changed,
    .handle = seg_handle,
};

static struct hiobject *seg_arg(struct gcall *c) { return kind_arg(c, 0, kHISegmentedViewKind); }

static struct segment *segment_arg(struct gcall *c, struct hiobject **out)
{
    struct hiobject *v = seg_arg(c);
    if (out) *out = v;
    if (!v) return NULL;
    struct segments_data *d = segments_of(v);
    uint32_t index = A(c, 1);
    return index >= 1 && index <= d->n ? &d->s[index - 1] : NULL;
}

BRIDGE(b_HISegmentedViewCreate)
{
    if (A(c, 1)) gw32(A(c, 1), 0);
    if (!A(c, 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    CGRect frame = hirect_arg(A(c, 0));
    struct hiobject *v = ctl_new(&seg_kind, &frame, 0);
    gw32(A(c, 1), v->ref);
    R32(c, noErr);
}

BRIDGE(b_HISegmentedViewSetSegmentCount)
{
    struct hiobject *v = seg_arg(c);
    if (!v || !A(c, 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    seg_resize(v, A(c, 1));
    int32_t value = cvw(v)->value, n = (int32_t)A(c, 1);
    cvw(v)->minimum = 0;
    cvw(v)->maximum = n;
    if (value > n) cvw(v)->value = n;
    ctl_changed(v, 0);
    R32(c, noErr);
}

BRIDGE(b_HISegmentedViewGetSegmentCount)
{
    struct hiobject *v = seg_arg(c);
    R32(c, v ? segments_of(v)->n : 0);
}

BRIDGE(b_HISegmentedViewSetSegmentBehavior)
{
    struct hiobject *v;
    struct segment *s = segment_arg(c, &v);
    if (!s || A(c, 2) < kHISegmentBehaviorMomentary || A(c, 2) > kHISegmentBehaviorSticky) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    s->behavior = A(c, 2);
    R32(c, noErr);
}

BRIDGE(b_HISegmentedViewGetSegmentBehavior)
{
    struct segment *s = segment_arg(c, NULL);
    R32(c, s ? s->behavior : 0);
}

BRIDGE(b_HISegmentedViewChangeSegmentAttributes)
{
    struct segment *s = segment_arg(c, NULL);
    if (!s) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    s->attributes = (s->attributes | A(c, 2)) & ~A(c, 3);
    R32(c, noErr);
}

BRIDGE(b_HISegmentedViewGetSegmentAttributes)
{
    struct segment *s = segment_arg(c, NULL);
    R32(c, s ? s->attributes : 0);
}

BRIDGE(b_HISegmentedViewSetSegmentValue)
{
    struct hiobject *v;
    struct segment *s = segment_arg(c, &v);
    if (!s) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    s->value = (int32_t)A(c, 2);
    if (s->behavior == kHISegmentBehaviorRadio && s->value) {
        struct segments_data *d = segments_of(v);
        for (uint32_t k = 0; k < d->n; ++k)
            if (&d->s[k] != s && d->s[k].behavior == kHISegmentBehaviorRadio) d->s[k].value = 0;
        cvw(v)->value = (int32_t)A(c, 1);
    }
    ctl_changed(v, 0);
    R32(c, noErr);
}

BRIDGE(b_HISegmentedViewGetSegmentValue)
{
    struct segment *s = segment_arg(c, NULL);
    R32(c, s ? (uint32_t)s->value : 0);
}

BRIDGE(b_HISegmentedViewSetSegmentEnabled)
{
    struct hiobject *v;
    struct segment *s = segment_arg(c, &v);
    if (!s) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    s->enabled = (uint8_t)A(c, 2);
    ctl_changed(v, 0);
    R32(c, noErr);
}

BRIDGE(b_HISegmentedViewIsSegmentEnabled)
{
    struct segment *s = segment_arg(c, NULL);
    R32(c, s ? (uint32_t)(s->enabled != 0) : 0);
}

BRIDGE(b_HISegmentedViewSetSegmentCommand)
{
    struct segment *s = segment_arg(c, NULL);
    if (!s) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    s->command = A(c, 2);
    R32(c, noErr);
}

BRIDGE(b_HISegmentedViewGetSegmentCommand)
{
    struct segment *s = segment_arg(c, NULL);
    R32(c, s ? s->command : 0);
}

BRIDGE(b_HISegmentedViewSetSegmentLabel)
{
    struct hiobject *v;
    struct segment *s = segment_arg(c, &v);
    if (!s) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    CFStringRef label = string_arg(A(c, 2));
    if (s->label) CFRelease(s->label);
    s->label = label ? CFStringCreateCopy(NULL, label) : NULL;
    ctl_changed(v, 0);
    R32(c, noErr);
}

BRIDGE(b_HISegmentedViewCopySegmentLabel)
{
    struct segment *s = segment_arg(c, NULL);
    if (!s || !A(c, 2)) {
        if (A(c, 2)) gw32(A(c, 2), 0);
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (s->label) CFRetain(s->label);
    gw32(A(c, 2), s->label ? s32_cf_to_guest(s->label) : 0);
    R32(c, noErr);
}

BRIDGE(b_HISegmentedViewSetSegmentContentWidth)
{
    struct hiobject *v;
    struct segment *s = segment_arg(c, &v);
    if (!s) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    s->auto_width = (uint8_t)A(c, 2);
    s->width = AF(c, 3);
    ctl_changed(v, 0);
    R32(c, noErr);
}

BRIDGE(b_HISegmentedViewGetSegmentContentWidth)
{
    struct hiobject *v;
    struct segment *s = segment_arg(c, &v);
    if (A(c, 2)) gw8(A(c, 2), s ? (uint8_t)(s->auto_width != 0) : 0);
    RD(c, s ? (s->auto_width ? seg_width(v, s) - 16 : s->width) : 0.0);
}

BRIDGE(b_HISegmentedViewSetSegmentImage)
{
    struct hiobject *v;
    struct segment *s = segment_arg(c, &v);
    if (!s || !A(c, 2)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint8_t fresh[10] = {0};
    memcpy(fresh, g2h(A(c, 2)), 6);
    ctl_content_retain(fresh);
    ctl_content_release(s->image);
    memcpy(s->image, fresh, 10);
    ctl_changed(v, 0);
    R32(c, noErr);
}

BRIDGE(b_HISegmentedViewGetSegmentImageContentType)
{
    struct segment *s = segment_arg(c, NULL);
    int16_t type = 0;
    if (s) memcpy(&type, s->image, 2);
    R32(c, (uint32_t)(int32_t)type);
}

BRIDGE(b_HISegmentedViewCopySegmentImage)
{
    struct segment *s = segment_arg(c, NULL);
    if (!s || !A(c, 2)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    int16_t want = (int16_t)gr16(A(c, 2)), have;
    memcpy(&have, s->image, 2);
    if (want != have) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    memcpy(g2h(A(c, 2)), s->image, 6);
    ctl_content_retain(s->image);
    R32(c, noErr);
}

struct combo_data {
    CFMutableArrayRef items;
    uint32_t attributes;
    int list_visible;
    uint32_t list_width, list_height, visible_items;
};

static struct combo_data *combo_of(struct hiobject *v) { return ((struct cview *)v->family)->kx; }

static const struct ctl_kind *edit(void) { return ctl_unicode_text_kind(); }

static void combo_init(struct hiobject *v)
{
    edit()->init(v);
    struct combo_data *d = calloc(1, sizeof(*d));
    d->items = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    d->visible_items = 6;
    cvw(v)->kx = d;
}

static void combo_dispose(struct hiobject *v)
{
    struct cview *cv = v->family;
    struct combo_data *d = cv->kx;
    if (d) {
        CFRelease(d->items);
        free(d);
        cv->kx = NULL;
    }
    edit()->dispose(v);
}

static CGRect combo_button(struct hiobject *v)
{
    CGRect b = ctl_bounds(v);
    double w = fmin(20, b.size.width);
    return CGRectMake(CGRectGetMaxX(b) - w, b.origin.y, w, b.size.height);
}

static CGRect combo_text_box(struct hiobject *v)
{
    CGRect b = CGRectInset(ctl_bounds(v), 6, 2);
    b.size.width = fmax(0, CGRectGetMinX(combo_button(v)) - 4 - b.origin.x);
    return b;
}

static void combo_draw(struct hiobject *v, CGContextRef cg, int16_t part)
{
    (void)part;
    CGRect r = ctl_bounds(v);
    HIThemeButtonDrawInfo info;
    memset(&info, 0, sizeof(info));
    info.state = cvw(v)->hilite == kHIComboBoxDisclosurePart ? kThemeStatePressed : ctl_theme_state(v);
    int16_t size = ctl_size_of(v);
    info.kind = size == kControlSizeSmall ? kThemeComboBoxSmall : size == kControlSizeMini ? kThemeComboBoxMini : kThemeComboBox;
    CGRect label;
    HIThemeDrawButton(&r, &info, cg, kHIThemeOrientationNormal, &label);
    ctl_text_draw_content(v, cg);
}

static int16_t combo_hit(struct hiobject *v, CGPoint p)
{
    if (!CGRectContainsPoint(ctl_bounds(v), p)) return 0;
    return CGRectContainsPoint(combo_button(v), p) ? kHIComboBoxDisclosurePart : kHIComboBoxEditTextPart;
}

static int combo_part(struct hiobject *v, int16_t part, CGRect *r)
{
    if (part == kHIComboBoxDisclosurePart) {
        *r = combo_button(v);
        return 1;
    }
    if (part == kHIComboBoxEditTextPart) {
        CGRect b = ctl_bounds(v), button = combo_button(v);
        *r = CGRectMake(b.origin.x, b.origin.y, b.size.width - button.size.width, b.size.height);
        return 1;
    }
    return 0;
}

static CFComparisonResult compare_items(const void *a, const void *b, void *context)
{
    (void)context;
    return CFStringCompare(a, b, kCFCompareCaseInsensitive);
}

static void combo_sort(struct combo_data *d)
{
    CFArraySortValues(d->items, CFRangeMake(0, CFArrayGetCount(d->items)), compare_items, NULL);
}

static int32_t combo_data_tag(struct hiobject *v, struct ctl_data_req *r)
{
    struct combo_data *d = combo_of(v);
    switch (r->tag) {
    case kHIComboBoxListTag: {
        r->actual = 4;
        if (r->get) {
            if (!r->buffer) return noErr;
            if (r->size != 4) return errDataSizeMismatch;
            CFArrayRef copy = CFArrayCreateCopy(NULL, d->items);
            gw32(r->buffer, s32_cf_to_guest(copy));
            return noErr;
        }
        if (!r->buffer || r->size != 4) return errDataSizeMismatch;
        CFTypeRef a = s32_cf_from_guest(gr32(r->buffer));
        CFArrayRemoveAllValues(d->items);
        if (a && CFGetTypeID(a) == CFArrayGetTypeID()) CFArrayAppendArray(d->items, a, CFRangeMake(0, CFArrayGetCount(a)));
        if (d->attributes & kHIComboBoxAutoSortAttribute) combo_sort(d);
        return noErr;
    }
    case kHIComboBoxListPixelWidthTag:
    case kHIComboBoxListPixelHeightTag: {
        uint32_t *slot = r->tag == kHIComboBoxListPixelWidthTag ? &d->list_width : &d->list_height;
        int32_t status = ctl_data_u32(r, slot);
        if (!r->get && status == noErr) d->attributes &= ~(uint32_t)kHIComboBoxAutoSizeListAttribute;
        return status;
    }
    case kHIComboBoxNumVisibleItemsTag: return ctl_data_u32(r, &d->visible_items);
    default: return edit()->data ? edit()->data(v, r) : eventNotHandledErr;
    }
}

static int16_t combo_focus(struct hiobject *v, int16_t part, int everything) { return edit()->focus(v, part, everything); }

static void combo_select(struct hiobject *v, CFIndex index)
{
    struct combo_data *d = combo_of(v);
    if (index < 0 || index >= CFArrayGetCount(d->items)) return;
    ctl_text_put(v, CFArrayGetValueAtIndex(d->items, index));
    uint32_t event = carbon_event_create(kEventClassHIComboBox, kEventComboBoxListItemSelected, nil);
    carbon_event_set_param(event, kEventParamDirectObject, typeControlRef, 4, &v->ref);
    uint32_t item = (uint32_t)index;
    carbon_event_set_param(event, kEventParamComboBoxListSelectedItemIndex, typeCFIndex, 4, &item);
    ctl_send_to_all(event, v);
    carbon_event_release(event);
}

static void combo_complete(struct hiobject *v)
{
    struct combo_data *d = combo_of(v);
    if (!(d->attributes & kHIComboBoxAutoCompletionAttribute)) return;
    CFStringRef text = ctl_text_get(v);
    CFIndex n = text ? CFStringGetLength(text) : 0;
    if (!n) {
        if (text) CFRelease(text);
        return;
    }
    for (CFIndex k = 0; k < CFArrayGetCount(d->items); ++k) {
        CFStringRef item = CFArrayGetValueAtIndex(d->items, k);
        if (CFStringGetLength(item) > n && CFStringCompareWithOptions(item, text, CFRangeMake(0, n), kCFCompareCaseInsensitive) == 0) {
            CFMutableStringRef joined = CFStringCreateMutableCopy(NULL, 0, text);
            CFStringRef rest = CFStringCreateWithSubstring(NULL, item, CFRangeMake(n, CFStringGetLength(item) - n));
            CFStringAppend(joined, rest);
            CFRelease(rest);
            ctl_text_put(v, joined);
            CFRelease(joined);
            int32_t sel[2] = {(int32_t)n, (int32_t)CFStringGetLength(item)};
            uint32_t buffer = gcalloc(1, 4);
            gw16(buffer, (uint16_t)sel[0]);
            gw16(buffer + 2, (uint16_t)sel[1]);
            ctl_set_data(v, kHIComboBoxEditTextPart, kControlEditTextSelectionTag, buffer, 4);
            gfree(buffer);
            break;
        }
    }
    CFRelease(text);
}

static int32_t combo_handle(struct hiobject *v, uint32_t event, uint32_t kind)
{
    struct combo_data *d = combo_of(v);
    uint32_t cls = carbon_event_class(event);
    if (kind == KIND_UNHANDLED_HIT) {
        int16_t part = 0;
        get_part_param(event, &part);
        if (part == kHIComboBoxDisclosurePart) {
            d->list_visible = !d->list_visible;
            ctl_changed(v, 0);
        }
        return eventNotHandledErr;
    }
    if (cls == kEventClassControl && kind == kEventControlTrack) {
        CGPoint p;
        if (event_local(event, v, &p) && combo_hit(v, p) == kHIComboBoxDisclosurePart) return eventNotHandledErr;
    }
    if (cls == kEventClassTextInput && kind == kEventTextInputUnicodeForKeyEvent) {
        UniChar u[8] = {0};
        carbon_event_get_param(event, kEventParamTextInputSendText, typeUnicodeText, sizeof(u), u);
        if (d->list_visible && (u[0] == kUpArrowCharCode || u[0] == kDownArrowCharCode || u[0] == kReturnCharCode)) {
            CFStringRef text = ctl_text_get(v);
            CFIndex n = CFArrayGetCount(d->items), at = -1;
            for (CFIndex k = 0; k < n && text; ++k)
                if (CFStringCompare(text, CFArrayGetValueAtIndex(d->items, k), 0) == kCFCompareEqualTo) at = k;
            if (text) CFRelease(text);
            if (u[0] == kReturnCharCode) {
                d->list_visible = 0;
                ctl_changed(v, 0);
                if (at >= 0) combo_select(v, at);
                return noErr;
            }
            combo_select(v, u[0] == kUpArrowCharCode ? (at > 0 ? at - 1 : 0) : (at + 1 < n ? at + 1 : n - 1));
            return noErr;
        }
        int32_t status = edit()->handle(v, event, kind);
        if (status == noErr && u[0] >= 0x20 && u[0] != 0x7F) {
            combo_complete(v);
            if (d->attributes & kHIComboBoxAutoDisclosureAttribute) d->list_visible = 1;
        }
        return status;
    }
    return edit()->handle(v, event, kind);
}

static const struct ctl_kind combo_kind = {
    .code = kControlKindHIComboBox,
    .class_id = "com.apple.HIComboBox",
    .features = F_FOCUS | F_DATA | F_FOCUS_ON_CLICK,
    .text_input = 1,
    .sizes = SIZE_NORMAL | SIZE_SMALL | SIZE_MINI,
    .has_text = 1,
    .init = combo_init,
    .dispose = combo_dispose,
    .draw = combo_draw,
    .text_box = combo_text_box,
    .hit = combo_hit,
    .part_rect = combo_part,
    .data = combo_data_tag,
    .focus = combo_focus,
    .handle = combo_handle,
};

static struct hiobject *combo_arg(struct gcall *c) { return kind_arg(c, 0, kControlKindHIComboBox); }

static void apply_style(struct hiobject *v, uint32_t style)
{
    if (!style) return;
    uint32_t buffer = gmemdup(g2h(style), 24);
    ctl_set_data(v, 0, kControlFontStyleTag, buffer, 24);
    gfree(buffer);
}

BRIDGE(b_HIComboBoxCreate)
{
    if (A(c, 5)) gw32(A(c, 5), 0);
    if (!A(c, 5)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    CGRect frame = hirect_arg(A(c, 0));
    struct hiobject *v = ctl_new(&combo_kind, &frame, 0);
    ctl_text_init_model(v, string_arg(A(c, 1)), 0, 0);
    apply_style(v, A(c, 2));
    struct combo_data *d = combo_of(v);
    CFTypeRef list = s32_cf_from_guest(A(c, 3));
    if (list && CFGetTypeID(list) == CFArrayGetTypeID()) CFArrayAppendArray(d->items, list, CFRangeMake(0, CFArrayGetCount(list)));
    d->attributes = A(c, 4);
    if (d->attributes & kHIComboBoxAutoSortAttribute) combo_sort(d);
    gw32(A(c, 5), v->ref);
    R32(c, noErr);
}

BRIDGE(b_HIComboBoxGetItemCount)
{
    struct hiobject *v = combo_arg(c);
    R32(c, v ? (uint32_t)CFArrayGetCount(combo_of(v)->items) : 0);
}

static void combo_insert(struct combo_data *d, CFIndex index, CFStringRef text, CFIndex *at)
{
    CFIndex n = CFArrayGetCount(d->items);
    CFStringRef copy = CFStringCreateCopy(NULL, text);
    if (d->attributes & kHIComboBoxAutoSortAttribute) {
        index = 0;
        while (index < n && CFStringCompare(CFArrayGetValueAtIndex(d->items, index), copy, kCFCompareCaseInsensitive) != kCFCompareGreaterThan)
            ++index;
    } else if (index < 0 || index > n) {
        index = n;
    }
    CFArrayInsertValueAtIndex(d->items, index, copy);
    CFRelease(copy);
    if (at) *at = index;
}

BRIDGE(b_HIComboBoxInsertTextItemAtIndex)
{
    struct hiobject *v = combo_arg(c);
    CFStringRef text = string_arg(A(c, 2));
    if (!v || !text) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    combo_insert(combo_of(v), (CFIndex)(int32_t)A(c, 1), text, NULL);
    R32(c, noErr);
}

BRIDGE(b_HIComboBoxAppendTextItem)
{
    struct hiobject *v = combo_arg(c);
    CFStringRef text = string_arg(A(c, 1));
    if (!v || !text) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    CFIndex at = 0;
    combo_insert(combo_of(v), -1, text, &at);
    if (A(c, 2)) gw32(A(c, 2), (uint32_t)at);
    R32(c, noErr);
}

BRIDGE(b_HIComboBoxCopyTextItemAtIndex)
{
    struct hiobject *v = combo_arg(c);
    CFIndex index = (CFIndex)(int32_t)A(c, 1);
    if (A(c, 2)) gw32(A(c, 2), 0);
    if (!v || !A(c, 2) || index < 0 || index >= CFArrayGetCount(combo_of(v)->items)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    CFStringRef copy = CFStringCreateCopy(NULL, CFArrayGetValueAtIndex(combo_of(v)->items, index));
    gw32(A(c, 2), s32_cf_to_guest(copy));
    R32(c, noErr);
}

BRIDGE(b_HIComboBoxRemoveItemAtIndex)
{
    struct hiobject *v = combo_arg(c);
    CFIndex index = (CFIndex)(int32_t)A(c, 1);
    if (!v || index < 0 || index >= CFArrayGetCount(combo_of(v)->items)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    CFArrayRemoveValueAtIndex(combo_of(v)->items, index);
    R32(c, noErr);
}

BRIDGE(b_HIComboBoxChangeAttributes)
{
    struct hiobject *v = combo_arg(c);
    if (!v) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    struct combo_data *d = combo_of(v);
    d->attributes = (d->attributes | A(c, 1)) & ~A(c, 2);
    if (d->attributes & kHIComboBoxAutoSortAttribute) combo_sort(d);
    R32(c, noErr);
}

BRIDGE(b_HIComboBoxGetAttributes)
{
    struct hiobject *v = combo_arg(c);
    if (!v || !A(c, 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    gw32(A(c, 1), combo_of(v)->attributes);
    R32(c, noErr);
}

BRIDGE(b_HIComboBoxIsListVisible)
{
    struct hiobject *v = combo_arg(c);
    R32(c, v ? (uint32_t)(combo_of(v)->list_visible != 0) : 0);
}

BRIDGE(b_HIComboBoxSetListVisible)
{
    struct hiobject *v = combo_arg(c);
    if (!v) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    combo_of(v)->list_visible = (uint8_t)A(c, 1);
    ctl_changed(v, 0);
    R32(c, noErr);
}

struct search_data {
    uint32_t attributes;
    uint32_t menu;
    CFStringRef descriptive;
};

static struct search_data *search_of(struct hiobject *v) { return ((struct cview *)v->family)->kx; }

static void search_init(struct hiobject *v)
{
    edit()->init(v);
    cvw(v)->kx = calloc(1, sizeof(struct search_data));
}

static void search_dispose(struct hiobject *v)
{
    struct cview *cv = v->family;
    struct search_data *d = cv->kx;
    if (d) {
        if (d->menu) ctl_menu_release(d->menu);
        if (d->descriptive) CFRelease(d->descriptive);
        free(d);
        cv->kx = NULL;
    }
    edit()->dispose(v);
}

static uint32_t search_attributes(struct search_data *d)
{
    return d->attributes | (d->menu ? kHISearchFieldAttributesSearchIcon : 0);
}

static int search_has_text(struct hiobject *v)
{
    CFStringRef t = ctl_text_get(v);
    int has = t && CFStringGetLength(t) > 0;
    if (t) CFRelease(t);
    return has;
}

static CGRect search_icon(struct hiobject *v)
{
    CGRect b = ctl_bounds(v);
    return CGRectMake(b.origin.x + 2, b.origin.y, fmin(18, b.size.width), b.size.height);
}

static CGRect search_cancel(struct hiobject *v)
{
    CGRect b = ctl_bounds(v);
    double w = fmin(18, b.size.width);
    return CGRectMake(CGRectGetMaxX(b) - w - 2, b.origin.y, w, b.size.height);
}

static int16_t search_hit(struct hiobject *v, CGPoint p)
{
    struct search_data *d = search_of(v);
    if (!CGRectContainsPoint(ctl_bounds(v), p)) return 0;
    if ((search_attributes(d) & kHISearchFieldAttributesSearchIcon) && CGRectContainsPoint(search_icon(v), p))
        return kControlSearchFieldMenuPart;
    if ((d->attributes & kHISearchFieldAttributesCancel) && search_has_text(v) && CGRectContainsPoint(search_cancel(v), p))
        return kControlSearchFieldCancelPart;
    return kControlEditTextPart;
}

static int search_part(struct hiobject *v, int16_t part, CGRect *r)
{
    struct search_data *d = search_of(v);
    if (part == kControlSearchFieldMenuPart && (search_attributes(d) & kHISearchFieldAttributesSearchIcon)) {
        *r = search_icon(v);
        return 1;
    }
    if (part == kControlSearchFieldCancelPart && (d->attributes & kHISearchFieldAttributesCancel) && search_has_text(v)) {
        *r = search_cancel(v);
        return 1;
    }
    if (part == kControlEditTextPart) {
        *r = ctl_bounds(v);
        return 1;
    }
    return 0;
}

static CGRect search_text_box(struct hiobject *v)
{
    struct search_data *d = search_of(v);
    CGRect b = CGRectInset(ctl_bounds(v), 8, 2);
    if (search_attributes(d) & kHISearchFieldAttributesSearchIcon) {
        b.origin.x += 14;
        b.size.width -= 14;
    }
    if (d->attributes & kHISearchFieldAttributesCancel) b.size.width -= 14;
    if (b.size.width < 0) b.size.width = 0;
    return b;
}

static void search_glyphs(struct hiobject *v, CGContextRef cg)
{
    struct search_data *d = search_of(v);
    CGContextSetRGBStrokeColor(cg, 0.45, 0.45, 0.45, 1);
    CGContextSetLineWidth(cg, 1.5);
    if (search_attributes(d) & kHISearchFieldAttributesSearchIcon) {
        CGRect r = search_icon(v);
        double x = CGRectGetMidX(r) - 1, y = CGRectGetMidY(r) - 1;
        CGContextStrokeEllipseInRect(cg, CGRectMake(x - 3.5, y - 3.5, 7, 7));
        CGContextMoveToPoint(cg, x + 2.5, y + 2.5);
        CGContextAddLineToPoint(cg, x + 6, y + 6);
        CGContextStrokePath(cg);
    }
    if ((d->attributes & kHISearchFieldAttributesCancel) && search_has_text(v)) {
        CGRect r = search_cancel(v);
        double x = CGRectGetMidX(r), y = CGRectGetMidY(r);
        double g = cvw(v)->hilite == kControlSearchFieldCancelPart ? 0.35 : 0.6;
        CGContextSetRGBFillColor(cg, g, g, g, 1);
        CGContextFillEllipseInRect(cg, CGRectMake(x - 6, y - 6, 12, 12));
        CGContextSetRGBStrokeColor(cg, 1, 1, 1, 1);
        CGContextMoveToPoint(cg, x - 2.5, y - 2.5);
        CGContextAddLineToPoint(cg, x + 2.5, y + 2.5);
        CGContextMoveToPoint(cg, x + 2.5, y - 2.5);
        CGContextAddLineToPoint(cg, x - 2.5, y + 2.5);
        CGContextStrokePath(cg);
    }
}

static void search_draw(struct hiobject *v, CGContextRef cg, int16_t part)
{
    (void)part;
    struct cview *cv = cvw(v);
    struct search_data *d = search_of(v);
    int16_t size = ctl_size_of(v);
    HIThemeFrameDrawInfo frame;
    memset(&frame, 0, sizeof(frame));
    frame.kind = size == kControlSizeSmall  ? kHIThemeFrameTextFieldRoundSmall
                 : size == kControlSizeMini ? kHIThemeFrameTextFieldRoundMini
                                            : kHIThemeFrameTextFieldRound;
    frame.state = ctl_theme_state(v) == kThemeStatePressed ? kThemeStateActive : ctl_theme_state(v);
    frame.isFocused = cv->focus_part != 0 && ctl_eff_active(v);
    CGRect b = CGRectInset(ctl_bounds(v), 1, 1);
    HIThemeDrawFrame(&b, &frame, cg, kHIThemeOrientationNormal);
    search_glyphs(v, cg);
    if (d->descriptive && !search_has_text(v) && !cv->focus_part) {
        CGContextSaveGState(cg);
        ctl_draw_text(v, cg, d->descriptive, search_text_box(v), kHIThemeTextHorizontalFlushLeft, kHIThemeTextVerticalFlushCenter, kThemeSystemFont, 1);
        CGContextRestoreGState(cg);
    } else {
        ctl_text_draw_content(v, cg);
    }
}

static int32_t search_handle(struct hiobject *v, uint32_t event, uint32_t kind)
{
    struct search_data *d = search_of(v);
    uint32_t cls = carbon_event_class(event);
    if (kind == KIND_UNHANDLED_HIT) {
        int16_t part = 0;
        get_part_param(event, &part);
        if (part == kControlSearchFieldCancelPart) {
            ctl_text_put(v, CFSTR(""));
            uint32_t e = carbon_event_create(kEventClassSearchField, kEventSearchFieldCancelClicked, nil);
            carbon_event_set_param(e, kEventParamDirectObject, typeControlRef, 4, &v->ref);
            ctl_send(e, v);
            carbon_event_release(e);
        } else if (part == kControlSearchFieldMenuPart) {
            uint32_t e = carbon_event_create(kEventClassSearchField, kEventSearchFieldSearchClicked, nil);
            carbon_event_set_param(e, kEventParamDirectObject, typeControlRef, 4, &v->ref);
            ctl_send(e, v);
            carbon_event_release(e);
            if (ctl_view(v) && d->menu) {
                CGRect icon = search_icon(v);
                struct cwindow *w = ctl_window(v);
                CGPoint at = ctl_local_to_window(v, CGPointMake(icon.origin.x, CGRectGetMaxY(icon)));
                if (w) {
                    double left = 0, top = 0;
                    carbon_window_structure_origin(w, &left, &top);
                    at = CGPointMake(at.x + left, at.y + top);
                }
                int16_t id = 0, chosen = 0;
                ctl_menu_pop_up(d->menu, at, 0, &id, &chosen);
                uint32_t modifiers = 0;
                carbon_event_get_param(event, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
                if (chosen > 0 && ctl_view(v)) ctl_send_menu_command(v, d->menu, (uint16_t)chosen, modifiers);
            }
        }
        return eventNotHandledErr;
    }
    if (cls == kEventClassControl && kind == kEventControlTrack) {
        CGPoint p;
        if (event_local(event, v, &p) && search_hit(v, p) != kControlEditTextPart) return eventNotHandledErr;
    }
    return edit()->handle(v, event, kind);
}

static int32_t search_data_tag(struct hiobject *v, struct ctl_data_req *r) { return edit()->data ? edit()->data(v, r) : eventNotHandledErr; }
static int16_t search_focus(struct hiobject *v, int16_t part, int everything) { return edit()->focus(v, part, everything); }

static const struct ctl_kind search_kind = {
    .code = kControlKindHISearchField,
    .class_id = "com.apple.HISearchField",
    .features = F_FOCUS | F_DATA | F_FOCUS_ON_CLICK,
    .text_input = 1,
    .sizes = SIZE_NORMAL | SIZE_SMALL | SIZE_MINI,
    .has_text = 1,
    .init = search_init,
    .dispose = search_dispose,
    .draw = search_draw,
    .text_box = search_text_box,
    .hit = search_hit,
    .part_rect = search_part,
    .data = search_data_tag,
    .focus = search_focus,
    .handle = search_handle,
};

static struct hiobject *search_arg(struct gcall *c) { return kind_arg(c, 0, kControlKindHISearchField); }

static void search_set_menu(struct search_data *d, uint32_t menu)
{
    if (menu) ctl_menu_retain(menu);
    if (d->menu) ctl_menu_release(d->menu);
    d->menu = menu;
}

static void search_set_text(struct search_data *d, CFStringRef text)
{
    if (text) CFRetain(text);
    if (d->descriptive) CFRelease(d->descriptive);
    d->descriptive = text;
}

BRIDGE(b_HISearchFieldCreate)
{
    if (A(c, 4)) gw32(A(c, 4), 0);
    if (!A(c, 4)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    CGRect frame = hirect_arg(A(c, 0));
    struct hiobject *v = ctl_new(&search_kind, &frame, 0);
    ctl_text_init_model(v, CFSTR(""), 0, 0);
    struct search_data *d = search_of(v);
    d->attributes = A(c, 1);
    search_set_menu(d, A(c, 2));
    search_set_text(d, string_arg(A(c, 3)));
    gw32(A(c, 4), v->ref);
    R32(c, noErr);
}

BRIDGE(b_HISearchFieldSetSearchMenu)
{
    struct hiobject *v = search_arg(c);
    if (!v) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    search_set_menu(search_of(v), A(c, 1));
    ctl_changed(v, 0);
    R32(c, noErr);
}

BRIDGE(b_HISearchFieldGetSearchMenu)
{
    struct hiobject *v = search_arg(c);
    if (!v || !A(c, 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    gw32(A(c, 1), search_of(v)->menu);
    R32(c, noErr);
}

BRIDGE(b_HISearchFieldChangeAttributes)
{
    struct hiobject *v = search_arg(c);
    if (!v) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    struct search_data *d = search_of(v);
    d->attributes = (d->attributes | A(c, 1)) & ~A(c, 2);
    ctl_changed(v, 0);
    R32(c, noErr);
}

BRIDGE(b_HISearchFieldGetAttributes)
{
    struct hiobject *v = search_arg(c);
    if (!v || !A(c, 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    gw32(A(c, 1), search_attributes(search_of(v)));
    R32(c, noErr);
}

BRIDGE(b_HISearchFieldSetDescriptiveText)
{
    struct hiobject *v = search_arg(c);
    if (!v) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    search_set_text(search_of(v), string_arg(A(c, 1)));
    ctl_changed(v, 0);
    R32(c, noErr);
}

BRIDGE(b_HISearchFieldCopyDescriptiveText)
{
    struct hiobject *v = search_arg(c);
    if (A(c, 1)) gw32(A(c, 1), 0);
    if (!v || !A(c, 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    CFStringRef t = search_of(v)->descriptive;
    if (t) gw32(A(c, 1), s32_cf_to_guest(CFStringCreateCopy(NULL, t)));
    R32(c, noErr);
}

@interface S32CocoaHolder : NSView
@end

@implementation S32CocoaHolder
- (NSView *)hitTest:(NSPoint)point
{
    NSView *hit = [super hitTest:point];
    return hit == self ? nil : hit;
}
- (void)resizeSubviewsWithOldSize:(NSSize)old
{
    for (NSView *view in [self subviews]) {
        NSPoint p = [view frame].origin;
        [view setFrameOrigin:NSMakePoint(p.x, p.y + [self bounds].size.height - old.height)];
    }
}
@end
void bridge_forward(const char *name, uint32_t *id, struct gcall *c);

/* They cover the content in its units, which are others after a change of the mode. */
void carbon_cocoa_views_fit(NSView *content)
{
    for (NSView *view in [content subviews])
        if ([view isKindOfClass:[S32CocoaHolder class]] && !NSEqualRects([view frame], [content bounds])) [view setFrame:[content bounds]];
}

struct cocoa_view_data {
    NSView *holder;
    NSView *view;
};

static void cocoa_sync(struct hiobject *v)
{
    struct cocoa_view_data *d = cvw(v)->kd;
    if (!d || !d->view) return;
    NSView *view = d->view;
    struct cwindow *w = ctl_window(v);
    if (!w || !w->content) {
        [view removeFromSuperview];
        [d->holder removeFromSuperview];
        return;
    }
    if (!d->holder) {
        d->holder = [[S32CocoaHolder alloc] initWithFrame:[w->content bounds]];
        [d->holder setAutoresizingMask:NSViewWidthSizable | NSViewHeightSizable];
    }
    if ([d->holder superview] != w->content) {
        [d->holder setFrame:[w->content bounds]];
        [w->content addSubview:d->holder];
    }
    if ([view superview] != d->holder) [d->holder addSubview:view];
    CGRect r = ctl_window_rect(v);
    if (w->content_view) {
        CGRect base = ctl_window_rect(w->content_view);
        r.origin.x -= base.origin.x;
        r.origin.y -= base.origin.y;
    }
    NSRect frame = NSMakeRect(r.origin.x, [d->holder bounds].size.height - CGRectGetMaxY(r), r.size.width, r.size.height);
    if (!NSEqualRects([view frame], frame)) [view setFrame:frame];
    BOOL hidden = !ctl_eff_visible(v);
    if ([view isHidden] != hidden) [view setHidden:hidden];
}

static void cocoa_init(struct hiobject *v) { cvw(v)->kd = calloc(1, sizeof(struct cocoa_view_data)); }

static void cocoa_set_view(struct hiobject *v, NSView *view)
{
    struct cocoa_view_data *d = cvw(v)->kd;
    if (!d || d->view == view) return;
    if (d->view) {
        [d->view removeFromSuperview];
        [d->view release];
    }
    d->view = [view retain];
    cocoa_sync(v);
}

static void cocoa_dispose(struct hiobject *v)
{
    struct cview *cv = v->family;
    struct cocoa_view_data *d = cv->kd;
    if (d && d->view) {
        [d->view removeFromSuperview];
        [d->view release];
    }
    if (d) {
        [d->holder removeFromSuperview];
        [d->holder release];
    }
    free(d);
    cv->kd = NULL;
}

static void cocoa_draw(struct hiobject *v, CGContextRef cg, int16_t part) { cocoa_sync(v); }
static void cocoa_changed(struct hiobject *v, int what) { cocoa_sync(v); }

static int32_t cocoa_handle(struct hiobject *v, uint32_t event, uint32_t kind)
{
    if (carbon_event_class(event) == kEventClassControl &&
        (kind == kEventControlVisibilityChanged || kind == kEventControlOwningWindowChanged))
        cocoa_sync(v);
    return eventNotHandledErr;
}

static const struct ctl_kind cocoa_kind = {
    .code = 'cocv',
    .class_id = "com.apple.HICocoaView",
    .init = cocoa_init,
    .dispose = cocoa_dispose,
    .draw = cocoa_draw,
    .changed = cocoa_changed,
    .handle = cocoa_handle,
};

BRIDGE(b_HICocoaViewCreate)
{
    if (A(c, 2)) gw32(A(c, 2), 0);
    if (!A(c, 2)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    id view = A(c, 0) ? objc_from_guest(A(c, 0)) : nil;
    if (view && ![view isKindOfClass:[NSView class]]) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    CGRect frame = view ? NSRectToCGRect([view frame]) : CGRectZero;
    struct hiobject *v = ctl_new(&cocoa_kind, &frame, 1);
    cocoa_set_view(v, view);
    gw32(A(c, 2), v->ref);
    R32(c, noErr);
}

BRIDGE(b_HICocoaViewGetView)
{
    struct hiobject *v = kind_arg(c, 0, 'cocv');
    struct cocoa_view_data *d = v ? cvw(v)->kd : NULL;
    R32(c, d && d->view ? objc_to_guest(d->view) : 0);
}

BRIDGE(b_HICocoaViewSetView)
{
    struct hiobject *v = kind_arg(c, 0, 'cocv');
    id view = A(c, 1) ? objc_from_guest(A(c, 1)) : nil;
    if (!v || (view && ![view isKindOfClass:[NSView class]])) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    cocoa_set_view(v, view);
    R32(c, noErr);
}

static const struct ctl_kind web_kind = {
    .code = 'wbvw',
    .class_id = "com.apple.HIWebView",
    .init = cocoa_init,
    .dispose = cocoa_dispose,
    .draw = cocoa_draw,
    .changed = cocoa_changed,
    .handle = cocoa_handle,
};

BRIDGE(b_WebInitForCarbon)
{
    static uint32_t id;
    bridge_forward("_NSApplicationLoad", &id, c);
}

BRIDGE(b_HIWebViewCreate)
{
    if (!A(c, 0)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    gw32(A(c, 0), 0);
    dlopen("/System/Library/Frameworks/WebKit.framework/WebKit", RTLD_LAZY);
    NSView *view = [[NSClassFromString(@"WebView") alloc] initWithFrame:NSMakeRect(0, 0, 400, 400)];
    if (!view) {
        R32(c, (uint32_t)memFullErr);
        return;
    }
    struct hiobject *v = ctl_new(&web_kind, &CGRectZero, 0);
    cocoa_set_view(v, view);
    [view release];
    gw32(A(c, 0), v->ref);
    R32(c, noErr);
}

BRIDGE(b_HIWebViewGetWebView)
{
    struct hiobject *v = kind_arg(c, 0, 'wbvw');
    struct cocoa_view_data *d = v ? cvw(v)->kd : NULL;
    R32(c, d && d->view ? objc_to_guest(d->view) : 0);
}

BRIDGE(b_WebConvertNSImageToCGImageRef)
{
    id image = A(c, 0) ? objc_from_guest(A(c, 0)) : nil;
    CGImageRef cg = [image isKindOfClass:[NSImage class]] ? [image CGImageForProposedRect:NULL context:nil hints:nil] : NULL;
    R32(c, cg ? s32_cf_to_guest(CGImageRetain(cg)) : 0);
}

static const struct bridge_def defs[] = {
    BFN("_WebInitForCarbon", b_WebInitForCarbon),
    BFN("_HIWebViewCreate", b_HIWebViewCreate),
    BFN("_HIWebViewGetWebView", b_HIWebViewGetWebView),
    BFN("_WebConvertNSImageToCGImageRef", b_WebConvertNSImageToCGImageRef),
    BFN("_HICocoaViewCreate", b_HICocoaViewCreate),
    BFN("_HICocoaViewGetView", b_HICocoaViewGetView),
    BFN("_HICocoaViewSetView", b_HICocoaViewSetView),
    BFN("_HIScrollViewCreate", b_HIScrollViewCreate),
    BFN("_HIScrollViewSetScrollBarAutoHide", b_HIScrollViewSetScrollBarAutoHide),
    BFN("_HIScrollViewGetScrollBarAutoHide", b_HIScrollViewGetScrollBarAutoHide),
    BFN("_HIScrollViewNavigate", b_HIScrollViewNavigate),
    BFN("_HIScrollViewCanNavigate", b_HIScrollViewCanNavigate),
    BFN("_HISegmentedViewCreate", b_HISegmentedViewCreate),
    BFN("_HISegmentedViewSetSegmentCount", b_HISegmentedViewSetSegmentCount),
    BFN("_HISegmentedViewGetSegmentCount", b_HISegmentedViewGetSegmentCount),
    BFN("_HISegmentedViewSetSegmentBehavior", b_HISegmentedViewSetSegmentBehavior),
    BFN("_HISegmentedViewGetSegmentBehavior", b_HISegmentedViewGetSegmentBehavior),
    BFN("_HISegmentedViewChangeSegmentAttributes", b_HISegmentedViewChangeSegmentAttributes),
    BFN("_HISegmentedViewGetSegmentAttributes", b_HISegmentedViewGetSegmentAttributes),
    BFN("_HISegmentedViewSetSegmentValue", b_HISegmentedViewSetSegmentValue),
    BFN("_HISegmentedViewGetSegmentValue", b_HISegmentedViewGetSegmentValue),
    BFN("_HISegmentedViewSetSegmentEnabled", b_HISegmentedViewSetSegmentEnabled),
    BFN("_HISegmentedViewIsSegmentEnabled", b_HISegmentedViewIsSegmentEnabled),
    BFN("_HISegmentedViewSetSegmentCommand", b_HISegmentedViewSetSegmentCommand),
    BFN("_HISegmentedViewGetSegmentCommand", b_HISegmentedViewGetSegmentCommand),
    BFN("_HISegmentedViewSetSegmentLabel", b_HISegmentedViewSetSegmentLabel),
    BFN("_HISegmentedViewCopySegmentLabel", b_HISegmentedViewCopySegmentLabel),
    BFN("_HISegmentedViewSetSegmentContentWidth", b_HISegmentedViewSetSegmentContentWidth),
    BFN("_HISegmentedViewGetSegmentContentWidth", b_HISegmentedViewGetSegmentContentWidth),
    BFN("_HISegmentedViewSetSegmentImage", b_HISegmentedViewSetSegmentImage),
    BFN("_HISegmentedViewGetSegmentImageContentType", b_HISegmentedViewGetSegmentImageContentType),
    BFN("_HISegmentedViewCopySegmentImage", b_HISegmentedViewCopySegmentImage),
    BFN("_HIComboBoxCreate", b_HIComboBoxCreate),
    BFN("_HIComboBoxGetItemCount", b_HIComboBoxGetItemCount),
    BFN("_HIComboBoxInsertTextItemAtIndex", b_HIComboBoxInsertTextItemAtIndex),
    BFN("_HIComboBoxAppendTextItem", b_HIComboBoxAppendTextItem),
    BFN("_HIComboBoxCopyTextItemAtIndex", b_HIComboBoxCopyTextItemAtIndex),
    BFN("_HIComboBoxRemoveItemAtIndex", b_HIComboBoxRemoveItemAtIndex),
    BFN("_HIComboBoxChangeAttributes", b_HIComboBoxChangeAttributes),
    BFN("_HIComboBoxGetAttributes", b_HIComboBoxGetAttributes),
    BFN("_HIComboBoxIsListVisible", b_HIComboBoxIsListVisible),
    BFN("_HIComboBoxSetListVisible", b_HIComboBoxSetListVisible),
    BFN("_HISearchFieldCreate", b_HISearchFieldCreate),
    BFN("_HISearchFieldSetSearchMenu", b_HISearchFieldSetSearchMenu),
    BFN("_HISearchFieldGetSearchMenu", b_HISearchFieldGetSearchMenu),
    BFN("_HISearchFieldChangeAttributes", b_HISearchFieldChangeAttributes),
    BFN("_HISearchFieldGetAttributes", b_HISearchFieldGetAttributes),
    BFN("_HISearchFieldSetDescriptiveText", b_HISearchFieldSetDescriptiveText),
    BFN("_HISearchFieldCopyDescriptiveText", b_HISearchFieldCopyDescriptiveText),
};

void ctl_kinds_register_hiviews(void)
{
    ctl_register_kind(&scroll_kind);
    ctl_register_kind(&seg_kind);
    ctl_register_kind(&combo_kind);
    ctl_register_kind(&search_kind);
    ctl_register_kind(&cocoa_kind);
    ctl_register_kind(&web_kind);
}

void bridge_carbon_control_hiviews_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
