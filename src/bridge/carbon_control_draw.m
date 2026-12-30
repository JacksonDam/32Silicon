#import "carbon_controls.h"
#include "carbon_dialogs.h"

#include "../log.h"

#include <math.h>

static void region_from_rect(struct qrgn *r, CGRect rect)
{
    int16_t q[4];
    if (CGRectIsNull(rect) || CGRectIsEmpty(rect)) {
        wm_rgn_clear(r);
        return;
    }
    q[0] = (int16_t)fmax(-32767, floor(rect.origin.y));
    q[1] = (int16_t)fmax(-32767, floor(rect.origin.x));
    q[2] = (int16_t)fmin(32767, ceil(rect.origin.y + rect.size.height));
    q[3] = (int16_t)fmin(32767, ceil(rect.origin.x + rect.size.width));
    wm_rgn_rect(r, q);
}

static void dispose_region(uint32_t rgn)
{
    uint32_t dispose = bridge_lookup("_DisposeRgn");
    if (dispose && rgn) cpu_call(dispose, &rgn, 1);
}

uint32_t ctl_pixels_port(CGContextRef cg)
{
    uint8_t *data = CGBitmapContextGetData(cg);
    if (!data) return 0;
    uint32_t bounds = gcalloc(1, 12), port = 0;
    gw16(bounds + 4, (uint16_t)CGBitmapContextGetHeight(cg));
    gw16(bounds + 6, (uint16_t)CGBitmapContextGetWidth(cg));
    if (DG("_NewGWorldFromPtr", bounds + 8, k32BGRAPixelFormat, bounds, 0, 0, 0, h2g(data),
           (uint32_t)CGBitmapContextGetBytesPerRow(cg)) == noErr)
        port = gr32(bounds + 8);
    gfree(bounds);
    return port;
}

static void draw_one(struct hiobject *v, struct cwindow *w, int16_t part)
{
    struct cview *cv = ctl_view(v);
    if (!cv || !cv->visible || !cv->drawing) return;
    if (cv->role == ROLE_VIEW) {
        struct qrgn *structure = wm_rgn_new();
        if (ctl_region(v, kControlStructureMetaPart, structure) != noErr) {
            int16_t q[4];
            ctl_rect_to_qd(cv->frame, q);
            wm_rgn_rect(structure, q);
        }
        uint32_t old = ctl_current_port();
        ctl_set_current_port(w->port);
        struct ctl_port_state *saved = ctl_port_save(w->port);
        ctl_port_clip_to(w->port, structure);
        uint32_t event = ctl_event(kEventControlDraw, v);
        carbon_event_set_param(event, kEventParamControlPart, typeControlPartCode, 2, &part);
        carbon_event_set_param(event, kEventParamGrafPort, typeGrafPtr, 4, &w->port);
        ctl_port_get_clip(w->port, structure);
        uint32_t rgn = wm_rgn_handle(structure);
        carbon_event_set_param(event, kEventParamRgnHandle, typeQDRgnHandle, 4, &rgn);
        ctl_send(event, v);
        carbon_event_release(event);
        dispose_region(rgn);
        ctl_port_restore(saved, w->port);
        ctl_port_state_free(saved);
        ctl_set_current_port(old);
        wm_rgn_free(structure);
        carbon_window_mark_dirty(w);
    }
    if (part != kDrawControlEntireControl) return;
    cv = ctl_view(v);
    if (!cv) return;
    int n = cv->nsubviews;
    struct hiobject **subs = malloc((size_t)(n ? n : 1) * sizeof(*subs));
    memcpy(subs, cv->subviews, (size_t)n * sizeof(*subs));
    for (int k = 0; k < n; ++k) hiobject_retain(subs[k]);
    for (int k = 0; k < n; ++k) {
        if (ctl_view(subs[k])) draw_one(subs[k], w, kDrawControlEntireControl);
    }
    for (int k = 0; k < n; ++k) hiobject_release(subs[k]);
    free(subs);
}

void ctl_draw(struct hiobject *v, int16_t part)
{
    struct cwindow *w = ctl_window(v);
    if (!w || carbon_window_is_compositing(w) || !ctl_drawable(v)) return;
    hiobject_retain(v);
    draw_one(v, w, part);
    hiobject_release(v);
}

