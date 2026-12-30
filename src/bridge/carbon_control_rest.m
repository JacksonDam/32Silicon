#import "carbon_controls.h"

#include "../log.h"

#include <math.h>

static struct cview *cvw(struct hiobject *v) { return ctl_view(v); }

static void set_part_param(uint32_t event, int16_t part) { carbon_event_set_param(event, kEventParamControlPart, typeControlPartCode, 2, &part); }

static uint32_t guest(const char *name, const uint32_t *args, int n, int *ok) { return ctl_guest_call(name, args, n, ok); }

static uint32_t point_slot(CGPoint p) { return (uint32_t)(uint16_t)(int16_t)lround(p.y) | (uint32_t)(uint16_t)(int16_t)lround(p.x) << 16; }

static void stop_timer(CFRunLoopTimerRef *t)
{
    if (!*t) return;
    CFRunLoopTimerInvalidate(*t);
    CFRelease(*t);
    *t = NULL;
}

int32_t ctl_contextual_click(struct hiobject *v, CGPoint window_point, int *shown)
{
    *shown = 0;
    if (!ctl_view(v)) return errUnknownControl;
    uint32_t event = ctl_event(kEventControlContextualMenuClick, v);
    float f[2] = {(float)window_point.x, (float)window_point.y};
    carbon_event_set_param(event, kEventParamMouseLocation, typeHIPoint, 8, f);
    *shown = ctl_send(event, v) == noErr;
    carbon_event_release(event);
    return noErr;
}

BRIDGE(b_HandleControlContextualMenuClick)
{
    struct hiobject *v = ctl_live(A(c, 0));
    if (A(c, 2)) gw8(A(c, 2), 0);
    if (!v) {
        R32(c, (uint32_t)errUnknownControl);
        return;
    }
    CGPoint p = CGPointMake((int16_t)(A(c, 1) >> 16), (int16_t)(A(c, 1) & 0xFFFF));
    struct cwindow *w = ctl_window(v);
    CGPoint window = w ? ctl_port_to_window(w, p) : p;
    int shown = 0;
    int32_t status = ctl_contextual_click(v, window, &shown);
    if (A(c, 2)) gw8(A(c, 2), (uint8_t)shown);
    R32(c, (uint32_t)status);
}

static int32_t drag_event(struct hiobject *v, uint32_t kind, uint32_t drag, int *likes)
{
    uint32_t event = ctl_event(kind, v);
    carbon_event_set_param(event, kEventParamDragRef, typeDragRef, 4, &drag);
    int32_t status = ctl_send(event, v);
    if (likes) {
        uint8_t flag = 0;
        if (status == noErr) carbon_event_get_param(event, kEventParamControlWouldAcceptDrop, typeBoolean, 1, &flag);
        *likes = flag != 0;
    }
    carbon_event_release(event);
    return status;
}

int32_t ctl_drag_tracking(struct hiobject *v, uint32_t message, uint32_t drag, int *likes)
{
    struct cview *cv = cvw(v);
    if (likes) *likes = 0;
    if (!cv) return errUnknownControl;
    if (!cv->drag_tracking) return noErr;
    switch (message) {
    case kDragTrackingEnterControl: {
        int liked = 0;
        int32_t status = drag_event(v, kEventControlDragEnter, drag, &liked);
        if ((cv = cvw(v))) cv->drag_entered = status == noErr;
        if (likes) *likes = status == noErr && liked;
        return noErr;
    }
    case kDragTrackingInControl:
        if (cv->drag_entered) drag_event(v, kEventControlDragWithin, drag, NULL);
        return noErr;
    case kDragTrackingLeaveControl:
        if (cv->drag_entered) drag_event(v, kEventControlDragLeave, drag, NULL);
        if ((cv = cvw(v))) cv->drag_entered = 0;
        return noErr;
    default: return paramErr;
    }
}

int32_t ctl_drag_receive(struct hiobject *v, uint32_t drag)
{
    struct cview *cv = cvw(v);
    if (!cv) return errUnknownControl;
    if (!cv->drag_tracking || !cv->drag_entered) return noErr;
    int32_t status = drag_event(v, kEventControlDragReceive, drag, NULL);
    if ((cv = cvw(v))) cv->drag_entered = 0;
    return status == eventNotHandledErr ? dragNotAcceptedErr : status;
}

