#import "carbon_controls.h"
#include "carbon_dialogs.h"
#include "icon_internal.h"
#include "image_data.h"

#include "../log.h"

#include <math.h>

void ctl_kinds_register_hiviews(void);
void ctl_kinds_register_rest(void);
const struct ctl_kind *ctl_rest_kind_for_proc(int16_t proc_id);

static struct cview *cvw(struct hiobject *v) { return ctl_view(v); }
static void *kd(struct hiobject *v) { return ((struct cview *)v->family)->kd; }

static void free_kd(struct hiobject *v)
{
    struct cview *cv = v->family;
    free(cv->kd);
    cv->kd = NULL;
}

static CFStringRef string_arg(uint32_t ref)
{
    CFTypeRef s = s32_cf_from_guest(ref);
    return s && CFGetTypeID(s) == CFStringGetTypeID() ? s : NULL;
}

static struct hiobject *control_arg(struct gcall *c, unsigned i) { return ctl_live(A(c, i)); }

static struct hiobject *kind_arg(struct gcall *c, unsigned i, uint32_t code)
{
    struct hiobject *v = ctl_live(A(c, i));
    return v && ctl_is_kind(v, code) ? v : NULL;
}

static void out_ref(struct gcall *c, unsigned out, struct hiobject *v, int32_t status)
{
    if (A(c, out)) gw32(A(c, out), v && status == noErr ? v->ref : 0);
    R32(c, (uint32_t)status);
}

static int32_t create(struct gcall *c, uint32_t code, CFStringRef title, struct hiobject **out)
{
    return ctl_create_and_place(A(c, 0), A(c, 1), ctl_kind_for_code(code), title, out);
}

static CGPoint global_of(struct hiobject *v, CGPoint local)
{
    struct cwindow *w = ctl_window(v);
    CGPoint p = ctl_local_to_window(v, local);
    if (!w) return p;
    double left = 0, top = 0;
    carbon_window_structure_origin(w, &left, &top);
    return CGPointMake(p.x + left, p.y + top);
}

static uint32_t guest_menu_for_id(int16_t id)
{
    if (id == -12345 || !id) return 0;
    uint32_t arg = (uint32_t)(int32_t)id;
    int ok = 0;
    uint32_t menu = ctl_guest_call("_GetMenuHandle", &arg, 1, &ok);
    if (ok && menu) return menu;
    menu = ctl_guest_call("_GetMenu", &arg, 1, &ok);
    if (ok && menu) {
        uint32_t args[2] = {menu, (uint32_t)-1};
        ctl_guest_call("_InsertMenu", args, 2, &ok);
        return menu;
    }
    return 0;
}

static void get_part_param(uint32_t event, int16_t *part) { carbon_event_get_param(event, kEventParamControlPart, typeControlPartCode, 2, part); }
static void set_part_param(uint32_t event, int16_t part) { carbon_event_set_param(event, kEventParamControlPart, typeControlPartCode, 2, &part); }

static int32_t optimal(uint32_t event, CGRect frame, double width, double height, int16_t baseline)
{
    int16_t q[4];
    ctl_rect_to_qd(frame, q);
    if (width > 0) q[3] = (int16_t)(q[1] + ceil(width));
    if (height > 0) q[2] = (int16_t)(q[0] + ceil(height));
    carbon_event_set_param(event, kEventParamControlOptimalBounds, typeQDRectangle, 8, q);
    carbon_event_set_param(event, kEventParamControlOptimalBaselineOffset, typeSInt16, 2, &baseline);
    return noErr;
}

static int32_t repeating_parts(uint32_t event, const int16_t *parts, int n)
{
    int16_t part = 0;
    get_part_param(event, &part);
    uint8_t repeats = 0;
    for (int k = 0; k < n; ++k)
        if (parts[k] == part) repeats = 1;
    carbon_event_set_param(event, kEventParamControlPartAutoRepeats, typeBoolean, 1, &repeats);
    return noErr;
}

static int16_t whole(struct hiobject *v, CGPoint p, int16_t part) { return CGRectContainsPoint(ctl_bounds(v), p) ? part : kControlNoPart; }

static int whole_rect(struct hiobject *v, int16_t part, int16_t want, CGRect *r)
{
    if (part != want) return 0;
    *r = ctl_bounds(v);
    return 1;
}

static int16_t no_focus(struct hiobject *v, int16_t part, int everything)
{
    (void)v, (void)part, (void)everything;
    return kControlFocusNoPart;
}

static void draw_image(CGContextRef cg, CGImageRef image, CGRect r, int scale)
{
    if (!image) return;
    CGRect at = r;
    if (!scale) {
        double w = CGImageGetWidth(image), h = CGImageGetHeight(image);
        at = CGRectMake(r.origin.x + (r.size.width - w) / 2, r.origin.y + (r.size.height - h) / 2, w, h);
    }
    CGContextSaveGState(cg);
    CGContextClipToRect(cg, r);
    CGContextTranslateCTM(cg, at.origin.x, at.origin.y + at.size.height);
    CGContextScaleCTM(cg, 1, -1);
    s32_draw_image(cg, CGRectMake(0, 0, at.size.width, at.size.height), image);
    CGContextRestoreGState(cg);
}

static int icon_content(int16_t type)
{
    return type == kControlContentIconSuiteRes || type == kControlContentCIconRes || type == kControlContentICONRes ||
           type == kControlContentIconSuiteHandle || type == kControlContentCIconHandle || type == kControlContentICON ||
           type == kControlContentIconRef;
}

static uint32_t content_picture(const uint8_t content[10])
{
    int16_t type, id;
    uint32_t ref;
    memcpy(&type, content, 2);
    memcpy(&id, content + 2, 2);
    memcpy(&ref, content + 2, 4);
    return type == kControlContentPictHandle ? ref : type == kControlContentPictRes ? carbon_get_resource('PICT', id) : 0;
}

static int picture_size(uint32_t picture, CGSize *size)
{
    uint32_t p = picture ? gr32(picture) : 0;
    if (!p) return 0;
    int16_t frame[4];
    for (int k = 0; k < 4; ++k) frame[k] = (int16_t)OSSwapInt16(gr16(p + 2 + 2 * (uint32_t)k));
    *size = CGSizeMake(frame[3] - frame[1], frame[2] - frame[0]);
    return size->width > 0 && size->height > 0;
}

/* QuickDraw paints into the pixels of the view's context: the current port has the view's coordinates. */
static void draw_picture(struct hiobject *v, CGContextRef cg, uint32_t picture, CGRect at, CGRect clip)
{
    uint32_t port = ctl_current_port();
    if (!picture || !gr32(picture) || !ctl_window(v) || !port) return;
    CGContextFlush(cg);
    CGPoint o = ctl_local_to_event(v, at.origin), k = ctl_local_to_event(v, clip.origin);
    int16_t q[4], c[4];
    ctl_rect_to_qd(CGRectMake(o.x, o.y, at.size.width, at.size.height), q);
    ctl_rect_to_qd(CGRectMake(k.x, k.y, clip.size.width, clip.size.height), c);
    struct qrgn *area = wm_rgn_new();
    wm_rgn_rect(area, c);
    struct ctl_port_state *saved = ctl_port_save(port);
    ctl_port_clip_to(port, area);
    uint32_t rect = gmemdup(q, 8);
    uint32_t args[2] = {picture, rect};
    int ok = 0;
    ctl_guest_call("_DrawPicture", args, 2, &ok);
    gfree(rect);
    ctl_port_restore(saved, port);
    ctl_port_state_free(saved);
    wm_rgn_free(area);
}

static CGSize content_size(const uint8_t content[10], CGSize room, int scale)
{
    int16_t type;
    uint32_t ref;
    memcpy(&type, content, 2);
    memcpy(&ref, content + 2, 4);
    CGSize size = CGSizeZero;
    if (picture_size(content_picture(content), &size)) return size;
    if ((type == kControlContentCGImageRef || type == kHIViewContentCGImageRef) && ref) {
        CFTypeRef o = s32_cf_from_guest(ref);
        if (o && CFGetTypeID(o) == CGImageGetTypeID())
            size = CGSizeMake(CGImageGetWidth((CGImageRef)o), CGImageGetHeight((CGImageRef)o));
        if (scale) size = room;
    } else if (icon_content(type) && ref) {
        double side = fmin(room.width, room.height), pick = 16;
        static const double sizes[] = {128, 48, 32};
        for (int k = 2; k >= 0; --k)
            if (sizes[k] <= side) pick = sizes[k];
        if (scale) pick = fmax(side, 0);
        size = CGSizeMake(pick, pick);
    }
    return size;
}

static void draw_content(struct hiobject *v, CGContextRef cg, const uint8_t content[10], CGRect r, int scale, int16_t transform)
{
    int16_t type;
    uint32_t ref;
    memcpy(&type, content, 2);
    memcpy(&ref, content + 2, 4);
    uint32_t picture = content_picture(content);
    CGSize size;
    if ((type == kControlContentCGImageRef || type == kHIViewContentCGImageRef) && ref) {
        CFTypeRef o = s32_cf_from_guest(ref);
        if (o && CFGetTypeID(o) == CGImageGetTypeID()) draw_image(cg, (CGImageRef)o, r, scale);
    } else if (icon_content(type) && ref) {
        icon_content_draw(cg, r, type, ref, kAlignNone, transform, scale);
    } else if (picture_size(picture, &size)) {
        CGRect at = scale ? r : CGRectMake(floor(r.origin.x + (r.size.width - size.width) / 2),
                                           floor(r.origin.y + (r.size.height - size.height) / 2), size.width, size.height);
        draw_picture(v, cg, picture, at, r);
    }
}

static void read_content(uint32_t info, uint8_t out[10])
{
    memset(out, 0, 10);
    if (info) memcpy(out, g2h(info), 6);
}

static void set_content(uint8_t slot[10], uint32_t info)
{
    uint8_t fresh[10];
    read_content(info, fresh);
    ctl_content_retain(fresh);
    ctl_content_release(slot);
    memcpy(slot, fresh, 10);
}

static void popup_arrow(CGContextRef cg, CGRect r, int orientation, int small, uint32_t state)
{
    HIThemePopupArrowDrawInfo info;
    memset(&info, 0, sizeof(info));
    info.state = state;
    info.orientation = (ThemeArrowOrientation)orientation;
    info.size = small ? kThemeArrow5pt : kThemeArrow7pt;
    ctl_draw_popup_arrow(&r, &info, cg, kHIThemeOrientationNormal);
}

static CFRunLoopTimerRef animation_timer(struct hiobject *v, double interval, void (*tick)(CFRunLoopTimerRef, void *))
{
    CFRunLoopTimerContext context = {0, v, NULL, NULL, NULL};
    CFRunLoopTimerRef t = CFRunLoopTimerCreate(NULL, CFAbsoluteTimeGetCurrent() + interval, interval, 0, 0, tick, &context);
    CFRunLoopAddTimer(CFRunLoopGetMain(), t, kCFRunLoopCommonModes);
    return t;
}

static void stop_timer(CFRunLoopTimerRef *t)
{
    if (!*t) return;
    CFRunLoopTimerInvalidate(*t);
    CFRelease(*t);
    *t = NULL;
}

struct popup_data {
    uint32_t menu;
    int16_t menu_id;
    int owned;
    int check_current;
    int16_t extra_height;
    int16_t title_width;
    int variable;
    int16_t justification;
    uint8_t style;
};

static void popup_reset(struct popup_data *p)
{
    memset(p, 0, sizeof(*p));
    p->check_current = 1;
    p->title_width = -1;
    p->menu_id = -12345;
}

static void popup_release(struct popup_data *p)
{
    if (p->menu) ctl_menu_release(p->menu);
    p->menu = 0;
}

static void popup_set_menu(struct hiobject *v, struct popup_data *p, uint32_t menu, int owned, int keep_range)
{
    if (menu && !owned) ctl_menu_retain(menu);
    popup_release(p);
    p->menu = menu;
    p->owned = owned;
    if (menu) {
        int16_t id = ctl_menu_id(menu);
        if (id) p->menu_id = id;
    }
    if (keep_range) return;
    int n = menu ? ctl_menu_count(menu) : 0;
    struct cview *cv = cvw(v);
    int32_t value = cv->value;
    if (n <= 0) ctl_set_range(v, 0, 0, 0);
    else ctl_set_range(v, value < 1 ? 1 : value > n ? n : value, 1, n);
}

static double popup_title_width(struct hiobject *v, struct popup_data *p)
{
    struct cview *cv = cvw(v);
    if (p->title_width >= 0) return p->title_width;
    if (!cv->title || !CFStringGetLength(cv->title)) return 0;
    double w = 0, h = 0, b = 0;
    ctl_text_size(cv->title, ctl_text_font_id(v, kThemeSystemFont), 0, &w, &h, &b);
    return ceil(w) + 4;
}

static CGRect popup_button_rect(struct hiobject *v, struct popup_data *p, CGRect r)
{
    double t = popup_title_width(v, p);
    if (t > r.size.width) t = r.size.width;
    return CGRectMake(r.origin.x + t, r.origin.y, r.size.width - t, r.size.height);
}

static void popup_draw_in(struct hiobject *v, struct popup_data *p, CGContextRef cg, CGRect r, int draw_title)
{
    struct cview *cv = cvw(v);
    CGRect button = popup_button_rect(v, p, r);
    int font = ctl_text_font_id(v, kThemeSystemFont);
    if (draw_title && button.origin.x > r.origin.x) {
        CGRect title = CGRectMake(r.origin.x, r.origin.y, button.origin.x - r.origin.x - 4, r.size.height);
        int flush = p->justification == teFlushRight ? kHIThemeTextHorizontalFlushRight
                  : p->justification == teCenter     ? kHIThemeTextHorizontalFlushCenter
                                                     : kHIThemeTextHorizontalFlushLeft;
        ctl_draw_text(v, cg, cv->title, title, flush, kHIThemeTextVerticalFlushCenter, font, 1);
    }
    int16_t size = ctl_size_of(v);
    ThemeButtonKind kind = size == kControlSizeSmall ? kThemePopupButtonSmall : size == kControlSizeMini ? kThemePopupButtonMini
                                                                                                         : kThemePopupButton;
    CFStringRef item = p->menu && cv->value > 0 ? ctl_menu_item_text(p->menu, cv->value) : NULL;
    ctl_draw_button(v, cg, button, kind, 0, kThemeAdornmentNone, item, font, NULL);
    if (item) CFRelease(item);
}

static int16_t popup_track_menu(struct hiobject *v, struct popup_data *p, CGRect button, int below)
{
    struct cview *cv = cvw(v);
    if (!p->menu || !ctl_menu_valid(p->menu)) return kControlNoPart;
    int n = ctl_menu_count(p->menu);
    if (p->check_current)
        for (int k = 1; k <= n; ++k) ctl_menu_check(p->menu, k, k == cv->value);
    CGPoint at = global_of(v, below ? CGPointMake(button.origin.x, CGRectGetMaxY(button)) : button.origin);
    int16_t id = 0, chosen = 0;
    ctl_hilite(v, kControlMenuPart);
    ctl_menu_pop_up(p->menu, at, below ? 0 : cv->value, &id, &chosen);
    if (ctl_view(v)) ctl_hilite(v, 0);
    if (!ctl_view(v) || chosen <= 0) return kControlNoPart;
    return chosen;
}

static struct popup_data *popup_of(struct hiobject *v) { return kd(v); }

static void popupb_init(struct hiobject *v)
{
    struct cview *cv = cvw(v);
    struct popup_data *p = calloc(1, sizeof(*p));
    popup_reset(p);
    cv->kd = p;
}

static void popupb_dispose(struct hiobject *v)
{
    struct cview *cv = v->family;
    struct popup_data *p = cv->kd;
    if (p) popup_release(p);
    free_kd(v);
}

static void popupb_classic(struct hiobject *v, int16_t variant)
{
    struct cview *cv = cvw(v);
    struct popup_data *p = cv->kd;
    p->style = (uint8_t)(cv->value >> 8);
    p->justification = (int16_t)(cv->value & 0xFF) == 0xFF ? teFlushRight : (int16_t)(cv->value & 0x7F);
    p->title_width = (int16_t)cv->maximum;
    p->variable = (variant & 2) != 0;
    p->menu_id = (int16_t)cv->minimum;
    uint32_t menu = guest_menu_for_id(p->menu_id);
    if (menu && (variant & 4) && cv->refcon) {
        uint32_t args[2] = {menu, cv->refcon};
        int ok = 0;
        ctl_guest_call("_AppendResMenu", args, 2, &ok);
    }
    cv->value = cv->minimum = cv->maximum = 0;
    popup_set_menu(v, p, menu, 0, 0);
    if (menu) p->menu_id = (int16_t)cv->minimum == 1 ? ctl_menu_id(menu) : p->menu_id;
}

static void popupb_draw(struct hiobject *v, CGContextRef cg, int16_t part)
{
    (void)part;
    popup_draw_in(v, popup_of(v), cg, ctl_bounds(v), 1);
}

static int16_t popupb_hit(struct hiobject *v, CGPoint p) { return whole(v, p, kControlMenuPart); }
static int popupb_part(struct hiobject *v, int16_t part, CGRect *r) { return whole_rect(v, part, kControlMenuPart, r); }

static int32_t popup_tags(struct hiobject *v, struct popup_data *p, struct ctl_data_req *r)
{
    switch (r->tag) {
    case kControlPopupButtonMenuRefTag:
    case kControlPopupButtonOwnedMenuRefTag: {
        uint32_t menu = p->menu;
        int32_t status = ctl_data_u32(r, &menu);
        if (!r->get && status == noErr) {
            popup_set_menu(v, p, menu, r->tag == kControlPopupButtonOwnedMenuRefTag, 1);
            ctl_changed(v, 0);
        }
        return status;
    }
    case kControlPopupButtonMenuIDTag: {
        int16_t id = p->menu_id;
        int32_t status = ctl_data_s16(r, &id);
        if (!r->get && status == noErr) {
            p->menu_id = id;
            uint32_t menu = guest_menu_for_id(id);
            if (menu) popup_set_menu(v, p, menu, 0, 1);
            ctl_changed(v, 0);
        }
        return status;
    }
    case kControlPopupButtonExtraHeightTag: return ctl_data_s16(r, &p->extra_height);
    case kControlPopupButtonCheckCurrentTag: return ctl_data_bool(r, &p->check_current);
    default: return eventNotHandledErr;
    }
}

static int32_t popupb_data(struct hiobject *v, struct ctl_data_req *r) { return popup_tags(v, popup_of(v), r); }