void ctl_draw_window(struct cwindow *w)
{
    if (!w || !(w->visible || w->showing)) return;
    if (carbon_window_is_compositing(w)) {
        if (ctl_canvas(w)) ctl_mark_subtree(ctl_canvas(w), NULL, 1);
        ctl_render(w, NULL);
        return;
    }
    struct hiobject *root = w->root_view;
    if (root && ctl_drawable(root)) ctl_draw(root, kDrawControlEntireControl);
}

static void update_walk(struct hiobject *v, struct cwindow *w, const struct qrgn *area)
{
    struct cview *cv = ctl_view(v);
    if (!cv || !cv->visible || !cv->drawing) return;
    int hit = 1;
    if (cv->role == ROLE_VIEW && area) {
        struct qrgn *s = wm_rgn_new();
        if (ctl_region(v, kControlStructureMetaPart, s) == noErr) {
            wm_rgn_sect(s, area);
            hit = !wm_rgn_empty(s);
        }
        wm_rgn_free(s);
    }
    if (hit && cv->role == ROLE_VIEW) draw_one(v, w, kDrawControlEntireControl);
    if (hit && cv->role == ROLE_VIEW) return;
    for (int k = 0; k < cv->nsubviews; ++k) update_walk(cv->subviews[k], w, area);
}

void ctl_update(struct cwindow *w, const struct qrgn *port_area)
{
    if (!w || !w->visible) return;
    if (carbon_window_is_compositing(w)) {
        ctl_draw_window(w);
        return;
    }
    if (w->root_view) update_walk(w->root_view, w, port_area);
}

void ctl_draw_in_port(struct hiobject *v, uint32_t port)
{
    struct cview *cv = ctl_view(v);
    if (!cv || !cv->visible || !cv->drawing || !ctl_port_valid(port)) return;
    if (cv->role == ROLE_VIEW) {
        struct qrgn *structure = wm_rgn_new();
        if (ctl_region(v, kControlStructureMetaPart, structure) != noErr) {
            int16_t q[4];
            ctl_rect_to_qd(cv->frame, q);
            wm_rgn_rect(structure, q);
        }
        struct ctl_port_state *saved = ctl_port_save(port);
        ctl_port_clip_to(port, structure);
        uint32_t event = ctl_event(kEventControlDraw, v);
        int16_t part = 0;
        carbon_event_set_param(event, kEventParamControlPart, typeControlPartCode, 2, &part);
        carbon_event_set_param(event, kEventParamGrafPort, typeGrafPtr, 4, &port);
        ctl_send(event, v);
        carbon_event_release(event);
        ctl_port_restore(saved, port);
        ctl_port_state_free(saved);
        wm_rgn_free(structure);
    }
    cv = ctl_view(v);
    for (int k = 0; cv && k < cv->nsubviews; ++k) ctl_draw_in_port(cv->subviews[k], port);
}

static int can_mark(struct hiobject *v)
{
    struct cview *cv = ctl_view(v);
    if (!cv || !ctl_eff_visible(v)) return 0;
    for (struct hiobject *k = v; k; k = ((struct cview *)k->family)->superview) {
        struct cview *c = k->family;
        if (!c || !c->drawing) return 0;
    }
    return 1;
}

void ctl_mark(struct hiobject *v, const CGRect *local, int add)
{
    struct cview *cv = ctl_view(v);
    if (!cv) return;
    struct cwindow *w = carbon_window(cv->window);
    if (w && !carbon_window_is_compositing(w)) {
        if (!add) return;
        CGRect r = local ? *local : ctl_bounds(v);
        CGPoint a = ctl_local_to_window(v, r.origin);
        CGPoint port = ctl_window_to_port(w, a);
        struct qrgn *area = wm_rgn_new();
        region_from_rect(area, CGRectMake(port.x, port.y, r.size.width, r.size.height));
        carbon_window_inval_local(w, area);
        wm_rgn_free(area);
        return;
    }
    if (add && (!can_mark(v) || (cv->features & F_DOES_NOT_DRAW))) return;
    CGRect bounds = CGRectMake(0, 0, cv->frame.size.width, cv->frame.size.height);
    CGRect r = local ? CGRectIntersection(CGRectOffset(*local, -cv->origin.x, -cv->origin.y), bounds) : bounds;
    if (!cv->needs_display) cv->needs_display = wm_rgn_new();
    struct qrgn *area = wm_rgn_new();
    region_from_rect(area, r);
    if (add) wm_rgn_union(cv->needs_display, area);
    else wm_rgn_diff(cv->needs_display, area);
    wm_rgn_free(area);
}