BRIDGE(b_HandleControlDragTracking)
{
    struct hiobject *v = ctl_live(A(c, 0));
    int likes = 0;
    int32_t status = v ? ctl_drag_tracking(v, (int16_t)A(c, 1), A(c, 2), &likes) : errUnknownControl;
    if (A(c, 3)) gw8(A(c, 3), (uint8_t)likes);
    R32(c, (uint32_t)status);
}

BRIDGE(b_HandleControlDragReceive)
{
    struct hiobject *v = ctl_live(A(c, 0));
    R32(c, (uint32_t)(v ? ctl_drag_receive(v, A(c, 1)) : errUnknownControl));
}

BRIDGE(b_SetControlDragTrackingEnabled)
{
    struct hiobject *v = ctl_live(A(c, 0));
    if (!v) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    cvw(v)->drag_tracking = (uint8_t)A(c, 1) != 0;
    R32(c, noErr);
}

BRIDGE(b_IsControlDragTrackingEnabled)
{
    struct hiobject *v = ctl_live(A(c, 0));
    if (!v || !A(c, 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    gw8(A(c, 1), (uint8_t)(cvw(v)->drag_tracking != 0));
    R32(c, noErr);
}

BRIDGE(b_SetAutomaticControlDragTrackingEnabledForWindow)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (w) w->auto_drag_tracking = (uint8_t)A(c, 1) != 0;
    R32(c, noErr);
}

BRIDGE(b_IsAutomaticControlDragTrackingEnabledForWindow)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w || !A(c, 1)) {
        R32(c, (uint32_t)(w ? paramErr : errInvalidWindowRef));
        return;
    }
    gw8(A(c, 1), (uint8_t)(w->auto_drag_tracking != 0));
    R32(c, noErr);
}

static struct hiobject *drag_view;
static int drag_likes;

static struct hiobject *drag_target(uint32_t window, double h, double v)
{
    struct cwindow *w = window ? carbon_window(window) : NULL;
    if (!w || !w->auto_drag_tracking || !w->root_view) return NULL;
    CGPoint p = ctl_global_to_window(w, h, v);
    struct hiobject *x = ctl_view_for_mouse(w->root_view, p);
    while (x) {
        struct cview *cv = ctl_view(x);
        if (!cv) return NULL;
        if (cv->drag_tracking && cv->role == ROLE_VIEW && ctl_eff_visible(x)) return x;
        x = cv->superview;
    }
    return NULL;
}

static void drag_leave(uint32_t drag)
{
    struct hiobject *old = drag_view;
    drag_view = NULL;
    drag_likes = 0;
    if (!old) return;
    if (ctl_view(old)) ctl_drag_tracking(old, kDragTrackingLeaveControl, drag, NULL);
    hiobject_release(old);
}

void ctl_drag_moved(uint32_t window, double h, double v, uint32_t drag)
{
    struct hiobject *target = drag_target(window, h, v);
    if (target != drag_view) {
        drag_leave(drag);
        if (!target) return;
        hiobject_retain(target);
        drag_view = target;
        ctl_drag_tracking(target, kDragTrackingEnterControl, drag, &drag_likes);
        return;
    }
    if (drag_view && ctl_view(drag_view)) ctl_drag_tracking(drag_view, kDragTrackingInControl, drag, NULL);
}

int32_t ctl_drag_dropped(uint32_t drag)
{
    struct hiobject *target = drag_view;
    int likes = drag_likes;
    drag_view = NULL;
    drag_likes = 0;
    if (!target) return eventNotHandledErr;
    int32_t status = eventNotHandledErr;
    if (ctl_view(target)) {
        if (likes) status = ctl_drag_receive(target, drag);
        else ctl_drag_tracking(target, kDragTrackingLeaveControl, drag, NULL);
    }
    hiobject_release(target);
    return likes ? status : eventNotHandledErr;
}

void ctl_drag_cancelled(uint32_t drag) { drag_leave(drag); }

