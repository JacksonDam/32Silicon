#import "carbon_controls.h"
#include "carbon_dialogs.h"

#include "image_data.h"
#include "objc.h"
#include "../log.h"

#include <math.h>

enum { L_VERSION = 0, L_TOP = 4, L_LEFT = 14, L_BOTTOM = 24, L_RIGHT = 34, L_SCALE_X = 44, L_SCALE_Y = 54, L_POS_X = 64, L_POS_Y = 74 };

static uint32_t serial;

static uint32_t lay_view(const uint8_t *l, int at)
{
    uint32_t v;
    memcpy(&v, l + at, 4);
    return v;
}

static uint16_t lay_kind(const uint8_t *l, int at)
{
    uint16_t k;
    memcpy(&k, l + at + 4, 2);
    return k;
}

static float lay_float(const uint8_t *l, int at)
{
    float f;
    memcpy(&f, l + at + 6, 4);
    return f;
}

int ctl_layout_active(struct hiobject *v)
{
    for (struct hiobject *k = v; k; k = ((struct cview *)k->family)->superview) {
        struct cview *cv = k->family;
        if (!cv || cv->layout_suspended > 0) return 0;
    }
    return 1;
}

static struct hiobject *relative_of(struct hiobject *v, uint32_t ref)
{
    struct cview *cv = ctl_view(v);
    if (!ref) return cv ? cv->superview : NULL;
    return ctl_live(ref);
}

static CGRect relative_rect(struct hiobject *v, struct hiobject *r, CGRect frame_or_bounds)
{
    struct cview *cv = ctl_view(v);
    if (r == cv->superview) return CGRectMake(((struct cview *)r->family)->origin.x, ((struct cview *)r->family)->origin.y,
                                              frame_or_bounds.size.width, frame_or_bounds.size.height);
    return frame_or_bounds;
}

static int names(struct hiobject *v, struct hiobject *r)
{
    struct cview *cv = ctl_view(v);
    const uint8_t *l = cv->layout;
    static const int at[] = {L_TOP, L_LEFT, L_BOTTOM, L_RIGHT, L_SCALE_X, L_SCALE_Y, L_POS_X, L_POS_Y};
    for (int k = 0; k < 8; ++k) {
        uint16_t kind = lay_kind(l, at[k]);
        int used = k < 4 ? kind != kHILayoutBindNone : k < 6 ? lay_float(l, at[k]) != 0 : kind != kHILayoutPositionNone;
        if (used && relative_of(v, lay_view(l, at[k])) == r) return 1;
    }
    return 0;
}

static double edge(CGRect r, int which)
{
    switch (which) {
    case 0: return CGRectGetMinY(r);
    case 1: return CGRectGetMinX(r);
    case 2: return CGRectGetMaxY(r);
    default: return CGRectGetMaxX(r);
    }
}

static double side_delta(const uint8_t *l, int at, int vertical, CGRect old, CGRect now)
{
    uint16_t kind = lay_kind(l, at);
    if (kind == kHILayoutBindMin) return vertical ? CGRectGetMinY(now) - CGRectGetMinY(old) : CGRectGetMinX(now) - CGRectGetMinX(old);
    if (kind == kHILayoutBindMax) return vertical ? CGRectGetMaxY(now) - CGRectGetMaxY(old) : CGRectGetMaxX(now) - CGRectGetMaxX(old);
    return 0;
}

static CGRect apply_scale_position(struct hiobject *v, CGRect frame, struct hiobject *only)
{
    struct cview *cv = ctl_view(v);
    const uint8_t *l = cv->layout;
    for (int axis = 0; axis < 2; ++axis) {
        int at = axis ? L_SCALE_Y : L_SCALE_X;
        float ratio = lay_float(l, at);
        struct hiobject *r = relative_of(v, lay_view(l, at));
        if (ratio != 0 && r && (!only || r == only)) {
            struct cview *rc = ctl_view(r);
            CGRect rr = relative_rect(v, r, r == cv->superview ? ctl_bounds(r) : rc->frame);
            if (axis) frame.size.height = ratio * rr.size.height;
            else frame.size.width = ratio * rr.size.width;
        }
    }
    for (int axis = 0; axis < 2; ++axis) {
        int at = axis ? L_POS_Y : L_POS_X;
        uint16_t kind = lay_kind(l, at);
        struct hiobject *r = relative_of(v, lay_view(l, at));
        if (kind == kHILayoutPositionNone || !r || (only && r != only)) continue;
        struct cview *rc = ctl_view(r);
        if (!rc) continue;
        CGRect rr = relative_rect(v, r, r == cv->superview ? ctl_bounds(r) : rc->frame);
        double offset = lay_float(l, at);
        double rmin = axis ? CGRectGetMinY(rr) : CGRectGetMinX(rr), rmax = axis ? CGRectGetMaxY(rr) : CGRectGetMaxX(rr);
        double size = axis ? frame.size.height : frame.size.width;
        double origin;
        if (kind == kHILayoutPositionMin) origin = rmin + offset;
        else if (kind == kHILayoutPositionMax) origin = rmax - size + offset;
        else origin = (rmin + rmax) / 2 - size / 2 + offset;
        if (axis) frame.origin.y = origin;
        else frame.origin.x = origin;
    }
    return frame;
}

static int layout_depth;

static void layout_one(struct hiobject *v, struct hiobject *r, CGRect old, CGRect now)
{
    struct cview *cv = ctl_view(v);
    if (!cv || !ctl_layout_active(v)) return;
    const uint8_t *l = cv->layout;
    if (r == cv->superview) {
        struct cview *rc = ctl_view(r);
        old = CGRectMake(rc->origin.x, rc->origin.y, old.size.width, old.size.height);
        now = CGRectMake(rc->origin.x, rc->origin.y, now.size.width, now.size.height);
    }
    CGRect f = cv->frame;
    double top = CGRectGetMinY(f), left = CGRectGetMinX(f), bottom = CGRectGetMaxY(f), right = CGRectGetMaxX(f);
    int bt = lay_kind(l, L_TOP) && relative_of(v, lay_view(l, L_TOP)) == r;
    int bb = lay_kind(l, L_BOTTOM) && relative_of(v, lay_view(l, L_BOTTOM)) == r;
    int bl = lay_kind(l, L_LEFT) && relative_of(v, lay_view(l, L_LEFT)) == r;
    int br = lay_kind(l, L_RIGHT) && relative_of(v, lay_view(l, L_RIGHT)) == r;
    double dt = bt ? side_delta(l, L_TOP, 1, old, now) : 0, db = bb ? side_delta(l, L_BOTTOM, 1, old, now) : 0;
    double dl = bl ? side_delta(l, L_LEFT, 0, old, now) : 0, dr = br ? side_delta(l, L_RIGHT, 0, old, now) : 0;
    if (bt && bb) {
        top += dt;
        bottom += db;
    } else if (bt || bb) {
        double d = bt ? dt : db;
        top += d;
        bottom += d;
    }
    if (bl && br) {
        left += dl;
        right += dr;
    } else if (bl || br) {
        double d = bl ? dl : dr;
        left += d;
        right += d;
    }
    CGRect frame = CGRectMake(left, top, right - left, bottom - top);
    frame = apply_scale_position(v, frame, r);
    (void)edge;
    if (!CGRectEqualToRect(frame, cv->frame)) ctl_set_frame(v, frame);
}

static void gather_dependents(struct hiobject *r, struct hiobject ***list, int *n)
{
    struct cview *rc = ctl_view(r);
    if (!rc) return;
    struct cview *parent = ctl_view(rc->superview);
    int cap = 0;
    struct hiobject **out = NULL;
    int m = 0;
    if (parent) {
        for (int k = 0; k < parent->nsubviews; ++k) {
            struct hiobject *s = parent->subviews[k];
            if (s == r || !ctl_view(s) || !((struct cview *)s->family)->layout_serial) continue;
            if (names(s, r)) {
                if (m == cap) out = realloc(out, (size_t)(cap = cap ? cap * 2 : 8) * sizeof(*out));
                out[m++] = s;
            }
        }
    }
    for (int k = 0; k < rc->nsubviews; ++k) {
        struct hiobject *s = rc->subviews[k];
        if (!ctl_view(s) || !((struct cview *)s->family)->layout_serial) continue;
        if (names(s, r)) {
            if (m == cap) out = realloc(out, (size_t)(cap = cap ? cap * 2 : 8) * sizeof(*out));
            out[m++] = s;
        }
    }
    for (int i = 1; i < m; ++i)
        for (int j = i; j > 0 && ((struct cview *)out[j - 1]->family)->layout_serial > ((struct cview *)out[j]->family)->layout_serial;
             --j) {
            struct hiobject *t = out[j];
            out[j] = out[j - 1];
            out[j - 1] = t;
        }
    *list = out;
    *n = m;
}

void ctl_layout_frame_changed(struct hiobject *v, CGRect old, CGRect now)
{
    if (layout_depth >= 32) return;
    struct hiobject **list = NULL;
    int n = 0;
    gather_dependents(v, &list, &n);
    if (!n) {
        free(list);
        return;
    }
    ++layout_depth;
    for (int k = 0; k < n; ++k) hiobject_retain(list[k]);
    for (int k = 0; k < n; ++k) {
        if (ctl_view(list[k]) && ctl_view(v)) layout_one(list[k], v, old, now);
    }
    for (int k = 0; k < n; ++k) hiobject_release(list[k]);
    --layout_depth;
    free(list);
}

static struct ctl_area *areas;

static struct ctl_area *area_for(uint32_t ref)
{
    for (struct ctl_area *a = areas; a; a = a->next) {
        if (a->ref == ref) return a;
    }
    return NULL;
}

void ctl_areas_free(struct hiobject *v)
{
    for (struct ctl_area **link = &areas; *link;) {
        struct ctl_area *a = *link;
        if (a->view == v) {
            *link = a->next;
            wm_rgn_free(a->shape);
            handle_drop(a->ref);
            free(a);
        } else {
            link = &a->next;
        }
    }
}