void ctl_mark_subtree(struct hiobject *v, const CGRect *local, int add)
{
    struct cview *cv = ctl_view(v);
    if (!cv) return;
    ctl_mark(v, local, add);
    for (int k = 0; k < cv->nsubviews; ++k) {
        struct hiobject *sub = cv->subviews[k];
        struct cview *sc = ctl_view(sub);
        if (!sc) continue;
        if (local) {
            CGRect r = CGRectOffset(*local, -cv->origin.x, -cv->origin.y);
            r = CGRectOffset(r, -sc->frame.origin.x + sc->origin.x, -sc->frame.origin.y + sc->origin.y);
            ctl_mark_subtree(sub, &r, add);
        } else {
            ctl_mark_subtree(sub, NULL, add);
        }
    }
}

void ctl_mark_region(struct hiobject *v, const struct qrgn *local, int add)
{
    struct cview *cv = ctl_view(v);
    if (!cv || !local) return;
    struct cwindow *w = carbon_window(cv->window);
    if (w && !carbon_window_is_compositing(w)) {
        if (!add) return;
        struct qrgn *copy = wm_rgn_new();
        wm_rgn_copy(copy, local);
        CGPoint o = ctl_window_to_port(w, ctl_local_to_window(v, CGPointZero));
        wm_rgn_offset(copy, (int)lround(o.x), (int)lround(o.y));
        carbon_window_inval_local(w, copy);
        wm_rgn_free(copy);
        return;
    }
    if (add && (!can_mark(v) || (cv->features & F_DOES_NOT_DRAW))) return;
    if (!cv->needs_display) cv->needs_display = wm_rgn_new();
    struct qrgn *copy = wm_rgn_new();
    wm_rgn_copy(copy, local);
    wm_rgn_offset(copy, (int)lround(-cv->origin.x), (int)lround(-cv->origin.y));
    int16_t b[4] = {0, 0, (int16_t)ceil(cv->frame.size.height), (int16_t)ceil(cv->frame.size.width)};
    wm_rgn_sect_rect(copy, b);
    if (add) wm_rgn_union(cv->needs_display, copy);
    else wm_rgn_diff(cv->needs_display, copy);
    wm_rgn_free(copy);
}

void ctl_mark_window_rect(struct cwindow *w, CGRect window)
{
    if (!w || CGRectIsNull(window) || CGRectIsEmpty(window)) return;
    if (!carbon_window_is_compositing(w)) {
        CGPoint p = ctl_window_to_port(w, window.origin);
        struct qrgn *area = wm_rgn_new();
        region_from_rect(area, CGRectMake(p.x, p.y, window.size.width, window.size.height));
        carbon_window_inval_local(w, area);
        wm_rgn_free(area);
        return;
    }
    struct hiobject *content = ctl_canvas(w);
    struct cview *cv = ctl_view(content);
    if (!cv) return;
    CGPoint o = ctl_window_to_local(content, window.origin);
    CGRect local = CGRectMake(o.x, o.y, window.size.width, window.size.height);
    if (!cv->needs_display) cv->needs_display = wm_rgn_new();
    struct qrgn *area = wm_rgn_new();
    region_from_rect(area, CGRectOffset(local, -cv->origin.x, -cv->origin.y));
    int16_t b[4] = {0, 0, (int16_t)ceil(cv->frame.size.height), (int16_t)ceil(cv->frame.size.width)};
    wm_rgn_sect_rect(area, b);
    wm_rgn_union(cv->needs_display, area);
    wm_rgn_free(area);
}

int ctl_needs_display(struct hiobject *v)
{
    struct cview *cv = ctl_view(v);
    if (!cv) return 0;
    if (cv->needs_display && !wm_rgn_empty(cv->needs_display)) return 1;
    for (int k = 0; k < cv->nsubviews; ++k) {
        if (ctl_needs_display(cv->subviews[k])) return 1;
    }
    return 0;
}