static void idle_view(struct hiobject *v)
{
    struct cview *cv = cvw(v);
    if (!cv) return;
    if (cv->def_proc && ctl_cdef_takes(v, F_IDLE)) ctl_cdef(v, MSG_IDLE, 0);
    else if (cv->kind == &ctl_kind_user_pane && (cv->features & F_IDLE) && cv->user_procs[3]) {
        uint32_t args[1] = {v->ref};
        cpu_call(cv->user_procs[3], args, 1);
    }
    cv = cvw(v);
    for (int k = 0; cv && k < cv->nsubviews; ++k) {
        idle_view(cv->subviews[k]);
        cv = cvw(v);
    }
}

BRIDGE(b_IdleControls)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w || !w->root_view) return;
    hiobject_retain(w->root_view);
    struct hiobject *root = w->root_view;
    idle_view(root);
    hiobject_release(root);
}

struct list_data {
    uint32_t list;
    int16_t ldef;
    uint32_t key_filter;
    int double_click;
    int auto_size;
};

static struct list_data *list_of(struct hiobject *v) { return cvw(v)->kd; }

static void list_init(struct hiobject *v) { cvw(v)->kd = calloc(1, sizeof(struct list_data)); }

static void list_dispose(struct hiobject *v)
{
    struct cview *cv = v->family;
    struct list_data *d = cv->kd;
    if (d && d->list) {
        int ok = 0;
        guest("_LDispose", &d->list, 1, &ok);
    }
    free(d);
    cv->kd = NULL;
}

static void list_make(struct hiobject *v, int16_t rows, int16_t columns, int horiz, int vert, int16_t cell_h, int16_t cell_w, int grow)
{
    struct cview *cv = cvw(v);
    struct list_data *d = list_of(v);
    if (!bridge_lookup("_LNew") || !cv->window) return;
    int16_t q[4];
    ctl_rect_to_qd(cv->frame, q);
    if (vert) q[3] = (int16_t)(q[3] - 15);
    if (horiz) q[2] = (int16_t)(q[2] - 15);
    int16_t data[4] = {0, 0, rows, columns};
    uint32_t view = gmemdup(q, 8), bounds = gmemdup(data, 8);
    uint32_t args[9] = {view, bounds, point_slot(CGPointMake(cell_w, cell_h)), (uint32_t)(int32_t)d->ldef, cv->window, 1,
                        (uint32_t)(grow != 0), (uint32_t)(horiz != 0), (uint32_t)(vert != 0)};
    uint32_t old = ctl_current_port();
    struct cwindow *w = carbon_window(cv->window);
    if (w) ctl_set_current_port(w->port);
    int ok = 0;
    d->list = guest("_LNew", args, 9, &ok);
    ctl_set_current_port(old);
    gfree(view);
    gfree(bounds);
}

static void list_draw(struct hiobject *v, CGContextRef cg, int16_t part)
{
    (void)part;
    struct list_data *d = list_of(v);
    CGRect b = ctl_bounds(v);
    HIThemeFrameDrawInfo info = {0, kHIThemeFrameListBox, ctl_theme_state(v) == kThemeStatePressed ? kThemeStateActive : ctl_theme_state(v), 0};
    HIThemeDrawFrame(&b, &info, cg, kHIThemeOrientationNormal);
    if (!d->list || ctl_compositing(v)) return;
    CGContextSetRGBFillColor(cg, 1, 1, 1, 1);
    CGContextFillRect(cg, CGRectInset(b, 1, 1));
    CGContextFlush(cg);
    int ok = 0;
    uint32_t rgn = guest("_NewRgn", NULL, 0, &ok);
    if (!rgn) return;
    int16_t q[4];
    ctl_rect_to_qd(cvw(v)->frame, q);
    uint32_t rect = gmemdup(q, 8);
    uint32_t a1[2] = {rgn, rect};
    guest("_RectRgn", a1, 2, &ok);
    uint32_t a2[2] = {rgn, d->list};
    guest("_LUpdate", a2, 2, &ok);
    guest("_DisposeRgn", &rgn, 1, &ok);
    gfree(rect);
}

static int16_t list_hit(struct hiobject *v, CGPoint p) { return CGRectContainsPoint(ctl_bounds(v), p) ? kControlListBoxPart : 0; }

static int list_part(struct hiobject *v, int16_t part, CGRect *r)
{
    if (part != kControlListBoxPart) return 0;
    *r = ctl_bounds(v);
    return 1;
}