static void area_event(struct ctl_area *a, uint32_t kind, double h, double vv, uint32_t modifiers)
{
    struct hiobject *v = a->view;
    uint32_t event = ctl_event(kind, v);
    carbon_event_set_param(event, kEventParamHIViewTrackingArea, typeHIViewTrackingAreaRef, 4, &a->ref);
    carbon_event_set_param(event, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
    struct cwindow *w = ctl_window(v);
    CGPoint local = ctl_window_to_local(v, ctl_global_to_window(w, h, vv));
    float f[2] = {(float)local.x, (float)local.y};
    carbon_event_set_param(event, kEventParamMouseLocation, typeHIPoint, 8, f);
    ctl_send(event, v);
    carbon_event_release(event);
}

void ctl_areas_motion(double h, double vv, uint32_t modifiers)
{
    for (struct ctl_area *a = areas; a; a = a->next) {
        struct hiobject *v = a->view;
        struct cwindow *w = ctl_window(v);
        int in = 0;
        if (w && ctl_eff_visible(v)) {
            CGPoint local = ctl_window_to_local(v, ctl_global_to_window(w, h, vv));
            if (a->whole) in = CGRectContainsPoint(ctl_bounds(v), local);
            else in = wm_rgn_contains(a->shape, (int)floor(local.y), (int)floor(local.x));
        }
        if (in == a->inside) continue;
        a->inside = in;
        area_event(a, in ? kEventControlTrackingAreaEntered : kEventControlTrackingAreaExited, h, vv, modifiers);
    }
}

static struct hiobject *view(struct gcall *c, unsigned i) { return ctl_live(A(c, i)); }

static void read_hirect(uint32_t a, CGRect *r)
{
    float f[4];
    memcpy(f, g2h(a), 16);
    *r = CGRectMake(f[0], f[1], f[2], f[3]);
}

static void write_hirect(uint32_t a, CGRect r)
{
    float f[4] = {(float)r.origin.x, (float)r.origin.y, (float)r.size.width, (float)r.size.height};
    memcpy(g2h(a), f, 16);
}

static int shape_region(uint32_t shape_ref, struct qrgn *out)
{
    HIShapeRef shape = shape_ref ? (HIShapeRef)s32_cf_from_guest(shape_ref) : NULL;
    if (!shape) return 0;
    wm_rgn_clear(out);
    HIRect b;
    HIShapeGetBounds(shape, &b);
    int16_t r[4];
    ctl_rect_to_qd(b, r);
    for (int v = r[0]; v < r[2]; ++v) {
        int run = -1;
        for (int h = r[1]; h <= r[3]; ++h) {
            CGPoint p = CGPointMake(h + 0.5, v + 0.5);
            int in = h < r[3] && HIShapeContainsPoint(shape, &p);
            if (in && run < 0) run = h;
            if (!in && run >= 0) {
                struct qrgn *row = wm_rgn_new();
                int16_t q[4] = {(int16_t)v, (int16_t)run, (int16_t)(v + 1), (int16_t)h};
                wm_rgn_rect(row, q);
                wm_rgn_union(out, row);
                wm_rgn_free(row);
                run = -1;
            }
        }
    }
    return 1;
}

static HIShapeRef region_shape(const struct qrgn *r)
{
    HIMutableShapeRef shape = HIShapeCreateMutable();
    int16_t (*rects)[4] = NULL;
    int n = wm_rgn_rects(r, &rects);
    for (int k = 0; k < n; ++k) {
        CGRect rect = CGRectMake(rects[k][1], rects[k][0], rects[k][3] - rects[k][1], rects[k][2] - rects[k][0]);
        HIShapeUnionWithRect(shape, &rect);
    }
    free(rects);
    return shape;
}

BRIDGE(b_HIViewGetRoot)
{
    struct cwindow *w = carbon_window(A(c, 0));
    R32(c, w && w->root_view ? w->root_view->ref : 0);
}

BRIDGE(b_HIViewAddSubview)
{
    struct hiobject *parent = view(c, 0), *child = view(c, 1);
    R32(c, (uint32_t)(parent && child ? ctl_embed(child, parent) : controlHandleInvalidErr));
}

BRIDGE(b_HIViewRemoveFromSuperview)
{
    struct hiobject *v = view(c, 0);
    struct cview *cv = ctl_view(v);
    if (!cv) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    R32(c, (uint32_t)ctl_remove(v));
}

BRIDGE(b_HIViewGetSuperview)
{
    struct cview *cv = ctl_view(view(c, 0));
    R32(c, cv && cv->superview ? cv->superview->ref : 0);
}

BRIDGE(b_HIViewGetFirstSubview)
{
    struct cview *cv = ctl_view(view(c, 0));
    R32(c, cv && cv->nsubviews ? cv->subviews[cv->nsubviews - 1]->ref : 0);
}

BRIDGE(b_HIViewGetLastSubview)
{
    struct cview *cv = ctl_view(view(c, 0));
    R32(c, cv && cv->nsubviews ? cv->subviews[0]->ref : 0);
}

BRIDGE(b_HIViewGetNextView)
{
    struct hiobject *v = view(c, 0);
    struct cview *cv = ctl_view(v);
    struct cview *parent = cv ? ctl_view(cv->superview) : NULL;
    int k = ctl_index_of(v);
    R32(c, parent && k > 0 ? parent->subviews[k - 1]->ref : 0);
}

BRIDGE(b_HIViewGetPreviousView)
{
    struct hiobject *v = view(c, 0);
    struct cview *cv = ctl_view(v);
    struct cview *parent = cv ? ctl_view(cv->superview) : NULL;
    int k = ctl_index_of(v);
    R32(c, parent && k >= 0 && k + 1 < parent->nsubviews ? parent->subviews[k + 1]->ref : 0);
}

BRIDGE(b_HIViewCountSubviews)
{
    struct cview *cv = ctl_view(view(c, 0));
    R32(c, cv ? (uint32_t)cv->nsubviews : 0);
}

BRIDGE(b_HIViewGetIndexedSubview)
{
    struct cview *cv = ctl_view(view(c, 0));
    int32_t index = (int32_t)A(c, 1);
    if (!cv) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    if (index < 1 || index > cv->nsubviews) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (A(c, 2)) gw32(A(c, 2), cv->subviews[index - 1]->ref);
    R32(c, noErr);
}

BRIDGE(b_HIViewSetZOrder)
{
    struct hiobject *v = view(c, 0), *other = A(c, 2) ? view(c, 2) : NULL;
    struct cview *cv = ctl_view(v);
    uint32_t op = A(c, 1);
    if (!cv) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    struct cview *parent = ctl_view(cv->superview);
    if (!parent || (A(c, 2) && (!other || ((struct cview *)other->family)->superview != cv->superview || other == v)) ||
        (op != kHIViewZOrderAbove && op != kHIViewZOrderBelow)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    int k = ctl_index_of(v);
    memmove(parent->subviews + k, parent->subviews + k + 1, (size_t)(parent->nsubviews - k - 1) * sizeof(*parent->subviews));
    parent->nsubviews--;
    int at;
    if (!other) at = op == kHIViewZOrderAbove ? parent->nsubviews : 0;
    else {
        int o = ctl_index_of(other);
        at = op == kHIViewZOrderAbove ? o + 1 : o;
    }
    memmove(parent->subviews + at + 1, parent->subviews + at, (size_t)(parent->nsubviews - at) * sizeof(*parent->subviews));
    parent->subviews[at] = v;
    parent->nsubviews++;
    if (at != k) ctl_changed(v, 0);
    R32(c, noErr);
}

BRIDGE(b_HIViewSetVisible)
{
    struct hiobject *v = view(c, 0);
    if (!v) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    ctl_set_visible(v, (uint8_t)A(c, 1), 1);
    R32(c, noErr);
}

BRIDGE(b_HIViewIsVisible)
{
    if (!ctl_on_screen(view(c, 0))) {
        R32(c, 0);
        return;
    }
    struct hiobject *v = view(c, 0);
    R32(c, v && ctl_window(v) ? (uint32_t)ctl_eff_visible(v) : 0);
}

BRIDGE(b_HIViewIsLatentlyVisible)
{
    struct cview *cv = ctl_view(view(c, 0));
    R32(c, cv ? (uint32_t)(cv->visible != 0) : 0);
}

BRIDGE(b_HIViewSetHilite)
{
    struct hiobject *v = view(c, 0);
    if (!v) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    ctl_hilite(v, (uint16_t)A(c, 1));
    R32(c, noErr);
}

BRIDGE(b_HIViewIsActive)
{
    struct hiobject *v = view(c, 0);
    struct cview *cv = ctl_view(v);
    if (A(c, 1)) gw8(A(c, 1), cv ? cv->active != 0 : 0);
    R32(c, v ? (uint32_t)ctl_eff_active(v) : 0);
}

BRIDGE(b_HIViewSetActivated)
{
    struct hiobject *v = view(c, 0);
    if (!v) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    ctl_set_active(v, (uint8_t)A(c, 1));
    R32(c, noErr);
}

BRIDGE(b_HIViewIsEnabled)
{
    struct hiobject *v = view(c, 0);
    struct cview *cv = ctl_view(v);
    if (A(c, 1)) gw8(A(c, 1), cv ? cv->enabled != 0 : 0);
    R32(c, v ? (uint32_t)ctl_eff_enabled(v) : 0);
}

BRIDGE(b_HIViewSetEnabled)
{
    struct hiobject *v = view(c, 0);
    if (!v) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    ctl_set_enabled(v, (uint8_t)A(c, 1));
    R32(c, noErr);
}

BRIDGE(b_HIViewIsCompositingEnabled)
{
    struct hiobject *v = view(c, 0);
    R32(c, v ? (uint32_t)ctl_compositing(v) : 0);
}

BRIDGE(b_HIViewSetText)
{
    struct hiobject *v = view(c, 0);
    CFTypeRef s = s32_cf_from_guest(A(c, 1));
    if (!v) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    if (s && CFGetTypeID(s) != CFStringGetTypeID()) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (ctl_is_text(v)) {
        ctl_text_put(v, s ? s : CFSTR(""));
        R32(c, noErr);
        return;
    }
    uint32_t text = A(c, 1), buffer = gmemdup(&text, 4);
    if (ctl_set_data(v, 0, kControlEditTextCFStringTag, buffer, 4) != noErr) ctl_set_title(v, s);
    gfree(buffer);
    R32(c, noErr);
}

BRIDGE(b_HIViewCopyText)
{
    struct hiobject *v = view(c, 0);
    struct cview *cv = ctl_view(v);
    if (!cv) {
        R32(c, 0);
        return;
    }
    if (!ctl_is_text(v)) {
        uint32_t buffer = gcalloc(1, 4), given = 0;
        if (ctl_get_data(v, 0, kControlEditTextCFStringTag, buffer, 4, NULL) == noErr) given = gr32(buffer);
        gfree(buffer);
        if (given) {
            R32(c, given);
            return;
        }
        cv = ctl_view(v);
    }
    CFStringRef s = ctl_is_text(v) ? ctl_text_get(v) : CFStringCreateCopy(NULL, cv && cv->title ? cv->title : CFSTR(""));
    R32(c, s32_cf_to_guest(s));
}

BRIDGE(b_HIViewGetValue)
{
    struct cview *cv = ctl_view(view(c, 0));
    R32(c, cv ? (uint32_t)cv->value : 0);
}
BRIDGE(b_HIViewGetMinimum)
{
    struct cview *cv = ctl_view(view(c, 0));
    R32(c, cv ? (uint32_t)cv->minimum : 0);
}
BRIDGE(b_HIViewGetMaximum)
{
    struct cview *cv = ctl_view(view(c, 0));
    R32(c, cv ? (uint32_t)cv->maximum : 0);
}
BRIDGE(b_HIViewGetViewSize)
{
    struct cview *cv = ctl_view(view(c, 0));
    R32(c, cv ? (uint32_t)cv->view_size : 0);
}

static void set_number(struct gcall *c, void (*fn)(struct hiobject *, int32_t))
{
    struct hiobject *v = view(c, 0);
    if (!v) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    fn(v, (int32_t)A(c, 1));
    R32(c, noErr);
}

BRIDGE(b_HIViewSetValue) { set_number(c, ctl_set_value); }
BRIDGE(b_HIViewSetMinimum) { set_number(c, ctl_set_minimum); }
BRIDGE(b_HIViewSetMaximum) { set_number(c, ctl_set_maximum); }
BRIDGE(b_HIViewSetViewSize) { set_number(c, ctl_set_view_size); }

BRIDGE(b_HIViewIsValid) { R32(c, view(c, 0) != NULL); }

BRIDGE(b_HIViewSetID)
{
    struct cview *cv = ctl_view(view(c, 0));
    if (!cv) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    cv->signature = A(c, 1);
    cv->id = (int32_t)A(c, 2);
    R32(c, noErr);
}

BRIDGE(b_HIViewGetID)
{
    struct cview *cv = ctl_view(view(c, 0));
    if (!cv || !A(c, 1)) {
        R32(c, (uint32_t)(cv ? paramErr : controlHandleInvalidErr));
        return;
    }
    gw32(A(c, 1), cv->signature);
    gw32(A(c, 1) + 4, (uint32_t)cv->id);
    R32(c, noErr);
}

BRIDGE(b_HIViewSetCommandID)
{
    struct cview *cv = ctl_view(view(c, 0));
    if (cv) cv->command = A(c, 1);
    R32(c, (uint32_t)(cv ? noErr : controlHandleInvalidErr));
}

BRIDGE(b_HIViewGetCommandID)
{
    struct cview *cv = ctl_view(view(c, 0));
    if (A(c, 1)) gw32(A(c, 1), cv ? cv->command : 0);
    R32(c, (uint32_t)(cv ? noErr : controlHandleInvalidErr));
}

BRIDGE(b_HIViewGetKind)
{
    struct hiobject *v = view(c, 0);
    if (!v || !A(c, 1)) {
        R32(c, (uint32_t)(v ? paramErr : controlHandleInvalidErr));
        return;
    }
    uint32_t buffer = gcalloc(1, 8);
    int32_t status = ctl_get_data(v, 0, kControlKindTag, buffer, 8, NULL);
    if (status == noErr) memcpy(AP(c, 1), g2h(buffer), 8);
    gfree(buffer);
    R32(c, (uint32_t)status);
}

BRIDGE(b_HIViewGetBounds)
{
    struct hiobject *v = view(c, 0);
    if (!v || !A(c, 1)) {
        R32(c, (uint32_t)(v ? paramErr : controlHandleInvalidErr));
        return;
    }
    CGRect r = ctl_bounds(v);
    r.origin = ctl_local_to_event(v, r.origin);
    write_hirect(A(c, 1), r);
    R32(c, noErr);
}

BRIDGE(b_HIViewGetFrame)
{
    struct cview *cv = ctl_view(view(c, 0));
    if (!cv || !A(c, 1)) {
        R32(c, (uint32_t)(cv ? paramErr : controlHandleInvalidErr));
        return;
    }
    write_hirect(A(c, 1), cv->frame);
    R32(c, noErr);
}

BRIDGE(b_HIViewSetFrame)
{
    struct hiobject *v = view(c, 0);
    if (!v || !A(c, 1)) {
        R32(c, (uint32_t)(v ? paramErr : controlHandleInvalidErr));
        return;
    }
    CGRect r;
    read_hirect(A(c, 1), &r);
    ctl_set_frame(v, r);
    R32(c, noErr);
}

BRIDGE(b_HIViewMoveBy)
{
    struct hiobject *v = view(c, 0);
    struct cview *cv = ctl_view(v);
    if (!cv) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    ctl_set_frame(v, CGRectOffset(cv->frame, AF(c, 1), AF(c, 2)));
    R32(c, noErr);
}

BRIDGE(b_HIViewPlaceInSuperviewAt)
{
    struct hiobject *v = view(c, 0);
    struct cview *cv = ctl_view(v);
    if (!cv) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    CGRect f = cv->frame;
    f.origin = CGPointMake(AF(c, 1), AF(c, 2));
    ctl_set_frame(v, f);
    R32(c, noErr);
}

BRIDGE(b_HIViewReshapeStructure)
{
    struct hiobject *v = view(c, 0);
    if (!v) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    if (ctl_compositing(v)) ctl_mark(v, NULL, 1);
    R32(c, noErr);
}

BRIDGE(b_HIViewRegionChanged)
{
    struct hiobject *v = view(c, 0);
    if (!v) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    if (ctl_compositing(v) && (int16_t)A(c, 1) == kControlStructureMetaPart) ctl_mark(v, NULL, 1);
    R32(c, noErr);
}

BRIDGE(b_HIViewCopyShape)
{
    struct hiobject *v = view(c, 0);
    if (A(c, 2)) gw32(A(c, 2), 0);
    if (!v) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    struct qrgn *r = wm_rgn_new();
    int32_t status = ctl_region(v, (int16_t)A(c, 1), r);
    if (status == noErr) {
        HIShapeRef shape = region_shape(r);
        if (A(c, 2)) gw32(A(c, 2), s32_cf_to_guest(shape));
    }
    wm_rgn_free(r);
    R32(c, (uint32_t)status);
}

BRIDGE(b_HIViewGetOptimalBounds)
{
    struct hiobject *v = view(c, 0);
    if (!v) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    int16_t r[4], baseline = 0;
    if (!ctl_optimal_known(v, r, &baseline)) {
        r[2] = r[0];
        r[3] = r[1];
    }
    struct cview *cv = ctl_view(v);
    if (A(c, 1)) write_hirect(A(c, 1), CGRectMake(cv->frame.origin.x, cv->frame.origin.y, r[3] - r[1], r[2] - r[0]));
    if (A(c, 2)) {
        float b = baseline;
        memcpy(AP(c, 2), &b, 4);
    }
    R32(c, noErr);
}

static void text_attribute(struct gcall *c, uint32_t tag, uint32_t value)
{
    struct hiobject *v = view(c, 0);
    if (!v) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    uint32_t buffer = gmemdup(&value, 4);
    int32_t status = ctl_set_data(v, (int16_t)A(c, 1), tag, buffer, 4);
    gfree(buffer);
    R32(c, (uint32_t)status);
}

BRIDGE(b_HIViewSetTextFont) { text_attribute(c, kControlThemeTextFontTag, A(c, 2)); }
BRIDGE(b_HIViewSetTextHorizontalFlush) { text_attribute(c, kControlThemeTextHorizontalFlushTag, A(c, 2)); }
BRIDGE(b_HIViewSetTextVerticalFlush) { text_attribute(c, kControlThemeTextVerticalFlushTag, A(c, 2)); }
BRIDGE(b_HIViewSetTextTruncation)
{
    uint32_t value = A(c, 2) == kHIThemeTextTruncationDefault ? (uint32_t)-1 : A(c, 2);
    text_attribute(c, kControlThemeTextTruncationTag, value);
}

BRIDGE(b_HIViewGetThemeTextInfo)
{
    struct hiobject *v = view(c, 0);
    if (!v) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    if (A(c, 2) != 1 || !A(c, 3)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    R32(c, (uint32_t)ctl_get_data(v, (int16_t)A(c, 1), kControlThemeTextInfoTag, A(c, 3), 36, NULL));
}

BRIDGE(b_HIViewGetViewForMouseEvent)
{
    struct hiobject *start = view(c, 0);
    if (A(c, 2)) gw32(A(c, 2), 0);
    if (!start) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    struct cwindow *w = ctl_window(start);
    double h = 0, vv = 0;
    CGPoint p;
    float f[2];
    if (carbon_event_get_param(A(c, 1), kEventParamWindowMouseLocation, typeHIPoint, 8, f)) {
        p = CGPointMake(f[0], f[1]);
    } else if (carbon_event_get_point(A(c, 1), kEventParamMouseLocation, &h, &vv)) {
        p = ctl_global_to_window(w, h, vv);
    } else {
        struct carbon_input *in = carbon_input_state();
        p = ctl_global_to_window(w, in->h, in->v);
    }
    struct hiobject *hit = ctl_view_for_mouse(start, p);
    if (A(c, 2)) gw32(A(c, 2), hit ? hit->ref : 0);
    R32(c, noErr);
}

BRIDGE(b_HIViewClick)
{
    struct hiobject *v = view(c, 0);
    R32(c, (uint32_t)(v ? ctl_click(v, A(c, 1)) : controlHandleInvalidErr));
}

BRIDGE(b_HIViewSimulateClick)
{
    struct hiobject *v = view(c, 0);
    int16_t part = 0;
    int32_t status = v ? ctl_simulate_click(v, (int16_t)A(c, 1), A(c, 2), &part) : controlHandleInvalidErr;
    if (A(c, 3)) gw16(A(c, 3), (uint16_t)part);
    R32(c, (uint32_t)status);
}

BRIDGE(b_HIViewGetPartHit)
{
    struct hiobject *v = view(c, 0);
    if (!v || !A(c, 1)) {
        R32(c, (uint32_t)(v ? paramErr : controlHandleInvalidErr));
        return;
    }
    float f[2];
    memcpy(f, AP(c, 1), 8);
    int16_t part = ctl_test(v, CGPointMake(f[0], f[1]), 0);
    if (A(c, 2)) gw16(A(c, 2), (uint16_t)part);
    R32(c, noErr);
}

BRIDGE(b_HIViewGetSubviewHit)
{
    struct hiobject *v = view(c, 0);
    if (A(c, 3)) gw32(A(c, 3), 0);
    if (!v || !A(c, 1)) {
        R32(c, (uint32_t)(v ? paramErr : controlHandleInvalidErr));
        return;
    }
    float f[2];
    memcpy(f, AP(c, 1), 8);
    struct hiobject *hit = ctl_subview_hit(v, ctl_event_to_local(v, CGPointMake(f[0], f[1])), (uint8_t)A(c, 2));
    if (A(c, 3)) gw32(A(c, 3), hit ? hit->ref : 0);
    R32(c, noErr);
}

static int client_event(uint32_t event, uint32_t count, uint32_t list)
{
    uint32_t cls = carbon_event_class(event), kind = carbon_event_kind(event);
    for (uint32_t k = 0; k < count; ++k) {
        if (gr32(list + 8 * k) == cls && gr32(list + 8 * k + 4) == kind) return 1;
    }
    return 0;
}

static int track_mouse(struct hiobject *v, double timeout, struct qrgn *shape, uint8_t *was_in, CGPoint *where,
                       uint32_t *modifiers, uint32_t *result)
{
    struct cwindow *w = ctl_window(v);
    if (shape) {
        struct carbon_input *now = carbon_input_state();
        CGPoint local = ctl_window_to_local(v, ctl_global_to_window(w, now->h, now->v));
        int in = wm_rgn_contains(shape, (int)floor(local.y), (int)floor(local.x));
        if (in != *was_in) {
            *was_in = (uint8_t)in;
            *where = local;
            *modifiers = now->modifiers;
            *result = in ? kMouseTrackingMouseEntered : kMouseTrackingMouseExited;
            return 1;
        }
    }
    for (;;) {
        struct track_event e;
        int kind = carbon_track_next(0, timeout, 0, 1, &e);
        CGPoint local = ctl_window_to_local(v, ctl_global_to_window(w, e.h, e.v));
        *where = local;
        *modifiers = e.modifiers;
        switch (kind) {
        case TRACK_DOWN: *result = kMouseTrackingMouseDown; break;
        case TRACK_UP: *result = kMouseTrackingMouseUp; break;
        case TRACK_DRAGGED: *result = kMouseTrackingMouseDragged; break;
        case TRACK_MOVED: *result = kMouseTrackingMouseMoved; break;
        case TRACK_MODIFIERS: *result = kMouseTrackingKeyModifiersChanged; break;
        case TRACK_CANCEL: *result = kMouseTrackingUserCancelled; break;
        case TRACK_TIMEOUT: *result = kMouseTrackingTimedOut; break;
        default: *result = kMouseTrackingMouseUp; break;
        }
        if (!shape) return 1;
        int in = wm_rgn_contains(shape, (int)floor(local.y), (int)floor(local.x));
        if (kind == TRACK_DOWN || kind == TRACK_UP || kind == TRACK_TIMEOUT || kind == TRACK_CANCEL || kind == TRACK_RELEASED) {
            *was_in = (uint8_t)in;
            return 1;
        }
        if (in != *was_in) {
            *was_in = (uint8_t)in;
            *result = in ? kMouseTrackingMouseEntered : kMouseTrackingMouseExited;
            return 1;
        }
    }
}

BRIDGE(b_HIViewTrackMouseLocation)
{
    struct hiobject *v = view(c, 0);
    if (!v) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    double timeout = AD(c, 2);
    uint32_t count = A(c, 4), list = A(c, 5);
    if (count && list) {
        uint32_t queue_fn = bridge_lookup("_GetMainEventQueue");
        uint32_t queue = queue_fn ? (uint32_t)cpu_call(queue_fn, NULL, 0) : 0;
        uint32_t find = bridge_lookup("_AcquireFirstMatchingEventInQueue");
        if (find && queue) {
            uint32_t args[4] = {queue, count, list, 0};
            uint32_t event = (uint32_t)cpu_call(find, args, 4);
            if (event && client_event(event, count, list)) {
                uint32_t remove = bridge_lookup("_RemoveEventFromQueue");
                uint32_t rargs[2] = {queue, event};
                if (remove) cpu_call(remove, rargs, 2);
                if (A(c, 8)) gw32(A(c, 8), event);
                if (A(c, 9)) gw16(A(c, 9), kMouseTrackingClientEvent);
                R32(c, noErr);
                return;
            }
        }
    }
    CGPoint where;
    uint32_t modifiers = 0, result = 0;
    track_mouse(v, timeout <= 0 && timeout != 0 ? -1 : timeout, NULL, NULL, &where, &modifiers, &result);
    if (A(c, 6)) {
        float f[2] = {(float)where.x, (float)where.y};
        memcpy(AP(c, 6), f, 8);
    }
    if (A(c, 7)) gw32(A(c, 7), modifiers);
    if (A(c, 8)) gw32(A(c, 8), 0);
    if (A(c, 9)) gw16(A(c, 9), (uint16_t)result);
    R32(c, noErr);
}

BRIDGE(b_HIViewTrackMouseShape)
{
    struct hiobject *v = view(c, 0);
    if (!v) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    struct qrgn *shape = wm_rgn_new();
    if (!shape_region(A(c, 1), shape)) {
        wm_rgn_free(shape);
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint8_t was_in = A(c, 2) ? gr8(A(c, 2)) : 0;
    double timeout = AD(c, 4);
    CGPoint where;
    uint32_t modifiers = 0, result = 0;
    track_mouse(v, timeout <= 0 && timeout != 0 ? -1 : timeout, shape, &was_in, &where, &modifiers, &result);
    wm_rgn_free(shape);
    if (A(c, 2)) gw8(A(c, 2), was_in);
    if (A(c, 8)) gw32(A(c, 8), modifiers);
    if (A(c, 9)) gw32(A(c, 9), 0);
    if (A(c, 10)) gw16(A(c, 10), (uint16_t)result);
    R32(c, noErr);
}

BRIDGE(b_HIViewNewTrackingArea)
{
    struct hiobject *v = view(c, 0);
    if (A(c, 4)) gw32(A(c, 4), 0);
    if (!v) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    struct ctl_area *a = calloc(1, sizeof(*a));
    a->view = v;
    a->id = (uint64_t)A(c, 2) | (uint64_t)A(c, 3) << 32;
    a->shape = wm_rgn_new();
    a->whole = !A(c, 1) || !shape_region(A(c, 1), a->shape);
    a->ref = handle_for_opaque(a);
    a->next = areas;
    areas = a;
    if (A(c, 4)) gw32(A(c, 4), a->ref);
    R32(c, noErr);
}

BRIDGE(b_HIViewChangeTrackingArea)
{
    struct ctl_area *a = area_for(A(c, 0));
    if (!a) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    a->whole = !A(c, 1) || !shape_region(A(c, 1), a->shape);
    R32(c, noErr);
}

BRIDGE(b_HIViewGetTrackingAreaID)
{
    struct ctl_area *a = area_for(A(c, 0));
    if (!a) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (A(c, 1)) memcpy(AP(c, 1), &a->id, 8);
    R32(c, noErr);
}

BRIDGE(b_HIViewDisposeTrackingArea)
{
    for (struct ctl_area **link = &areas; *link; link = &(*link)->next) {
        if ((*link)->ref == A(c, 0)) {
            struct ctl_area *a = *link;
            *link = a->next;
            wm_rgn_free(a->shape);
            handle_drop(a->ref);
            free(a);
            R32(c, noErr);
            return;
        }
    }
    R32(c, (uint32_t)paramErr);
}

BRIDGE(b_HIViewGetNeedsDisplay)
{
    struct hiobject *v = view(c, 0);
    R32(c, v ? (uint32_t)ctl_needs_display(v) : 0);
}

BRIDGE(b_HIViewSetNeedsDisplay)
{
    struct hiobject *v = view(c, 0);
    if (!v) {
        if (carbon_nib_is_control(A(c, 0))) {
            if (A(c, 1) & 0xff) carbon_nib_draw_again(A(c, 0));
            R32(c, noErr);
            return;
        }
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    ctl_mark(v, NULL, (uint8_t)A(c, 1));
    R32(c, noErr);
}

BRIDGE(b_HIViewSetNeedsDisplayInRect)
{
    struct hiobject *v = view(c, 0);
    if (!v) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    CGRect r = ctl_bounds(v);
    if (A(c, 1)) read_hirect(A(c, 1), &r);
    ctl_mark(v, &r, (uint8_t)A(c, 2));
    R32(c, noErr);
}

BRIDGE(b_HIViewSetNeedsDisplayInShape)
{
    struct hiobject *v = view(c, 0);
    if (!v) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    struct qrgn *r = wm_rgn_new();
    if (A(c, 1) && shape_region(A(c, 1), r)) ctl_mark_region(v, r, (uint8_t)A(c, 2));
    else ctl_mark(v, NULL, (uint8_t)A(c, 2));
    wm_rgn_free(r);
    R32(c, noErr);
}

BRIDGE(b_HIViewSetNeedsDisplayInRegion)
{
    struct hiobject *v = view(c, 0);
    if (!v) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (!A(c, 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    struct qrgn *r = wm_rgn_new();
    wm_rgn_read(A(c, 1), r);
    ctl_mark_region(v, r, (uint8_t)A(c, 2));
    wm_rgn_free(r);
    R32(c, noErr);
}

BRIDGE(b_HIViewSetSubviewsNeedDisplayInShape)
{
    struct hiobject *v = view(c, 0);
    if (!v) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    struct qrgn *r = wm_rgn_new();
    if (A(c, 1) && shape_region(A(c, 1), r)) {
        int16_t b[4];
        wm_rgn_bounds(r, b);
        CGRect rect = ctl_rect_from_qd(b);
        ctl_mark_subtree(v, &rect, (uint8_t)A(c, 2) != 0);
    } else {
        ctl_mark_subtree(v, NULL, (uint8_t)A(c, 2) != 0);
    }
    wm_rgn_free(r);
    R32(c, noErr);
}

BRIDGE(b_HIViewRender)
{
    struct hiobject *v = view(c, 0);
    struct cwindow *w = ctl_window(v);
    if (!v) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    if (w && carbon_window_is_compositing(w)) ctl_render(w, v);
    else if (w) ctl_draw(v, kDrawControlEntireControl);
    R32(c, noErr);
}

BRIDGE(b_HIViewGetSizeConstraints)
{
    struct hiobject *v = view(c, 0);
    if (!v) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    uint32_t event = ctl_event(kEventControlGetSizeConstraints, v);
    float mn[2] = {0, 0}, mx[2] = {0, 0};
    if (ctl_send(event, v) == noErr) {
        carbon_event_get_param(event, kEventParamMinimumSize, typeHISize, 8, mn);
        carbon_event_get_param(event, kEventParamMaximumSize, typeHISize, 8, mx);
    }
    carbon_event_release(event);
    if (A(c, 1)) memcpy(AP(c, 1), mn, 8);
    if (A(c, 2)) memcpy(AP(c, 2), mx, 8);
    R32(c, noErr);
}

static int convert_views(uint32_t from_ref, uint32_t to_ref, struct hiobject **from, struct hiobject **to)
{
    *from = from_ref ? ctl_live(from_ref) : NULL;
    *to = to_ref ? ctl_live(to_ref) : NULL;
    if ((from_ref && !*from) || (to_ref && !*to)) return controlHandleInvalidErr;
    return noErr;
}

static CGPoint to_window(struct hiobject *v, CGPoint p) { return v ? ctl_local_to_window(v, ctl_event_to_local(v, p)) : p; }
static CGPoint from_window(struct hiobject *v, CGPoint p) { return v ? ctl_local_to_event(v, ctl_window_to_local(v, p)) : p; }

BRIDGE(b_HIViewConvertPoint)
{
    struct hiobject *from, *to;
    int32_t status = !A(c, 1) && !A(c, 2) ? paramErr : convert_views(A(c, 1), A(c, 2), &from, &to);
    if (status != noErr || !A(c, 0)) {
        R32(c, (uint32_t)(status ? status : paramErr));
        return;
    }
    float f[2];
    memcpy(f, AP(c, 0), 8);
    CGPoint p = from_window(to, to_window(from, CGPointMake(f[0], f[1])));
    f[0] = (float)p.x;
    f[1] = (float)p.y;
    memcpy(AP(c, 0), f, 8);
    R32(c, noErr);
}

BRIDGE(b_HIViewConvertRect)
{
    struct hiobject *from, *to;
    int32_t status = !A(c, 1) && !A(c, 2) ? paramErr : convert_views(A(c, 1), A(c, 2), &from, &to);
    if (status != noErr || !A(c, 0)) {
        R32(c, (uint32_t)(status ? status : paramErr));
        return;
    }
    CGRect r;
    read_hirect(A(c, 0), &r);
    r.origin = from_window(to, to_window(from, r.origin));
    write_hirect(A(c, 0), r);
    R32(c, noErr);
}

BRIDGE(b_HIViewConvertRegion)
{
    struct hiobject *from, *to;
    int32_t status = !A(c, 1) && !A(c, 2) ? paramErr : convert_views(A(c, 1), A(c, 2), &from, &to);
    if (status != noErr || !A(c, 0)) {
        R32(c, (uint32_t)(status ? status : paramErr));
        return;
    }
    CGPoint p = from_window(to, to_window(from, CGPointZero));
    struct qrgn *r = wm_rgn_new();
    wm_rgn_read(A(c, 0), r);
    wm_rgn_offset(r, (int)lround(p.x), (int)lround(p.y));
    wm_rgn_write(A(c, 0), r);
    wm_rgn_free(r);
    R32(c, noErr);
}

BRIDGE(b_HIViewSetDrawingEnabled)
{
    struct cview *cv = ctl_view(view(c, 0));
    if (!cv) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    cv->drawing = (uint8_t)A(c, 1) != 0;
    R32(c, noErr);
}

BRIDGE(b_HIViewIsDrawingEnabled)
{
    struct cview *cv = ctl_view(view(c, 0));
    R32(c, cv ? (uint32_t)(cv->drawing != 0) : 0);
}

BRIDGE(b_HIViewScrollRect)
{
    struct hiobject *v = view(c, 0);
    struct cwindow *w = ctl_window(v);
    if (!v) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    if (!w) {
        R32(c, noErr);
        return;
    }
    CGRect r = ctl_bounds(v);
    if (A(c, 1)) read_hirect(A(c, 1), &r);
    double dx = AF(c, 2), dy = AF(c, 3);
    CGRect visible = ctl_visible_window_rect(v);
    CGPoint o = ctl_local_to_window(v, r.origin);
    CGRect wr = CGRectIntersection(CGRectMake(o.x, o.y, r.size.width, r.size.height), visible);
    if (!CGRectIsNull(wr) && carbon_window_is_compositing(w)) {
        CGPoint p = ctl_window_to_port(w, wr.origin);
        int16_t q[4];
        ctl_rect_to_qd(CGRectMake(p.x, p.y, wr.size.width, wr.size.height), q);
        struct qrgn *exposed = wm_rgn_new();
        wm_scroll(w->port, q, (int)lround(dx), (int)lround(dy), exposed);
        CGPoint back = ctl_port_to_window(w, CGPointZero);
        wm_rgn_offset(exposed, (int)lround(back.x), (int)lround(back.y));
        CGPoint lo = ctl_local_to_window(v, CGPointZero);
        wm_rgn_offset(exposed, (int)lround(-lo.x), (int)lround(-lo.y));
        ctl_mark_region(v, exposed, 1);
        wm_rgn_free(exposed);
        carbon_window_mark_dirty(w);
    } else {
        ctl_mark(v, &r, 1);
    }
    R32(c, noErr);
}

BRIDGE(b_HIViewSetBoundsOrigin)
{
    struct cview *cv = ctl_view(view(c, 0));
    if (!cv) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    cv->origin = CGPointMake(AF(c, 1), AF(c, 2));
    R32(c, noErr);
}

BRIDGE(b_HIViewAdvanceFocus)
{
    struct hiobject *root = view(c, 0);
    if (!root) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    R32(c, (uint32_t)ctl_advance_focus(root, (A(c, 1) & shiftKey) != 0, ctl_focus_everything_default(), 1));
}

BRIDGE(b_HIViewAdvanceFocusWithOptions)
{
    struct hiobject *root = view(c, 0);
    if (!root) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    uint32_t options = A(c, 2);
    int everything = (options & kHIViewFocusOnAnyControl) ? 1 : (options & kHIViewFocusTraditionally) ? 0
                                                                                                     : ctl_focus_everything_default();
    R32(c, (uint32_t)ctl_advance_focus(root, (A(c, 1) & shiftKey) != 0, everything, !(options & kHIViewFocusWithoutWrapping)));
}

BRIDGE(b_HIViewGetFocusPart)
{
    struct hiobject *v = view(c, 0);
    struct cwindow *w = ctl_window(v);
    if (!v) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    int16_t part = w && w->focus_view == v ? w->focus_part : 0;
    if (A(c, 1)) gw16(A(c, 1), (uint16_t)part);
    R32(c, noErr);
}

BRIDGE(b_HIViewSubtreeContainsFocus)
{
    struct hiobject *v = view(c, 0);
    struct hiobject *focus = ctl_focus_of(ctl_window(v));
    R32(c, v && focus && ctl_contains(v, focus));
}

BRIDGE(b_HIViewSetNextFocus)
{
    struct hiobject *v = view(c, 0), *next = A(c, 1) ? view(c, 1) : NULL;
    struct cview *cv = ctl_view(v);
    if (!cv) {
        R32(c, (uint32_t)errUnknownControl);
        return;
    }
    if (A(c, 1) && (!next || ((struct cview *)next->family)->superview != cv->superview)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    cv->next_focus = next;
    R32(c, noErr);
}

BRIDGE(b_HIViewSetFirstSubViewFocus)
{
    struct hiobject *v = view(c, 0), *first = A(c, 1) ? view(c, 1) : NULL;
    struct cview *cv = ctl_view(v);
    if (!cv) {
        R32(c, (uint32_t)errUnknownControl);
        return;
    }
    if (A(c, 1) && (!first || ((struct cview *)first->family)->superview != v)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    cv->first_focus = first;
    R32(c, noErr);
}

BRIDGE(b_HIViewSetFocus)
{
    struct hiobject *v = view(c, 0);
    struct cwindow *w = ctl_window(v);
    if (!v) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    uint32_t options = A(c, 2);
    int everything = (options & kHIViewFocusOnAnyControl) ? 1 : ctl_focus_everything_default();
    R32(c, (uint32_t)ctl_set_focus(w, v, (int16_t)A(c, 1), everything));
}

BRIDGE(b_HIViewGetFocus)
{
    struct cwindow *w = carbon_window(A(c, 0));
    struct hiobject *v = ctl_focus_of(w);
    if (A(c, 1)) gw32(A(c, 1), v ? v->ref : 0);
    if (A(c, 2)) gw16(A(c, 2), v ? (uint16_t)w->focus_part : 0);
    R32(c, (uint32_t)(w ? noErr : errInvalidWindowRef));
}

BRIDGE(b_HIViewShowsFocus)
{
    struct hiobject *v = view(c, 0);
    struct cwindow *w = ctl_window(v);
    int16_t part = (int16_t)A(c, 1);
    int shows = v && w && w->focus_view == v && (part == kHIViewNoPart || part == w->focus_part) && ctl_eff_active(v) &&
                ctl_eff_enabled(v) && ctl_window_active(v);
    R32(c, (uint32_t)shows);
}

BRIDGE(b_HIViewGetLayoutInfo)
{
    struct cview *cv = ctl_view(view(c, 0));
    if (!cv) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (!A(c, 1) || gr32(A(c, 1)) != kHILayoutInfoVersionZero) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    memcpy(AP(c, 1) + 4, cv->layout + 4, 80);
    R32(c, noErr);
}

BRIDGE(b_HIViewSetLayoutInfo)
{
    struct hiobject *v = view(c, 0);
    struct cview *cv = ctl_view(v);
    if (!cv) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (!A(c, 1) || gr32(A(c, 1)) != kHILayoutInfoVersionZero) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    const uint8_t *l = AP(c, 1);
    static const int at[] = {L_TOP, L_LEFT, L_BOTTOM, L_RIGHT, L_SCALE_X, L_SCALE_Y, L_POS_X, L_POS_Y};
    for (int k = 0; k < 8; ++k) {
        uint32_t ref = lay_view(l, at[k]);
        struct hiobject *r = ref ? ctl_live(ref) : NULL;
        if (ref && !r) {
            R32(c, (uint32_t)paramErr);
            return;
        }
    }
    memcpy(cv->layout, l, 84);
    cv->layout_serial = ++serial;
    ctl_notify_simple(kEventControlLayoutInfoChanged, v);
    R32(c, noErr);
}

BRIDGE(b_HIViewSuspendLayout)
{
    struct cview *cv = ctl_view(view(c, 0));
    if (cv) cv->layout_suspended++;
    R32(c, (uint32_t)(cv ? noErr : paramErr));
}

BRIDGE(b_HIViewResumeLayout)
{
    struct cview *cv = ctl_view(view(c, 0));
    if (cv && cv->layout_suspended > 0) cv->layout_suspended--;
    R32(c, (uint32_t)(cv ? noErr : paramErr));
}

BRIDGE(b_HIViewIsLayoutActive)
{
    struct hiobject *v = view(c, 0);
    R32(c, v ? (uint32_t)ctl_layout_active(v) : 0);
}

BRIDGE(b_HIViewIsLayoutLatentlyActive)
{
    struct cview *cv = ctl_view(view(c, 0));
    R32(c, cv ? (uint32_t)(cv->layout_suspended == 0) : 0);
}

BRIDGE(b_HIViewApplyLayout)
{
    struct hiobject *v = view(c, 0);
    struct cview *cv = ctl_view(v);
    if (!cv) {
        R32(c, noErr);
        return;
    }
    if (ctl_layout_active(v)) {
        CGRect frame = apply_scale_position(v, cv->frame, NULL);
        if (!CGRectEqualToRect(frame, cv->frame)) ctl_set_frame(v, frame);
    }
    R32(c, noErr);
}

static int content_size(uint32_t type)
{
    (void)type;
    return 10;
}

BRIDGE(b_HIViewSetImageContent)
{
    struct hiobject *v = view(c, 0);
    if (!v) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    uint8_t none[10] = {0};
    uint32_t buffer = A(c, 2) ? A(c, 2) : gmemdup(none, 10);
    int32_t status = ctl_set_data(v, (int16_t)A(c, 1), kControlContentTag, buffer, content_size(0));
    if (!A(c, 2)) gfree(buffer);
    R32(c, (uint32_t)status);
}

BRIDGE(b_HIViewCopyImageContentWithSize)
{
    struct hiobject *v = view(c, 0);
    if (!v || !A(c, 3)) {
        R32(c, (uint32_t)(v ? paramErr : controlHandleInvalidErr));
        return;
    }
    int32_t status = ctl_get_data(v, (int16_t)A(c, 1), kControlContentTag, A(c, 3), (int32_t)A(c, 2), NULL);
    if (status == noErr) {
        uint8_t content[10] = {0};
        memcpy(content, AP(c, 3), A(c, 2) < 10 ? A(c, 2) : 10);
        ctl_content_retain(content);
    }
    R32(c, (uint32_t)status);
}

BRIDGE(b_HIViewRetainImageContent)
{
    if (!A(c, 0)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint8_t content[10];
    memcpy(content, AP(c, 0), 10);
    int16_t type;
    memcpy(&type, content, 2);
    uint32_t ref;
    memcpy(&ref, content + 2, 4);
    if ((type == kHIViewContentImageResource || type == kHIViewContentImageFile) && ref) {
        CFTypeRef o = s32_cf_from_guest(ref);
        if (o) CFRetain(o);
    } else {
        ctl_content_retain(content);
    }
    R32(c, noErr);
}

BRIDGE(b_HIViewReleaseImageContent)
{
    if (!A(c, 0)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint8_t content[10];
    memcpy(content, AP(c, 0), 10);
    int16_t type;
    memcpy(&type, content, 2);
    uint32_t ref;
    memcpy(&ref, content + 2, 4);
    if ((type == kHIViewContentImageResource || type == kHIViewContentImageFile) && ref) {
        CFTypeRef o = s32_cf_from_guest(ref);
        if (o) CFRelease(o);
    } else {
        ctl_content_release(content);
    }
    gw16(A(c, 0), kHIViewContentNone);
    R32(c, noErr);
}

BRIDGE(b_HIViewGetWindow)
{
    struct cview *cv = ctl_view(view(c, 0));
    R32(c, cv && carbon_window(cv->window) ? cv->window : 0);
}

BRIDGE(b_HIViewGetAttributes)
{
    struct cview *cv = ctl_view(view(c, 0));
    if (A(c, 1)) gw32(A(c, 1), cv ? cv->attributes : 0);
    R32(c, (uint32_t)(cv ? noErr : controlHandleInvalidErr));
}

BRIDGE(b_HIViewChangeAttributes)
{
    struct cview *cv = ctl_view(view(c, 0));
    if (!cv) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    uint32_t valid = kHIViewAttributeSendCommandToUserFocus | kHIViewAttributeIsFieldEditor;
    if ((A(c, 1) | A(c, 2)) & ~valid) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    cv->attributes = (cv->attributes | A(c, 1)) & ~A(c, 2);
    R32(c, noErr);
}

static void draw_subtree(struct hiobject *v, CGContextRef cg, CGPoint origin, CGPoint at, uint32_t port)
{
    struct cview *cv = ctl_view(v);
    if (!cv || !cv->visible || !cv->drawing) return;
    CGContextSaveGState(cg);
    CGContextTranslateCTM(cg, origin.x - cv->origin.x, origin.y - cv->origin.y);
    CGContextClipToRect(cg, ctl_bounds(v));
    if (!(cv->features & F_DOES_NOT_DRAW)) {
        uint32_t event = ctl_event(kEventControlDraw, v);
        int16_t part = 0;
        carbon_event_set_param(event, kEventParamControlPart, typeControlPartCode, 2, &part);
        uint32_t context = s32_cf_to_guest(cg);
        carbon_event_set_param(event, kEventParamCGContextRef, typeCGContextRef, 4, &context);
        if (port) {
            CGRect b = CGRectIntersection(ctl_bounds(v), CGContextGetClipBoundingBox(cg));
            int16_t q[4];
            ctl_rect_to_qd(b, q);
            struct qrgn *local = wm_rgn_new();
            wm_rgn_rect(local, q);
            DG("_SetOrigin", (uint32_t)(int32_t)lround(cv->origin.x - at.x), (uint32_t)(int32_t)lround(cv->origin.y - at.y));
            ctl_port_set_clip(port, local);
            wm_rgn_free(local);
        }
        ctl_send(event, v);
        carbon_event_release(event);
    }
    cv = ctl_view(v);
    for (int k = 0; cv && k < cv->nsubviews; ++k) {
        struct cview *sc = ctl_view(cv->subviews[k]);
        if (sc)
            draw_subtree(cv->subviews[k], cg, CGPointMake(cv->origin.x + sc->frame.origin.x, cv->origin.y + sc->frame.origin.y),
                         CGPointMake(at.x + sc->frame.origin.x, at.y + sc->frame.origin.y), port);
    }
    CGContextRestoreGState(cg);
}

CGImageRef ctl_offscreen_image(struct hiobject *v, CGRect *frame)
{
    struct cview *cv = ctl_view(v);
    size_t width = (size_t)ceil(cv->frame.size.width), height = (size_t)ceil(cv->frame.size.height);
    if (!width || !height) return NULL;
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    uint32_t pixels = gcalloc(height, width * 4);
    CGContextRef cg = pixels ? CGBitmapContextCreate(g2h(pixels), width, height, 8, width * 4, space,
                                                     (CGBitmapInfo)kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Host)
                             : NULL;
    CGColorSpaceRelease(space);
    if (!cg) {
        gfree(pixels);
        return NULL;
    }
    CGContextTranslateCTM(cg, 0, (CGFloat)height);
    CGContextScaleCTM(cg, 1, -1);
    uint32_t port = ctl_pixels_port(cg), old = ctl_current_port();
    if (port) ctl_set_current_port(port);
    draw_subtree(v, cg, CGPointZero, CGPointZero, port);
    ctl_set_current_port(old);
    if (port) DG("_DisposeGWorld", port);
    CGImageRef image = CGBitmapContextCreateImage(cg);
    CGContextRelease(cg);
    gfree(pixels);
    if (frame) *frame = CGRectMake(0, 0, width, height);
    return image;
}

BRIDGE(b_HIViewCreateOffscreenImage)
{
    struct hiobject *v = view(c, 0);
    if (A(c, 3)) gw32(A(c, 3), 0);
    if (!v) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    if (A(c, 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    CGRect frame;
    CGImageRef image = ctl_offscreen_image(v, &frame);
    if (!image) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (A(c, 2)) write_hirect(A(c, 2), frame);
    if (A(c, 3)) gw32(A(c, 3), s32_cf_to_guest(image));
    R32(c, noErr);
}

BRIDGE(b_HIViewGetFeatures)
{
    struct cview *cv = ctl_view(view(c, 0));
    uint64_t features = cv ? (uint64_t)(cv->features & F_HIVIEW_MASK) : 0;
    if (A(c, 1)) memcpy(AP(c, 1), &features, 8);
    R32(c, (uint32_t)(cv ? noErr : controlHandleInvalidErr));
}

BRIDGE(b_HIViewChangeFeatures)
{
    struct hiobject *v = view(c, 0);
    struct cview *cv = ctl_view(v);
    if (!cv) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    uint32_t set = A(c, 1) & F_HIVIEW_MASK, clear = A(c, 3) & F_HIVIEW_MASK;
    cv->features = (cv->features | set) & ~clear;
    R32(c, noErr);
}

CGImageRef ctl_transformed_image(CGImageRef image, uint32_t transform)
{
    size_t width = CGImageGetWidth(image), height = CGImageGetHeight(image);
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGContextRef cg = CGBitmapContextCreate(NULL, width, height, 8, 0, space,
                                            (CGBitmapInfo)kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Host);
    CGColorSpaceRelease(space);
    if (!cg) return NULL;
    CGRect all = CGRectMake(0, 0, width, height);
    if (transform == kHITransformDisabled) CGContextSetAlpha(cg, 0.5);
    s32_draw_image(cg, all, image);
    if (transform == kHITransformSelected) {
        CGContextSetBlendMode(cg, kCGBlendModeSourceAtop);
        CGContextSetRGBFillColor(cg, 0, 0, 0, 0.5);
        CGContextFillRect(cg, all);
    }
    CGImageRef out = CGBitmapContextCreateImage(cg);
    CGContextRelease(cg);
    return out;
}

BRIDGE(b_HICreateTransformedCGImage)
{
    CGImageRef image = (CGImageRef)s32_cf_from_guest(A(c, 0));
    if (A(c, 2)) gw32(A(c, 2), 0);
    uint32_t transform = A(c, 1);
    if (!image || CFGetTypeID(image) != CGImageGetTypeID() ||
        (transform != kHITransformNone && transform != kHITransformDisabled && transform != kHITransformSelected)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    CGImageRef out = ctl_transformed_image(image, transform);
    if (A(c, 2)) gw32(A(c, 2), out ? s32_cf_to_guest(out) : 0);
    R32(c, out ? noErr : (uint32_t)paramErr);
}

BRIDGE(b_HIViewGetEventTarget)
{
    struct hiobject *v = view(c, 0);
    R32(c, v ? v->target : 0);
}

BRIDGE(b_HIViewSetUpTextColor)
{
    struct hiobject *v = view(c, 0);
    CGContextRef cg = (CGContextRef)s32_cf_from_guest(A(c, 1));
    if (!v) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    struct cview *cv = ctl_view(v);
    for (struct hiobject *k = cv->superview; k; k = ((struct cview *)k->family)->superview) {
        if (!ctl_view(k)) break;
        uint32_t event = ctl_event(kEventControlApplyTextColor, k);
        carbon_event_set_param(event, kEventParamControlSubControl, typeControlRef, 4, &v->ref);
        uint32_t context = A(c, 1);
        carbon_event_set_param(event, kEventParamCGContextRef, typeCGContextRef, 4, &context);
        int32_t status = ctl_send(event, k);
        carbon_event_release(event);
        if (status == noErr) {
            R32(c, noErr);
            return;
        }
    }
    if (cg && CFGetTypeID(cg) == CGContextGetTypeID()) {
        CGColorRef color = ctl_text_color(v);
        CGContextSetFillColorWithColor(cg, color);
        CGColorRelease(color);
    }
    R32(c, noErr);
}

static int space_window(uint32_t space, uint32_t object, struct cwindow **w, struct hiobject **v)
{
    *w = NULL;
    *v = NULL;
    switch (space) {
    case kHICoordSpace72DPIGlobal:
    case kHICoordSpaceScreenPixel: return 1;
    case kHICoordSpaceWindow:
        *w = carbon_window(object);
        return *w != NULL;
    case kHICoordSpaceView:
        *v = ctl_live(object);
        *w = *v ? ctl_window(*v) : NULL;
        return *v != NULL;
    default: return 0;
    }
}

static CGPoint space_to_global(uint32_t space, struct cwindow *w, struct hiobject *v, CGPoint p)
{
    if (space == kHICoordSpace72DPIGlobal || space == kHICoordSpaceScreenPixel) return p;
    if (v) p = to_window(v, p);
    if (!w) return p;
    double left = 0, top = 0;
    carbon_window_structure_origin(w, &left, &top);
    return CGPointMake(p.x + left, p.y + top);
}

static CGPoint global_to_space(uint32_t space, struct cwindow *w, struct hiobject *v, CGPoint p)
{
    if (space == kHICoordSpace72DPIGlobal || space == kHICoordSpaceScreenPixel) return p;
    if (w) {
        double left = 0, top = 0;
        carbon_window_structure_origin(w, &left, &top);
        p = CGPointMake(p.x - left, p.y - top);
    }
    return from_window(v, p);
}

static int convert_point(uint32_t from, uint32_t fobj, uint32_t to, uint32_t tobj, CGPoint *p)
{
    struct cwindow *fw, *tw;
    struct hiobject *fv, *tv;
    if (!space_window(from, fobj, &fw, &fv) || !space_window(to, tobj, &tw, &tv)) return 0;
    *p = global_to_space(to, tw, tv, space_to_global(from, fw, fv, *p));
    return 1;
}

BRIDGE(b_HIPointConvert)
{
    float f[2];
    memcpy(f, AP(c, 0), 8);
    CGPoint p = CGPointMake(f[0], f[1]);
    if (convert_point(A(c, 1), A(c, 2), A(c, 3), A(c, 4), &p)) {
        f[0] = (float)p.x;
        f[1] = (float)p.y;
        memcpy(AP(c, 0), f, 8);
    }
}

BRIDGE(b_HIRectConvert)
{
    CGRect r;
    read_hirect(A(c, 0), &r);
    if (convert_point(A(c, 1), A(c, 2), A(c, 3), A(c, 4), &r.origin)) write_hirect(A(c, 0), r);
}

BRIDGE(b_HISizeConvert) { (void)c; }

BRIDGE(b_HIGetScaleFactor) { RD(c, 1.0); }

BRIDGE(b_HIViewDrawCGImage)
{
    CGContextRef cg = (CGContextRef)s32_cf_from_guest(A(c, 0));
    CGImageRef image = (CGImageRef)s32_cf_from_guest(A(c, 2));
    if (!cg || !image || !A(c, 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    CGRect r;
    read_hirect(A(c, 1), &r);
    CGContextSaveGState(cg);
    CGContextTranslateCTM(cg, r.origin.x, r.origin.y + r.size.height);
    CGContextScaleCTM(cg, 1, -1);
    s32_draw_image(cg, CGRectMake(0, 0, r.size.width, r.size.height), image);
    CGContextRestoreGState(cg);
    R32(c, noErr);
}

BRIDGE(b_HIViewDrawNSImage)
{
    CGContextRef cg = (CGContextRef)s32_cf_from_guest(A(c, 0));
    NSImage *image = (NSImage *)s32_objc_from_guest(A(c, 2));
    if (!cg || !image || !A(c, 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    CGRect r;
    read_hirect(A(c, 1), &r);
    CGContextSaveGState(cg);
    CGContextTranslateCTM(cg, r.origin.x, r.origin.y + r.size.height);
    CGContextScaleCTM(cg, 1, -1);
    [NSGraphicsContext saveGraphicsState];
    [NSGraphicsContext setCurrentContext:[NSGraphicsContext graphicsContextWithCGContext:cg flipped:NO]];
    [image drawInRect:NSMakeRect(0, 0, r.size.width, r.size.height) fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1];
    [NSGraphicsContext restoreGraphicsState];
    CGContextRestoreGState(cg);
    R32(c, noErr);
}

BRIDGE(b_HIShapeGetBounds)
{
    HIShapeRef shape = (HIShapeRef)s32_cf_from_guest(A(c, 0));
    HIRect r = CGRectZero;
    if (shape) HIShapeGetBounds(shape, &r);
    if (A(c, 1)) write_hirect(A(c, 1), r);
    R32(c, A(c, 1));
}

BRIDGE(b_HIShapeIsEmpty)
{
    HIShapeRef shape = (HIShapeRef)s32_cf_from_guest(A(c, 0));
    R32(c, shape ? (uint32_t)HIShapeIsEmpty(shape) : 1);
}

BRIDGE(b_HIShapeContainsPoint)
{
    HIShapeRef shape = (HIShapeRef)s32_cf_from_guest(A(c, 0));
    float f[2] = {0, 0};
    if (A(c, 1)) memcpy(f, AP(c, 1), 8);
    CGPoint p = CGPointMake(f[0], f[1]);
    R32(c, shape ? (uint32_t)HIShapeContainsPoint(shape, &p) : 0);
}

BRIDGE(b_HIShapeCreateWithRect)
{
    CGRect r = CGRectZero;
    if (A(c, 0)) read_hirect(A(c, 0), &r);
    R32(c, s32_cf_to_guest(HIShapeCreateWithRect(&r)));
}

BRIDGE(b_HIShapeCreateMutable) { R32(c, s32_cf_to_guest(HIShapeCreateMutable())); }

BRIDGE(b_HIShapeCreateCopy)
{
    HIShapeRef shape = (HIShapeRef)s32_cf_from_guest(A(c, 0));
    R32(c, shape ? s32_cf_to_guest(HIShapeCreateCopy(shape)) : 0);
}

BRIDGE(b_HIShapeCreateMutableCopy)
{
    HIShapeRef shape = (HIShapeRef)s32_cf_from_guest(A(c, 0));
    R32(c, shape ? s32_cf_to_guest(HIShapeCreateMutableCopy(shape)) : 0);
}

BRIDGE(b_HIShapeUnionWithRect)
{
    HIMutableShapeRef shape = (HIMutableShapeRef)s32_cf_from_guest(A(c, 0));
    CGRect r = CGRectZero;
    if (A(c, 1)) read_hirect(A(c, 1), &r);
    R32(c, (uint32_t)(shape ? HIShapeUnionWithRect(shape, &r) : paramErr));
}

BRIDGE(b_HIShapeSetEmpty)
{
    HIMutableShapeRef shape = (HIMutableShapeRef)s32_cf_from_guest(A(c, 0));
    R32(c, (uint32_t)(shape ? HIShapeSetEmpty(shape) : paramErr));
}

BRIDGE(b_HIShapeOffset)
{
    HIMutableShapeRef shape = (HIMutableShapeRef)s32_cf_from_guest(A(c, 0));
    R32(c, (uint32_t)(shape ? HIShapeOffset(shape, AF(c, 1), AF(c, 2)) : paramErr));
}

BRIDGE(b_HIShapeIntersectsRect)
{
    HIShapeRef shape = (HIShapeRef)s32_cf_from_guest(A(c, 0));
    CGRect r = CGRectZero;
    if (A(c, 1)) read_hirect(A(c, 1), &r);
    R32(c, shape ? (uint32_t)HIShapeIntersectsRect(shape, &r) : 0);
}

BRIDGE(b_HIShapeGetAsQDRgn)
{
    struct qrgn *r = wm_rgn_new();
    int ok = shape_region(A(c, 0), r);
    if (ok && A(c, 1)) wm_rgn_write(A(c, 1), r);
    wm_rgn_free(r);
    R32(c, (uint32_t)(ok ? noErr : paramErr));
}

BRIDGE(b_HIShapeCreateWithQDRgn)
{
    struct qrgn *r = wm_rgn_new();
    wm_rgn_read(A(c, 0), r);
    HIShapeRef shape = region_shape(r);
    wm_rgn_free(r);
    R32(c, s32_cf_to_guest(shape));
}

BRIDGE(b_HIShapeSetQDClip)
{
    CFTypeRef shape = A(c, 0) ? s32_cf_from_guest(A(c, 0)) : NULL;
    if (!shape || CFGetTypeID(shape) != HIShapeGetTypeID() || !A(c, 1) || !wm_port_rec(A(c, 1))) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    struct qrgn *r = wm_rgn_new();
    shape_region(A(c, 0), r);
    uint32_t rgn = wm_rgn_handle(r);
    wm_rgn_free(r);
    int ok = 0;
    uint32_t args[2] = {A(c, 1), rgn};
    ctl_guest_call("_SetPortClipRegion", args, 2, &ok);
    uint32_t dispose[1] = {rgn};
    ctl_guest_call("_DisposeRgn", dispose, 1, &ok);
    R32(c, noErr);
}

static void put_id(uint32_t a, HIViewID id)
{
    gw32(a, id.signature);
    gw32(a + 4, (uint32_t)id.id);
}

static void init_content_id(uint32_t a) { put_id(a, kHIViewWindowContentID); }
static void init_close_id(uint32_t a) { put_id(a, (HIViewID){'wind', 2}); }
static void init_collapse_id(uint32_t a) { put_id(a, (HIViewID){'wind', 3}); }
static void init_zoom_id(uint32_t a) { put_id(a, (HIViewID){'wind', 4}); }
static void init_toolbar_button_id(uint32_t a) { put_id(a, (HIViewID){'wind', 5}); }
static void init_title_id(uint32_t a) { put_id(a, (HIViewID){'wind', 6}); }
static void init_toolbar_id(uint32_t a) { put_id(a, (HIViewID){'wind', 8}); }
static void init_grow_id(uint32_t a) { put_id(a, kHIViewWindowGrowBoxID); }
static void init_text_view_class(uint32_t a) { gw32(a, s32_cf_to_guest(CFSTR("com.apple.HITextView"))); }

static const struct bridge_def defs[] = {
    BDATA("_kHIViewWindowContentID", 8, init_content_id),
    BDATA("_kHIViewWindowCloseBoxID", 8, init_close_id),
    BDATA("_kHIViewWindowCollapseBoxID", 8, init_collapse_id),
    BDATA("_kHIViewWindowZoomBoxID", 8, init_zoom_id),
    BDATA("_kHIViewWindowToolbarButtonID", 8, init_toolbar_button_id),
    BDATA("_kHIViewWindowTitleID", 8, init_title_id),
    BDATA("_kHIViewWindowToolbarID", 8, init_toolbar_id),
    BDATA("_kHIViewWindowGrowBoxID", 8, init_grow_id),
    BDATA("_kHITextViewClassID", 4, init_text_view_class),
    BFN("_HIViewGetRoot", b_HIViewGetRoot),
    BFN("_HIViewAddSubview", b_HIViewAddSubview),
    BFN("_HIViewRemoveFromSuperview", b_HIViewRemoveFromSuperview),
    BFN("_HIViewGetSuperview", b_HIViewGetSuperview),
    BFN("_HIViewGetFirstSubview", b_HIViewGetFirstSubview),
    BFN("_HIViewGetLastSubview", b_HIViewGetLastSubview),
    BFN("_HIViewGetNextView", b_HIViewGetNextView),
    BFN("_HIViewGetPreviousView", b_HIViewGetPreviousView),
    BFN("_HIViewCountSubviews", b_HIViewCountSubviews),
    BFN("_HIViewGetIndexedSubview", b_HIViewGetIndexedSubview),
    BFN("_HIViewSetZOrder", b_HIViewSetZOrder),
    BFN("_HIViewSetVisible", b_HIViewSetVisible),
    BFN("_HIViewIsVisible", b_HIViewIsVisible),
    BFN("_HIViewIsLatentlyVisible", b_HIViewIsLatentlyVisible),
    BFN("_HIViewSetHilite", b_HIViewSetHilite),
    BFN("_HIViewIsActive", b_HIViewIsActive),
    BFN("_HIViewSetActivated", b_HIViewSetActivated),
    BFN("_HIViewIsEnabled", b_HIViewIsEnabled),
    BFN("_HIViewSetEnabled", b_HIViewSetEnabled),
    BFN("_HIViewIsCompositingEnabled", b_HIViewIsCompositingEnabled),
    BFN("_HIViewSetText", b_HIViewSetText),
    BFN("_HIViewCopyText", b_HIViewCopyText),
    BFN("_HIViewGetValue", b_HIViewGetValue),
    BFN("_HIViewSetValue", b_HIViewSetValue),
    BFN("_HIViewGetMinimum", b_HIViewGetMinimum),
    BFN("_HIViewSetMinimum", b_HIViewSetMinimum),
    BFN("_HIViewGetMaximum", b_HIViewGetMaximum),
    BFN("_HIViewSetMaximum", b_HIViewSetMaximum),
    BFN("_HIViewGetViewSize", b_HIViewGetViewSize),
    BFN("_HIViewSetViewSize", b_HIViewSetViewSize),
    BFN("_HIViewIsValid", b_HIViewIsValid),
    BFN("_HIViewSetID", b_HIViewSetID),
    BFN("_HIViewGetID", b_HIViewGetID),
    BFN("_HIViewSetCommandID", b_HIViewSetCommandID),
    BFN("_HIViewGetCommandID", b_HIViewGetCommandID),
    BFN("_HIViewGetKind", b_HIViewGetKind),
    BFN("_HIViewGetBounds", b_HIViewGetBounds),
    BFN("_HIViewGetFrame", b_HIViewGetFrame),
    BFN("_HIViewSetFrame", b_HIViewSetFrame),
    BFN("_HIViewMoveBy", b_HIViewMoveBy),
    BFN("_HIViewPlaceInSuperviewAt", b_HIViewPlaceInSuperviewAt),
    BFN("_HIViewReshapeStructure", b_HIViewReshapeStructure),
    BFN("_HIViewRegionChanged", b_HIViewRegionChanged),
    BFN("_HIViewCopyShape", b_HIViewCopyShape),
    BFN("_HIViewGetOptimalBounds", b_HIViewGetOptimalBounds),
    BFN("_HIViewSetTextFont", b_HIViewSetTextFont),
    BFN("_HIViewSetTextHorizontalFlush", b_HIViewSetTextHorizontalFlush),
    BFN("_HIViewSetTextVerticalFlush", b_HIViewSetTextVerticalFlush),
    BFN("_HIViewSetTextTruncation", b_HIViewSetTextTruncation),
    BFN("_HIViewGetThemeTextInfo", b_HIViewGetThemeTextInfo),
    BFN("_HIViewGetViewForMouseEvent", b_HIViewGetViewForMouseEvent),
    BFN("_HIViewClick", b_HIViewClick),
    BFN("_HIViewSimulateClick", b_HIViewSimulateClick),
    BFN("_HIViewGetPartHit", b_HIViewGetPartHit),
    BFN("_HIViewGetSubviewHit", b_HIViewGetSubviewHit),
    BFN("_HIViewTrackMouseLocation", b_HIViewTrackMouseLocation),
    BFN("_HIViewTrackMouseShape", b_HIViewTrackMouseShape),
    BFN("_HIViewNewTrackingArea", b_HIViewNewTrackingArea),
    BFN("_HIViewChangeTrackingArea", b_HIViewChangeTrackingArea),
    BFN("_HIViewGetTrackingAreaID", b_HIViewGetTrackingAreaID),
    BFN("_HIViewDisposeTrackingArea", b_HIViewDisposeTrackingArea),
    BFN("_HIViewGetNeedsDisplay", b_HIViewGetNeedsDisplay),
    BFN("_HIViewSetNeedsDisplay", b_HIViewSetNeedsDisplay),
    BFN("_HIViewSetNeedsDisplayInRect", b_HIViewSetNeedsDisplayInRect),
    BFN("_HIViewSetNeedsDisplayInShape", b_HIViewSetNeedsDisplayInShape),
    BFN("_HIViewSetNeedsDisplayInRegion", b_HIViewSetNeedsDisplayInRegion),
    BFN("_HIViewSetSubviewsNeedDisplayInShape", b_HIViewSetSubviewsNeedDisplayInShape),
    BFN("_HIViewRender", b_HIViewRender),
    BFN("_HIViewGetSizeConstraints", b_HIViewGetSizeConstraints),
    BFN("_HIViewConvertPoint", b_HIViewConvertPoint),
    BFN("_HIViewConvertRect", b_HIViewConvertRect),
    BFN("_HIViewConvertRegion", b_HIViewConvertRegion),
    BFN("_HIViewSetDrawingEnabled", b_HIViewSetDrawingEnabled),
    BFN("_HIViewIsDrawingEnabled", b_HIViewIsDrawingEnabled),
    BFN("_HIViewScrollRect", b_HIViewScrollRect),
    BFN("_HIViewSetBoundsOrigin", b_HIViewSetBoundsOrigin),
    BFN("_HIViewAdvanceFocus", b_HIViewAdvanceFocus),
    BFN("_HIViewAdvanceFocusWithOptions", b_HIViewAdvanceFocusWithOptions),
    BFN("_HIViewGetFocusPart", b_HIViewGetFocusPart),
    BFN("_HIViewSubtreeContainsFocus", b_HIViewSubtreeContainsFocus),
    BFN("_HIViewSetNextFocus", b_HIViewSetNextFocus),
    BFN("_HIViewSetFirstSubViewFocus", b_HIViewSetFirstSubViewFocus),
    BFN("_HIViewSetFocus", b_HIViewSetFocus),
    BFN("_HIViewGetFocus", b_HIViewGetFocus),
    BFN("_HIViewShowsFocus", b_HIViewShowsFocus),
    BFN("_HIViewGetLayoutInfo", b_HIViewGetLayoutInfo),
    BFN("_HIViewSetLayoutInfo", b_HIViewSetLayoutInfo),
    BFN("_HIViewSuspendLayout", b_HIViewSuspendLayout),
    BFN("_HIViewResumeLayout", b_HIViewResumeLayout),
    BFN("_HIViewIsLayoutActive", b_HIViewIsLayoutActive),
    BFN("_HIViewIsLayoutLatentlyActive", b_HIViewIsLayoutLatentlyActive),
    BFN("_HIViewApplyLayout", b_HIViewApplyLayout),
    BFN("_HIViewSetImageContent", b_HIViewSetImageContent),
    BFN("_HIViewCopyImageContentWithSize", b_HIViewCopyImageContentWithSize),
    BFN("_HIViewRetainImageContent", b_HIViewRetainImageContent),
    BFN("_HIViewReleaseImageContent", b_HIViewReleaseImageContent),
    BFN("_HIViewGetWindow", b_HIViewGetWindow),
    BFN("_HIViewGetAttributes", b_HIViewGetAttributes),
    BFN("_HIViewChangeAttributes", b_HIViewChangeAttributes),
    BFN("_HIViewCreateOffscreenImage", b_HIViewCreateOffscreenImage),
    BFN("_HIViewGetFeatures", b_HIViewGetFeatures),
    BFN("_HIViewChangeFeatures", b_HIViewChangeFeatures),
    BFN("_HICreateTransformedCGImage", b_HICreateTransformedCGImage),
    BFN("_HIViewGetEventTarget", b_HIViewGetEventTarget),
    BFN("_HIViewSetUpTextColor", b_HIViewSetUpTextColor),
    BFN("_HIPointConvert", b_HIPointConvert),
    BFN("_HIRectConvert", b_HIRectConvert),
    BFN("_HISizeConvert", b_HISizeConvert),
    BFN("_HIGetScaleFactor", b_HIGetScaleFactor),
    BFN("_HIViewDrawCGImage", b_HIViewDrawCGImage),
    BFN("_HIViewDrawNSImage", b_HIViewDrawNSImage),
    BFN("_HIShapeGetBounds", b_HIShapeGetBounds),
    BFN("_HIShapeIsEmpty", b_HIShapeIsEmpty),
    BFN("_HIShapeContainsPoint", b_HIShapeContainsPoint),
    BFN("_HIShapeCreateWithRect", b_HIShapeCreateWithRect),
    BFN("_HIShapeCreateMutable", b_HIShapeCreateMutable),
    BFN("_HIShapeCreateCopy", b_HIShapeCreateCopy),
    BFN("_HIShapeCreateMutableCopy", b_HIShapeCreateMutableCopy),
    BFN("_HIShapeUnionWithRect", b_HIShapeUnionWithRect),
    BFN("_HIShapeSetEmpty", b_HIShapeSetEmpty),
    BFN("_HIShapeOffset", b_HIShapeOffset),
    BFN("_HIShapeIntersectsRect", b_HIShapeIntersectsRect),
    BFN("_HIShapeGetAsQDRgn", b_HIShapeGetAsQDRgn),
    BFN("_HIShapeCreateWithQDRgn", b_HIShapeCreateWithQDRgn),
    BFN("_HIShapeSetQDClip", b_HIShapeSetQDClip),
};

void bridge_carbon_hiview_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