static void gather_dirty(struct hiobject *v, struct qrgn *dirty)
{
    struct cview *cv = ctl_view(v);
    if (!cv) return;
    if (cv->needs_display && !wm_rgn_empty(cv->needs_display) && can_mark(v)) {
        struct qrgn *copy = wm_rgn_new();
        wm_rgn_copy(copy, cv->needs_display);
        CGPoint o = ctl_local_to_window(v, cv->origin);
        wm_rgn_offset(copy, (int)lround(o.x), (int)lround(o.y));
        int16_t vis[4];
        ctl_rect_to_qd(ctl_visible_window_rect(v), vis);
        wm_rgn_sect_rect(copy, vis);
        wm_rgn_union(dirty, copy);
        wm_rgn_free(copy);
    }
    for (int k = 0; k < cv->nsubviews; ++k) gather_dirty(cv->subviews[k], dirty);
}

static void clear_dirty(struct hiobject *v, const struct qrgn *area)
{
    struct cview *cv = ctl_view(v);
    if (!cv) return;
    if (cv->needs_display) {
        if (!area) {
            wm_rgn_clear(cv->needs_display);
        } else {
            struct qrgn *copy = wm_rgn_new();
            wm_rgn_copy(copy, area);
            CGPoint o = ctl_local_to_window(v, cv->origin);
            wm_rgn_offset(copy, (int)lround(-o.x), (int)lround(-o.y));
            wm_rgn_diff(cv->needs_display, copy);
            wm_rgn_free(copy);
        }
    }
    for (int k = 0; k < cv->nsubviews; ++k) clear_dirty(cv->subviews[k], area);
}

struct render {
    struct cwindow *w;
    CGContextRef cg;
    double content_left, content_top;
    const struct qrgn *dirty;
    uint32_t port;
};

static void enter_port(struct render *r, CGPoint origin, const struct qrgn *local)
{
    if (!r->port) {
        r->port = ctl_pixels_port(r->cg);
        ctl_port_reach(r->port, (int)lround(r->content_left), (int)lround(r->content_top));
    }
    if (!r->port) return;
    ctl_set_current_port(r->port);
    DG("_SetOrigin", (uint32_t)(int32_t)lround(-origin.x), (uint32_t)(int32_t)lround(-origin.y));
    ctl_port_set_clip(r->port, local);
}

static void render_view(struct render *r, struct hiobject *v)
{
    struct cview *cv = ctl_view(v);
    if (!cv || !cv->visible || !cv->drawing) return;
    CGRect visible = ctl_visible_window_rect(v);
    int16_t vis[4];
    ctl_rect_to_qd(visible, vis);
    struct qrgn *area = wm_rgn_new();
    wm_rgn_copy(area, r->dirty);
    wm_rgn_sect_rect(area, vis);
    if (wm_rgn_empty(area)) {
        wm_rgn_free(area);
        return;
    }
    if ((cv->role == ROLE_VIEW || cv->role == ROLE_CONTENT_VIEW || cv->role == ROLE_FRAME_VIEW) && !(cv->features & F_DOES_NOT_DRAW)) {
        CGPoint origin = ctl_local_to_window(v, CGPointZero);
        CGContextSaveGState(r->cg);
        CGContextTranslateCTM(r->cg, origin.x, origin.y);
        int16_t (*rects)[4] = NULL;
        int n = wm_rgn_rects(area, &rects);
        CGRect *clip = calloc((size_t)(n ? n : 1), sizeof(*clip));
        HIMutableShapeRef shape = HIShapeCreateMutable();
        struct qrgn *local = wm_rgn_new();
        wm_rgn_copy(local, area);
        wm_rgn_offset(local, (int)lround(-origin.x), (int)lround(-origin.y));
        for (int k = 0; k < n; ++k) {
            clip[k] = CGRectMake(rects[k][1] - origin.x, rects[k][0] - origin.y, rects[k][3] - rects[k][1],
                                 rects[k][2] - rects[k][0]);
            HIShapeUnionWithRect(shape, &clip[k]);
        }
        CGContextClipToRects(r->cg, clip, (size_t)n);
        free(clip);
        free(rects);
        uint32_t event = ctl_event(kEventControlDraw, v);
        int16_t part = 0;
        carbon_event_set_param(event, kEventParamControlPart, typeControlPartCode, 2, &part);
        uint32_t context = s32_cf_to_guest(r->cg);
        carbon_event_set_param(event, kEventParamCGContextRef, typeCGContextRef, 4, &context);
        uint32_t rgn = wm_rgn_handle(local);
        carbon_event_set_param(event, kEventParamRgnHandle, typeQDRgnHandle, 4, &rgn);
        uint32_t guest_shape = s32_cf_to_guest(shape);
        carbon_event_set_param(event, kEventParamShape, typeHIShapeRef, 4, &guest_shape);
        uint32_t old = ctl_current_port();
        enter_port(r, origin, local);
        struct ctl_port_state *saved = ctl_port_save(r->port);
        hiobject_retain(v);
        ctl_send(event, v);
        carbon_event_release(event);
        ctl_port_restore(saved, r->port);
        ctl_port_state_free(saved);
        ctl_set_current_port(old);
        dispose_region(rgn);
        CFRelease(shape);
        wm_rgn_free(local);
        CGContextRestoreGState(r->cg);
        cv = ctl_view(v);
        hiobject_release(v);
        if (!cv) {
            wm_rgn_free(area);
            return;
        }
    }
    wm_rgn_free(area);
    int n = cv->nsubviews;
    struct hiobject **subs = malloc((size_t)(n ? n : 1) * sizeof(*subs));
    memcpy(subs, cv->subviews, (size_t)n * sizeof(*subs));
    for (int k = 0; k < n; ++k) hiobject_retain(subs[k]);
    for (int k = 0; k < n; ++k) render_view(r, subs[k]);
    for (int k = 0; k < n; ++k) hiobject_release(subs[k]);
    free(subs);
}