static int32_t list_data_tag(struct hiobject *v, struct ctl_data_req *r)
{
    struct list_data *d = list_of(v);
    switch (r->tag) {
    case kControlListBoxListHandleTag:
        if (!r->get) return errDataNotSupported;
        return ctl_data_u32(r, &d->list);
    case kControlListBoxKeyFilterTag: return ctl_data_u32(r, &d->key_filter);
    case kControlListBoxDoubleClickTag: return ctl_data_bool(r, &d->double_click);
    case kControlListBoxLDEFTag: return ctl_data_s16(r, &d->ldef);
    default: return eventNotHandledErr;
    }
}

static void list_changed(struct hiobject *v, int what)
{
    struct list_data *d = list_of(v);
    if (what != CHANGE_STATE || !d->list) return;
    uint32_t args[2] = {(uint32_t)(ctl_eff_active(v) != 0), d->list};
    int ok = 0;
    guest("_LActivate", args, 2, &ok);
}

static int32_t list_handle(struct hiobject *v, uint32_t event, uint32_t kind)
{
    struct list_data *d = list_of(v);
    if (carbon_event_class(event) != kEventClassControl || kind != kEventControlTrack) return eventNotHandledErr;
    float f[2];
    if (!carbon_event_get_param(event, kEventParamMouseLocation, typeHIPoint, 8, f)) return eventNotHandledErr;
    uint32_t modifiers = 0;
    carbon_event_get_param(event, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
    d->double_click = 0;
    if (d->list && !ctl_compositing(v)) {
        struct cview *cv = cvw(v);
        CGPoint local = ctl_event_to_local(v, CGPointMake(f[0], f[1]));
        CGPoint port = CGPointMake(local.x + cv->frame.origin.x, local.y + cv->frame.origin.y);
        uint32_t args[3] = {point_slot(port), (uint32_t)(uint16_t)modifiers, d->list};
        int ok = 0;
        d->double_click = (uint8_t)guest("_LClick", args, 3, &ok) != 0;
    } else {
        for (;;) {
            struct track_event e;
            int k = carbon_track_next(1, -1, 0, 0, &e);
            if (k == TRACK_UP || k == TRACK_RELEASED || !ctl_view(v)) break;
        }
    }
    set_part_param(event, d->double_click ? kControlListBoxDoubleClickPart : kControlListBoxPart);
    return noErr;
}

static void list_classic(struct hiobject *v, int16_t variant)
{
    struct cview *cv = cvw(v);
    struct list_data *d = list_of(v);
    d->auto_size = variant & 1;
    uint32_t h = carbon_get_resource('ldes', (int16_t)cv->value);
    cv->value = 0;
    uint32_t p = h ? gr32(h) : 0;
    if (!p || s32_handle_size(h) < 17) return;
    d->ldef = (int16_t)gr16(p + 14);
    list_make(v, (int16_t)gr16(p + 2), (int16_t)gr16(p + 4), gr8(p + 12), gr8(p + 10), (int16_t)gr16(p + 6), (int16_t)gr16(p + 8),
              gr8(p + 16));
}

static const struct ctl_kind list_kind = {
    .code = kControlKindListBox,
    .class_id = "com.apple.hiview",
    .features = F_FOCUS | F_DATA | F_FOCUS_ON_CLICK,
    .has_text = 1,
    .init = list_init,
    .classic = list_classic,
    .dispose = list_dispose,
    .draw = list_draw,
    .hit = list_hit,
    .part_rect = list_part,
    .data = list_data_tag,
    .changed = list_changed,
    .handle = list_handle,
};

struct stbx_data {
    CFStringRef text;
    uint32_t delay_before, delay_between;
    uint16_t amount;
    int animating;
    int auto_scroll;
    double offset;
    CFRunLoopTimerRef timer;
};

static struct stbx_data *stbx_of(struct hiobject *v) { return cvw(v)->kd; }

static void stbx_init(struct hiobject *v)
{
    struct stbx_data *d = calloc(1, sizeof(*d));
    d->amount = 1;
    d->animating = 1;
    cvw(v)->kd = d;
}

static void stbx_dispose(struct hiobject *v)
{
    struct cview *cv = v->family;
    struct stbx_data *d = cv->kd;
    if (d) {
        stop_timer(&d->timer);
        if (d->text) CFRelease(d->text);
    }
    free(d);
    cv->kd = NULL;
}

static double stbx_text_height(struct hiobject *v)
{
    struct stbx_data *d = stbx_of(v);
    double w = 0, h = 0, b = 0;
    if (d->text) ctl_text_size(d->text, ctl_text_font_id(v, kThemeSmallSystemFont), ctl_bounds(v).size.width - 8, &w, &h, &b);
    return h;
}

static void stbx_tick(CFRunLoopTimerRef t, void *info)
{
    struct hiobject *v = info;
    struct cview *cv = v->destroyed ? NULL : v->family;
    if (!cv || !cv->kd) return;
    struct stbx_data *d = cv->kd;
    d->offset += d->amount;
    if (d->offset > stbx_text_height(v)) d->offset = -ctl_bounds(v).size.height;
    CFRunLoopTimerSetNextFireDate(t, CFAbsoluteTimeGetCurrent() + d->delay_between / 60.0);
    if (ctl_drawable(v)) ctl_changed(v, 0);
}

static void stbx_timer(struct hiobject *v)
{
    struct stbx_data *d = stbx_of(v);
    int want = d->auto_scroll && d->animating;
    if (want && !d->timer) {
        CFRunLoopTimerContext context = {0, v, NULL, NULL, NULL};
        double between = d->delay_between ? d->delay_between / 60.0 : 1.0 / 60;
        d->timer = CFRunLoopTimerCreate(NULL, CFAbsoluteTimeGetCurrent() + d->delay_before / 60.0, between, 0, 0, stbx_tick, &context);
        CFRunLoopAddTimer(CFRunLoopGetMain(), d->timer, kCFRunLoopCommonModes);
    }
    if (!want) stop_timer(&d->timer);
}

static void stbx_load(struct hiobject *v, int16_t id)
{
    struct stbx_data *d = stbx_of(v);
    uint32_t h = carbon_get_resource('TEXT', id);
    if (d->text) CFRelease(d->text);
    d->text = h && gr32(h) ? ctl_mac_roman(g2h(gr32(h)), s32_handle_size(h)) : NULL;
    d->offset = 0;
}

static void stbx_classic(struct hiobject *v, int16_t variant)
{
    struct cview *cv = cvw(v);
    struct stbx_data *d = stbx_of(v);
    d->auto_scroll = variant & 1;
    d->delay_before = (uint32_t)(uint16_t)cv->minimum;
    d->delay_between = (uint32_t)(uint16_t)cv->maximum;
    stbx_load(v, (int16_t)cv->value);
    cv->value = cv->minimum = cv->maximum = 0;
    stbx_timer(v);
}

static void stbx_draw(struct hiobject *v, CGContextRef cg, int16_t part)
{
    (void)part;
    struct stbx_data *d = stbx_of(v);
    CGRect b = ctl_bounds(v);
    if (!d->text) return;
    CGContextSaveGState(cg);
    CGContextClipToRect(cg, b);
    double h = fmax(stbx_text_height(v), b.size.height);
    CGRect box = CGRectMake(b.origin.x + 4, b.origin.y - d->offset, b.size.width - 8, h);
    ctl_draw_text(v, cg, d->text, box, kHIThemeTextHorizontalFlushLeft, kHIThemeTextVerticalFlushTop, ctl_text_font_id(v, kThemeSmallSystemFont), 0);
    CGContextRestoreGState(cg);
}

static int32_t stbx_data_tag(struct hiobject *v, struct ctl_data_req *r)
{
    struct stbx_data *d = stbx_of(v);
    int32_t status;
    switch (r->tag) {
    case kControlScrollTextBoxDelayBeforeAutoScrollTag: status = ctl_data_u32(r, &d->delay_before); break;
    case kControlScrollTextBoxDelayBetweenAutoScrollTag: status = ctl_data_u32(r, &d->delay_between); break;
    case kControlScrollTextBoxAutoScrollAmountTag: status = ctl_data_fixed(r, &d->amount, 2); break;
    case kControlScrollTextBoxAnimatingTag: status = ctl_data_bool(r, &d->animating); break;
    case kControlScrollTextBoxContentsTag: {
        if (r->get) return errDataNotSupported;
        int16_t id = 0;
        status = ctl_data_s16(r, &id);
        if (status == noErr) stbx_load(v, id);
        break;
    }
    default: return eventNotHandledErr;
    }
    if (!r->get && status == noErr) {
        stop_timer(&d->timer);
        stbx_timer(v);
        ctl_changed(v, 0);
    }
    return status;
}

static const struct ctl_kind stbx_kind = {
    .code = kControlKindScrollingTextBox,
    .class_id = "com.apple.hiview",
    .features = F_DATA,
    .has_text = 1,
    .init = stbx_init,
    .classic = stbx_classic,
    .dispose = stbx_dispose,
    .draw = stbx_draw,
    .data = stbx_data_tag,
};


__attribute__((weak)) const struct ctl_kind *ctl_browser_kind(void) { return NULL; }

const struct ctl_kind *ctl_rest_kind_for_proc(int16_t proc_id)
{
    switch (proc_id) {
    case 464: return ctl_browser_kind();
    case kControlListBoxProc:
    case kControlListBoxAutoSizeProc: return &list_kind;
    case kControlScrollTextBoxProc:
    case kControlScrollTextBoxAutoScrollProc: return &stbx_kind;
    default: return NULL;
    }
}

static int compositing_window(uint32_t window)
{
    struct cwindow *w = window ? carbon_window(window) : NULL;
    return w && carbon_window_is_compositing(w);
}

BRIDGE(b_CreateListBoxControl)
{
    if (A(c, 11)) gw32(A(c, 11), 0);
    if (compositing_window(A(c, 0))) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    struct hiobject *v = NULL;
    int32_t status = ctl_create_and_place(A(c, 0), A(c, 1), &list_kind, NULL, &v);
    if (v) {
        struct list_data *d = list_of(v);
        d->auto_size = (uint8_t)A(c, 2);
        if (A(c, 10)) {
            uint32_t spec = A(c, 10);
            d->ldef = gr32(spec) == kListDefStandardTextType ? 0 : (int16_t)gr32(spec + 4);
        }
        ctl_create_finish(v, A(c, 0));
        if (ctl_view(v))
            list_make(v, (int16_t)A(c, 3), (int16_t)A(c, 4), (uint8_t)A(c, 5), (uint8_t)A(c, 6), (int16_t)A(c, 7), (int16_t)A(c, 8),
                      (uint8_t)A(c, 9));
    }
    if (A(c, 11)) gw32(A(c, 11), v && status == noErr ? v->ref : 0);
    R32(c, (uint32_t)status);
}

BRIDGE(b_CreateScrollingTextBoxControl)
{
    if (A(c, 7)) gw32(A(c, 7), 0);
    if (compositing_window(A(c, 0))) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    struct hiobject *v = NULL;
    int32_t status = ctl_create_and_place(A(c, 0), A(c, 1), &stbx_kind, NULL, &v);
    if (v) {
        struct stbx_data *d = stbx_of(v);
        stbx_load(v, (int16_t)A(c, 2));
        d->auto_scroll = (uint8_t)A(c, 3);
        d->delay_before = A(c, 4);
        d->delay_between = A(c, 5);
        d->amount = (uint16_t)A(c, 6);
        stbx_timer(v);
        ctl_create_finish(v, A(c, 0));
    }
    if (A(c, 7)) gw32(A(c, 7), v && status == noErr ? v->ref : 0);
    R32(c, (uint32_t)status);
}

struct ctl_txn_backend {
    uint32_t (*create)(struct hiobject *v, uint32_t frame_options);
    void (*dispose)(struct hiobject *v, uint32_t txn);
    void (*draw)(struct hiobject *v, uint32_t txn, CGContextRef cg);
    int32_t (*handle)(struct hiobject *v, uint32_t txn, uint32_t event, uint32_t kind);
    void (*focus)(struct hiobject *v, uint32_t txn, int focused);
    CFStringRef (*copy_text)(uint32_t txn, int selected);
    int32_t (*put_text)(uint32_t txn, CFStringRef text, int selected);
    int (*selection)(uint32_t txn, int32_t sel[2], int set);
};

static const struct ctl_txn_backend *txn_backend;

void ctl_set_txn_backend(const struct ctl_txn_backend *backend) { txn_backend = backend; }

struct textview_data {
    uint32_t txn;
    CGColorRef background;
};

static struct textview_data *textview_of(struct hiobject *v) { return cvw(v)->kx; }

static const struct ctl_kind *edit(void) { return ctl_unicode_text_kind(); }

static void textview_init(struct hiobject *v)
{
    edit()->init(v);
    struct textview_data *d = calloc(1, sizeof(*d));
    d->background = CGColorCreateGenericRGB(1, 1, 1, 1);
    cvw(v)->kx = d;
}

static void textview_dispose(struct hiobject *v)
{
    struct cview *cv = v->family;
    struct textview_data *d = cv->kx;
    if (d) {
        if (d->txn && txn_backend && txn_backend->dispose) txn_backend->dispose(v, d->txn);
        if (d->background) CGColorRelease(d->background);
        free(d);
        cv->kx = NULL;
    }
    edit()->dispose(v);
}

static void textview_draw(struct hiobject *v, CGContextRef cg, int16_t part)
{
    struct textview_data *d = textview_of(v);
    if (d->background) {
        CGContextSaveGState(cg);
        CGContextSetFillColorWithColor(cg, d->background);
        CGContextFillRect(cg, ctl_bounds(v));
        CGContextRestoreGState(cg);
    }
    if (d->txn && txn_backend && txn_backend->draw) txn_backend->draw(v, d->txn, cg);
    else edit()->draw(v, cg, part);
}

static int16_t textview_hit(struct hiobject *v, CGPoint p) { return edit()->hit(v, p); }
static int textview_part(struct hiobject *v, int16_t part, CGRect *r) { return edit()->part_rect(v, part, r); }
static int16_t textview_focus(struct hiobject *v, int16_t part, int everything)
{
    int16_t now = edit()->focus(v, part, everything);
    struct textview_data *d = textview_of(v);
    if (d && d->txn && txn_backend && txn_backend->focus) txn_backend->focus(v, d->txn, now != 0);
    return now;
}

static int32_t textview_data(struct hiobject *v, struct ctl_data_req *r)
{
    struct textview_data *d = textview_of(v);
    int selected = r->tag == kControlEditTextInsertCFStringRefTag;
    if (d->txn && txn_backend && txn_backend->copy_text) switch (r->tag) {
    case kControlEditTextCharCount:
    case kControlEditTextCFStringTag:
    case kControlEditTextInsertCFStringRefTag: {
        CFStringRef s = NULL;
        int32_t status;
        if (r->tag == kControlEditTextCharCount && !r->get) return errDataNotSupported;
        if (r->get) {
            s = txn_backend->copy_text(d->txn, selected);
            uint32_t count = s ? (uint32_t)CFStringGetLength(s) : 0;
            status = r->tag == kControlEditTextCharCount ? ctl_data_u32(r, &count) : ctl_data_cfstring(r, &s, 0);
        } else {
            status = ctl_data_cfstring(r, &s, 1);
            if (status == noErr) status = txn_backend->put_text(d->txn, s ? s : CFSTR(""), selected);
        }
        if (s) CFRelease(s);
        return status;
    }
    case kControlEditTextSelectionTag: {
        int32_t now[2] = {0, 0};
        struct cwindow *w = ctl_window(v);
        int focused = w && ctl_focus_of(w) == v;
        if (focused) txn_backend->selection(d->txn, now, 0);
        int16_t sel[2] = {(int16_t)now[0], (int16_t)now[1]};
        int32_t status = ctl_data_fixed(r, sel, 4);
        if (!r->get && status == noErr && focused) {
            now[0] = sel[0];
            now[1] = sel[1];
            txn_backend->selection(d->txn, now, 1);
        }
        return status;
    }
    }
    switch (r->tag) {
    case kControlEditTextCharCount:
    case kControlEditTextSelectionTag:
    case kControlEditTextCFStringTag:
    case kControlEditTextInsertCFStringRefTag: return edit()->data(v, r);
    default: return eventNotHandledErr;
    }
}

static int32_t textview_handle(struct hiobject *v, uint32_t event, uint32_t kind)
{
    struct textview_data *d = textview_of(v);
    if (d && d->txn && txn_backend && txn_backend->handle) {
        int32_t r = txn_backend->handle(v, d->txn, event, kind);
        if (r != eventNotHandledErr) return r;
    }
    return edit()->handle(v, event, kind);
}

static const struct ctl_kind textview_kind = {
    .code = 'hitx',
    .class_id = "com.apple.HITextView",
    .features = F_FOCUS | F_DATA | F_FOCUS_ON_CLICK,
    .text_input = 1,
    .has_text = 1,
    .init = textview_init,
    .dispose = textview_dispose,
    .draw = textview_draw,
    .hit = textview_hit,
    .part_rect = textview_part,
    .data = textview_data,
    .focus = textview_focus,
    .handle = textview_handle,
};

BRIDGE(b_HITextViewCreate)
{
    if (A(c, 3)) gw32(A(c, 3), 0);
    if (!A(c, 3) || A(c, 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    CGRect frame = CGRectZero;
    if (A(c, 0)) {
        float f[4];
        memcpy(f, g2h(A(c, 0)), 16);
        frame = CGRectMake(f[0], f[1], f[2], f[3]);
    }
    struct hiobject *v = ctl_new(&textview_kind, &frame, 0);
    ctl_text_init_model(v, CFSTR(""), 0, 0);
    if (txn_backend && txn_backend->create) textview_of(v)->txn = txn_backend->create(v, A(c, 2));
    gw32(A(c, 3), v->ref);
    R32(c, noErr);
}

static struct hiobject *textview_arg(struct gcall *c)
{
    struct hiobject *v = ctl_live(A(c, 0));
    return v && cvw(v)->kind == &textview_kind ? v : NULL;
}

BRIDGE(b_HITextViewGetTXNObject)
{
    struct hiobject *v = textview_arg(c);
    R32(c, v ? textview_of(v)->txn : 0);
}

BRIDGE(b_HITextViewSetBackgroundColor)
{
    struct hiobject *v = textview_arg(c);
    if (!v) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    struct textview_data *d = textview_of(v);
    CFTypeRef color = s32_cf_from_guest(A(c, 1));
    if (color && CFGetTypeID(color) != CGColorGetTypeID()) color = NULL;
    if (color) CFRetain(color);
    if (d->background) CGColorRelease(d->background);
    d->background = (CGColorRef)color;
    ctl_changed(v, 0);
    R32(c, noErr);
}

BRIDGE(b_HITextViewCopyBackgroundColor)
{
    struct hiobject *v = textview_arg(c);
    if (A(c, 1)) gw32(A(c, 1), 0);
    if (!v || !A(c, 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    CGColorRef color = textview_of(v)->background;
    if (color) gw32(A(c, 1), s32_cf_to_guest(CGColorRetain(color)));
    R32(c, noErr);
}

static const struct bridge_def defs[] = {
    BFN("_HandleControlContextualMenuClick", b_HandleControlContextualMenuClick),
    BFN("_HandleControlDragTracking", b_HandleControlDragTracking),
    BFN("_HandleControlDragReceive", b_HandleControlDragReceive),
    BFN("_SetControlDragTrackingEnabled", b_SetControlDragTrackingEnabled),
    BFN("_IsControlDragTrackingEnabled", b_IsControlDragTrackingEnabled),
    BFN("_SetAutomaticControlDragTrackingEnabledForWindow", b_SetAutomaticControlDragTrackingEnabledForWindow),
    BFN("_IsAutomaticControlDragTrackingEnabledForWindow", b_IsAutomaticControlDragTrackingEnabledForWindow),
    BFN("_IdleControls", b_IdleControls),
    BFN("_CreateListBoxControl", b_CreateListBoxControl),
    BFN("_CreateScrollingTextBoxControl", b_CreateScrollingTextBoxControl),
    BFN("_HITextViewCreate", b_HITextViewCreate),
    BFN("_HITextViewGetTXNObject", b_HITextViewGetTXNObject),
    BFN("_HITextViewSetBackgroundColor", b_HITextViewSetBackgroundColor),
    BFN("_HITextViewCopyBackgroundColor", b_HITextViewCopyBackgroundColor),
};

void ctl_kinds_register_rest(void)
{
    ctl_register_kind(&list_kind);
    ctl_register_kind(&stbx_kind);
    ctl_register_kind(&textview_kind);
    if (ctl_browser_kind()) ctl_register_kind(ctl_browser_kind());
}

void bridge_carbon_control_rest_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