static int32_t popup_unhandled_hit(struct hiobject *v, struct popup_data *p, uint32_t event)
{
    int16_t part = 0;
    get_part_param(event, &part);
    uint32_t modifiers = 0;
    carbon_event_get_param(event, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
    int32_t item = cvw(v)->value;
    if (part != kControlMenuPart || !p->menu || item <= 0 || !ctl_menu_item_command(p->menu, item)) return eventNotHandledErr;
    ctl_send_menu_command(v, p->menu, (uint16_t)item, modifiers);
    return noErr;
}

static int32_t popupb_handle(struct hiobject *v, uint32_t event, uint32_t kind)
{
    struct popup_data *p = popup_of(v);
    if (kind == KIND_UNHANDLED_HIT) return popup_unhandled_hit(v, p, event);
    if (carbon_event_class(event) != kEventClassControl) return eventNotHandledErr;
    switch (kind) {
    case kEventControlTrack: {
        int16_t chosen = popup_track_menu(v, p, popup_button_rect(v, p, ctl_bounds(v)), 0);
        if (chosen > 0) ctl_set_value(v, chosen);
        set_part_param(event, chosen > 0 ? kControlMenuPart : kControlNoPart);
        return noErr;
    }
    case kEventControlGetOptimalBounds: {
        struct cview *cv = cvw(v);
        double widest = 0;
        int font = ctl_text_font_id(v, kThemeSystemFont);
        for (int k = 1; p->menu && k <= ctl_menu_count(p->menu); ++k) {
            CFStringRef t = ctl_menu_item_text(p->menu, k);
            double w = 0, h = 0, b = 0;
            if (t) ctl_text_size(t, font, 0, &w, &h, &b);
            if (w > widest) widest = w;
            if (t) CFRelease(t);
        }
        int16_t size = ctl_size_of(v);
        double height = (size == kControlSizeSmall ? 17 : size == kControlSizeMini ? 15 : 20) + p->extra_height;
        return optimal(event, cv->frame, popup_title_width(v, p) + widest + 40, height, (int16_t)-5);
    }
    default: return eventNotHandledErr;
    }
}

static const struct ctl_kind popup_kind = {
    .code = kControlKindPopupButton,
    .class_id = "com.apple.HIPopupButton",
    .features = F_FOCUS | F_DATA | F_CALC_BEST,
    .sizes = SIZE_NORMAL | SIZE_SMALL | SIZE_MINI | SIZE_AUTO,
    .has_text = 1,
    .init = popupb_init,
    .classic = popupb_classic,
    .dispose = popupb_dispose,
    .draw = popupb_draw,
    .hit = popupb_hit,
    .part_rect = popupb_part,
    .data = popupb_data,
    .handle = popupb_handle,
};

struct arrow_data {
    int16_t orientation;
    int16_t size;
};

static void parr_init(struct hiobject *v) { cvw(v)->kd = calloc(1, sizeof(struct arrow_data)); }

static void parr_classic(struct hiobject *v, int16_t variant)
{
    struct arrow_data *d = kd(v);
    d->orientation = (int16_t)(variant & 3);
    d->size = (variant & 4) ? kControlPopupArrowSizeSmall : kControlPopupArrowSizeNormal;
}

static void parr_draw(struct hiobject *v, CGContextRef cg, int16_t part)
{
    (void)part;
    struct arrow_data *d = kd(v);
    static const int orientation[4] = {kThemeArrowRight, kThemeArrowLeft, kThemeArrowUp, kThemeArrowDown};
    popup_arrow(cg, ctl_bounds(v), orientation[d->orientation & 3], d->size == kControlPopupArrowSizeSmall, ctl_theme_state(v));
}

static const struct ctl_kind parr_kind = {
    .code = kControlKindPopupArrow,
    .class_id = "com.apple.hipopuparrow",
    .features = F_DATA,
    .init = parr_init,
    .classic = parr_classic,
    .dispose = free_kd,
    .draw = parr_draw,
    .focus = no_focus,
};

struct bevel_data {
    uint16_t behavior;
    uint16_t thickness;
    uint8_t content[10];
    uint32_t menu;
    int owned;
    int16_t menu_value;
    int16_t last_menu;
    int16_t menu_id;
    int32_t delay;
    int16_t text_align, text_offset, graphic_align;
    int16_t graphic_offset[2];
    int16_t placement;
    int16_t transform;
    int scale;
    int16_t bevel_kind;
    int multi;
    int center_glyph;
    uint16_t menu_behavior;
    int menu_right;
    int16_t chosen;
};

static struct bevel_data *bevel_of(struct hiobject *v) { return kd(v); }

static void bevel_init(struct hiobject *v)
{
    struct bevel_data *d = calloc(1, sizeof(*d));
    d->thickness = kControlBevelButtonNormalBevel;
    d->bevel_kind = -1;
    cvw(v)->kd = d;
}

static void bevel_set_menu(struct bevel_data *d, uint32_t menu, int owned)
{
    if (menu && !owned) ctl_menu_retain(menu);
    if (d->menu) ctl_menu_release(d->menu);
    d->menu = menu;
    d->owned = owned;
    if (menu) d->menu_id = ctl_menu_id(menu);
}

static void bevel_dispose(struct hiobject *v)
{
    struct bevel_data *d = bevel_of(v);
    if (d) {
        ctl_content_release(d->content);
        if (d->menu) ctl_menu_release(d->menu);
    }
    free_kd(v);
}

static void bevel_behaviour(struct hiobject *v)
{
    struct cview *cv = cvw(v);
    struct bevel_data *d = bevel_of(v);
    uint16_t mode = d->behavior & (kControlBehaviorToggles | kControlBehaviorSticky);
    if (mode) cv->features |= F_AUTO_TOGGLE;
    else cv->features &= ~(uint32_t)F_AUTO_TOGGLE;
    d->multi = (d->behavior & kControlBehaviorMultiValueMenu) != 0;
}

static void bevel_classic(struct hiobject *v, int16_t variant)
{
    struct cview *cv = cvw(v);
    struct bevel_data *d = bevel_of(v);
    d->thickness = (uint16_t)(variant & 3);
    d->menu_right = (variant & 4) != 0;
    d->behavior = (uint16_t)(cv->minimum & 0xFF00);
    int16_t type = (int16_t)(cv->minimum & 0xFF), id = (int16_t)cv->maximum;
    memcpy(d->content, &type, 2);
    memcpy(d->content + 2, &id, 2);
    d->menu_behavior = d->behavior & (kControlBehaviorMultiValueMenu | kControlBehaviorCommandMenu);
    uint32_t menu = guest_menu_for_id((int16_t)cv->value);
    if (menu) bevel_set_menu(d, menu, 0);
    cv->value = 0;
    cv->minimum = 0;
    cv->maximum = 1;
    bevel_behaviour(v);
}

static ThemeButtonKind bevel_theme_kind(struct hiobject *v)
{
    struct bevel_data *d = bevel_of(v);
    if (d->bevel_kind >= 0) return (ThemeButtonKind)d->bevel_kind;
    switch (d->thickness) {
    case kControlBevelButtonSmallBevel: return kThemeBevelButtonSmall;
    case kControlBevelButtonLargeBevel: return kThemeBevelButtonLarge;
    default: return kThemeBevelButtonMedium;
    }
}

static void bevel_draw(struct hiobject *v, CGContextRef cg, int16_t part)
{
    (void)part;
    struct cview *cv = cvw(v);
    struct bevel_data *d = bevel_of(v);
    CGRect b = ctl_bounds(v), label = b;
    int font = ctl_text_font_id(v, kThemeSmallSystemFont);
    ctl_draw_button(v, cg, b, bevel_theme_kind(v), cv->value, kThemeAdornmentNone, NULL, font, &label);
    CGRect inner = CGRectInset(label, 2, 2), text = inner;
    if ((d->behavior & kControlBehaviorOffsetContents) && cv->hilite) inner = text = CGRectOffset(inner, 1, 1);
    CGSize graphic = content_size(d->content, inner.size, d->scale);
    int hflush = d->text_align == teFlushLeft || d->text_align == teJustLeft ? kHIThemeTextHorizontalFlushLeft
               : d->text_align == teFlushRight                              ? kHIThemeTextHorizontalFlushRight
                                                                            : kHIThemeTextHorizontalFlushCenter;
    int vflush = kHIThemeTextVerticalFlushCenter;
    if (graphic.width > 0 && graphic.height > 0) {
        int align = d->graphic_align == kControlBevelButtonAlignSysDirection ? kControlBevelButtonAlignLeft : d->graphic_align;
        int place = !cv->title || !CFStringGetLength(cv->title) ? kControlBevelButtonPlaceNormally
                    : d->placement == kControlBevelButtonPlaceSysDirection ? kControlBevelButtonPlaceToRightOfGraphic
                                                                           : d->placement;
        double tw = 0, th = 0, base = 0;
        if (place != kControlBevelButtonPlaceNormally) ctl_text_size(cv->title, font, 0, &tw, &th, &base);
        int beside = place == kControlBevelButtonPlaceToRightOfGraphic || place == kControlBevelButtonPlaceToLeftOfGraphic;
        int over = place == kControlBevelButtonPlaceBelowGraphic || place == kControlBevelButtonPlaceAboveGraphic;
        double width = graphic.width + (beside ? tw + 3 : 0), height = graphic.height + (over ? th + 1 : 0);
        int left = align == kControlBevelButtonAlignLeft || align == kControlBevelButtonAlignTopLeft ||
                   align == kControlBevelButtonAlignBottomLeft;
        int right = align == kControlBevelButtonAlignRight || align == kControlBevelButtonAlignTopRight ||
                    align == kControlBevelButtonAlignBottomRight;
        int top = align == kControlBevelButtonAlignTop || align == kControlBevelButtonAlignTopLeft ||
                  align == kControlBevelButtonAlignTopRight;
        int bottom = align == kControlBevelButtonAlignBottom || align == kControlBevelButtonAlignBottomLeft ||
                     align == kControlBevelButtonAlignBottomRight;
        CGRect group = CGRectMake(left ? inner.origin.x : right ? CGRectGetMaxX(inner) - width : floor(CGRectGetMidX(inner) - width / 2),
                                  top ? inner.origin.y : bottom ? CGRectGetMaxY(inner) - height : floor(CGRectGetMidY(inner) - height / 2),
                                  width, height);
        CGRect at = CGRectMake(group.origin.x, group.origin.y, graphic.width, graphic.height);
        if (place == kControlBevelButtonPlaceToLeftOfGraphic) at.origin.x = CGRectGetMaxX(group) - graphic.width;
        else if (beside) at.origin.y = group.origin.y;
        if (place == kControlBevelButtonPlaceAboveGraphic) at.origin.y = CGRectGetMaxY(group) - graphic.height;
        if (over) at.origin.x = left ? group.origin.x : right ? CGRectGetMaxX(group) - graphic.width : group.origin.x;
        at = CGRectOffset(at, right ? -d->graphic_offset[1] : d->graphic_offset[1], bottom ? -d->graphic_offset[0] : d->graphic_offset[0]);
        if (place == kControlBevelButtonPlaceToRightOfGraphic) {
            text.origin.x = CGRectGetMaxX(at) + 3;
            text.size.width = CGRectGetMaxX(inner) - text.origin.x;
        } else if (place == kControlBevelButtonPlaceToLeftOfGraphic) {
            text.size.width = at.origin.x - 3 - text.origin.x;
        } else if (place == kControlBevelButtonPlaceBelowGraphic) {
            text.origin.y = CGRectGetMaxY(at) + 1;
            text.size.height = fmax(CGRectGetMaxY(inner), CGRectGetMaxY(at) + 1 + th) - text.origin.y;
            vflush = kHIThemeTextVerticalFlushTop;
        } else if (place == kControlBevelButtonPlaceAboveGraphic) {
            text.origin.y = fmin(text.origin.y, at.origin.y - 1 - th);
            text.size.height = at.origin.y - 1 - text.origin.y;
            vflush = kHIThemeTextVerticalFlushBottom;
        }
        if (beside && hflush == kHIThemeTextHorizontalFlushCenter)
            hflush = place == kControlBevelButtonPlaceToRightOfGraphic ? kHIThemeTextHorizontalFlushLeft : kHIThemeTextHorizontalFlushRight;
        CGContextSaveGState(cg);
        CGContextClipToRect(cg, CGRectInset(b, 1, 1));
        draw_content(v, cg, d->content, at, 1, d->transform);
        CGContextRestoreGState(cg);
    }
    if (cv->title && text.size.width > 0 && text.size.height > 0) {
        double by = hflush == kHIThemeTextHorizontalFlushRight ? -d->text_offset : d->text_offset;
        ctl_draw_text(v, cg, cv->title, CGRectOffset(text, by, 0), hflush, vflush, font, 1);
    }
    if (d->menu) {
        CGRect glyph = d->menu_right || !d->center_glyph
                         ? CGRectMake(CGRectGetMaxX(b) - 11, b.origin.y + (b.size.height - 7) / 2, 7, 7)
                         : CGRectMake(b.origin.x + (b.size.width - 7) / 2, CGRectGetMaxY(b) - 9, 7, 7);
        popup_arrow(cg, glyph, d->menu_right ? kThemeArrowRight : kThemeArrowDown, 1, ctl_theme_state(v));
    }
}

static int16_t bevel_hit(struct hiobject *v, CGPoint p)
{
    return whole(v, p, bevel_of(v)->menu ? kControlMenuPart : kControlButtonPart);
}

static int bevel_part(struct hiobject *v, int16_t part, CGRect *r)
{
    return whole_rect(v, part, bevel_of(v)->menu ? kControlMenuPart : kControlButtonPart, r);
}

static int32_t bevel_data_tag(struct hiobject *v, struct ctl_data_req *r)
{
    struct bevel_data *d = bevel_of(v);
    int32_t status;
    switch (r->tag) {
    case kControlBevelButtonContentTag:
        status = ctl_data_content(r, d->content, 0);
        break;
    case kControlBevelButtonTransformTag: status = ctl_data_s16(r, &d->transform); break;
    case kControlBevelButtonTextAlignTag: status = ctl_data_s16(r, &d->text_align); break;
    case kControlBevelButtonTextOffsetTag: status = ctl_data_s16(r, &d->text_offset); break;
    case kControlBevelButtonGraphicAlignTag: status = ctl_data_s16(r, &d->graphic_align); break;
    case kControlBevelButtonGraphicOffsetTag: status = ctl_data_fixed(r, d->graphic_offset, 4); break;
    case kControlBevelButtonTextPlaceTag: status = ctl_data_s16(r, &d->placement); break;
    case kControlBevelButtonMenuValueTag: status = ctl_data_s16(r, &d->menu_value); break;
    case kControlBevelButtonMenuRefTag:
    case kControlBevelButtonOwnedMenuRefTag: {
        uint32_t menu = d->menu;
        status = ctl_data_u32(r, &menu);
        if (!r->get && status == noErr) bevel_set_menu(d, menu, r->tag == kControlBevelButtonOwnedMenuRefTag);
        break;
    }
    case kControlBevelButtonCenterPopupGlyphTag: status = ctl_data_bool(r, &d->center_glyph); break;
    case kControlBevelButtonLastMenuTag: status = ctl_data_s16(r, &d->last_menu); break;
    case kControlBevelButtonMenuDelayTag: status = ctl_data_s32(r, &d->delay); break;
    case kControlBevelButtonScaleIconTag: status = ctl_data_bool(r, &d->scale); break;
    case kControlBevelButtonKindTag: status = ctl_data_s16(r, &d->bevel_kind); break;
    case kControlBevelButtonIsMultiValueMenuTag: status = ctl_data_bool(r, &d->multi); break;
    default: return eventNotHandledErr;
    }
    if (!r->get && status == noErr) ctl_changed(v, 0);
    return status;
}

static int32_t bevel_handle(struct hiobject *v, uint32_t event, uint32_t kind)
{
    struct cview *cv = cvw(v);
    struct bevel_data *d = bevel_of(v);
    if (kind == KIND_UNHANDLED_HIT) {
        int16_t part = 0;
        get_part_param(event, &part);
        uint32_t modifiers = 0;
        carbon_event_get_param(event, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
        if (part != kControlMenuPart || !d->menu || d->chosen <= 0 || !ctl_menu_item_command(d->menu, d->chosen))
            return eventNotHandledErr;
        ctl_send_menu_command(v, d->menu, (uint16_t)d->chosen, modifiers);
        return noErr;
    }
    if (carbon_event_class(event) != kEventClassControl) return eventNotHandledErr;
    switch (kind) {
    case kEventControlGetAutoToggleValue: {
        int32_t value = (d->behavior & kControlBehaviorSticky) ? 1 : cv->value == 1 ? 0 : 1;
        carbon_event_set_param(event, kEventParamControlValue, typeSInt32, 4, &value);
        return noErr;
    }
    case kEventControlTrack: {
        if (!d->menu) return eventNotHandledErr;
        struct popup_data p;
        popup_reset(&p);
        p.menu = d->menu;
        p.check_current = 0;
        int16_t chosen = popup_track_menu(v, &p, ctl_bounds(v), 1);
        if (chosen > 0 && ctl_view(v)) {
            if (!(d->menu_behavior & kControlBehaviorCommandMenu)) {
                if (d->multi) {
                    ctl_menu_check(d->menu, chosen, 1);
                } else {
                    if (d->menu_value > 0) ctl_menu_check(d->menu, d->menu_value, 0);
                    ctl_menu_check(d->menu, chosen, 1);
                }
                d->menu_value = chosen;
            }
            d->last_menu = d->menu_id;
            d->chosen = chosen;
        }
        set_part_param(event, chosen > 0 ? kControlMenuPart : kControlNoPart);
        return noErr;
    }
    case kEventControlGetOptimalBounds: {
        double w = 0, h = 0, b = 0;
        ctl_text_size(cv->title, ctl_text_font_id(v, kThemeSmallSystemFont), 0, &w, &h, &b);
        return optimal(event, cv->frame, w + 16 + (d->menu ? 14 : 0), h + 10, 0);
    }
    default: return eventNotHandledErr;
    }
}

static const struct ctl_kind bevel_kind = {
    .code = kControlKindBevelButton,
    .class_id = "com.apple.HIBevelButton",
    .features = F_FOCUS | F_DATA | F_CALC_BEST | F_RADIO,
    .sizes = SIZE_NORMAL | SIZE_SMALL | SIZE_AUTO,
    .has_text = 1,
    .init = bevel_init,
    .classic = bevel_classic,
    .dispose = bevel_dispose,
    .draw = bevel_draw,
    .hit = bevel_hit,
    .part_rect = bevel_part,
    .data = bevel_data_tag,
    .handle = bevel_handle,
};

struct round_data {
    uint8_t content[10];
};

static void round_init(struct hiobject *v) { cvw(v)->kd = calloc(1, sizeof(struct round_data)); }

static void round_dispose(struct hiobject *v)
{
    struct round_data *d = kd(v);
    if (d) ctl_content_release(d->content);
    free_kd(v);
}

static CGRect round_rect(struct hiobject *v)
{
    CGRect b = ctl_bounds(v);
    double d = ctl_size_of(v) == kControlRoundButtonLargeSize ? 25 : 20;
    return CGRectMake(b.origin.x + (b.size.width - d) / 2, b.origin.y + (b.size.height - d) / 2, d, d);
}

static void round_draw(struct hiobject *v, CGContextRef cg, int16_t part)
{
    (void)part;
    struct round_data *d = kd(v);
    CGRect r = round_rect(v), label = r;
    ctl_draw_button(v, cg, r, ctl_size_of(v) == kControlRoundButtonLargeSize ? kThemeRoundButtonLarge : kThemeRoundButton, 0,
                    kThemeAdornmentNone, NULL, kThemeSystemFont, &label);
    draw_content(v, cg, d->content, label, 1, kTransformNone);
}

static int16_t round_hit(struct hiobject *v, CGPoint p) { return CGRectContainsPoint(round_rect(v), p) ? kControlButtonPart : 0; }

static int round_part(struct hiobject *v, int16_t part, CGRect *r)
{
    if (part != kControlButtonPart) return 0;
    *r = round_rect(v);
    return 1;
}

static int32_t round_data_tag(struct hiobject *v, struct ctl_data_req *r)
{
    struct round_data *d = kd(v);
    if (r->tag != kControlRoundButtonContentTag) return eventNotHandledErr;
    int32_t status = ctl_data_content(r, d->content, 0);
    if (!r->get && status == noErr) ctl_changed(v, 0);
    return status;
}

static const struct ctl_kind round_kind = {
    .code = kControlKindRoundButton,
    .class_id = "com.apple.HIRoundButton",
    .features = F_FOCUS | F_DATA,
    .sizes = SIZE_NORMAL | SIZE_LARGE,
    .init = round_init,
    .dispose = round_dispose,
    .draw = round_draw,
    .hit = round_hit,
    .part_rect = round_part,
    .data = round_data_tag,
};

static int is_radio(struct hiobject *v)
{
    struct cview *cv = ctl_view(v);
    return cv && (cv->features & F_RADIO);
}

static void rgrp_init(struct hiobject *v) { cvw(v)->minimum = -1; }

static void rgrp_subviews(struct hiobject *v)
{
    struct cview *cv = cvw(v);
    int n = cv->nsubviews, added = n > cv->maximum;
    cv->maximum = n;
    if (added && is_radio(cv->subviews[n - 1])) {
        struct hiobject *sub = cv->subviews[n - 1];
        if (cv->value == 0) {
            cv->value = n;
            ctl_set_value(sub, 1);
        } else {
            ctl_set_value(sub, 0);
        }
    } else if (!added) {
        int on = 0;
        for (int k = 0; k < n && !on; ++k)
            if (is_radio(cv->subviews[k]) && cvw(cv->subviews[k])->value == 1) on = k + 1;
        cv->value = on;
    }
}

static void rgrp_changed(struct hiobject *v, int what)
{
    struct cview *cv = cvw(v);
    if (what == CHANGE_SUBVIEWS) {
        rgrp_subviews(v);
        return;
    }
    if (what != CHANGE_VALUE && what != CHANGE_RANGE) return;
    int32_t value = cv->value;
    for (int k = 0; k < cv->nsubviews; ++k) {
        struct hiobject *sub = cv->subviews[k];
        if (is_radio(sub)) ctl_set_value(sub, k + 1 == value ? 1 : 0);
        cv = cvw(v);
        if (!cv) return;
    }
}

void ctl_radio_changed(struct hiobject *v)
{
    struct cview *cv = cvw(v);
    struct hiobject *group = cv ? cv->superview : NULL;
    if (!is_radio(v) || !group || !ctl_is_kind(group, kControlKindRadioGroup)) return;
    struct cview *gc = cvw(group);
    int index = 0;
    for (int k = 0; k < gc->nsubviews; ++k)
        if (gc->subviews[k] == v) index = k + 1;
    if (index && cv->value == 1 && gc->value != index) ctl_set_value(group, index);
    else if (index && cv->value == 0 && gc->value == index) ctl_set_value(group, 0);
}

static int16_t rgrp_hit(struct hiobject *v, CGPoint p) { return whole(v, p, kControlNoPart); }

static const struct ctl_kind rgrp_kind = {
    .code = kControlKindRadioGroup,
    .class_id = "com.apple.HIRadioGroup",
    .features = F_FOCUS | F_DATA | F_EMBED,
    .init = rgrp_init,
    .hit = rgrp_hit,
    .focus = no_focus,
    .changed = rgrp_changed,
};

struct slider_data {
    int16_t orientation;
    uint32_t ticks;
    CGRect drag_thumb;
};

static struct slider_data *slider_of(struct hiobject *v) { return kd(v); }

static void slider_init(struct hiobject *v)
{
    cvw(v)->kd = calloc(1, sizeof(struct slider_data));
    cvw(v)->features |= F_GHOST;
}

static void slider_live(struct hiobject *v, int live)
{
    struct cview *cv = cvw(v);
    if (live) {
        cv->features |= F_LIVE;
        cv->features &= ~(uint32_t)F_GHOST;
    } else {
        cv->features |= F_GHOST;
        cv->features &= ~(uint32_t)F_LIVE;
    }
}

static void slider_classic(struct hiobject *v, int16_t variant)
{
    struct slider_data *d = slider_of(v);
    slider_live(v, variant & 1);
    d->orientation = (variant & 8) ? kControlSliderDoesNotPoint : (variant & 4) ? kControlSliderPointsUpOrLeft
                                                                                 : kControlSliderPointsDownOrRight;
}

struct slider_geometry {
    int vertical;
    CGRect track, thumb;
};

static HIThemeTrackDrawInfo slider_info(struct hiobject *v, int32_t value)
{
    struct cview *cv = cvw(v);
    HIThemeTrackDrawInfo info;
    memset(&info, 0, sizeof(info));
    int16_t size = ctl_size_of(v), orientation = slider_of(v)->orientation;
    info.kind = size == kControlSizeSmall ? kThemeSmallSlider : size == kControlSizeMini ? kThemeMiniSlider : kThemeMediumSlider;
    info.bounds = ctl_bounds(v);
    info.min = cv->minimum;
    info.max = cv->maximum > cv->minimum ? cv->maximum : cv->minimum;
    info.value = value;
    info.attributes = kThemeTrackShowThumb |
                      (info.bounds.size.height > info.bounds.size.width ? kThemeTrackRightToLeft : kThemeTrackHorizontal);
    info.enableState = !ctl_eff_enabled(v) ? kThemeTrackDisabled : !ctl_eff_active(v) ? kThemeTrackInactive : kThemeTrackActive;
    info.trackInfo.slider.thumbDir = orientation == kControlSliderPointsUpOrLeft ? kThemeThumbUpward
                                   : orientation == kControlSliderDoesNotPoint   ? kThemeThumbPlain
                                                                                 : kThemeThumbDownward;
    info.trackInfo.slider.pressState = cv->hilite == kControlIndicatorPart ? kThemeThumbPressed : 0;
    return info;
}

static CGRect slider_thumb(struct hiobject *v, int32_t value)
{
    HIThemeTrackDrawInfo info = slider_info(v, value);
    HIShapeRef shape = NULL;
    CGRect r = CGRectZero;
    if (HIThemeGetTrackThumbShape(&info, &shape) == noErr && shape) HIShapeGetBounds(shape, &r);
    if (shape) CFRelease(shape);
    return r;
}

static struct slider_geometry slider_layout(struct hiobject *v, int32_t value)
{
    struct slider_geometry g;
    g.track = ctl_bounds(v);
    g.vertical = g.track.size.height > g.track.size.width;
    g.thumb = slider_thumb(v, value);
    return g;
}

static int slider_part(struct hiobject *v, int16_t part, CGRect *r)
{
    if (part != kControlIndicatorPart) return 0;
    *r = slider_thumb(v, cvw(v)->value);
    return 1;
}

static int16_t slider_hit(struct hiobject *v, CGPoint p)
{
    HIThemeTrackDrawInfo info = slider_info(v, cvw(v)->value);
    ControlPartCode part = 0;
    return HIThemeHitTestTrack(&info, &p, &part) ? part : 0;
}

static void slider_draw(struct hiobject *v, CGContextRef cg, int16_t part)
{
    (void)part;
    struct slider_data *d = slider_of(v);
    HIThemeTrackDrawInfo info = slider_info(v, cvw(v)->value);
    HIThemeDrawTrack(&info, NULL, cg, kHIThemeOrientationNormal);
    if (d->ticks && d->orientation != kControlSliderDoesNotPoint)
        HIThemeDrawTrackTickMarks(&info, d->ticks, cg, kHIThemeOrientationNormal);
}

static int32_t slider_value_at(struct hiobject *v, CGRect thumb)
{
    struct cview *cv = cvw(v);
    CGRect low = slider_thumb(v, cv->minimum), high = slider_thumb(v, cv->maximum);
    int vertical = cv->frame.size.height > cv->frame.size.width;
    double travel = vertical ? high.origin.y - low.origin.y : high.origin.x - low.origin.x;
    double offset = vertical ? thumb.origin.y - low.origin.y : thumb.origin.x - low.origin.x;
    if (travel == 0) return cv->minimum;
    return (int32_t)lround(cv->minimum + ((double)cv->maximum - cv->minimum) * offset / travel);
}

static int32_t slider_handle(struct hiobject *v, uint32_t event, uint32_t kind)
{
    struct cview *cv = cvw(v);
    if (carbon_event_class(event) != kEventClassControl) return eventNotHandledErr;
    switch (kind) {
    case kEventControlTrack: {
        float f[2];
        uint32_t action = 0;
        if (!carbon_event_get_param(event, kEventParamMouseLocation, typeHIPoint, 8, f)) return eventNotHandledErr;
        carbon_event_get_param(event, kEventParamControlAction, typeControlActionUPP, 4, &action);
        CGPoint p = ctl_event_to_local(v, CGPointMake(f[0], f[1]));
        struct slider_geometry g = slider_layout(v, cv->value);
        int32_t before = cv->value;
        if (!CGRectContainsPoint(g.thumb, p)) {
            CGRect thumb = g.thumb;
            if (g.vertical) thumb.origin.y = p.y - thumb.size.height / 2;
            else thumb.origin.x = p.x - thumb.size.width / 2;
            ctl_set_value(v, slider_value_at(v, thumb));
            if (cv->features & F_LIVE) ctl_call_action(v, action == (uint32_t)-1 ? cv->action : action, kControlIndicatorPart);
        }
        if (ctl_view(v)) ctl_track_indicator(v, CGPointMake(f[0], f[1]), action == (uint32_t)-1 ? cv->action : action);
        int16_t part = ctl_view(v) && cv->value != before ? kControlIndicatorPart : 0;
        set_part_param(event, part);
        return noErr;
    }
    case kEventControlGetIndicatorDragConstraint: {
        struct slider_geometry g = slider_layout(v, cv->value);
        slider_of(v)->drag_thumb = g.thumb;
        return ctl_track_constraint(v, event, g.track, g.thumb, g.vertical);
    }
    case kEventControlIndicatorMoved:
    case kEventControlGhostingFinished: {
        int16_t q[2] = {0, 0};
        carbon_event_get_param(event, kEventParamControlIndicatorOffset, typeQDPoint, 4, q);
        ctl_set_value(v, slider_value_at(v, CGRectOffset(slider_of(v)->drag_thumb, q[1], q[0])));
        return noErr;
    }
    case kEventControlGetOptimalBounds: {
        int vertical = cv->frame.size.height > cv->frame.size.width;
        double t = slider_of(v)->ticks ? 25 : 18;
        return optimal(event, cv->frame, vertical ? t : 0, vertical ? 0 : t, 0);
    }
    default: return eventNotHandledErr;
    }
}

static const struct ctl_kind slider_kind = {
    .code = kControlKindSlider,
    .class_id = "com.apple.HISlider",
    .features = F_FOCUS | F_DATA,
    .sizes = SIZE_NORMAL | SIZE_SMALL | SIZE_MINI | SIZE_AUTO,
    .indicator = kControlIndicatorPart,
    .init = slider_init,
    .classic = slider_classic,
    .dispose = free_kd,
    .draw = slider_draw,
    .hit = slider_hit,
    .part_rect = slider_part,
    .handle = slider_handle,
};

struct arrows_data {
    int32_t increment;
};

static void larr_init(struct hiobject *v)
{
    struct arrows_data *d = calloc(1, sizeof(*d));
    d->increment = 1;
    cvw(v)->kd = d;
}

static int larr_part(struct hiobject *v, int16_t part, CGRect *r)
{
    CGRect b = ctl_bounds(v);
    double half = floor(b.size.height / 2) + 1;
    if (part == kControlUpButtonPart) *r = CGRectMake(b.origin.x, b.origin.y, b.size.width, half);
    else if (part == kControlDownButtonPart) *r = CGRectMake(b.origin.x, b.origin.y + half, b.size.width, b.size.height - half);
    else return 0;
    return 1;
}

static int16_t larr_hit(struct hiobject *v, CGPoint p)
{
    CGRect r;
    if (larr_part(v, kControlUpButtonPart, &r) && CGRectContainsPoint(r, p)) return kControlUpButtonPart;
    if (larr_part(v, kControlDownButtonPart, &r) && CGRectContainsPoint(r, p)) return kControlDownButtonPart;
    return 0;
}

static void larr_draw(struct hiobject *v, CGContextRef cg, int16_t part)
{
    (void)part;
    struct cview *cv = cvw(v);
    HIThemeButtonDrawInfo info;
    memset(&info, 0, sizeof(info));
    info.state = ctl_theme_state(v);
    if (info.state == kThemeStatePressed) info.state = kThemeStateActive;
    if (cv->hilite == kControlUpButtonPart) info.state = kThemeStatePressedUp;
    if (cv->hilite == kControlDownButtonPart) info.state = kThemeStatePressedDown;
    int16_t size = ctl_size_of(v);
    info.kind = size == kControlSizeSmall ? kThemeIncDecButtonSmall : size == kControlSizeMini ? kThemeIncDecButtonMini
                                                                                               : kThemeIncDecButton;
    CGRect b = ctl_bounds(v), label;
    HIThemeDrawButton(&b, &info, cg, kHIThemeOrientationNormal, &label);
}

static int32_t larr_data(struct hiobject *v, struct ctl_data_req *r)
{
    if (r->tag != kControlLittleArrowsIncrementValueTag) return eventNotHandledErr;
    return ctl_data_s32(r, &((struct arrows_data *)kd(v))->increment);
}

static int32_t larr_handle(struct hiobject *v, uint32_t event, uint32_t kind)
{
    if (carbon_event_class(event) != kEventClassControl) return eventNotHandledErr;
    if (kind == kEventControlGetActionProcPart) {
        static const int16_t parts[] = {kControlUpButtonPart, kControlDownButtonPart};
        return repeating_parts(event, parts, 2);
    }
    if (kind == kEventControlGetOptimalBounds) return optimal(event, cvw(v)->frame, 13, 23, 0);
    return eventNotHandledErr;
}

static const struct ctl_kind larr_kind = {
    .code = kControlKindLittleArrows,
    .class_id = "com.apple.HILittleArrows",
    .features = F_FOCUS | F_DATA | F_INVERTS_UPDOWN,
    .sizes = SIZE_NORMAL | SIZE_SMALL | SIZE_MINI | SIZE_AUTO,
    .init = larr_init,
    .dispose = free_kd,
    .draw = larr_draw,
    .hit = larr_hit,
    .data = larr_data,
    .handle = larr_handle,
};

struct progress_data {
    int indeterminate;
    int animating;
    uint32_t phase;
    CFRunLoopTimerRef timer;
};

static struct progress_data *progress_of(struct hiobject *v) { return kd(v); }

static void progress_tick(CFRunLoopTimerRef t, void *info)
{
    (void)t;
    struct hiobject *v = info;
    struct cview *cv = v->destroyed ? NULL : v->family;
    if (!cv || !cv->kd) return;
    struct progress_data *d = cv->kd;
    ++d->phase;
    if (ctl_drawable(v)) ctl_changed(v, 0);
}

static void progress_timer(struct hiobject *v)
{
    struct progress_data *d = progress_of(v);
    struct cview *cv = cvw(v);
    int want = d->animating && (cv->kind->code == kControlKindChasingArrows || d->indeterminate);
    if (want && !d->timer) d->timer = animation_timer(v, 1.0 / 30, progress_tick);
    if (!want) stop_timer(&d->timer);
}

static void progress_init(struct hiobject *v)
{
    struct progress_data *d = calloc(1, sizeof(*d));
    d->animating = 1;
    cvw(v)->kd = d;
    progress_timer(v);
}

static void progress_dispose(struct hiobject *v)
{
    struct progress_data *d = kd(v);
    if (d) stop_timer(&d->timer);
    free_kd(v);
}

static void progress_draw(struct hiobject *v, CGContextRef cg, int16_t part)
{
    (void)part;
    struct cview *cv = cvw(v);
    struct progress_data *d = progress_of(v);
    CGRect b = ctl_bounds(v);
    if (cv->kind->code == kControlKindChasingArrows) {
        HIThemeChasingArrowsDrawInfo info = {0, ctl_theme_state(v), d->phase % 8};
        HIThemeDrawChasingArrows(&b, &info, cg, kHIThemeOrientationNormal);
        return;
    }
    HIThemeTrackDrawInfo info;
    memset(&info, 0, sizeof(info));
    int large = ctl_size_of(v) == kControlSizeLarge;
    if (cv->kind->code == kControlKindRelevanceBar) info.kind = kThemeRelevanceBar;
    else if (d->indeterminate) info.kind = large ? kThemeLargeIndeterminateBar : kThemeMediumIndeterminateBar;
    else info.kind = large ? kThemeLargeProgressBar : kThemeMediumProgressBar;
    info.bounds = b;
    info.min = cv->minimum;
    info.max = cv->maximum > cv->minimum ? cv->maximum : cv->minimum;
    info.value = cv->value;
    info.attributes = b.size.height > b.size.width ? 0 : kThemeTrackHorizontal;
    info.enableState = !ctl_eff_enabled(v) ? kThemeTrackDisabled : !ctl_eff_active(v) ? kThemeTrackInactive : kThemeTrackActive;
    info.trackInfo.progress.phase = (UInt8)d->phase;
    HIThemeDrawTrack(&info, NULL, cg, kHIThemeOrientationNormal);
}

static int32_t progress_data_tag(struct hiobject *v, struct ctl_data_req *r)
{
    struct progress_data *d = progress_of(v);
    int32_t status;
    if (r->tag == kControlProgressBarIndeterminateTag && cvw(v)->kind->code == kControlKindProgressBar)
        status = ctl_data_bool(r, &d->indeterminate);
    else if (r->tag == kControlProgressBarAnimatingTag && cvw(v)->kind->code != kControlKindRelevanceBar)
        status = ctl_data_bool(r, &d->animating);
    else return eventNotHandledErr;
    if (!r->get && status == noErr) {
        progress_timer(v);
        ctl_changed(v, 0);
    }
    return status;
}

static const struct ctl_kind progress_kind = {
    .code = kControlKindProgressBar,
    .class_id = "com.apple.HIProgressBar",
    .features = F_DATA,
    .sizes = SIZE_NORMAL | SIZE_LARGE,
    .init = progress_init,
    .dispose = progress_dispose,
    .draw = progress_draw,
    .data = progress_data_tag,
    .focus = no_focus,
};

static const struct ctl_kind relevance_kind = {
    .code = kControlKindRelevanceBar,
    .class_id = "com.apple.HIRelevanceBar",
    .features = F_DATA,
    .init = progress_init,
    .dispose = progress_dispose,
    .draw = progress_draw,
    .data = progress_data_tag,
    .focus = no_focus,
};

static const struct ctl_kind chasing_kind = {
    .code = kControlKindChasingArrows,
    .class_id = "com.apple.HIChasingArrows",
    .features = F_DATA | F_IDLE_TIMER,
    .sizes = SIZE_NORMAL | SIZE_SMALL | SIZE_MINI,
    .init = progress_init,
    .dispose = progress_dispose,
    .draw = progress_draw,
    .data = progress_data_tag,
    .focus = no_focus,
};

struct tab {
    CFStringRef name;
    int enabled;
    int16_t icon_suite;
    uint8_t content[10];
    uint8_t font[24];
    int has_font;
};

struct tabs_data {
    int16_t direction;
    int n;
    struct tab *tabs;
};

static struct tabs_data *tabs_of(struct hiobject *v) { return kd(v); }

static void tabs_resize(struct hiobject *v, int n)
{
    struct tabs_data *d = tabs_of(v);
    if (n < 0) n = 0;
    for (int k = n; k < d->n; ++k) {
        if (d->tabs[k].name) CFRelease(d->tabs[k].name);
        ctl_content_release(d->tabs[k].content);
    }
    d->tabs = realloc(d->tabs, (size_t)(n ? n : 1) * sizeof(*d->tabs));
    for (int k = d->n; k < n; ++k) {
        memset(&d->tabs[k], 0, sizeof(d->tabs[k]));
        d->tabs[k].enabled = 1;
    }
    d->n = n;
}

static void tabs_init(struct hiobject *v) { cvw(v)->kd = calloc(1, sizeof(struct tabs_data)); }

static void tabs_dispose(struct hiobject *v)
{
    if (kd(v)) {
        tabs_resize(v, 0);
        free(tabs_of(v)->tabs);
    }
    free_kd(v);
}

static void tabs_set_count(struct hiobject *v, int n)
{
    tabs_resize(v, n);
    if (n > 0) ctl_set_range(v, 1, 1, n);
    else ctl_set_range(v, 0, 0, 0);
}

static void tabs_classic(struct hiobject *v, int16_t variant)
{
    struct cview *cv = cvw(v);
    struct tabs_data *d = tabs_of(v);
    d->direction = (int16_t)((variant >> 1) & 3);
    ctl_set_size(v, (variant & 1) ? kControlTabSizeSmall : kControlTabSizeLarge);
    int16_t id = (int16_t)cv->value;
    cv->value = cv->minimum = cv->maximum = 0;
    uint32_t h = id ? carbon_get_resource('tab#', id) : 0;
    uint32_t p = h ? gr32(h) : 0;
    if (!p || (int16_t)gr16(p) != 0) {
        tabs_set_count(v, 0);
        return;
    }
    int n = (int16_t)gr16(p + 2);
    uint32_t size = s32_handle_size(h), at = 4;
    tabs_resize(v, n > 0 ? n : 0);
    for (int k = 0; k < n && at + 3 <= size; ++k) {
        d->tabs[k].icon_suite = (int16_t)gr16(p + at);
        uint8_t len = gr8(p + at + 2);
        if (at + 3 + len > size) break;
        d->tabs[k].name = ctl_mac_roman(g2h(p + at + 3), len);
        at += 3 + len + 6;
    }
    tabs_set_count(v, n > 0 ? n : 0);
}

static double tab_height(struct hiobject *v)
{
    int16_t size = ctl_size_of(v);
    return size == kControlTabSizeSmall ? 18 : size == kControlTabSizeMini ? 15 : 22;
}

static int vertical_tabs(struct tabs_data *d) { return d->direction == kControlTabDirectionEast || d->direction == kControlTabDirectionWest; }

static CGRect tab_rect(struct hiobject *v, int index)
{
    struct tabs_data *d = tabs_of(v);
    CGRect b = ctl_bounds(v);
    double h = tab_height(v);
    int font = ctl_text_font_id(v, ctl_size_of(v) == kControlTabSizeSmall ? kThemeSmallSystemFont : kThemeSystemFont);
    double widths[64], total = 0;
    int n = d->n > 64 ? 64 : d->n;
    for (int k = 0; k < n; ++k) {
        double w = 0, th = 0, base = 0;
        if (d->tabs[k].name) ctl_text_size(d->tabs[k].name, font, 0, &w, &th, &base);
        widths[k] = fmax(ceil(w) + 20, 30);
        total += widths[k];
    }
    double along = vertical_tabs(d) ? b.size.height : b.size.width;
    double start = fmax(0, (along - total) / 2), at = start;
    for (int k = 0; k < index - 1 && k < n; ++k) at += widths[k];
    double w = index >= 1 && index <= n ? widths[index - 1] : 0;
    switch (d->direction) {
    case kControlTabDirectionSouth: return CGRectMake(b.origin.x + at, CGRectGetMaxY(b) - h, w, h);
    case kControlTabDirectionEast: return CGRectMake(CGRectGetMaxX(b) - h, b.origin.y + at, h, w);
    case kControlTabDirectionWest: return CGRectMake(b.origin.x, b.origin.y + at, h, w);
    default: return CGRectMake(b.origin.x + at, b.origin.y, w, h);
    }
}

static CGRect tab_pane(struct hiobject *v)
{
    struct tabs_data *d = tabs_of(v);
    CGRect b = ctl_bounds(v);
    double half = floor(tab_height(v) / 2);
    switch (d->direction) {
    case kControlTabDirectionSouth: return CGRectMake(b.origin.x, b.origin.y, b.size.width, b.size.height - half);
    case kControlTabDirectionEast: return CGRectMake(b.origin.x, b.origin.y, b.size.width - half, b.size.height);
    case kControlTabDirectionWest: return CGRectMake(b.origin.x + half, b.origin.y, b.size.width - half, b.size.height);
    default: return CGRectMake(b.origin.x, b.origin.y + half, b.size.width, b.size.height - half);
    }
}

static CGRect tab_content(struct hiobject *v)
{
    struct tabs_data *d = tabs_of(v);
    CGRect p = tab_pane(v);
    double half = ceil(tab_height(v) / 2);
    CGRect c = p;
    switch (d->direction) {
    case kControlTabDirectionSouth: c.size.height -= half; break;
    case kControlTabDirectionEast: c.size.width -= half; break;
    case kControlTabDirectionWest:
        c.origin.x += half;
        c.size.width -= half;
        break;
    default:
        c.origin.y += half;
        c.size.height -= half;
        break;
    }
    c = CGRectInset(c, 6, 6);
    return c.size.width > 0 && c.size.height > 0 ? c : CGRectZero;
}

static int tabs_part(struct hiobject *v, int16_t part, CGRect *r)
{
    struct tabs_data *d = tabs_of(v);
    if (part < 1 || part > d->n) return 0;
    *r = tab_rect(v, part);
    return 1;
}

static int16_t tabs_hit(struct hiobject *v, CGPoint p)
{
    struct tabs_data *d = tabs_of(v);
    for (int k = 1; k <= d->n; ++k)
        if (d->tabs[k - 1].enabled && CGRectContainsPoint(tab_rect(v, k), p)) return (int16_t)k;
    return 0;
}

static void tabs_draw(struct hiobject *v, CGContextRef cg, int16_t part)
{
    (void)part;
    struct cview *cv = cvw(v);
    struct tabs_data *d = tabs_of(v);
    static const ThemeTabDirection directions[4] = {kThemeTabNorth, kThemeTabSouth, kThemeTabEast, kThemeTabWest};
    ThemeTabDirection direction = directions[d->direction & 3];
    int16_t size = ctl_size_of(v);
    HIThemeTabSize tab_size = size == kControlTabSizeSmall ? kHIThemeTabSizeSmall : size == kControlTabSizeMini ? kHIThemeTabSizeMini
                                                                                                                : kHIThemeTabSizeNormal;
    CGRect pane = tab_pane(v);
    HIThemeTabPaneDrawInfo pinfo;
    memset(&pinfo, 0, sizeof(pinfo));
    pinfo.version = 1;
    pinfo.state = ctl_theme_state(v) == kThemeStatePressed ? kThemeStateActive : ctl_theme_state(v);
    pinfo.direction = direction;
    pinfo.size = tab_size;
    pinfo.kind = kHIThemeTabKindNormal;
    pinfo.adornment = kHIThemeTabPaneAdornmentNormal;
    CGContextSaveGState(cg);
    if (d->n > 0) {
        CGRect tabs = CGRectNull;
        for (int k = 1; k <= d->n; ++k) tabs = CGRectUnion(tabs, tab_rect(v, k));
        CGContextAddRect(cg, ctl_bounds(v));
        CGContextAddRect(cg, CGRectIntersection(CGRectInset(tabs, 1, 1), ctl_bounds(v)));
        CGContextEOClip(cg);
    }
    HIThemeDrawTabPane(&pane, &pinfo, cg, kHIThemeOrientationNormal);
    CGContextRestoreGState(cg);
    int font = ctl_text_font_id(v, size == kControlTabSizeSmall ? kThemeSmallSystemFont : kThemeSystemFont);
    for (int k = 1; k <= d->n; ++k) {
        HIThemeTabDrawInfo info;
        memset(&info, 0, sizeof(info));
        info.version = 1;
        int front = cv->value == k, pressed = cv->hilite == k, enabled = d->tabs[k - 1].enabled && ctl_eff_enabled(v);
        int active = ctl_eff_active(v) && ctl_window_active(v);
        info.style = !enabled ? (front ? kThemeTabFrontUnavailable : kThemeTabNonFrontUnavailable)
                   : !active  ? (front ? kThemeTabFrontInactive : kThemeTabNonFrontInactive)
                   : pressed  ? (front ? kThemeTabFront : kThemeTabNonFrontPressed)
                              : (front ? kThemeTabFront : kThemeTabNonFront);
        info.direction = direction;
        info.size = tab_size;
        info.adornment = kHIThemeTabAdornmentNone;
        info.kind = kHIThemeTabKindNormal;
        info.position = d->n == 1 ? kHIThemeTabPositionOnly : k == 1 ? kHIThemeTabPositionFirst : k == d->n ? kHIThemeTabPositionLast
                                                                                                             : kHIThemeTabPositionMiddle;
        CGRect r = tab_rect(v, k), label = r;
        HIThemeDrawTab(&r, &info, cg, kHIThemeOrientationNormal, &label);
        if (label.size.width <= 0) label = r;
        ctl_draw_text(v, cg, d->tabs[k - 1].name, label, kHIThemeTextHorizontalFlushCenter, kHIThemeTextVerticalFlushCenter, font, 1);
    }
}

static int32_t tabs_data_tag(struct hiobject *v, struct ctl_data_req *r)
{
    struct tabs_data *d = tabs_of(v);
    if (r->tag == kControlTabContentRectTag) {
        if (!r->get) return errDataNotSupported;
        int16_t q[4];
        CGRect c = tab_content(v);
        if (ctl_noncomp_space(v)) c = CGRectOffset(c, cvw(v)->frame.origin.x, cvw(v)->frame.origin.y);
        ctl_rect_to_qd(c, q);
        return ctl_data_fixed(r, q, 8);
    }
    int per_tab = r->tag == kControlTabEnabledFlagTag || r->tag == kControlTabInfoTag || r->tag == kControlTabImageContentTag ||
                  (r->tag == kControlTabFontStyleTag && r->part >= 1);
    if (!per_tab) return eventNotHandledErr;
    if (r->part < 1 || r->part > d->n) return errDataNotSupported;
    struct tab *t = &d->tabs[r->part - 1];
    int32_t status;
    switch (r->tag) {
    case kControlTabEnabledFlagTag: status = ctl_data_bool(r, &t->enabled); break;
    case kControlTabFontStyleTag:
        status = ctl_data_fixed(r, t->font, 24);
        if (!r->get && status == noErr) t->has_font = 1;
        break;
    case kControlTabImageContentTag: status = ctl_data_content(r, t->content, 1); break;
    default: {
        if (!r->buffer || r->size < 2) return errDataSizeMismatch;
        int16_t version = (int16_t)gr16(r->buffer);
        if (version != kControlTabInfoVersionZero && version != kControlTabInfoVersionOne) return controlInvalidDataVersionErr;
        int32_t want = version == kControlTabInfoVersionOne ? 8 : 260;
        if (r->size != want) return errDataSizeMismatch;
        r->actual = want;
        if (r->get) {
            gw16(r->buffer + 2, (uint16_t)t->icon_suite);
            if (version == kControlTabInfoVersionOne) {
                if (t->name) CFRetain(t->name);
                gw32(r->buffer + 4, t->name ? s32_cf_to_guest(t->name) : 0);
            } else {
                uint8_t p[256];
                ctl_pstring(t->name, p);
                memcpy(g2h(r->buffer + 4), p, 256);
            }
            return noErr;
        }
        t->icon_suite = (int16_t)gr16(r->buffer + 2);
        CFStringRef name = NULL;
        if (version == kControlTabInfoVersionOne) {
            CFTypeRef s = s32_cf_from_guest(gr32(r->buffer + 4));
            if (s && CFGetTypeID(s) == CFStringGetTypeID()) name = CFStringCreateCopy(NULL, s);
        } else {
            name = ctl_mac_roman(g2h(r->buffer + 5), gr8(r->buffer + 4));
        }
        if (t->name) CFRelease(t->name);
        t->name = name;
        status = noErr;
        break;
    }
    }
    if (!r->get && status == noErr) ctl_changed(v, 0);
    return status;
}

static void tabs_changed(struct hiobject *v, int what)
{
    struct cview *cv = cvw(v);
    struct tabs_data *d = tabs_of(v);
    if (what == CHANGE_RANGE && cv->maximum != d->n && cv->maximum >= 0) tabs_resize(v, cv->maximum);
}

static int32_t tabs_handle(struct hiobject *v, uint32_t event, uint32_t kind)
{
    if (carbon_event_class(event) != kEventClassControl) return eventNotHandledErr;
    if (kind == kEventControlGetAutoToggleValue) {
        int16_t part = 0;
        get_part_param(event, &part);
        int32_t value = part > 0 ? part : cvw(v)->value;
        carbon_event_set_param(event, kEventParamControlValue, typeSInt32, 4, &value);
        return noErr;
    }
    return eventNotHandledErr;
}

static const struct ctl_kind tabs_kind = {
    .code = kControlKindTabs,
    .class_id = "com.apple.HITabbedView",
    .features = F_FOCUS | F_DATA | F_EMBED | F_SPECIAL_BG | F_AUTO_TOGGLE | F_CALC_BEST,
    .sizes = SIZE_NORMAL | SIZE_SMALL | SIZE_MINI | SIZE_LARGE,
    .has_text = 1,
    .init = tabs_init,
    .classic = tabs_classic,
    .dispose = tabs_dispose,
    .draw = tabs_draw,
    .hit = tabs_hit,
    .part_rect = tabs_part,
    .data = tabs_data_tag,
    .changed = tabs_changed,
    .handle = tabs_handle,
};

struct triangle_data {
    int16_t orientation;
    int displays_title;
    int32_t current;
    int16_t last;
};

static struct triangle_data *triangle_of(struct hiobject *v) { return kd(v); }

static void tri_init(struct hiobject *v)
{
    struct triangle_data *d = calloc(1, sizeof(*d));
    d->displays_title = 1;
    cvw(v)->kd = d;
}

static void tri_classic(struct hiobject *v, int16_t variant)
{
    struct cview *cv = cvw(v);
    struct triangle_data *d = triangle_of(v);
    d->orientation = (variant & 1) ? kControlDisclosureTrianglePointLeft : kControlDisclosureTrianglePointDefault;
    if (variant & 2) cv->features |= F_AUTO_TOGGLE;
    d->current = d->last = (int16_t)cv->value;
}

static void tri_draw(struct hiobject *v, CGContextRef cg, int16_t part)
{
    (void)part;
    struct cview *cv = cvw(v);
    struct triangle_data *d = triangle_of(v);
    CGRect b = ctl_bounds(v);
    double side = fmin(b.size.height, 16);
    int left = d->orientation == kControlDisclosureTrianglePointLeft;
    CGRect tri = left ? CGRectMake(CGRectGetMaxX(b) - side, b.origin.y, side, side) : CGRectMake(b.origin.x, b.origin.y, side, side);
    HIThemeButtonDrawInfo info;
    memset(&info, 0, sizeof(info));
    info.state = ctl_theme_state(v);
    info.kind = kThemeDisclosureButton;
    info.value = cv->value ? kThemeDisclosureDown : left ? kThemeDisclosureLeft : kThemeDisclosureRight;
    CGRect label;
    HIThemeDrawButton(&tri, &info, cg, kHIThemeOrientationNormal, &label);
    if (d->displays_title && cv->title) {
        CGRect text = left ? CGRectMake(b.origin.x, b.origin.y, b.size.width - side - 2, b.size.height)
                           : CGRectMake(b.origin.x + side + 2, b.origin.y, b.size.width - side - 2, b.size.height);
        ctl_draw_text(v, cg, cv->title, text, left ? kHIThemeTextHorizontalFlushRight : kHIThemeTextHorizontalFlushLeft,
                      kHIThemeTextVerticalFlushCenter, ctl_text_font_id(v, kThemeSystemFont), 1);
    }
}

static int16_t tri_hit(struct hiobject *v, CGPoint p) { return whole(v, p, kControlTrianglePart); }
static int tri_part(struct hiobject *v, int16_t part, CGRect *r) { return whole_rect(v, part, kControlTrianglePart, r); }

static void tri_changed(struct hiobject *v, int what)
{
    struct triangle_data *d = triangle_of(v);
    struct cview *cv = cvw(v);
    if (what != CHANGE_VALUE || cv->value == d->current) return;
    d->last = (int16_t)cv->value;
    d->current = cv->value;
}

static int32_t tri_data(struct hiobject *v, struct ctl_data_req *r)
{
    if (r->tag != kControlTriangleLastValueTag) return eventNotHandledErr;
    return ctl_data_s16(r, &triangle_of(v)->last);
}

static const struct ctl_kind triangle_kind = {
    .code = kControlKindDisclosureTriangle,
    .class_id = "com.apple.HIDisclosureTriangle",
    .features = F_FOCUS | F_DATA | F_CALC_BEST,
    .has_text = 1,
    .init = tri_init,
    .classic = tri_classic,
    .dispose = free_kd,
    .draw = tri_draw,
    .hit = tri_hit,
    .part_rect = tri_part,
    .data = tri_data,
    .changed = tri_changed,
};

static CGRect disb_rect(struct hiobject *v)
{
    CGRect b = ctl_bounds(v);
    double h = fmin(b.size.height, 21);
    return CGRectMake(b.origin.x, b.origin.y + (b.size.height - h) / 2, b.size.width, h);
}

static void disb_draw(struct hiobject *v, CGContextRef cg, int16_t part)
{
    (void)part;
    struct cview *cv = cvw(v);
    CGRect r = disb_rect(v), label = r;
    ctl_draw_button(v, cg, r, kThemeRoundedBevelButton, 0, kThemeAdornmentNone, NULL, kThemeSystemFont, &label);
    CGRect glyph = CGRectMake(r.origin.x + (r.size.width - 7) / 2, r.origin.y + (r.size.height - 7) / 2, 7, 7);
    popup_arrow(cg, glyph, cv->value ? kThemeArrowUp : kThemeArrowDown, 1, ctl_theme_state(v));
}

static int16_t disb_hit(struct hiobject *v, CGPoint p) { return CGRectContainsPoint(disb_rect(v), p) ? kControlButtonPart : 0; }

static int disb_part(struct hiobject *v, int16_t part, CGRect *r)
{
    if (part != kControlButtonPart) return 0;
    *r = disb_rect(v);
    return 1;
}

static const struct ctl_kind disb_kind = {
    .code = kControlKindDisclosureButton,
    .class_id = "com.apple.HIDisclosureButton",
    .features = F_FOCUS | F_DATA,
    .sizes = SIZE_NORMAL | SIZE_SMALL | SIZE_MINI,
    .draw = disb_draw,
    .hit = disb_hit,
    .part_rect = disb_part,
};

struct group_data {
    int primary;
    int title_kind;
    double title_shown;
    struct popup_data popup;
};

enum { GROUP_TEXT, GROUP_CHECK, GROUP_POPUP };

static struct group_data *group_of(struct hiobject *v) { return kd(v); }

static void grp_init(struct hiobject *v)
{
    struct group_data *d = calloc(1, sizeof(*d));
    d->primary = 1;
    popup_reset(&d->popup);
    struct cview *cv = cvw(v);
    cv->kd = d;
    d->title_kind = cv->kind->code == kControlKindCheckGroupBox ? GROUP_CHECK : cv->kind->code == kControlKindPopupGroupBox ? GROUP_POPUP
                                                                                                                          : GROUP_TEXT;
}

static void grp_dispose(struct hiobject *v)
{
    struct group_data *d = kd(v);
    if (d) popup_release(&d->popup);
    free_kd(v);
}

static double grp_title_height(struct hiobject *v)
{
    struct group_data *d = group_of(v);
    struct cview *cv = cvw(v);
    if (d->title_kind == GROUP_POPUP) return 20;
    if (d->title_kind == GROUP_CHECK) return 18;
    if (!cv->title || !CFStringGetLength(cv->title)) return 0;
    double w = 0, h = 0, b = 0;
    ctl_text_size(cv->title, ctl_text_font_id(v, kThemeSmallSystemFont), 0, &w, &h, &b);
    return ceil(h);
}

static CGRect grp_title(struct hiobject *v)
{
    struct cview *cv = cvw(v);
    struct group_data *d = group_of(v);
    CGRect b = ctl_bounds(v);
    double h = grp_title_height(v);
    if (h <= 0) return CGRectZero;
    double w = 0, th = 0, base = 0;
    if (cv->title) ctl_text_size(cv->title, ctl_text_font_id(v, kThemeSmallSystemFont), 0, &w, &th, &base);
    double extra = d->title_kind == GROUP_CHECK ? 22 : d->title_kind == GROUP_POPUP ? popup_title_width(v, &d->popup) + 60 : 0;
    double width = fmin(ceil(w) + extra, b.size.width - 12);
    return CGRectMake(b.origin.x + 6, b.origin.y, width > 0 ? width : 0, fmin(h, b.size.height));
}

static CGRect grp_frame(struct hiobject *v)
{
    CGRect b = ctl_bounds(v);
    double h = grp_title_height(v);
    if (h > b.size.height) h = b.size.height;
    return CGRectMake(b.origin.x, b.origin.y + h, b.size.width, b.size.height - h);
}

static int grp_areas(struct hiobject *v, CGRect out[2])
{
    struct group_data *d = group_of(v);
    out[0] = grp_frame(v);
    out[1] = grp_title(v);
    double width = out[1].size.width;
    out[1].size.width = fmax(width, d->title_shown);
    d->title_shown = width;
    return 2;
}

static void grp_draw(struct hiobject *v, CGContextRef cg, int16_t part)
{
    (void)part;
    struct cview *cv = cvw(v);
    struct group_data *d = group_of(v);
    CGRect frame = grp_frame(v), title = grp_title(v);
    HIThemeGroupBoxDrawInfo info = {0, ctl_theme_state(v) == kThemeStatePressed ? kThemeStateActive : ctl_theme_state(v),
                                    d->primary ? kHIThemeGroupBoxKindPrimary : kHIThemeGroupBoxKindSecondary};
    HIThemeDrawGroupBox(&frame, &info, cg, kHIThemeOrientationNormal);
    int font = ctl_text_font_id(v, kThemeSmallSystemFont);
    if (d->title_kind == GROUP_CHECK)
        ctl_draw_button(v, cg, title, kThemeCheckBox, cv->value, kThemeAdornmentNone, cv->title, font, NULL);
    else if (d->title_kind == GROUP_POPUP)
        popup_draw_in(v, &d->popup, cg, title, 1);
    else
        ctl_draw_text(v, cg, cv->title, title, kHIThemeTextHorizontalFlushLeft, kHIThemeTextVerticalFlushCenter, font, 1);
}

static int16_t grp_title_part(struct group_data *d)
{
    return d->title_kind == GROUP_CHECK ? kControlCheckBoxPart : d->title_kind == GROUP_POPUP ? kControlMenuPart : 0;
}

static int16_t grp_hit(struct hiobject *v, CGPoint p)
{
    struct group_data *d = group_of(v);
    int16_t part = grp_title_part(d);
    return part && CGRectContainsPoint(grp_title(v), p) ? part : 0;
}

static int grp_part(struct hiobject *v, int16_t part, CGRect *r)
{
    struct group_data *d = group_of(v);
    if (!part || part != grp_title_part(d)) return 0;
    *r = grp_title(v);
    return 1;
}

static int16_t grp_focus(struct hiobject *v, int16_t part, int everything)
{
    struct group_data *d = group_of(v);
    (void)everything;
    if (d->title_kind == GROUP_TEXT || part == kControlFocusNoPart) return kControlFocusNoPart;
    struct cview *cv = cvw(v);
    if (part == kControlFocusNextPart || part == kControlFocusPrevPart) return cv->focus_part ? kControlFocusNoPart : grp_title_part(d);
    return grp_title_part(d);
}

static int32_t grp_data(struct hiobject *v, struct ctl_data_req *r)
{
    struct group_data *d = group_of(v);
    struct cview *cv = cvw(v);
    if (r->tag == kControlGroupBoxTitleRectTag || r->tag == kControlGroupBoxFrameRectTag) {
        if (!r->get) return errDataNotSupported;
        CGRect x = r->tag == kControlGroupBoxTitleRectTag ? grp_title(v) : grp_frame(v);
        if (ctl_noncomp_space(v)) x = CGRectOffset(x, cv->frame.origin.x, cv->frame.origin.y);
        int16_t q[4];
        ctl_rect_to_qd(x, q);
        return ctl_data_fixed(r, q, 8);
    }
    if (d->title_kind == GROUP_POPUP) return popup_tags(v, &d->popup, r);
    return eventNotHandledErr;
}

static int32_t grp_handle(struct hiobject *v, uint32_t event, uint32_t kind)
{
    struct group_data *d = group_of(v);
    if (kind == KIND_UNHANDLED_HIT) return d->title_kind == GROUP_POPUP ? popup_unhandled_hit(v, &d->popup, event) : eventNotHandledErr;
    if (carbon_event_class(event) != kEventClassControl) return eventNotHandledErr;
    if (kind == kEventControlTrack && d->title_kind == GROUP_POPUP) {
        CGRect title = grp_title(v);
        int16_t chosen = popup_track_menu(v, &d->popup, popup_button_rect(v, &d->popup, title), 0);
        if (chosen > 0) ctl_set_value(v, chosen);
        set_part_param(event, chosen > 0 ? kControlMenuPart : kControlNoPart);
        return noErr;
    }
    return eventNotHandledErr;
}

static void grp_classic(struct hiobject *v, int16_t variant)
{
    struct cview *cv = cvw(v);
    struct group_data *d = group_of(v);
    d->primary = !(variant & 4);
    if (d->title_kind == GROUP_CHECK) {
        cv->minimum = 0;
        cv->maximum = 2;
        cv->features |= F_AUTO_TOGGLE;
    } else if (d->title_kind == GROUP_POPUP) {
        d->popup.menu_id = (int16_t)cv->minimum;
        d->popup.title_width = (int16_t)cv->maximum;
        cv->value = cv->minimum = cv->maximum = 0;
        popup_set_menu(v, &d->popup, guest_menu_for_id(d->popup.menu_id), 0, 0);
    }
}

static const struct ctl_kind grp_kind = {
    .code = kControlKindGroupBox,
    .class_id = "com.apple.HIGroupBox",
    .features = F_FOCUS | F_DATA | F_EMBED | F_SPECIAL_BG | F_CALC_BEST,
    .sizes = SIZE_NORMAL | SIZE_SMALL | SIZE_MINI,
    .has_text = 1,
    .init = grp_init,
    .classic = grp_classic,
    .dispose = grp_dispose,
    .draw = grp_draw,
    .hit = grp_hit,
    .part_rect = grp_part,
    .data = grp_data,
    .focus = grp_focus,
    .handle = grp_handle,
    .areas = grp_areas,
};

static const struct ctl_kind cgrp_kind = {
    .code = kControlKindCheckGroupBox,
    .class_id = "com.apple.HICheckBoxGroup",
    .features = F_FOCUS | F_DATA | F_EMBED | F_SPECIAL_BG | F_CALC_BEST,
    .sizes = SIZE_NORMAL | SIZE_SMALL | SIZE_MINI,
    .has_text = 1,
    .init = grp_init,
    .classic = grp_classic,
    .dispose = grp_dispose,
    .draw = grp_draw,
    .hit = grp_hit,
    .part_rect = grp_part,
    .data = grp_data,
    .focus = grp_focus,
    .handle = grp_handle,
    .areas = grp_areas,
};

static const struct ctl_kind pgrp_kind = {
    .code = kControlKindPopupGroupBox,
    .class_id = "com.apple.HIGroupBox",
    .features = F_FOCUS | F_DATA | F_EMBED | F_SPECIAL_BG | F_CALC_BEST,
    .sizes = SIZE_NORMAL | SIZE_SMALL | SIZE_MINI,
    .has_text = 1,
    .init = grp_init,
    .classic = grp_classic,
    .dispose = grp_dispose,
    .draw = grp_draw,
    .hit = grp_hit,
    .part_rect = grp_part,
    .data = grp_data,
    .focus = grp_focus,
    .handle = grp_handle,
    .areas = grp_areas,
};

static void placard_draw(struct hiobject *v, CGContextRef cg, int16_t part)
{
    (void)part;
    CGRect b = ctl_bounds(v);
    HIThemePlacardDrawInfo info = {0, ctl_theme_state(v) == kThemeStatePressed ? kThemeStateActive : ctl_theme_state(v)};
    HIThemeDrawPlacard(&b, &info, cg, kHIThemeOrientationNormal);
}

static const struct ctl_kind placard_kind = {
    .code = kControlKindPlacard,
    .class_id = "com.apple.HIPlacardView",
    .features = F_DATA | F_EMBED | F_SPECIAL_BG,
    .draw = placard_draw,
    .focus = no_focus,
};

struct header_data {
    int list;
};

static void whed_init(struct hiobject *v) { cvw(v)->kd = calloc(1, sizeof(struct header_data)); }
static void whed_classic(struct hiobject *v, int16_t variant) { ((struct header_data *)kd(v))->list = variant & 1; }

static void whed_draw(struct hiobject *v, CGContextRef cg, int16_t part)
{
    (void)part;
    CGRect b = ctl_bounds(v);
    struct header_data *d = kd(v);
    HIThemeHeaderDrawInfo info = {0, ctl_theme_state(v) == kThemeStatePressed ? kThemeStateActive : ctl_theme_state(v),
                                  d->list ? kHIThemeHeaderKindList : kHIThemeHeaderKindWindow};
    HIThemeDrawHeader(&b, &info, cg, kHIThemeOrientationNormal);
}

static int32_t whed_data(struct hiobject *v, struct ctl_data_req *r)
{
    if (r->tag != kControlWindowHeaderIsListHeaderTag) return eventNotHandledErr;
    int32_t status = ctl_data_bool(r, &((struct header_data *)kd(v))->list);
    if (!r->get && status == noErr) ctl_changed(v, 0);
    return status;
}

static const struct ctl_kind whed_kind = {
    .code = kControlKindWindowHeader,
    .class_id = "com.apple.HIWindowHeaderView",
    .features = F_DATA | F_EMBED | F_SPECIAL_BG,
    .init = whed_init,
    .classic = whed_classic,
    .dispose = free_kd,
    .draw = whed_draw,
    .data = whed_data,
    .focus = no_focus,
};

static void sepa_draw(struct hiobject *v, CGContextRef cg, int16_t part)
{
    (void)part;
    CGRect b = ctl_bounds(v);
    HIThemeSeparatorDrawInfo info = {0, ctl_theme_state(v) == kThemeStatePressed ? kThemeStateActive : ctl_theme_state(v)};
    HIThemeDrawSeparator(&b, &info, cg, kHIThemeOrientationNormal);
}

static const struct ctl_kind sepa_kind = {
    .code = kControlKindSeparator,
    .class_id = "com.apple.HIVisualSeparator",
    .features = F_DATA | F_IGNORES_CLICKS,
    .draw = sepa_draw,
    .focus = no_focus,
};

struct image_ctl {
    uint8_t content[10];
    int16_t transform;
    int16_t alignment;
    int16_t res_id;
    int drag;
    int dont_track;
    uint32_t picture;
};

static struct image_ctl *imgc_of(struct hiobject *v) { return kd(v); }

static void imgc_init(struct hiobject *v) { cvw(v)->kd = calloc(1, sizeof(struct image_ctl)); }

static void imgc_dispose(struct hiobject *v)
{
    struct image_ctl *d = kd(v);
    if (d) ctl_content_release(d->content);
    free_kd(v);
}

static void well_classic(struct hiobject *v, int16_t variant)
{
    (void)variant;
    struct cview *cv = cvw(v);
    struct image_ctl *d = imgc_of(v);
    int16_t type = (int16_t)cv->minimum, id = (int16_t)cv->value;
    memcpy(d->content, &type, 2);
    memcpy(d->content + 2, &id, 2);
    cv->value = cv->minimum = 0;
    cv->maximum = 1;
}

static void well_draw(struct hiobject *v, CGContextRef cg, int16_t part)
{
    (void)part;
    struct image_ctl *d = imgc_of(v);
    CGRect b = ctl_bounds(v);
    HIThemeButtonDrawInfo info;
    memset(&info, 0, sizeof(info));
    info.state = ctl_theme_state(v);
    info.kind = kThemeBevelButton;
    info.value = kThemeButtonOff;
    HIThemeDrawGenericWell(&b, &info, cg, kHIThemeOrientationNormal);
    CGRect inner = CGRectInset(b, 4, 4);
    CGSize size;
    int fits = !picture_size(content_picture(d->content), &size) || (size.width <= inner.size.width && size.height <= inner.size.height);
    if (!fits) {
        double scale = fmin(inner.size.width / size.width, inner.size.height / size.height);
        size = CGSizeMake(floor(size.width * scale), floor(size.height * scale));
        inner = CGRectMake(floor(CGRectGetMidX(inner) - size.width / 2), floor(CGRectGetMidY(inner) - size.height / 2), size.width,
                           size.height);
    }
    draw_content(v, cg, d->content, inner, !fits, d->transform);
}

static int16_t well_hit(struct hiobject *v, CGPoint p) { return whole(v, p, kControlImageWellPart); }
static int well_part(struct hiobject *v, int16_t part, CGRect *r) { return whole_rect(v, part, kControlImageWellPart, r); }

static int32_t well_data(struct hiobject *v, struct ctl_data_req *r)
{
    struct image_ctl *d = imgc_of(v);
    int32_t status;
    switch (r->tag) {
    case kControlImageWellContentTag: status = ctl_data_content(r, d->content, 0); break;
    case kControlImageWellTransformTag: status = ctl_data_s16(r, &d->transform); break;
    case kControlImageWellIsDragDestinationTag: status = ctl_data_bool(r, &d->drag); break;
    default: return eventNotHandledErr;
    }
    if (!r->get && status == noErr) ctl_changed(v, 0);
    return status;
}

static const struct ctl_kind well_kind = {
    .code = kControlKindImageWell,
    .class_id = "com.apple.HIImageWell",
    .features = F_FOCUS | F_DATA,
    .init = imgc_init,
    .classic = well_classic,
    .dispose = imgc_dispose,
    .draw = well_draw,
    .hit = well_hit,
    .part_rect = well_part,
    .data = well_data,
};

static int32_t untracked(struct hiobject *v, uint32_t event, uint32_t kind, int16_t part)
{
    if (carbon_event_class(event) != kEventClassControl || kind != kEventControlTrack || !imgc_of(v)->dont_track)
        return eventNotHandledErr;
    set_part_param(event, part);
    return noErr;
}

static void icon_classic(struct hiobject *v, int16_t variant)
{
    struct cview *cv = cvw(v);
    struct image_ctl *d = imgc_of(v);
    d->dont_track = variant & 1;
    d->res_id = (int16_t)cv->value;
    int16_t type = (variant & 6) == 4 ? kControlContentIconSuiteRes : (variant & 6) == 2 ? kControlContentCIconRes
                                                                                         : kControlContentICONRes;
    memcpy(d->content, &type, 2);
    memcpy(d->content + 2, &d->res_id, 2);
    cv->value = 0;
}

static void icon_draw(struct hiobject *v, CGContextRef cg, int16_t part)
{
    (void)part;
    struct image_ctl *d = imgc_of(v);
    CGRect b = ctl_bounds(v);
    int16_t type;
    uint32_t ref;
    memcpy(&type, d->content, 2);
    memcpy(&ref, d->content + 2, 4);
    if (icon_content(type)) {
        if (ref) icon_content_draw(cg, b, type, ref, d->alignment, d->transform, 1);
        return;
    }
    draw_content(v, cg, d->content, b, 1, d->transform);
}

static int16_t icon_hit(struct hiobject *v, CGPoint p) { return whole(v, p, kControlIconPart); }
static int icon_part(struct hiobject *v, int16_t part, CGRect *r) { return whole_rect(v, part, kControlIconPart, r); }

static int32_t icon_data(struct hiobject *v, struct ctl_data_req *r)
{
    struct image_ctl *d = imgc_of(v);
    int32_t status;
    switch (r->tag) {
    case kControlIconContentTag: status = ctl_data_content(r, d->content, 0); break;
    case kControlIconTransformTag: status = ctl_data_s16(r, &d->transform); break;
    case kControlIconAlignmentTag: status = ctl_data_s16(r, &d->alignment); break;
    case kControlIconResourceIDTag:
        status = ctl_data_s16(r, &d->res_id);
        if (!r->get && status == noErr) memcpy(d->content + 2, &d->res_id, 2);
        break;
    default: return eventNotHandledErr;
    }
    if (!r->get && status == noErr) ctl_changed(v, 0);
    return status;
}

static int32_t icon_handle(struct hiobject *v, uint32_t event, uint32_t kind) { return untracked(v, event, kind, kControlIconPart); }

static const struct ctl_kind icon_kind = {
    .code = kControlKindIcon,
    .class_id = "com.apple.HIIconView",
    .features = F_FOCUS | F_DATA,
    .init = imgc_init,
    .classic = icon_classic,
    .dispose = imgc_dispose,
    .draw = icon_draw,
    .hit = icon_hit,
    .part_rect = icon_part,
    .data = icon_data,
    .handle = icon_handle,
};

static void pict_classic(struct hiobject *v, int16_t variant)
{
    struct cview *cv = cvw(v);
    struct image_ctl *d = imgc_of(v);
    d->dont_track = variant & 1;
    d->picture = carbon_get_resource('PICT', (int16_t)cv->value);
    cv->value = 0;
}

static void pict_draw(struct hiobject *v, CGContextRef cg, int16_t part)
{
    (void)part;
    draw_picture(v, cg, imgc_of(v)->picture, ctl_bounds(v), ctl_bounds(v));
}

static int16_t pict_hit(struct hiobject *v, CGPoint p) { return whole(v, p, kControlPicturePart); }
static int pict_part(struct hiobject *v, int16_t part, CGRect *r) { return whole_rect(v, part, kControlPicturePart, r); }

static int32_t pict_data(struct hiobject *v, struct ctl_data_req *r)
{
    if (r->tag != kControlPictureHandleTag) return eventNotHandledErr;
    int32_t status = ctl_data_u32(r, &imgc_of(v)->picture);
    if (!r->get && status == noErr) ctl_changed(v, 0);
    return status;
}

static int32_t pict_handle(struct hiobject *v, uint32_t event, uint32_t kind) { return untracked(v, event, kind, kControlPicturePart); }

static const struct ctl_kind pict_kind = {
    .code = kControlKindPicture,
    .class_id = "com.apple.HIPictureView",
    .features = F_DATA,
    .init = imgc_init,
    .classic = pict_classic,
    .dispose = imgc_dispose,
    .draw = pict_draw,
    .hit = pict_hit,
    .part_rect = pict_part,
    .data = pict_data,
    .handle = pict_handle,
    .focus = no_focus,
};

struct clock_data {
    uint16_t type;
    uint32_t flags;
    CFAbsoluteTime time;
    int animating;
    int typed;
    CFRunLoopTimerRef timer;
};

static struct clock_data *clock_of(struct hiobject *v) { return kd(v); }

static int clock_fields(struct clock_data *d, int16_t out[4])
{
    switch (d->type) {
    case kControlClockTypeHourMinuteSecond:
        out[0] = kControlClockHourDayPart, out[1] = kControlClockMinuteMonthPart, out[2] = kControlClockSecondYearPart;
        out[3] = kControlClockAMPMPart;
        return 4;
    case kControlClockTypeMonthDayYear:
        out[0] = kControlClockMinuteMonthPart, out[1] = kControlClockHourDayPart, out[2] = kControlClockSecondYearPart;
        return 3;
    case kControlClockTypeMonthYear:
        out[0] = kControlClockMinuteMonthPart, out[1] = kControlClockSecondYearPart;
        return 2;
    default:
        out[0] = kControlClockHourDayPart, out[1] = kControlClockMinuteMonthPart, out[2] = kControlClockAMPMPart;
        return 3;
    }
}

static int clock_is_date(struct clock_data *d) { return d->type == kControlClockTypeMonthDayYear || d->type == kControlClockTypeMonthYear; }

struct clock_parts {
    int year, month, day, hour, minute, second;
};

static struct clock_parts clock_decompose(CFAbsoluteTime t)
{
    struct clock_parts p = {0, 0, 0, 0, 0, 0};
    CFCalendarRef cal = CFCalendarCopyCurrent();
    CFCalendarDecomposeAbsoluteTime(cal, t, "yMdHms", &p.year, &p.month, &p.day, &p.hour, &p.minute, &p.second);
    CFRelease(cal);
    return p;
}

static CFAbsoluteTime clock_compose(struct clock_parts p)
{
    CFAbsoluteTime t = 0;
    CFCalendarRef cal = CFCalendarCopyCurrent();
    CFCalendarComposeAbsoluteTime(cal, &t, "yMdHms", p.year, p.month, p.day, p.hour, p.minute, p.second);
    CFRelease(cal);
    return t;
}

static CFStringRef clock_field_text(struct clock_data *d, int16_t part)
{
    struct clock_parts p = clock_decompose(d->time);
    switch (part) {
    case kControlClockHourDayPart:
        if (clock_is_date(d)) return CFStringCreateWithFormat(NULL, NULL, CFSTR("%d"), p.day);
        return CFStringCreateWithFormat(NULL, NULL, CFSTR("%d"), p.hour % 12 ? p.hour % 12 : 12);
    case kControlClockMinuteMonthPart:
        if (clock_is_date(d)) return CFStringCreateWithFormat(NULL, NULL, CFSTR("%d"), p.month);
        return CFStringCreateWithFormat(NULL, NULL, CFSTR("%02d"), p.minute);
    case kControlClockSecondYearPart:
        if (clock_is_date(d)) return CFStringCreateWithFormat(NULL, NULL, CFSTR("%d"), p.year);
        return CFStringCreateWithFormat(NULL, NULL, CFSTR("%02d"), p.second);
    default: return CFStringCreateCopy(NULL, p.hour >= 12 ? CFSTR("PM") : CFSTR("AM"));
    }
}

static int clock_arrows(struct clock_data *d) { return !(d->flags & kControlClockFlagDisplayOnly); }

static CGRect clock_arrow_rect(struct hiobject *v)
{
    CGRect b = ctl_bounds(v);
    return CGRectMake(CGRectGetMaxX(b) - 13, b.origin.y, 13, b.size.height);
}

static int clock_layout(struct hiobject *v, int16_t parts[4], CGRect rects[4])
{
    struct clock_data *d = clock_of(v);
    int n = clock_fields(d, parts);
    CGRect b = ctl_bounds(v);
    double x = b.origin.x + 3;
    int font = ctl_text_font_id(v, kThemeSmallSystemFont);
    for (int k = 0; k < n; ++k) {
        CFStringRef t = clock_field_text(d, parts[k]);
        double w = 0, h = 0, base = 0;
        ctl_text_size(t, font, 0, &w, &h, &base);
        CFRelease(t);
        rects[k] = CGRectMake(x, b.origin.y, ceil(w) + 2, b.size.height);
        x += ceil(w) + 2 + 6;
    }
    return n;
}

static void clock_draw(struct hiobject *v, CGContextRef cg, int16_t part)
{
    (void)part;
    struct cview *cv = cvw(v);
    struct clock_data *d = clock_of(v);
    CGRect b = ctl_bounds(v), field = b;
    if (clock_arrows(d)) field.size.width -= 15;
    HIThemeFrameDrawInfo frame = {0, kHIThemeFrameTextFieldSquare, ctl_theme_state(v) == kThemeStatePressed ? kThemeStateActive : ctl_theme_state(v),
                                  cv->focus_part != 0};
    field = CGRectInset(field, 1, 1);
    CGContextSetRGBFillColor(cg, 1, 1, 1, 1);
    CGContextFillRect(cg, field);
    HIThemeDrawFrame(&field, &frame, cg, kHIThemeOrientationNormal);
    int16_t parts[4];
    CGRect rects[4];
    int n = clock_layout(v, parts, rects);
    int font = ctl_text_font_id(v, kThemeSmallSystemFont);
    for (int k = 0; k < n; ++k) {
        if (cv->focus_part == parts[k]) {
            CGContextSaveGState(cg);
            HIThemeSetFill(kThemeBrushPrimaryHighlightColor, NULL, cg, kHIThemeOrientationNormal);
            CGContextFillRect(cg, CGRectInset(rects[k], 0, 2));
            CGContextRestoreGState(cg);
        }
        CFStringRef t = clock_field_text(d, parts[k]);
        ctl_draw_text(v, cg, t, rects[k], kHIThemeTextHorizontalFlushCenter, kHIThemeTextVerticalFlushCenter, font, 0);
        CFRelease(t);
        if (k + 1 < n && parts[k + 1] != kControlClockAMPMPart) {
            CGRect sep = CGRectMake(CGRectGetMaxX(rects[k]), b.origin.y, 6, b.size.height);
            ctl_draw_text(v, cg, clock_is_date(d) ? CFSTR("/") : CFSTR(":"), sep, kHIThemeTextHorizontalFlushCenter,
                          kHIThemeTextVerticalFlushCenter, font, 0);
        }
    }
    if (clock_arrows(d)) {
        HIThemeButtonDrawInfo info;
        memset(&info, 0, sizeof(info));
        info.state = cv->hilite == kControlUpButtonPart     ? kThemeStatePressedUp
                   : cv->hilite == kControlDownButtonPart   ? kThemeStatePressedDown
                   : ctl_theme_state(v) == kThemeStatePressed ? kThemeStateActive
                                                              : ctl_theme_state(v);
        info.kind = kThemeIncDecButtonSmall;
        CGRect a = clock_arrow_rect(v), label;
        HIThemeDrawButton(&a, &info, cg, kHIThemeOrientationNormal, &label);
    }
}

static int clock_part(struct hiobject *v, int16_t part, CGRect *r)
{
    struct clock_data *d = clock_of(v);
    if (part == kControlClockPart) {
        *r = ctl_bounds(v);
        return 1;
    }
    if ((part == kControlUpButtonPart || part == kControlDownButtonPart) && clock_arrows(d)) {
        CGRect a = clock_arrow_rect(v);
        double half = floor(a.size.height / 2);
        *r = part == kControlUpButtonPart ? CGRectMake(a.origin.x, a.origin.y, a.size.width, half)
                                          : CGRectMake(a.origin.x, a.origin.y + half, a.size.width, a.size.height - half);
        return 1;
    }
    int16_t parts[4];
    CGRect rects[4];
    int n = clock_layout(v, parts, rects);
    for (int k = 0; k < n; ++k)
        if (parts[k] == part) {
            *r = rects[k];
            return 1;
        }
    return 0;
}

static int16_t clock_hit(struct hiobject *v, CGPoint p)
{
    if (!CGRectContainsPoint(ctl_bounds(v), p)) return 0;
    static const int16_t parts[] = {kControlUpButtonPart, kControlDownButtonPart, kControlClockHourDayPart, kControlClockMinuteMonthPart,
                                    kControlClockSecondYearPart, kControlClockAMPMPart};
    for (size_t k = 0; k < sizeof(parts) / sizeof(parts[0]); ++k) {
        CGRect r;
        if (clock_part(v, parts[k], &r) && CGRectContainsPoint(r, p)) return parts[k];
    }
    return kControlClockPart;
}

static void clock_tick(CFRunLoopTimerRef t, void *info)
{
    (void)t;
    struct hiobject *v = info;
    struct cview *cv = v->destroyed ? NULL : v->family;
    if (!cv || !cv->kd) return;
    struct clock_data *d = cv->kd;
    d->time = CFAbsoluteTimeGetCurrent();
    if (ctl_drawable(v)) ctl_changed(v, 0);
}

static void clock_timer(struct hiobject *v)
{
    struct clock_data *d = clock_of(v);
    int want = (d->flags & kControlClockFlagLive) && (d->flags & kControlClockFlagDisplayOnly) && d->animating;
    if (want && !d->timer) d->timer = animation_timer(v, 1.0, clock_tick);
    if (!want) stop_timer(&d->timer);
}

static void clock_init(struct hiobject *v)
{
    struct clock_data *d = calloc(1, sizeof(*d));
    d->time = CFAbsoluteTimeGetCurrent();
    d->animating = 1;
    cvw(v)->kd = d;
}

static void clock_dispose(struct hiobject *v)
{
    struct clock_data *d = kd(v);
    if (d) stop_timer(&d->timer);
    free_kd(v);
}

static void clock_set_flags(struct hiobject *v, uint32_t flags)
{
    struct cview *cv = cvw(v);
    struct clock_data *d = clock_of(v);
    d->flags = flags;
    if (flags & kControlClockFlagDisplayOnly) cv->features &= ~(uint32_t)(F_FOCUS | F_FOCUS_ON_CLICK | F_IDLE_TIMER);
    else cv->features |= F_FOCUS | F_FOCUS_ON_CLICK;
    if ((flags & kControlClockFlagLive) && (flags & kControlClockFlagDisplayOnly)) cv->features |= F_IDLE_TIMER;
    clock_timer(v);
}

static void clock_classic(struct hiobject *v, int16_t variant)
{
    struct cview *cv = cvw(v);
    clock_of(v)->type = (uint16_t)(variant & 3);
    clock_set_flags(v, (uint32_t)(uint16_t)cv->value);
    cv->value = 0;
}

static void clock_changed_by_user(struct hiobject *v)
{
    ctl_changed(v, 0);
    uint32_t event = carbon_event_create(kEventClassClockView, kEventClockDateOrTimeChanged, nil);
    carbon_event_set_param(event, kEventParamDirectObject, typeControlRef, 4, &v->ref);
    ctl_send_to_all(event, v);
    carbon_event_release(event);
}

static void clock_step(struct hiobject *v, int16_t part, int delta)
{
    struct clock_data *d = clock_of(v);
    struct clock_parts p = clock_decompose(d->time);
    int date = clock_is_date(d);
    switch (part) {
    case kControlClockHourDayPart:
        if (date) p.day += delta;
        else p.hour += delta;
        break;
    case kControlClockMinuteMonthPart:
        if (date) p.month += delta;
        else p.minute += delta;
        break;
    case kControlClockSecondYearPart:
        if (date) p.year += delta;
        else p.second += delta;
        break;
    case kControlClockAMPMPart: p.hour = (p.hour + 12) % 24; break;
    default: return;
    }
    if (!date) {
        p.hour = ((p.hour % 24) + 24) % 24;
        p.minute = ((p.minute % 60) + 60) % 60;
        p.second = ((p.second % 60) + 60) % 60;
    }
    d->time = clock_compose(p);
    clock_changed_by_user(v);
}

static void clock_type_digit(struct hiobject *v, int16_t part, int digit)
{
    struct clock_data *d = clock_of(v);
    struct clock_parts p = clock_decompose(d->time);
    int date = clock_is_date(d);
    int value = d->typed * 10 + digit, max;
    switch (part) {
    case kControlClockHourDayPart: max = date ? 31 : 12; break;
    case kControlClockMinuteMonthPart: max = date ? 12 : 59; break;
    case kControlClockSecondYearPart: max = date ? 9999 : 59; break;
    default: return;
    }
    if (value > max) value = digit;
    d->typed = value;
    if (part == kControlClockHourDayPart) {
        if (date) p.day = value ? value : 1;
        else p.hour = (value % 12) + (p.hour >= 12 ? 12 : 0);
    } else if (part == kControlClockMinuteMonthPart) {
        if (date) p.month = value ? value : 1;
        else p.minute = value;
    } else {
        if (date) p.year = value;
        else p.second = value;
    }
    d->time = clock_compose(p);
    clock_changed_by_user(v);
}

static int16_t clock_focus(struct hiobject *v, int16_t part, int everything)
{
    (void)everything;
    struct cview *cv = cvw(v);
    struct clock_data *d = clock_of(v);
    d->typed = 0;
    if ((d->flags & kControlClockFlagDisplayOnly) || part == kControlFocusNoPart) return kControlFocusNoPart;
    int16_t parts[4];
    int n = clock_fields(d, parts), at = -1;
    for (int k = 0; k < n; ++k)
        if (parts[k] == cv->focus_part) at = k;
    if (part == kControlFocusNextPart) return at + 1 < n ? parts[at + 1] : kControlFocusNoPart;
    if (part == kControlFocusPrevPart) return at < 0 ? parts[n - 1] : at > 0 ? parts[at - 1] : kControlFocusNoPart;
    for (int k = 0; k < n; ++k)
        if (parts[k] == part) return part;
    return parts[0];
}

static int32_t clock_key(struct hiobject *v, UniChar ch)
{
    struct cview *cv = cvw(v);
    int16_t part = cv->focus_part;
    if (!part) return eventNotHandledErr;
    if (ch == kUpArrowCharCode || ch == kDownArrowCharCode) {
        clock_step(v, part, ch == kUpArrowCharCode ? 1 : -1);
        return noErr;
    }
    if (ch >= '0' && ch <= '9') {
        clock_type_digit(v, part, ch - '0');
        return noErr;
    }
    return eventNotHandledErr;
}

static int32_t clock_data_tag(struct hiobject *v, struct ctl_data_req *r)
{
    struct clock_data *d = clock_of(v);
    switch (r->tag) {
    case kControlClockLongDateTag: {
        struct clock_parts p = clock_decompose(d->time);
        int16_t rec[14];
        memset(rec, 0, sizeof(rec));
        if (r->get) {
            rec[0] = 1;
            rec[1] = (int16_t)p.year, rec[2] = (int16_t)p.month, rec[3] = (int16_t)p.day;
            rec[4] = (int16_t)p.hour, rec[5] = (int16_t)p.minute, rec[6] = (int16_t)p.second;
            rec[10] = p.hour >= 12;
            return ctl_data_fixed(r, rec, 28);
        }
        int32_t status = ctl_data_fixed(r, rec, 28);
        if (status != noErr) return status;
        p.year = rec[1], p.month = rec[2], p.day = rec[3], p.hour = rec[4], p.minute = rec[5], p.second = rec[6];
        d->time = clock_compose(p);
        ctl_changed(v, 0);
        return noErr;
    }
    case kControlClockAbsoluteTimeTag: {
        double t = d->time;
        int32_t status = ctl_data_fixed(r, &t, 8);
        if (!r->get && status == noErr) {
            d->time = t;
            ctl_changed(v, 0);
        }
        return status;
    }
    case kControlClockAnimatingTag: {
        int32_t status = ctl_data_bool(r, &d->animating);
        if (!r->get && status == noErr) clock_timer(v);
        return status;
    }
    default: return eventNotHandledErr;
    }
}

static int32_t clock_handle(struct hiobject *v, uint32_t event, uint32_t kind)
{
    uint32_t cls = carbon_event_class(event);
    struct cview *cv = cvw(v);
    if (kind == KIND_UNHANDLED_HIT) {
        int16_t part = 0;
        get_part_param(event, &part);
        if (part == kControlUpButtonPart || part == kControlDownButtonPart) {
            int16_t field = cv->focus_part;
            if (!field) {
                int16_t parts[4];
                clock_fields(clock_of(v), parts);
                field = parts[0];
            }
            clock_step(v, field, part == kControlUpButtonPart ? 1 : -1);
        } else if (part >= kControlClockHourDayPart && part <= kControlClockAMPMPart && ctl_window(v)) {
            ctl_set_focus(ctl_window(v), v, part, 0);
        }
        return eventNotHandledErr;
    }
    if (kind == KIND_HANDLE_KEY && cls == kEventClassKeyboard) {
        uint8_t ch = 0;
        carbon_event_get_param(event, kEventParamKeyMacCharCodes, typeChar, 1, &ch);
        return clock_key(v, ch);
    }
    if (cls == kEventClassTextInput && kind == kEventTextInputUnicodeForKeyEvent) {
        UniChar u[8] = {0};
        if (!carbon_event_get_param(event, kEventParamTextInputSendText, typeUnicodeText, sizeof(u), u)) return eventNotHandledErr;
        return clock_key(v, u[0]);
    }
    if (cls != kEventClassControl) return eventNotHandledErr;
    if (kind == kEventControlGetOptimalBounds) return optimal(event, cv->frame, 0, 22, 15);
    if (kind == kEventControlGetActionProcPart) {
        static const int16_t parts[] = {kControlUpButtonPart, kControlDownButtonPart};
        return repeating_parts(event, parts, 2);
    }
    return eventNotHandledErr;
}

static const struct ctl_kind clock_kind = {
    .code = kControlKindClock,
    .class_id = "com.apple.HIClock",
    .features = F_FOCUS | F_DATA | F_FOCUS_ON_CLICK,
    .sizes = SIZE_NORMAL | SIZE_SMALL | SIZE_MINI,
    .has_text = 1,
    .init = clock_init,
    .classic = clock_classic,
    .dispose = clock_dispose,
    .draw = clock_draw,
    .hit = clock_hit,
    .part_rect = clock_part,
    .data = clock_data_tag,
    .focus = clock_focus,
    .handle = clock_handle,
};

const struct ctl_kind *ctl_views_kind_for_proc(int16_t proc_id, int16_t *variant)
{
    *variant = (int16_t)(proc_id & 15);
    switch (proc_id >> 4) {
    case kControlBevelButtonSmallBevelProc >> 4: return (proc_id & 3) != 3 ? &bevel_kind : NULL;
    case kControlSliderProc >> 4: return &slider_kind;
    case kControlTriangleProc >> 4: return (proc_id & 15) < 4 ? &triangle_kind : NULL;
    case kControlProgressBarProc >> 4: return (proc_id & 15) == 0 ? &progress_kind : (proc_id & 15) == 1 ? &relevance_kind : NULL;
    case kControlLittleArrowsProc >> 4: return (proc_id & 15) == 0 ? &larr_kind : NULL;
    case kControlChasingArrowsProc >> 4: return (proc_id & 15) == 0 ? &chasing_kind : NULL;
    case kControlTabLargeProc >> 4: return (proc_id & 15) < 8 ? &tabs_kind : NULL;
    case kControlSeparatorLineProc >> 4: return (proc_id & 15) == 0 ? &sepa_kind : NULL;
    case kControlGroupBoxTextTitleProc >> 4:
        switch (proc_id & 3) {
        case 0: return &grp_kind;
        case 1: return &cgrp_kind;
        case 2: return &pgrp_kind;
        default: return NULL;
        }
    case kControlImageWellProc >> 4: return (proc_id & 15) == 0 ? &well_kind : NULL;
    case kControlPopupArrowEastProc >> 4: return (proc_id & 15) < 8 ? &parr_kind : NULL;
    case kControlPlacardProc >> 4: return (proc_id & 15) == 0 ? &placard_kind : NULL;
    case kControlClockTimeProc >> 4: return (proc_id & 15) < 4 ? &clock_kind : NULL;
    case kControlPictureProc >> 4: return (proc_id & 15) < 2 ? &pict_kind : NULL;
    case kControlIconProc >> 4: return (proc_id & 15) < 6 ? &icon_kind : NULL;
    case kControlWindowHeaderProc >> 4: return (proc_id & 15) < 2 ? &whed_kind : NULL;
    case kControlPopupButtonProc >> 4: return &popup_kind;
    case kControlRadioGroupProc >> 4: return (proc_id & 15) == 0 ? &rgrp_kind : NULL;
    case 30: return (proc_id & 15) == 0 ? &disb_kind : NULL;
    case 31: return (proc_id & 15) == 0 ? &round_kind : NULL;
    default: return ctl_rest_kind_for_proc(proc_id);
    }
}

BRIDGE(b_GetControlPopupMenuHandle)
{
    struct hiobject *v = kind_arg(c, 0, kControlKindPopupButton);
    R32(c, v ? popup_of(v)->menu : 0);
}

BRIDGE(b_SetControlPopupMenuHandle)
{
    struct hiobject *v = kind_arg(c, 0, kControlKindPopupButton);
    if (!v) return;
    popup_set_menu(v, popup_of(v), A(c, 1), 0, 1);
    ctl_changed(v, 0);
}

BRIDGE(b_GetControlPopupMenuID)
{
    struct hiobject *v = kind_arg(c, 0, kControlKindPopupButton);
    R32(c, v ? (uint32_t)(int32_t)popup_of(v)->menu_id : 0);
}

BRIDGE(b_SetControlPopupMenuID)
{
    struct hiobject *v = kind_arg(c, 0, kControlKindPopupButton);
    if (!v) return;
    struct popup_data *p = popup_of(v);
    p->menu_id = (int16_t)A(c, 1);
    uint32_t menu = guest_menu_for_id(p->menu_id);
    if (menu) popup_set_menu(v, p, menu, 0, 0);
    p->menu_id = (int16_t)A(c, 1);
    ctl_changed(v, 0);
}

BRIDGE(b_CreatePopupButtonControl)
{
    struct hiobject *v = NULL;
    int32_t status = create(c, kControlKindPopupButton, string_arg(A(c, 2)), &v);
    if (v) {
        struct popup_data *p = popup_of(v);
        p->menu_id = (int16_t)A(c, 3);
        p->variable = (uint8_t)A(c, 4);
        p->title_width = (int16_t)A(c, 5);
        p->justification = (int16_t)A(c, 6);
        p->style = (uint8_t)A(c, 7);
        uint32_t menu = guest_menu_for_id(p->menu_id);
        popup_set_menu(v, p, menu, 0, 0);
        p->menu_id = (int16_t)A(c, 3);
        ctl_create_finish(v, A(c, 0));
    }
    out_ref(c, 8, v, status);
}

BRIDGE(b_CreatePopupArrowControl)
{
    struct hiobject *v = NULL;
    int32_t status = create(c, kControlKindPopupArrow, NULL, &v);
    if (v) {
        struct arrow_data *d = kd(v);
        d->orientation = (int16_t)A(c, 2);
        d->size = (int16_t)A(c, 3);
        ctl_create_finish(v, A(c, 0));
    }
    out_ref(c, 4, v, status);
}

BRIDGE(b_CreateBevelButtonControl)
{
    struct hiobject *v = NULL;
    int32_t status = create(c, kControlKindBevelButton, string_arg(A(c, 2)), &v);
    if (v) {
        struct bevel_data *d = bevel_of(v);
        d->thickness = (uint16_t)A(c, 3);
        d->text_align = kControlBevelButtonAlignTextCenter;
        d->behavior = (uint16_t)A(c, 4);
        set_content(d->content, A(c, 5));
        uint32_t menu = guest_menu_for_id((int16_t)A(c, 6));
        if (menu) bevel_set_menu(d, menu, 0);
        d->menu_behavior = (uint16_t)A(c, 7);
        d->menu_right = (uint16_t)A(c, 8) == kControlBevelButtonMenuOnRight;
        d->behavior |= d->menu_behavior;
        bevel_behaviour(v);
        ctl_set_range(v, 0, 0, d->menu ? ctl_menu_count(d->menu) : 1);
        ctl_create_finish(v, A(c, 0));
    }
    out_ref(c, 9, v, status);
}

static struct hiobject *bevel_arg(struct gcall *c) { return kind_arg(c, 0, kControlKindBevelButton); }

static int32_t not_bevel(struct gcall *c)
{
    return control_arg(c, 0) ? errDataNotSupported : errUnknownControl;
}

BRIDGE(b_GetBevelButtonContentInfo)
{
    struct hiobject *v = bevel_arg(c);
    if (!v) {
        R32(c, (uint32_t)not_bevel(c));
        return;
    }
    if (A(c, 1)) memcpy(g2h(A(c, 1)), bevel_of(v)->content, 6);
    R32(c, noErr);
}

BRIDGE(b_SetBevelButtonContentInfo)
{
    struct hiobject *v = bevel_arg(c);
    if (!v) {
        R32(c, (uint32_t)not_bevel(c));
        return;
    }
    set_content(bevel_of(v)->content, A(c, 1));
    ctl_changed(v, 0);
    R32(c, noErr);
}

BRIDGE(b_GetBevelButtonMenuHandle)
{
    struct hiobject *v = bevel_arg(c);
    if (!v) {
        R32(c, (uint32_t)not_bevel(c));
        return;
    }
    if (A(c, 1)) gw32(A(c, 1), bevel_of(v)->menu);
    R32(c, noErr);
}

BRIDGE(b_GetBevelButtonMenuValue)
{
    struct hiobject *v = bevel_arg(c);
    if (!v) {
        R32(c, (uint32_t)not_bevel(c));
        return;
    }
    if (A(c, 1)) gw16(A(c, 1), (uint16_t)bevel_of(v)->menu_value);
    R32(c, noErr);
}

BRIDGE(b_SetBevelButtonMenuValue)
{
    struct hiobject *v = bevel_arg(c);
    if (!v) {
        R32(c, (uint32_t)not_bevel(c));
        return;
    }
    struct bevel_data *d = bevel_of(v);
    if (!d->menu) {
        R32(c, (uint32_t)errDataNotSupported);
        return;
    }
    int count = ctl_menu_count(d->menu), value = (int16_t)A(c, 1);
    value = value > count ? count : value < 1 ? 1 : value;
    if (!d->multi) {
        if (d->menu_value > 0) ctl_menu_check(d->menu, d->menu_value, 0);
        ctl_menu_check(d->menu, value, 1);
    }
    d->menu_value = (int16_t)value;
    R32(c, noErr);
}

BRIDGE(b_SetBevelButtonGraphicAlignment)
{
    struct hiobject *v = bevel_arg(c);
    if (!v) {
        R32(c, (uint32_t)not_bevel(c));
        return;
    }
    struct bevel_data *d = bevel_of(v);
    d->graphic_align = (int16_t)A(c, 1);
    d->graphic_offset[0] = (int16_t)A(c, 3);
    d->graphic_offset[1] = (int16_t)A(c, 2);
    ctl_changed(v, 0);
    R32(c, noErr);
}

BRIDGE(b_SetBevelButtonTextAlignment)
{
    struct hiobject *v = bevel_arg(c);
    if (!v) {
        R32(c, (uint32_t)not_bevel(c));
        return;
    }
    struct bevel_data *d = bevel_of(v);
    d->text_align = (int16_t)A(c, 1);
    d->text_offset = (int16_t)A(c, 2);
    ctl_changed(v, 0);
    R32(c, noErr);
}

BRIDGE(b_SetBevelButtonTextPlacement)
{
    struct hiobject *v = bevel_arg(c);
    if (!v) {
        R32(c, (uint32_t)not_bevel(c));
        return;
    }
    struct bevel_data *d = bevel_of(v);
    d->placement = (int16_t)A(c, 1);
    d->text_offset = 0;
    d->text_align = d->placement == kControlBevelButtonPlaceToRightOfGraphic  ? kControlBevelButtonAlignTextFlushLeft
                    : d->placement == kControlBevelButtonPlaceToLeftOfGraphic ? kControlBevelButtonAlignTextFlushRight
                                                                              : kControlBevelButtonAlignTextCenter;
    ctl_changed(v, 0);
    R32(c, noErr);
}

BRIDGE(b_SetBevelButtonTransform)
{
    struct hiobject *v = bevel_arg(c);
    if (!v) {
        R32(c, (uint32_t)not_bevel(c));
        return;
    }
    bevel_of(v)->transform = (int16_t)A(c, 1);
    ctl_changed(v, 0);
    R32(c, noErr);
}

static void set_data_bytes(struct hiobject *v, int16_t part, uint32_t tag, const void *bytes, int32_t size)
{
    uint32_t buffer = gmemdup(bytes, (uint32_t)size);
    ctl_set_data(v, part, tag, buffer, size);
    gfree(buffer);
}

BRIDGE(b_CreatePushButtonWithIconControl)
{
    struct hiobject *v = NULL;
    int32_t status = create(c, kControlKindPushButton, string_arg(A(c, 2)), &v);
    if (v) {
        if (A(c, 3)) set_data_bytes(v, 0, kControlPushButtonContentTag, g2h(A(c, 3)), 6);
        uint16_t alignment = (uint16_t)A(c, 4);
        set_data_bytes(v, 0, kControlPushButtonIconAlignmentTag, &alignment, 2);
        ctl_create_finish(v, A(c, 0));
    }
    out_ref(c, 5, v, status);
}

BRIDGE(b_CreateRadioGroupControl)
{
    struct hiobject *v = NULL;
    int32_t status = create(c, kControlKindRadioGroup, NULL, &v);
    if (v) {
        ctl_create_finish(v, A(c, 0));
    }
    out_ref(c, 2, v, status);
}

BRIDGE(b_CreateRoundButtonControl)
{
    struct hiobject *v = NULL;
    int32_t status = create(c, kControlKindRoundButton, NULL, &v);
    if (v) {
        ctl_set_size(v, (int16_t)A(c, 2) == kControlRoundButtonLargeSize ? kControlRoundButtonLargeSize : kControlRoundButtonNormalSize);
        if (A(c, 3)) set_content(((struct round_data *)kd(v))->content, A(c, 3));
        ctl_set_range(v, 0, 0, 1);
        ctl_create_finish(v, A(c, 0));
    }
    out_ref(c, 4, v, status);
}

BRIDGE(b_CreateGroupBoxControl)
{
    struct hiobject *v = NULL;
    int32_t status = create(c, kControlKindGroupBox, string_arg(A(c, 2)), &v);
    if (v) {
        group_of(v)->primary = (uint8_t)A(c, 3);
        ctl_create_finish(v, A(c, 0));
    }
    out_ref(c, 4, v, status);
}

BRIDGE(b_CreateCheckGroupBoxControl)
{
    struct hiobject *v = NULL;
    int32_t status = create(c, kControlKindCheckGroupBox, string_arg(A(c, 2)), &v);
    if (v) {
        group_of(v)->primary = (uint8_t)A(c, 4);
        int32_t value = (int32_t)A(c, 3);
        ctl_set_range(v, value < 0 ? 0 : value > 2 ? 2 : value, 0, 2);
        if ((uint8_t)A(c, 5)) cvw(v)->features |= F_AUTO_TOGGLE;
        ctl_create_finish(v, A(c, 0));
    }
    out_ref(c, 6, v, status);
}

BRIDGE(b_CreatePopupGroupBoxControl)
{
    struct hiobject *v = NULL;
    int32_t status = create(c, kControlKindPopupGroupBox, string_arg(A(c, 2)), &v);
    if (v) {
        struct group_data *d = group_of(v);
        d->primary = (uint8_t)A(c, 3);
        d->popup.menu_id = (int16_t)A(c, 4);
        d->popup.variable = (uint8_t)A(c, 5);
        d->popup.title_width = (int16_t)A(c, 6);
        d->popup.justification = (int16_t)A(c, 7);
        d->popup.style = (uint8_t)A(c, 8);
        popup_set_menu(v, &d->popup, guest_menu_for_id(d->popup.menu_id), 0, 0);
        d->popup.menu_id = (int16_t)A(c, 4);
        ctl_create_finish(v, A(c, 0));
    }
    out_ref(c, 9, v, status);
}

static void simple_create(struct gcall *c, uint32_t code, unsigned out)
{
    struct hiobject *v = NULL;
    int32_t status = create(c, code, NULL, &v);
    if (v) ctl_create_finish(v, A(c, 0));
    out_ref(c, out, v, status);
}

BRIDGE(b_CreatePlacardControl) { simple_create(c, kControlKindPlacard, 2); }
BRIDGE(b_CreateSeparatorControl) { simple_create(c, kControlKindSeparator, 2); }

BRIDGE(b_CreateWindowHeaderControl)
{
    struct hiobject *v = NULL;
    int32_t status = create(c, kControlKindWindowHeader, NULL, &v);
    if (v) {
        ((struct header_data *)kd(v))->list = (uint8_t)A(c, 2);
        ctl_create_finish(v, A(c, 0));
    }
    out_ref(c, 3, v, status);
}

static void clamp_range(struct hiobject *v, int32_t value, int32_t minimum, int32_t maximum)
{
    if (maximum < minimum) maximum = minimum;
    ctl_set_range(v, value < minimum ? minimum : value > maximum ? maximum : value, minimum, maximum);
}

static void nib_content(uint8_t content[6], const struct ctl_nib *n)
{
    uint32_t info = gcalloc(1, 6), ref = gcalloc(1, 4);
    uint32_t value = (uint16_t)n->content_id;
    if (n->content_type == kControlContentIconRef)
        value = DG("_GetIconRef", (uint32_t)-32768 /* kOnSystemDisk */, n->icon_creator, n->icon_type, ref) ? 0 : gr32(ref);
    if (value) {
        gw16(info, (uint16_t)n->content_type);
        if (n->content_type == kControlContentIconRef) gw32(info + 2, value);
        else gw16(info + 2, (uint16_t)value);
        set_content(content, info);
        if (n->content_type == kControlContentIconRef) DG("_ReleaseIconRef", value);
    }
    gfree(info);
    gfree(ref);
}

void ctl_nib_configure(struct hiobject *v, const struct ctl_nib *n)
{
    struct cview *cv = cvw(v);
    switch (cv->kind->code) {
    case kControlKindCheckBox:
    case kControlKindRadioButton:
        cv->features |= F_AUTO_TOGGLE;
        ctl_set_range(v, 0, 0, 2);
        break;
    case kControlKindBevelButton: {
        struct bevel_data *d = bevel_of(v);
        d->thickness = (uint16_t)n->thickness;
        d->text_align = n->text_align;
        d->text_offset = n->text_offset;
        d->graphic_align = n->graphic_align;
        d->placement = n->placement;
        memcpy(d->content, &n->content_type, 2);
        memcpy(d->content + 2, &n->content_id, 2);
        ctl_content_retain(d->content);
        if (n->menu) bevel_set_menu(d, n->menu, 0);
        ctl_set_range(v, 0, 0, d->menu ? ctl_menu_count(d->menu) : 1);
        break;
    }
    case kControlKindPopupButton:
        cv->value = n->value;
        popup_set_menu(v, popup_of(v), n->menu, 0, 0);
        break;
    case kControlKindSlider:
        slider_of(v)->ticks = (uint32_t)n->ticks;
        clamp_range(v, n->value, n->minimum, n->maximum);
        break;
    case kControlKindProgressBar:
        progress_of(v)->indeterminate = n->indeterminate;
        progress_timer(v);
        clamp_range(v, n->value, n->minimum, n->maximum);
        break;
    case kControlKindTabs: {
        struct tabs_data *d = tabs_of(v);
        d->direction = (int16_t)n->direction;
        tabs_resize(v, n->ntabs);
        for (int k = 0; k < n->ntabs; ++k) {
            d->tabs[k].name = n->tabs[k].name ? CFStringCreateCopy(NULL, n->tabs[k].name) : NULL;
            d->tabs[k].enabled = n->tabs[k].enabled;
            d->tabs[k].icon_suite = n->tabs[k].content_id;
        }
        tabs_set_count(v, n->ntabs);
        break;
    }
    case kControlKindRoundButton:
        nib_content(((struct round_data *)kd(v))->content, n);
        ctl_set_range(v, 0, 0, 1);
        break;
    case kControlKindIcon:
        nib_content(imgc_of(v)->content, n);
        if (n->content_type != kControlContentIconRef) imgc_of(v)->res_id = n->content_id;
        break;
    case kControlKindLittleArrows:
    case kControlKindRelevanceBar: clamp_range(v, n->value, n->minimum, n->maximum); break;
    case kControlKindPicture: imgc_of(v)->picture = n->content_id ? carbon_get_resource('PICT', n->content_id) : 0; break;
    case kControlKindGroupBox:
    case kControlKindCheckGroupBox:
    case kControlKindPopupGroupBox: {
        struct group_data *d = group_of(v);
        d->primary = n->primary;
        if (d->title_kind == GROUP_CHECK) {
            cv->features |= F_AUTO_TOGGLE;
            ctl_set_range(v, 0, 0, 2);
        } else if (d->title_kind == GROUP_POPUP) {
            cv->value = n->value;
            popup_set_menu(v, &d->popup, n->menu, 0, 0);
        }
        break;
    }
    case kControlKindDataBrowser: db_nib_configure(v, n); break;
    default: break;
    }
}

BRIDGE(b_CreateSliderControl)
{
    struct hiobject *v = NULL;
    int32_t status = create(c, kControlKindSlider, NULL, &v);
    if (v) {
        struct cview *cv = cvw(v);
        struct slider_data *d = slider_of(v);
        clamp_range(v, (int32_t)A(c, 2), (int32_t)A(c, 3), (int32_t)A(c, 4));
        d->orientation = (int16_t)A(c, 5);
        d->ticks = (uint16_t)A(c, 6);
        slider_live(v, (uint8_t)A(c, 7));
        cv->action = A(c, 8);
        cv->proc_id = (int16_t)(kControlSliderProc | ((uint8_t)A(c, 7) ? kControlSliderLiveFeedback : 0) |
                                (d->ticks ? kControlSliderHasTickMarks : 0) |
                                (d->orientation == kControlSliderPointsUpOrLeft ? kControlSliderReverseDirection : 0) |
                                (d->orientation == kControlSliderDoesNotPoint ? kControlSliderNonDirectional : 0));
        ctl_create_finish(v, A(c, 0));
    }
    out_ref(c, 9, v, status);
}

static struct hiobject *slider_arg(struct gcall *c) { return kind_arg(c, 0, kControlKindSlider); }

BRIDGE(b_HISliderGetThumbOrientation)
{
    struct hiobject *v = slider_arg(c);
    R32(c, v ? (uint32_t)(uint16_t)slider_of(v)->orientation : 0);
}

BRIDGE(b_HISliderSetThumbOrientation)
{
    struct hiobject *v = slider_arg(c);
    if (!v) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    slider_of(v)->orientation = (int16_t)A(c, 1);
    ctl_changed(v, 0);
    R32(c, noErr);
}

BRIDGE(b_HISliderGetTickMarkCount)
{
    struct hiobject *v = slider_arg(c);
    R32(c, v ? slider_of(v)->ticks : 0);
}

BRIDGE(b_HISliderSetTickMarkCount)
{
    struct hiobject *v = slider_arg(c);
    if (!v) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    slider_of(v)->ticks = A(c, 1);
    ctl_changed(v, 0);
    R32(c, noErr);
}

BRIDGE(b_CreateLittleArrowsControl)
{
    struct hiobject *v = NULL;
    int32_t status = create(c, kControlKindLittleArrows, NULL, &v);
    if (v) {
        clamp_range(v, (int32_t)A(c, 2), (int32_t)A(c, 3), (int32_t)A(c, 4));
        ((struct arrows_data *)kd(v))->increment = (int32_t)A(c, 5);
        ctl_create_finish(v, A(c, 0));
    }
    out_ref(c, 6, v, status);
}

BRIDGE(b_CreateProgressBarControl)
{
    struct hiobject *v = NULL;
    int32_t status = create(c, kControlKindProgressBar, NULL, &v);
    if (v) {
        clamp_range(v, (int32_t)A(c, 2), (int32_t)A(c, 3), (int32_t)A(c, 4));
        progress_of(v)->indeterminate = (uint8_t)A(c, 5);
        progress_timer(v);
        ctl_create_finish(v, A(c, 0));
    }
    out_ref(c, 6, v, status);
}

BRIDGE(b_CreateRelevanceBarControl)
{
    struct hiobject *v = NULL;
    int32_t status = create(c, kControlKindRelevanceBar, NULL, &v);
    if (v) {
        clamp_range(v, (int32_t)A(c, 2), (int32_t)A(c, 3), (int32_t)A(c, 4));
        ctl_create_finish(v, A(c, 0));
    }
    out_ref(c, 5, v, status);
}

BRIDGE(b_CreateChasingArrowsControl) { simple_create(c, kControlKindChasingArrows, 2); }

BRIDGE(b_CreateTabsControl)
{
    struct hiobject *v = NULL;
    int32_t status = create(c, kControlKindTabs, NULL, &v);
    if (v) {
        struct tabs_data *d = tabs_of(v);
        ctl_set_size(v, (int16_t)A(c, 2));
        d->direction = (int16_t)A(c, 3);
        int n = (uint16_t)A(c, 4);
        tabs_resize(v, n);
        for (int k = 0; k < n && A(c, 5); ++k) {
            uint32_t e = A(c, 5) + 10 * (uint32_t)k;
            uint32_t icon = gr32(e);
            if (icon) set_content(d->tabs[k].content, icon);
            CFStringRef name = string_arg(gr32(e + 4));
            d->tabs[k].name = name ? CFStringCreateCopy(NULL, name) : NULL;
            d->tabs[k].enabled = gr8(e + 8) != 0;
        }
        tabs_set_count(v, n);
        ctl_create_finish(v, A(c, 0));
    }
    out_ref(c, 6, v, status);
}

BRIDGE(b_GetTabContentRect)
{
    struct hiobject *v = kind_arg(c, 0, kControlKindTabs);
    if (!v) {
        R32(c, (uint32_t)(control_arg(c, 0) ? errDataNotSupported : errUnknownControl));
        return;
    }
    R32(c, (uint32_t)ctl_get_data(v, 0, kControlTabContentRectTag, A(c, 1), 8, NULL));
}

BRIDGE(b_SetTabEnabled)
{
    struct hiobject *v = kind_arg(c, 0, kControlKindTabs);
    if (!v) {
        R32(c, (uint32_t)(control_arg(c, 0) ? errDataNotSupported : errUnknownControl));
        return;
    }
    uint8_t flag = (uint8_t)A(c, 2) != 0;
    uint32_t buffer = gmemdup(&flag, 1);
    int32_t status = ctl_set_data(v, (int16_t)A(c, 1), kControlTabEnabledFlagTag, buffer, 1);
    gfree(buffer);
    R32(c, (uint32_t)status);
}

BRIDGE(b_CreateDisclosureTriangleControl)
{
    struct hiobject *v = NULL;
    int32_t status = create(c, kControlKindDisclosureTriangle, string_arg(A(c, 3)), &v);
    if (v) {
        struct triangle_data *d = triangle_of(v);
        d->orientation = (int16_t)A(c, 2);
        int32_t value = (int32_t)A(c, 4);
        ctl_set_range(v, value ? 1 : 0, 0, 1);
        d->current = value ? 1 : 0;
        d->last = (int16_t)d->current;
        d->displays_title = (uint8_t)A(c, 5);
        if ((uint8_t)A(c, 6)) cvw(v)->features |= F_AUTO_TOGGLE;
        ctl_create_finish(v, A(c, 0));
    }
    out_ref(c, 7, v, status);
}

BRIDGE(b_SetDisclosureTriangleLastValue)
{
    struct hiobject *v = kind_arg(c, 0, kControlKindDisclosureTriangle);
    if (!v) {
        R32(c, (uint32_t)(control_arg(c, 0) ? errDataNotSupported : errUnknownControl));
        return;
    }
    triangle_of(v)->last = (int16_t)A(c, 1);
    R32(c, noErr);
}

BRIDGE(b_HIDisclosureTriangleSetDisplaysTitle)
{
    struct hiobject *v = kind_arg(c, 0, kControlKindDisclosureTriangle);
    if (!v) {
        R32(c, (uint32_t)(ctl_view(ctl_live(A(c, 0))) ? noErr : paramErr));
        return;
    }
    triangle_of(v)->displays_title = (uint8_t)A(c, 1);
    ctl_changed(v, 0);
    R32(c, noErr);
}

BRIDGE(b_HIDisclosureTriangleGetDisplaysTitle)
{
    struct hiobject *v = kind_arg(c, 0, kControlKindDisclosureTriangle);
    R32(c, v ? (uint32_t)(triangle_of(v)->displays_title != 0) : 0);
}

BRIDGE(b_CreateDisclosureButtonControl)
{
    struct hiobject *v = NULL;
    int32_t status = create(c, kControlKindDisclosureButton, NULL, &v);
    if (v) {
        int32_t value = (int32_t)A(c, 2);
        ctl_set_range(v, value ? kControlDisclosureButtonDisclosed : kControlDisclosureButtonClosed, kControlDisclosureButtonClosed,
                      kControlDisclosureButtonDisclosed);
        if ((uint8_t)A(c, 3)) cvw(v)->features |= F_AUTO_TOGGLE;
        ctl_create_finish(v, A(c, 0));
    }
    out_ref(c, 4, v, status);
}

BRIDGE(b_CreateIconControl)
{
    struct hiobject *v = NULL;
    int32_t status = create(c, kControlKindIcon, NULL, &v);
    if (v) {
        struct image_ctl *d = imgc_of(v);
        set_content(d->content, A(c, 2));
        d->dont_track = (uint8_t)A(c, 3);
        int16_t type;
        memcpy(&type, d->content, 2);
        if (type == kControlContentIconSuiteRes || type == kControlContentCIconRes || type == kControlContentICONRes)
            memcpy(&d->res_id, d->content + 2, 2);
        ctl_create_finish(v, A(c, 0));
    }
    out_ref(c, 4, v, status);
}

BRIDGE(b_CreatePictureControl)
{
    struct hiobject *v = NULL;
    int32_t status = create(c, kControlKindPicture, NULL, &v);
    if (v) {
        struct image_ctl *d = imgc_of(v);
        uint8_t content[10];
        read_content(A(c, 2), content);
        int16_t type;
        memcpy(&type, content, 2);
        if (type == kControlContentPictHandle) memcpy(&d->picture, content + 2, 4);
        else if (type == kControlContentPictRes) {
            int16_t id;
            memcpy(&id, content + 2, 2);
            d->picture = carbon_get_resource('PICT', id);
        }
        d->dont_track = (uint8_t)A(c, 3);
        ctl_create_finish(v, A(c, 0));
    }
    out_ref(c, 4, v, status);
}

BRIDGE(b_CreateImageWellControl)
{
    struct hiobject *v = NULL;
    int32_t status = create(c, kControlKindImageWell, NULL, &v);
    if (v) {
        set_content(imgc_of(v)->content, A(c, 2));
        ctl_set_range(v, 0, 0, 0);
        ctl_create_finish(v, A(c, 0));
    }
    out_ref(c, 3, v, status);
}

static struct hiobject *well_arg(struct gcall *c, int32_t *status)
{
    struct hiobject *v = kind_arg(c, 0, kControlKindImageWell);
    *status = v ? noErr : control_arg(c, 0) ? errDataNotSupported : errUnknownControl;
    return v;
}

BRIDGE(b_GetImageWellContentInfo)
{
    int32_t status;
    struct hiobject *v = well_arg(c, &status);
    if (v && A(c, 1)) memcpy(g2h(A(c, 1)), imgc_of(v)->content, 6);
    R32(c, (uint32_t)status);
}

BRIDGE(b_SetImageWellContentInfo)
{
    int32_t status;
    struct hiobject *v = well_arg(c, &status);
    if (v) {
        set_content(imgc_of(v)->content, A(c, 1));
        ctl_changed(v, 0);
    }
    R32(c, (uint32_t)status);
}

BRIDGE(b_SetImageWellTransform)
{
    int32_t status;
    struct hiobject *v = well_arg(c, &status);
    if (v) {
        imgc_of(v)->transform = (int16_t)A(c, 1);
        ctl_changed(v, 0);
    }
    R32(c, (uint32_t)status);
}

BRIDGE(b_CreateClockControl)
{
    struct hiobject *v = NULL;
    int32_t status = create(c, kControlKindClock, NULL, &v);
    if (v) {
        clock_of(v)->type = (uint16_t)A(c, 2);
        clock_set_flags(v, A(c, 3));
        ctl_set_range(v, 0, 0, 0);
        ctl_create_finish(v, A(c, 0));
    }
    out_ref(c, 4, v, status);
}

static const struct bridge_def defs[] = {
    BFN("_GetControlPopupMenuHandle", b_GetControlPopupMenuHandle),
    BFN("_SetControlPopupMenuHandle", b_SetControlPopupMenuHandle),
    BFN("_GetControlPopupMenuID", b_GetControlPopupMenuID),
    BFN("_SetControlPopupMenuID", b_SetControlPopupMenuID),
    BFN("_CreatePopupButtonControl", b_CreatePopupButtonControl),
    BFN("_CreatePopupArrowControl", b_CreatePopupArrowControl),
    BFN("_CreateBevelButtonControl", b_CreateBevelButtonControl),
    BFN("_GetBevelButtonContentInfo", b_GetBevelButtonContentInfo),
    BFN("_SetBevelButtonContentInfo", b_SetBevelButtonContentInfo),
    BFN("_GetBevelButtonMenuHandle", b_GetBevelButtonMenuHandle),
    BFN("_GetBevelButtonMenuValue", b_GetBevelButtonMenuValue),
    BFN("_SetBevelButtonMenuValue", b_SetBevelButtonMenuValue),
    BFN("_SetBevelButtonGraphicAlignment", b_SetBevelButtonGraphicAlignment),
    BFN("_SetBevelButtonTextAlignment", b_SetBevelButtonTextAlignment),
    BFN("_SetBevelButtonTextPlacement", b_SetBevelButtonTextPlacement),
    BFN("_SetBevelButtonTransform", b_SetBevelButtonTransform),
    BFN("_CreatePushButtonWithIconControl", b_CreatePushButtonWithIconControl),
    BFN("_CreateRadioGroupControl", b_CreateRadioGroupControl),
    BFN("_CreateRoundButtonControl", b_CreateRoundButtonControl),
    BFN("_CreateGroupBoxControl", b_CreateGroupBoxControl),
    BFN("_CreateCheckGroupBoxControl", b_CreateCheckGroupBoxControl),
    BFN("_CreatePopupGroupBoxControl", b_CreatePopupGroupBoxControl),
    BFN("_CreatePlacardControl", b_CreatePlacardControl),
    BFN("_CreateWindowHeaderControl", b_CreateWindowHeaderControl),
    BFN("_CreateSeparatorControl", b_CreateSeparatorControl),
    BFN("_CreateSliderControl", b_CreateSliderControl),
    BFN("_HISliderGetThumbOrientation", b_HISliderGetThumbOrientation),
    BFN("_HISliderSetThumbOrientation", b_HISliderSetThumbOrientation),
    BFN("_HISliderGetTickMarkCount", b_HISliderGetTickMarkCount),
    BFN("_HISliderSetTickMarkCount", b_HISliderSetTickMarkCount),
    BFN("_CreateLittleArrowsControl", b_CreateLittleArrowsControl),
    BFN("_CreateProgressBarControl", b_CreateProgressBarControl),
    BFN("_CreateRelevanceBarControl", b_CreateRelevanceBarControl),
    BFN("_CreateChasingArrowsControl", b_CreateChasingArrowsControl),
    BFN("_CreateTabsControl", b_CreateTabsControl),
    BFN("_GetTabContentRect", b_GetTabContentRect),
    BFN("_SetTabEnabled", b_SetTabEnabled),
    BFN("_CreateDisclosureTriangleControl", b_CreateDisclosureTriangleControl),
    BFN("_SetDisclosureTriangleLastValue", b_SetDisclosureTriangleLastValue),
    BFN("_HIDisclosureTriangleSetDisplaysTitle", b_HIDisclosureTriangleSetDisplaysTitle),
    BFN("_HIDisclosureTriangleGetDisplaysTitle", b_HIDisclosureTriangleGetDisplaysTitle),
    BFN("_CreateDisclosureButtonControl", b_CreateDisclosureButtonControl),
    BFN("_CreateIconControl", b_CreateIconControl),
    BFN("_CreatePictureControl", b_CreatePictureControl),
    BFN("_CreateImageWellControl", b_CreateImageWellControl),
    BFN("_GetImageWellContentInfo", b_GetImageWellContentInfo),
    BFN("_SetImageWellContentInfo", b_SetImageWellContentInfo),
    BFN("_SetImageWellTransform", b_SetImageWellTransform),
    BFN("_CreateClockControl", b_CreateClockControl),
};

void ctl_kinds_register_views(void)
{
    static const struct ctl_kind *const all[] = {&popup_kind, &parr_kind, &bevel_kind, &round_kind, &rgrp_kind, &slider_kind,
                                                 &larr_kind, &progress_kind, &relevance_kind, &chasing_kind, &tabs_kind,
                                                 &triangle_kind, &disb_kind, &grp_kind, &cgrp_kind, &pgrp_kind, &placard_kind,
                                                 &whed_kind, &sepa_kind, &well_kind, &icon_kind, &pict_kind, &clock_kind};
    for (size_t k = 0; k < sizeof(all) / sizeof(all[0]); ++k) ctl_register_kind(all[k]);
    ctl_kinds_register_hiviews();
    ctl_kinds_register_rest();
}

void bridge_carbon_control_views_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