void ctl_render(struct cwindow *w, struct hiobject *limit)
{
    if (!w || !carbon_window_is_compositing(w) || !w->visible || !w->root_view) return;
    if (w->rendering) return; /* a draw handler flushed its own window: what it drew is presented, no view is drawn again */
    if (!ctl_needs_display(w->root_view)) return;
    struct qrgn *dirty = wm_rgn_new();
    gather_dirty(w->root_view, dirty);
    if (limit && limit != w->root_view) {
        int16_t s[4];
        ctl_rect_to_qd(ctl_visible_window_rect(limit), s);
        wm_rgn_sect_rect(dirty, s);
    }
    if (wm_rgn_empty(dirty)) {
        if (!limit || limit == w->root_view) clear_dirty(w->root_view, NULL);
        wm_rgn_free(dirty);
        return;
    }
    CGRect content = ctl_window_rect(ctl_canvas(w));
    CGContextRef cg = NULL;
    if (carbon_window_view_context(w, content.origin, &cg) || !cg) {
        wm_rgn_free(dirty);
        return;
    }
    CGContextRetain(cg);
    struct qrgn *erase = wm_rgn_new();
    wm_rgn_copy(erase, dirty);
    wm_rgn_offset(erase, (int)lround(-content.origin.x), (int)lround(-content.origin.y));
    carbon_window_erase_local(w, erase);
    wm_rgn_free(erase);
    struct render r = {w, cg, content.origin.x, content.origin.y, dirty, 0};
    CGContextSaveGState(cg);
    struct hiobject *root = w->root_view;
    hiobject_retain(root);
    uint32_t ref = w->ref;
    w->rendering = 1;
    render_view(&r, root);
    int live = carbon_window(ref) == w;
    if (live) w->rendering = 0;
    hiobject_release(root);
    CGContextRestoreGState(cg);
    CGContextRelease(cg);
    if (r.port) DG("_DisposeGWorld", r.port);
    if (!live) {
        wm_rgn_free(dirty);
        return;
    }
    if (w->root_view) clear_dirty(w->root_view, limit && limit != w->root_view ? dirty : NULL);
    wm_rgn_free(dirty);
    carbon_window_mark_dirty(w);
}

void ctl_erase_window_rect(struct cwindow *w, CGRect window)
{
    CGPoint p = ctl_window_to_port(w, window.origin);
    struct qrgn *area = wm_rgn_new();
    region_from_rect(area, CGRectMake(p.x, p.y, window.size.width, window.size.height));
    carbon_window_erase_local(w, area);
    wm_rgn_free(area);
}
