#import "carbon_controls.h"

#include "../log.h"

#include <math.h>

enum { ACTION_NONE = 0, ACTION_OWN = 0xFFFFFFFFu };

static uint32_t new_region(void)
{
    uint32_t fn = bridge_lookup("_NewRgn");
    return fn ? (uint32_t)cpu_call(fn, NULL, 0) : 0;
}

static void dispose_region(uint32_t rgn)
{
    uint32_t fn = bridge_lookup("_DisposeRgn");
    if (fn && rgn) cpu_call(fn, &rgn, 1);
}

static uint32_t point_slot(CGPoint p)
{
    int16_t h = (int16_t)lround(p.x), v = (int16_t)lround(p.y);
    return (uint32_t)(uint16_t)h << 16 | (uint16_t)v;
}

static void put_point(uint32_t a, CGPoint p)
{
    gw16(a, (uint16_t)(int16_t)lround(p.y));
    gw16(a + 2, (uint16_t)(int16_t)lround(p.x));
}

static int event_point(uint32_t event, uint32_t name, CGPoint *out)
{
    double h, v;
    if (!carbon_event_get_point(event, name, &h, &v)) return 0;
    *out = CGPointMake(h, v);
    return 1;
}

static void set_part(uint32_t event, int16_t part)
{
    carbon_event_set_param(event, kEventParamControlPart, typeControlPartCode, 2, &part);
}

static int16_t get_part(uint32_t event, int16_t fallback)
{
    int16_t part = fallback;
    carbon_event_get_param(event, kEventParamControlPart, typeControlPartCode, 2, &part);
    return part;
}

static void call_user_pane(struct hiobject *v, int slot, const uint32_t *args, int n, uint32_t *result)
{
    struct cview *cv = ctl_view(v);
    if (!cv || !cv->user_procs[slot]) return;
    uint32_t r = (uint32_t)cpu_call(cv->user_procs[slot], args, (unsigned)n);
    if (result) *result = r;
}

enum { UP_DRAW, UP_HIT, UP_TRACK, UP_IDLE, UP_KEY, UP_ACTIVATE, UP_FOCUS, UP_BACKGROUND, UP_DIALOG };

static int is_user_pane(struct hiobject *v)
{
    struct cview *cv = ctl_view(v);
    return cv && cv->kind == &ctl_kind_user_pane;
}

static int32_t region_default(struct hiobject *v, int16_t part, struct qrgn *out)
{
    struct cview *cv = ctl_view(v);
    CGRect b = ctl_bounds(v);
    CGPoint o = ctl_local_to_event(v, b.origin);
    CGRect structure = CGRectMake(o.x, o.y, b.size.width, b.size.height);
    int16_t q[4];
    switch (part) {
    case kControlStructureMetaPart:
    case kControlClickableMetaPart:
        ctl_rect_to_qd(structure, q);
        wm_rgn_rect(out, q);
        return noErr;
    case kControlOpaqueMetaPart:
        wm_rgn_clear(out);
        return noErr;
    case kControlContentMetaPart:
        return errInvalidPartCode;
    default:
        if (cv->kind && cv->kind->part_rect) {
            CGRect r;
            if (cv->kind->part_rect(v, part, &r)) {
                CGPoint p = ctl_local_to_event(v, r.origin);
                ctl_rect_to_qd(CGRectMake(p.x, p.y, r.size.width, r.size.height), q);
                wm_rgn_rect(out, q);
                return noErr;
            }
        }
        return errInvalidPartCode;
    }
}

static int32_t cdef_region(struct hiobject *v, int16_t part, uint32_t rgn)
{
    if (ctl_cdef_takes(v, F_GET_REGION)) {
        uint32_t rec = gcalloc(1, 6);
        gw32(rec, rgn);
        gw16(rec + 4, (uint16_t)part);
        int32_t status = ctl_cdef(v, MSG_GET_REGION, (int32_t)rec);
        gfree(rec);
        return status;
    }
    if (part == kControlStructureMetaPart || part == kControlClickableMetaPart) {
        ctl_cdef(v, MSG_CALC_CNTL_RGN, (int32_t)rgn);
        struct qrgn *r = wm_rgn_new();
        wm_rgn_read(rgn, r);
        int empty = wm_rgn_empty(r);
        wm_rgn_free(r);
        return empty ? eventNotHandledErr : noErr;
    }
    if (part == kControlIndicatorPart) {
        ctl_cdef(v, MSG_CALC_THUMB_RGN, (int32_t)rgn);
        struct qrgn *r = wm_rgn_new();
        wm_rgn_read(rgn, r);
        int empty = wm_rgn_empty(r);
        wm_rgn_free(r);
        return empty ? errInvalidPartCode : noErr;
    }
    return errInvalidPartCode;
}

int32_t ctl_region(struct hiobject *v, int16_t part, struct qrgn *out)
{
    wm_rgn_clear(out);
    if (!ctl_view(v)) return errUnknownControl;
    uint32_t rgn = new_region();
    uint32_t event = ctl_event(kEventControlGetPartRegion, v);
    set_part(event, part);
    carbon_event_set_param(event, kEventParamControlRegion, typeQDRgnHandle, 4, &rgn);
    int32_t status = ctl_send(event, v);
    carbon_event_release(event);
    if (status == noErr) wm_rgn_read(rgn, out);
    else if (status == eventNotHandledErr) status = region_default(v, part, out);
    dispose_region(rgn);
    return status;
}

int32_t ctl_shape(struct hiobject *v, int16_t part, struct qrgn *out_local)
{
    int32_t status = ctl_region(v, part, out_local);
    if (status != noErr) return status;
    struct cview *cv = ctl_view(v);
    if (cv && ctl_noncomp_space(v)) wm_rgn_offset(out_local, (int)lround(-cv->frame.origin.x), (int)lround(-cv->frame.origin.y));
    return noErr;
}

int16_t ctl_test(struct hiobject *v, CGPoint p, int check_state)
{
    struct cview *cv = ctl_view(v);
    if (!cv) return 0;
    if (check_state && (!ctl_eff_visible(v) || !ctl_eff_active(v) || !ctl_eff_enabled(v))) return 0;
    uint32_t event = ctl_event(kEventControlHitTest, v);
    float f[2] = {(float)p.x, (float)p.y};
    carbon_event_set_param(event, kEventParamMouseLocation, typeHIPoint, 8, f);
    uint32_t modifiers = carbon_input_state()->modifiers;
    carbon_event_set_param(event, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
    int16_t part = 0;
    if (ctl_send(event, v) == noErr) part = get_part(event, 0);
    carbon_event_release(event);
    return part;
}

static uint32_t resolve_action(struct hiobject *v, uint32_t action)
{
    struct cview *cv = ctl_view(v);
    if (action != ACTION_OWN) return action;
    return cv ? cv->action : 0;
}

void ctl_call_action(struct hiobject *v, uint32_t action, int16_t part)
{
    if (!action || !ctl_view(v)) return;
    if (action == ACTION_OWN) {
        struct cview *cv = ctl_view(v);
        if (cv->def_proc) ctl_cdef(v, MSG_AUTO_TRACK, (int32_t)(uint16_t)part);
        return;
    }
    uint32_t args[2] = {v->ref, (uint32_t)(int32_t)part};
    cpu_call(action, args, 2);
}

static CGPoint track_point(struct hiobject *v, const struct track_event *e)
{
    struct cwindow *w = ctl_window(v);
    return ctl_window_to_event(v, ctl_global_to_window(w, e->h, e->v));
}

static int part_repeats(struct hiobject *v, int16_t *part)
{
    uint32_t event = ctl_event(kEventControlGetActionProcPart, v);
    set_part(event, *part);
    uint8_t repeats = 0;
    if (ctl_send(event, v) == noErr) {
        *part = get_part(event, *part);
        carbon_event_get_param(event, kEventParamControlPartAutoRepeats, typeBoolean, 1, &repeats);
    }
    carbon_event_release(event);
    return repeats != 0;
}

static int16_t track_button(struct hiobject *v, CGPoint start, int16_t part, uint32_t action)
{
    struct cwindow *w = ctl_window(v);
    hiobject_retain(v);
    int16_t action_part = part;
    int repeats = part_repeats(v, &action_part);
    ctl_hilite(v, part);
    ctl_call_action(v, action, action_part);
    int inside = 1;
    double next_repeat = CFAbsoluteTimeGetCurrent() + 0.25;
    while (w && ctl_view(v)) {
        double timeout = -1;
        if (repeats && inside) {
            timeout = next_repeat - CFAbsoluteTimeGetCurrent();
            if (timeout < 0) timeout = 0;
        }
        struct track_event e;
        int kind = carbon_track_next(1, timeout, 0, 0, &e);
        if (!ctl_view(v)) break;
        if (kind == TRACK_TIMEOUT) {
            if (inside && (carbon_input_state()->buttons & 1)) ctl_call_action(v, action, action_part);
            next_repeat = CFAbsoluteTimeGetCurrent() + 1.0 / 15;
            continue;
        }
        CGPoint p = track_point(v, &e);
        int now = ctl_test(v, p, 0) == part;
        if (kind == TRACK_UP || kind == TRACK_RELEASED) {
            inside = now;
            break;
        }
        if (now != inside) {
            inside = now;
            ctl_hilite(v, inside ? part : 0);
        }
        ctl_call_action(v, action, inside ? action_part : 0);
    }
    if (ctl_view(v)) ctl_hilite(v, 0);
    int alive = ctl_view(v) != NULL;
    hiobject_release(v);
    (void)start;
    return alive && inside ? part : 0;
}

static void constraint_default(struct hiobject *v, CGPoint start, int16_t limit[4], int16_t slop[4], uint16_t *axis)
{
    CGRect b = ctl_bounds(v);
    CGPoint o = ctl_local_to_event(v, b.origin);
    ctl_rect_to_qd(CGRectMake(o.x, o.y, b.size.width, b.size.height), limit);
    slop[0] = slop[1] = -32767;
    slop[2] = slop[3] = 32767;
    *axis = 0;
    (void)start;
}

static CGPoint constrain(CGPoint delta, const int16_t limit[4], CGRect thumb, uint16_t axis, int point_only)
{
    if (axis == hAxisOnly) delta.y = 0;
    if (axis == vAxisOnly) delta.x = 0;
    if (point_only) {
        CGPoint p = CGPointMake(thumb.origin.x + delta.x, thumb.origin.y + delta.y);
        if (p.x < limit[1]) p.x = limit[1];
        if (p.x > limit[3]) p.x = limit[3];
        if (p.y < limit[0]) p.y = limit[0];
        if (p.y > limit[2]) p.y = limit[2];
        return CGPointMake(p.x - thumb.origin.x, p.y - thumb.origin.y);
    }
    double minx = limit[1] - thumb.origin.x, maxx = limit[3] - (thumb.origin.x + thumb.size.width);
    double miny = limit[0] - thumb.origin.y, maxy = limit[2] - (thumb.origin.y + thumb.size.height);
    if (maxx < minx) maxx = minx;
    if (maxy < miny) maxy = miny;
    if (delta.x < minx) delta.x = minx;
    if (delta.x > maxx) delta.x = maxx;
    if (delta.y < miny) delta.y = miny;
    if (delta.y > maxy) delta.y = maxy;
    return delta;
}

int16_t ctl_track_indicator(struct hiobject *v, CGPoint start, uint32_t action)
{
    struct cview *cv = ctl_view(v);
    struct cwindow *w = ctl_window(v);
    if (cv->def_proc && ctl_cdef(v, MSG_DRAG, 0xFFFF) != 0) return 0;
    struct qrgn *thumb_rgn = wm_rgn_new();
    int point_only = ctl_region(v, kControlIndicatorPart, thumb_rgn) != noErr || wm_rgn_empty(thumb_rgn);
    int16_t tb[4];
    wm_rgn_bounds(thumb_rgn, tb);
    int16_t limit[4], slop[4];
    uint16_t axis = 0;
    constraint_default(v, start, limit, slop, &axis);
    uint32_t event = ctl_event(kEventControlGetIndicatorDragConstraint, v);
    float f[2] = {(float)start.x, (float)start.y};
    carbon_event_set_param(event, kEventParamMouseLocation, typeHIPoint, 8, f);
    uint8_t rec[18];
    memset(rec, 0, sizeof(rec));
    int16_t start_rect[4] = {(int16_t)lround(start.y), (int16_t)lround(start.x), (int16_t)lround(start.y),
                             (int16_t)lround(start.x)};
    memcpy(rec, start_rect, 8);
    memcpy(rec + 8, slop, 8);
    carbon_event_set_param(event, kEventParamControlIndicatorDragConstraint, typeIndicatorDragConstraint, 18, rec);
    if (ctl_send(event, v) == noErr &&
        carbon_event_get_param(event, kEventParamControlIndicatorDragConstraint, typeIndicatorDragConstraint, 18, rec)) {
        memcpy(limit, rec, 8);
        memcpy(slop, rec + 8, 8);
        memcpy(&axis, rec + 16, 2);
    }
    carbon_event_release(event);
    CGRect thumb = point_only ? CGRectMake(start.x, start.y, 0, 0) : ctl_rect_from_qd(tb);
    int live = (cv->features & F_LIVE) != 0;
    CGPoint offset = CGPointZero;
    int went = 0;
    hiobject_retain(v);
    while (w && ctl_view(v)) {
        struct track_event e;
        int kind = carbon_track_next(1, -1, 0, 0, &e);
        if (!ctl_view(v)) break;
        CGPoint p = track_point(v, &e);
        CGPoint now = CGPointZero;
        if (p.x >= slop[1] && p.x < slop[3] && p.y >= slop[0] && p.y < slop[2])
            now = constrain(CGPointMake(p.x - start.x, p.y - start.y), limit, thumb, axis, point_only);
        now.x = round(now.x);
        now.y = round(now.y);
        if (live && (now.x != offset.x || now.y != offset.y)) {
            offset = now;
            went = 1;
            int32_t before = ctl_view(v)->value;
            struct qrgn *moved = wm_rgn_new();
            wm_rgn_copy(moved, thumb_rgn);
            wm_rgn_offset(moved, (int)offset.x, (int)offset.y);
            uint32_t rgn = wm_rgn_handle(moved);
            uint32_t moved_event = ctl_event(kEventControlIndicatorMoved, v);
            carbon_event_set_param(moved_event, kEventParamControlIndicatorRegion, typeQDRgnHandle, 4, &rgn);
            uint8_t ghosting = 0;
            carbon_event_set_param(moved_event, kEventParamControlIsGhosting, typeBoolean, 1, &ghosting);
            int16_t q[2] = {(int16_t)offset.y, (int16_t)offset.x};
            carbon_event_set_param(moved_event, kEventParamControlIndicatorOffset, typeQDPoint, 4, q);
            if (ctl_send(moved_event, v) == eventNotHandledErr && ctl_view(v) && ctl_view(v)->def_proc)
                ctl_cdef(v, MSG_CALC_VALUE_FROM_POS, (int32_t)rgn);
            carbon_event_release(moved_event);
            dispose_region(rgn);
            wm_rgn_free(moved);
            if (ctl_view(v) && ctl_view(v)->value != before) ctl_call_action(v, action, kControlIndicatorPart);
        } else if (!live) {
            offset = now;
            went = now.x != 0 || now.y != 0;
        }
        if (kind == TRACK_UP || kind == TRACK_RELEASED) break;
    }
    if (ctl_view(v) && !live) {
        uint32_t done = ctl_event(kEventControlGhostingFinished, v);
        int16_t q[2] = {(int16_t)offset.y, (int16_t)offset.x};
        carbon_event_set_param(done, kEventParamControlIndicatorOffset, typeQDPoint, 4, q);
        if (ctl_send(done, v) == eventNotHandledErr && ctl_view(v)->def_proc)
            ctl_cdef(v, MSG_POS, (int32_t)((uint32_t)(uint16_t)q[1] << 16 | (uint16_t)q[0]));
        carbon_event_release(done);
        if (ctl_view(v)) ctl_changed(v, 0);
    }
    wm_rgn_free(thumb_rgn);
    int alive = ctl_view(v) != NULL;
    hiobject_release(v);
    return alive && went ? kControlIndicatorPart : 0;
}

int16_t ctl_standard_track(struct hiobject *v, CGPoint start, uint32_t modifiers, uint32_t action)
{
    (void)modifiers;
    int16_t part = ctl_test(v, start, 0);
    if (!part) return 0;
    action = resolve_action(v, action);
    struct cview *cv = ctl_view(v);
    int16_t indicator = cv && cv->kind && cv->kind->indicator ? cv->kind->indicator : kControlIndicatorPart;
    if (part == indicator && (cv->def_proc || (cv->kind && cv->kind->indicator))) return ctl_track_indicator(v, start, action);
    return track_button(v, start, part, action);
}

void ctl_auto_toggle(struct hiobject *v, int16_t part)
{
    struct cview *cv = ctl_view(v);
    if (!cv || !(cv->features & F_AUTO_TOGGLE)) return;
    uint32_t event = ctl_event(kEventControlGetAutoToggleValue, v);
    set_part(event, part);
    int32_t value = cv->value == 1 ? 0 : 1;
    if (ctl_send(event, v) == noErr) carbon_event_get_param(event, kEventParamControlValue, typeSInt32, 4, &value);
    carbon_event_release(event);
    ctl_set_value(v, value);
}

int32_t ctl_send_command(struct hiobject *v, uint32_t command, uint32_t modifiers)
{
    struct cview *cv = ctl_view(v);
    if (!cv) return eventNotHandledErr;
    uint32_t event = carbon_event_create(kEventClassCommand, kEventCommandProcess, nil);
    uint8_t bytes[14] = {0};
    uint32_t attributes = kHICommandFromControl;
    memcpy(bytes, &attributes, 4);
    memcpy(bytes + 4, &command, 4);
    memcpy(bytes + 8, &v->ref, 4);
    carbon_event_set_param(event, kEventParamDirectObject, typeHICommand, 14, bytes);
    carbon_event_set_param(event, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
    uint32_t target = v->target;
    if (cv->attributes & kHIViewAttributeSendCommandToUserFocus) {
        uint32_t fn = bridge_lookup("_GetUserFocusEventTarget");
        if (fn) target = (uint32_t)cpu_call(fn, NULL, 0);
    }
    int32_t status = carbon_send(event, target, 0);
    carbon_event_release(event);
    return status;
}

int32_t ctl_send_menu_command(struct hiobject *v, uint32_t menu, uint16_t item, uint32_t modifiers)
{
    uint32_t command = ctl_menu_item_command(menu, item);
    if (!command) return eventNotHandledErr;
    uint32_t event = carbon_event_create(kEventClassCommand, kEventCommandProcess, nil);
    uint8_t bytes[14] = {0};
    uint32_t attributes = kHICommandFromMenu;
    memcpy(bytes, &attributes, 4);
    memcpy(bytes + 4, &command, 4);
    memcpy(bytes + 8, &menu, 4);
    memcpy(bytes + 12, &item, 2);
    carbon_event_set_param(event, kEventParamDirectObject, typeHICommand, 14, bytes);
    carbon_event_set_param(event, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
    int32_t status = carbon_send(event, v->target, 0);
    carbon_event_release(event);
    return status;
}

static struct hiobject *radio_group_of(struct hiobject *v)
{
    struct cview *cv = ctl_view(v);
    struct hiobject *super = cv ? cv->superview : NULL;
    return super && ctl_is_kind(super, kControlKindRadioGroup) ? super : NULL;
}

int32_t ctl_hit(struct hiobject *v, int16_t part, uint32_t modifiers, uint32_t clicks)
{
    struct cview *cv = ctl_view(v);
    if (!cv) return eventNotHandledErr;
    struct hiobject *group = (cv->features & F_RADIO) ? radio_group_of(v) : NULL;
    if (group) {
        struct cview *gc = ctl_view(group);
        for (int k = 0; k < gc->nsubviews; ++k)
            if (gc->subviews[k] == v) ctl_set_value(group, k + 1);
    }
    hiobject_retain(v);
    uint32_t event = ctl_event(kEventControlHit, v);
    set_part(event, part);
    carbon_event_set_param(event, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
    carbon_event_set_param(event, kEventParamClickCount, typeUInt32, 4, &clicks);
    int32_t taken = ctl_notify(event, v), status = taken;
    carbon_event_release(event);
    cv = ctl_view(v);
    if (status == eventNotHandledErr && cv && cv->kind && cv->kind->handle) {
        uint32_t command_event = ctl_event(kEventControlHit, v);
        set_part(command_event, part);
        carbon_event_set_param(command_event, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
        int32_t kind_status = cv->kind->handle(v, command_event, KIND_UNHANDLED_HIT);
        carbon_event_release(command_event);
        if (kind_status != eventNotHandledErr) status = kind_status;
    }
    cv = ctl_view(v);
    if (status == eventNotHandledErr && cv && cv->command) ctl_send_command(v, cv->command, modifiers);
    if (group && ctl_view(group)) {
        uint32_t gevent = ctl_event(kEventControlHit, group);
        set_part(gevent, kControlRadioGroupPart);
        carbon_event_set_param(gevent, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
        int32_t gstatus = ctl_notify(gevent, group);
        carbon_event_release(gevent);
        struct cview *gc = ctl_view(group);
        if (gstatus == eventNotHandledErr && gc && gc->command) ctl_send_command(group, gc->command, modifiers);
    }
    hiobject_release(v);
    return taken;
}

int16_t ctl_handle_click(struct hiobject *v, CGPoint p, uint32_t modifiers, uint32_t action, uint32_t clicks)
{
    struct cview *cv = ctl_view(v);
    if (!cv || !ctl_eff_visible(v) || !ctl_eff_active(v) || !ctl_eff_enabled(v)) return 0;
    if (!ctl_test(v, p, 1) &&
        !(ctl_is_kind(v, kControlKindSlider) && CGRectContainsPoint(ctl_bounds(v), ctl_event_to_local(v, p))))
        return 0;
    hiobject_retain(v);
    uint32_t event = ctl_event(kEventControlTrack, v);
    float f[2] = {(float)p.x, (float)p.y};
    carbon_event_set_param(event, kEventParamMouseLocation, typeHIPoint, 8, f);
    carbon_event_set_param(event, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
    carbon_event_set_param(event, kEventParamControlAction, typeControlActionUPP, 4, &action);
    int16_t part = 0;
    if (ctl_send(event, v) == noErr) part = get_part(event, 0);
    carbon_event_release(event);
    if (part && ctl_view(v)) {
        ctl_auto_toggle(v, part);
        if (ctl_view(v) && ctl_hit(v, part, modifiers, clicks) == noErr) part = 0;
    }
    hiobject_release(v);
    return part;
}

static void sleep_seconds(double s)
{
    double until = CFAbsoluteTimeGetCurrent() + s;
    while (CFAbsoluteTimeGetCurrent() < until) {
        carbon_present_dirty();
        double left = until - CFAbsoluteTimeGetCurrent();
        if (left > 0) usleep((useconds_t)(left * 1e6));
    }
}

int32_t ctl_simulate_click(struct hiobject *v, int16_t part, uint32_t modifiers, int16_t *out_part)
{
    if (!ctl_view(v)) return errUnknownControl;
    hiobject_retain(v);
    uint32_t event = ctl_event(kEventControlSimulateHit, v);
    set_part(event, part);
    carbon_event_set_param(event, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
    ctl_send(event, v);
    part = get_part(event, part);
    carbon_event_release(event);
    if (ctl_view(v)) {
        ctl_auto_toggle(v, part);
        if (ctl_view(v)) ctl_hit(v, part, modifiers, 1);
    }
    if (out_part) *out_part = part;
    hiobject_release(v);
    return noErr;
}

static int contains_point(struct hiobject *v, CGPoint window, int16_t part_meta)
{
    struct qrgn *r = wm_rgn_new();
    int in = 0;
    if (ctl_region(v, part_meta, r) == noErr) {
        CGPoint e = ctl_window_to_event(v, window);
        in = wm_rgn_contains(r, (int)floor(e.y), (int)floor(e.x));
    }
    wm_rgn_free(r);
    return in;
}

static struct hiobject *find_in(struct hiobject *v, CGPoint window, int16_t *part, int need_active, int any_state)
{
    struct cview *cv = ctl_view(v);
    if (!cv || !cv->visible) return NULL;
    for (int k = cv->nsubviews - 1; k >= 0; --k) {
        struct hiobject *hit = find_in(cv->subviews[k], window, part, need_active, any_state);
        if (hit) return hit;
    }
    if (cv->role != ROLE_VIEW) return NULL;
    if (any_state) {
        if (!contains_point(v, window, kControlStructureMetaPart)) return NULL;
        int16_t p = 0;
        if (ctl_eff_active(v) && ctl_eff_enabled(v)) p = ctl_test(v, ctl_window_to_event(v, window), 0);
        *part = p;
        return v;
    }
    if (need_active && (!ctl_eff_active(v) || !ctl_eff_enabled(v)))
        return contains_point(v, window, kControlStructureMetaPart) ? v : NULL;
    int16_t p = ctl_test(v, ctl_window_to_event(v, window), 1);
    if (!p) return NULL;
    *part = p;
    return v;
}

struct hiobject *ctl_find(struct cwindow *w, CGPoint window, int16_t *part, int need_active, int any_state)
{
    *part = 0;
    if (!w) return NULL;
    struct hiobject *start = w->root_view;
    if (!start) return NULL;
    struct hiobject *hit = find_in(start, window, part, need_active, any_state);
    struct cview *cv = ctl_view(hit);
    if (cv && cv->supervisor && ctl_view(cv->supervisor)) hit = cv->supervisor;
    return hit;
}

struct hiobject *ctl_subview_hit(struct hiobject *v, CGPoint local, int deep)
{
    struct cview *cv = ctl_view(v);
    if (!cv) return NULL;
    CGPoint window = ctl_local_to_window(v, local);
    for (int k = cv->nsubviews - 1; k >= 0; --k) {
        struct hiobject *sub = cv->subviews[k];
        struct cview *sc = ctl_view(sub);
        if (!sc || !sc->visible || (sc->features & F_IGNORES_CLICKS)) continue;
        if (!contains_point(sub, window, kControlClickableMetaPart)) continue;
        if (deep) {
            struct hiobject *inner = ctl_subview_hit(sub, ctl_window_to_local(sub, window), 1);
            if (inner) sub = inner;
        }
        struct cview *hc = ctl_view(sub);
        if (hc && hc->supervisor && ctl_view(hc->supervisor)) sub = hc->supervisor;
        return sub;
    }
    return NULL;
}

static int intercepts(struct hiobject *v, uint32_t mouse_event)
{
    uint32_t event = ctl_event(kEventControlInterceptSubviewClick, v);
    if (mouse_event) carbon_event_set_param(event, kEventParamEventRef, typeEventRef, 4, &mouse_event);
    int32_t status = ctl_send(event, v);
    carbon_event_release(event);
    return status == noErr;
}

static struct hiobject *descend(struct hiobject *v, CGPoint window, uint32_t mouse_event)
{
    if (intercepts(v, mouse_event)) return v;
    struct cview *cv = ctl_view(v);
    if (!cv) return NULL;
    for (int k = cv->nsubviews - 1; k >= 0; --k) {
        struct hiobject *sub = cv->subviews[k];
        struct cview *sc = ctl_view(sub);
        if (!sc || !sc->visible || (sc->features & F_IGNORES_CLICKS)) continue;
        if (sc->role == ROLE_VIEW && !contains_point(sub, window, kControlClickableMetaPart)) continue;
        struct hiobject *hit = descend(sub, window, mouse_event);
        if (hit) {
            struct cview *hc = ctl_view(hit);
            if (hc && hc->supervisor && ctl_view(hc->supervisor)) hit = hc->supervisor;
            return hit;
        }
    }
    return v;
}

struct hiobject *ctl_view_for_mouse(struct hiobject *start, CGPoint window)
{
    return start ? descend(start, window, 0) : NULL;
}

static int mouse_window_point(struct cwindow *w, uint32_t event, CGPoint *out)
{
    CGPoint p;
    if (event_point(event, kEventParamWindowMouseLocation, &p)) {
        *out = p;
        return 1;
    }
    if (event_point(event, kEventParamMouseLocation, &p)) {
        *out = ctl_global_to_window(w, p.x, p.y);
        return 1;
    }
    struct carbon_input *in = carbon_input_state();
    *out = ctl_global_to_window(w, in->h, in->v);
    return 1;
}

int32_t ctl_click(struct hiobject *v, uint32_t mouse_event)
{
    if (!ctl_view(v)) return errUnknownControl;
    uint32_t copy = 0;
    uint32_t fn = bridge_lookup("_CopyEventAs");
    if (fn && mouse_event) {
        uint32_t args[4] = {0, mouse_event, kEventClassControl, kEventControlClick};
        copy = (uint32_t)cpu_call(fn, args, 4);
    }
    uint32_t event = copy ? copy : ctl_event(kEventControlClick, v);
    carbon_event_set_param(event, kEventParamDirectObject, typeControlRef, 4, &v->ref);
    int32_t status = ctl_send(event, v);
    carbon_event_release(event);
    return status;
}

static int32_t default_click(struct hiobject *v, uint32_t event)
{
    struct cview *cv = ctl_view(v);
    struct cwindow *w = ctl_window(v);
    if (!cv) return eventNotHandledErr;
    CGPoint window = CGPointZero;
    mouse_window_point(w, event, &window);
    uint32_t modifiers = carbon_input_state()->modifiers, clicks = 1;
    carbon_event_get_param(event, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
    carbon_event_get_param(event, kEventParamClickCount, typeUInt32, 4, &clicks);
    if ((cv->features & F_FOCUS_ON_CLICK) && w && w->focus_view != v && ctl_eff_enabled(v))
        ctl_set_focus(w, v, kControlFocusNextPart, 0);
    if (!ctl_view(v)) return noErr;
    int16_t part = ctl_handle_click(v, ctl_window_to_event(v, window), modifiers, ACTION_OWN, clicks);
    return part || (cv->features & F_FOCUS_ON_CLICK) ? noErr : eventNotHandledErr;
}

int32_t ctl_window_content_click(struct cwindow *w, uint32_t mouse_event, int *handled)
{
    *handled = 0;
    if (!w || !w->root_view) return eventNotHandledErr;
    CGPoint window;
    mouse_window_point(w, mouse_event, &window);
    struct hiobject *v = ctl_view_for_mouse(w->root_view, window);
    struct cview *cv = ctl_view(v);
    if (!cv || cv->role != ROLE_VIEW) return eventNotHandledErr;
    uint32_t button = 1, modifiers = 0;
    uint16_t b16 = 1;
    if (carbon_event_get_param(mouse_event, kEventParamMouseButton, typeMouseButton, 2, &b16)) button = b16;
    carbon_event_get_param(mouse_event, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
    if ((button == 2 || (modifiers & controlKey)) && ctl_eff_enabled(v)) {
        uint32_t menu = ctl_event(kEventControlContextualMenuClick, v);
        float f[2] = {(float)window.x, (float)window.y};
        carbon_event_set_param(menu, kEventParamMouseLocation, typeHIPoint, 8, f);
        int32_t shown = ctl_send(menu, v);
        carbon_event_release(menu);
        if (shown == noErr) {
            *handled = 1;
            return noErr;
        }
        uint32_t select = carbon_event_create(kEventClassWindow, kEventWindowContextualMenuSelect, nil);
        carbon_event_set_param(select, kEventParamDirectObject, typeWindowRef, 4, &w->ref);
        float global[2] = {0, 0};
        if (carbon_event_get_param(mouse_event, kEventParamMouseLocation, typeHIPoint, 8, global))
            carbon_event_set_param(select, kEventParamMouseLocation, typeHIPoint, 8, global);
        carbon_event_set_param(select, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
        carbon_event_set_param(select, kEventParamMouseButton, typeMouseButton, 2, &b16);
        int16_t part = inContent;
        carbon_event_set_param(select, kEventParamWindowPartCode, typeWindowPartCode, 2, &part);
        int32_t selected = carbon_send(select, w->target, 0);
        carbon_event_release(select);
        if (selected == noErr) {
            *handled = 1;
            return noErr;
        }
    }
    int32_t status = ctl_click(v, mouse_event);
    *handled = status != eventNotHandledErr;
    return status;
}

static int focusable_kind(struct hiobject *v, int everything)
{
    struct cview *cv = ctl_view(v);
    if (!cv || !(cv->features & F_FOCUS)) return 0;
    return everything || (cv->kind && cv->kind->text_input);
}

static int32_t focus_answer(struct hiobject *v, uint32_t event)
{
    struct cview *cv = ctl_view(v);
    int16_t part = get_part(event, kControlFocusNoPart);
    uint8_t everything = 0;
    carbon_event_get_param(event, kEventParamControlFocusEverything, typeBoolean, 1, &everything);
    int16_t answer = kControlFocusNoPart;
    if (part != kControlFocusNoPart) {
        if (cv->def_proc) {
            if (ctl_cdef_takes(v, F_FOCUS)) answer = (int16_t)ctl_cdef(v, MSG_FOCUS, part);
        } else if (is_user_pane(v)) {
            uint32_t r = 0;
            if (cv->user_procs[UP_FOCUS]) {
                uint32_t args[2] = {v->ref, (uint32_t)(int32_t)part};
                call_user_pane(v, UP_FOCUS, args, 2, &r);
                answer = (int16_t)r;
            }
        } else if (cv->kind && cv->kind->focus) {
            answer = cv->kind->focus(v, part, everything);
        } else if (focusable_kind(v, everything)) {
            answer = part < 0 ? 1 : part;
        }
    } else {
        if (cv->def_proc && ctl_cdef_takes(v, F_FOCUS)) ctl_cdef(v, MSG_FOCUS, kControlFocusNoPart);
        if (is_user_pane(v) && cv->user_procs[UP_FOCUS]) {
            uint32_t args[2] = {v->ref, 0};
            call_user_pane(v, UP_FOCUS, args, 2, NULL);
        }
        if (cv->kind && cv->kind->focus && !cv->def_proc) cv->kind->focus(v, kControlFocusNoPart, everything);
    }
    set_part(event, answer);
    return noErr;
}

static int16_t ask_focus(struct hiobject *v, int16_t part, int everything)
{
    uint32_t event = ctl_event(kEventControlSetFocusPart, v);
    set_part(event, part);
    uint8_t all = everything != 0;
    carbon_event_set_param(event, kEventParamControlFocusEverything, typeBoolean, 1, &all);
    int16_t answer = kControlFocusNoPart;
    if (ctl_send(event, v) == noErr) answer = get_part(event, kControlFocusNoPart);
    carbon_event_release(event);
    return answer;
}

static void focus_changed(struct hiobject *v, int16_t previous, int16_t current)
{
    if (previous == current || !ctl_view(v)) return;
    uint32_t event = ctl_event(kEventControlFocusPartChanged, v);
    carbon_event_set_param(event, kEventParamControlPreviousPart, typeControlPartCode, 2, &previous);
    carbon_event_set_param(event, kEventParamControlCurrentPart, typeControlPartCode, 2, &current);
    ctl_send(event, v);
    carbon_event_release(event);
    if (ctl_view(v)) ctl_changed(v, 0);
}

static void drop_focus(struct cwindow *w)
{
    struct hiobject *old = w->focus_view;
    if (!old) return;
    int16_t previous = w->focus_part;
    hiobject_retain(old);
    ask_focus(old, kControlFocusNoPart, 0);
    if (w->focus_view == old) {
        w->focus_view = NULL;
        w->focus_part = 0;
    }
    struct cview *oc = ctl_view(old);
    if (oc) oc->focus_part = 0;
    focus_changed(old, previous, 0);
    hiobject_release(old);
}

int32_t ctl_set_focus(struct cwindow *w, struct hiobject *v, int16_t part, int everything)
{
    struct cview *cv = ctl_view(v);
    if (!w || !cv || cv->window != w->ref) return errUnknownControl;
    if (part == kControlFocusNoPart) {
        if (w->focus_view == v) drop_focus(w);
        return noErr;
    }
    if (w->focus_view && w->focus_view != v) drop_focus(w);
    int16_t previous = w->focus_view == v ? w->focus_part : 0;
    int16_t answer = ask_focus(v, part, everything);
    cv = ctl_view(v);
    if (!cv) return errUnknownControl;
    if (answer == kControlFocusNoPart) {
        if (w->focus_view == v) {
            w->focus_view = NULL;
            w->focus_part = 0;
            focus_changed(v, previous, 0);
        }
        return errCouldntSetFocus;
    }
    w->focus_view = v;
    w->focus_part = answer;
    cv->focus_part = answer;
    cv->last_part = answer;
    focus_changed(v, previous, answer);
    return noErr;
}

struct hiobject *ctl_focus_of(struct cwindow *w)
{
    return w && w->focus_view && ctl_view(w->focus_view) ? w->focus_view : NULL;
}

uint32_t carbon_focus_view_target(uint32_t window)
{
    struct hiobject *v = ctl_focus_of(carbon_window(window));
    return v ? v->target : 0;
}

int ctl_focus_everything_default(void) { return 0; }

static int candidate(struct hiobject *v)
{
    struct cview *cv = ctl_view(v);
    return cv && cv->role == ROLE_VIEW && ctl_eff_visible(v) && ctl_eff_enabled(v);
}

static int order_compare(struct hiobject *a, struct hiobject *b)
{
    struct cview *x = a->family, *y = b->family;
    if (x->frame.origin.y != y->frame.origin.y) return x->frame.origin.y < y->frame.origin.y ? -1 : 1;
    if (x->frame.origin.x != y->frame.origin.x) return x->frame.origin.x < y->frame.origin.x ? -1 : 1;
    return ctl_index_of(a) > ctl_index_of(b) ? -1 : 1;
}

static int sorted_children(struct hiobject *v, struct hiobject ***out)
{
    struct cview *cv = ctl_view(v);
    int n = cv ? cv->nsubviews : 0;
    struct hiobject **list = malloc((size_t)(n ? n : 1) * sizeof(*list));
    int m = 0;
    for (int k = 0; k < n; ++k) {
        struct cview *sc = ctl_view(cv->subviews[k]);
        if (sc && sc->visible && sc->enabled) list[m++] = cv->subviews[k];
    }
    for (int i = 1; i < m; ++i)
        for (int j = i; j > 0 && order_compare(list[j - 1], list[j]) > 0; --j) {
            struct hiobject *t = list[j];
            list[j] = list[j - 1];
            list[j - 1] = t;
        }
    if (cv && cv->first_focus && ctl_view(cv->first_focus)) {
        for (int k = 0; k < m; ++k) {
            if (list[k] == cv->first_focus) {
                memmove(list + 1, list, (size_t)k * sizeof(*list));
                list[0] = cv->first_focus;
                break;
            }
        }
    }
    *out = list;
    return m;
}

static struct hiobject *ask_candidate(struct hiobject *container, struct hiobject *from, int backward)
{
    uint32_t event = ctl_event(kEventControlGetNextFocusCandidate, container);
    if (from) carbon_event_set_param(event, kEventParamStartControl, typeControlRef, 4, &from->ref);
    set_part(event, backward ? kControlFocusPrevPart : kControlFocusNextPart);
    struct hiobject *next = NULL;
    if (ctl_send(event, container) == noErr) {
        uint32_t ref = 0;
        if (carbon_event_get_param(event, kEventParamNextControl, typeControlRef, 4, &ref)) next = ctl_live(ref);
    }
    carbon_event_release(event);
    return next;
}

static struct hiobject *default_candidate(struct hiobject *container, struct hiobject *from, int backward)
{
    struct hiobject **list = NULL;
    int n = sorted_children(container, &list);
    struct hiobject *result = NULL;
    if (!from) {
        result = n ? (backward ? list[n - 1] : list[0]) : NULL;
    } else if (!backward) {
        struct cview *fc = ctl_view(from);
        if (fc && fc->next_focus && ctl_view(fc->next_focus) && ((struct cview *)fc->next_focus->family)->superview == container) {
            result = fc->next_focus;
        } else {
            for (int k = 0; k < n; ++k) {
                if (list[k] == from) {
                    result = k + 1 < n ? list[k + 1] : NULL;
                    break;
                }
            }
        }
    } else {
        for (int k = 0; k < n && !result; ++k) {
            struct cview *kc = ctl_view(list[k]);
            if (kc && kc->next_focus == from) result = list[k];
        }
        if (!result) {
            for (int k = 0; k < n; ++k) {
                if (list[k] == from) {
                    result = k > 0 ? list[k - 1] : NULL;
                    break;
                }
            }
        }
    }
    free(list);
    return result;
}

static struct hiobject *child_after(struct hiobject *container, struct hiobject *from, int backward)
{
    return ask_candidate(container, from, backward);
}

static struct hiobject *last_descendant(struct hiobject *v)
{
    for (;;) {
        struct hiobject *last = child_after(v, NULL, 1);
        if (!last) return v;
        v = last;
    }
}

static struct hiobject *step(struct hiobject *root, struct hiobject *cur, int backward)
{
    if (!backward) {
        struct hiobject *first = child_after(cur, NULL, 0);
        if (first) return first;
        while (cur && cur != root) {
            struct hiobject *super = ((struct cview *)cur->family)->superview;
            if (!super) return NULL;
            struct hiobject *next = child_after(super, cur, 0);
            if (next) return next;
            cur = super;
        }
        return NULL;
    }
    if (cur == root) {
        struct hiobject *last = last_descendant(root);
        return last == root ? NULL : last;
    }
    struct hiobject *super = ((struct cview *)cur->family)->superview;
    if (!super) return NULL;
    struct hiobject *prev = child_after(super, cur, 1);
    if (prev) return last_descendant(prev);
    return super == root ? NULL : super;
}

int32_t ctl_advance_focus(struct hiobject *root, int backward, int everything, int wrap)
{
    struct cwindow *w = ctl_window(root);
    if (!w) return errCouldntSetFocus;
    struct hiobject *current = ctl_focus_of(w);
    if (current && !ctl_contains(root, current)) current = NULL;
    if (current) {
        int16_t was = w->focus_part;
        int16_t answer = ask_focus(current, backward ? kControlFocusPrevPart : kControlFocusNextPart, everything);
        if (answer != kControlFocusNoPart && answer != was) {
            w->focus_part = answer;
            ((struct cview *)current->family)->focus_part = answer;
            focus_changed(current, was, answer);
            return noErr;
        }
        if (answer == kControlFocusNoPart && w->focus_view == current) {
            ask_focus(current, was, everything);
        }
    }
    struct hiobject *cur = current ? current : root;
    int wrapped = 0;
    for (int guard = 0; guard < 100000; ++guard) {
        struct hiobject *next = step(root, cur, backward);
        if (!next) {
            if (!wrap || wrapped) {
                if (current && !wrap) drop_focus(w);
                return errCouldntSetFocus;
            }
            wrapped = 1;
            cur = root;
            continue;
        }
        if (next == current) return current ? noErr : errCouldntSetFocus;
        cur = next;
        if (!candidate(next)) continue;
        int16_t answer = ask_focus(next, backward ? kControlFocusPrevPart : kControlFocusNextPart, everything);
        if (answer == kControlFocusNoPart) continue;
        if (current && w->focus_view == current) {
            int16_t previous = w->focus_part;
            w->focus_view = NULL;
            ask_focus(current, kControlFocusNoPart, everything);
            struct cview *oc = ctl_view(current);
            if (oc) oc->focus_part = 0;
            focus_changed(current, previous, 0);
        }
        w->focus_view = next;
        w->focus_part = answer;
        ((struct cview *)next->family)->focus_part = answer;
        ((struct cview *)next->family)->last_part = answer;
        focus_changed(next, 0, answer);
        return noErr;
    }
    return errCouldntSetFocus;
}

int32_t ctl_data_fixed(struct ctl_data_req *r, void *value, int32_t length)
{
    r->actual = length;
    if (r->get) {
        if (!r->buffer) return noErr;
        if (r->size != length) return errDataSizeMismatch;
        memcpy(g2h(r->buffer), value, (size_t)length);
        return noErr;
    }
    if (r->size != length || !r->buffer) return errDataSizeMismatch;
    memcpy(value, g2h(r->buffer), (size_t)length);
    return noErr;
}

int32_t ctl_data_bytes(struct ctl_data_req *r, const void *bytes, int32_t length)
{
    r->actual = length;
    if (r->buffer && r->size > 0) memcpy(g2h(r->buffer), bytes, (size_t)(r->size < length ? r->size : length));
    return noErr;
}

int32_t ctl_data_bool(struct ctl_data_req *r, int *flag)
{
    uint8_t b = *flag != 0;
    int32_t status = ctl_data_fixed(r, &b, 1);
    if (!r->get && status == noErr) *flag = b != 0;
    return status;
}

int32_t ctl_data_u32(struct ctl_data_req *r, uint32_t *slot) { return ctl_data_fixed(r, slot, 4); }

int32_t ctl_data_s32(struct ctl_data_req *r, int32_t *slot) { return ctl_data_fixed(r, slot, 4); }

int32_t ctl_data_s16(struct ctl_data_req *r, int16_t *slot) { return ctl_data_fixed(r, slot, 2); }

int32_t ctl_data_cfstring(struct ctl_data_req *r, CFStringRef *slot, int copy_mutable)
{
    r->actual = 4;
    if (r->get) {
        if (!r->buffer) return noErr;
        if (r->size != 4) return errDataSizeMismatch;
        uint32_t ref = 0;
        if (*slot) {
            CFRetain(*slot);
            ref = s32_cf_to_guest(*slot);
        }
        gw32(r->buffer, ref);
        return noErr;
    }
    if (r->size != 4 || !r->buffer) return errDataSizeMismatch;
    CFTypeRef s = s32_cf_from_guest(gr32(r->buffer));
    if (s && CFGetTypeID(s) != CFStringGetTypeID()) return paramErr;
    CFStringRef copy = s ? (copy_mutable ? CFStringCreateCopy(NULL, s) : CFRetain(s)) : NULL;
    if (*slot) CFRelease(*slot);
    *slot = copy;
    return noErr;
}

void ctl_content_retain(const uint8_t c[10])
{
    int16_t type;
    memcpy(&type, c, 2);
    uint32_t ref;
    memcpy(&ref, c + 2, 4);
    if (!ref) return;
    if (type == kControlContentCGImageRef || type == kHIViewContentCGImageRef) {
        CFTypeRef o = s32_cf_from_guest(ref);
        if (o) CFRetain(o);
    } else if (type == kControlContentIconRef) {
        uint32_t fn = bridge_lookup("_AcquireIconRef");
        if (fn) cpu_call(fn, &ref, 1);
    }
}

void ctl_content_release(uint8_t c[10])
{
    int16_t type;
    memcpy(&type, c, 2);
    uint32_t ref;
    memcpy(&ref, c + 2, 4);
    if (!ref) return;
    if (type == kControlContentCGImageRef || type == kHIViewContentCGImageRef) {
        CFTypeRef o = s32_cf_from_guest(ref);
        if (o) CFRelease(o);
    } else if (type == kControlContentIconRef) {
        uint32_t fn = bridge_lookup("_ReleaseIconRef");
        if (fn) cpu_call(fn, &ref, 1);
    }
}

int32_t ctl_data_content(struct ctl_data_req *r, uint8_t content[10], int retain_on_get)
{
    if (r->get) {
        r->actual = r->size == 10 ? 10 : 6;
        if (!r->buffer) return noErr;
        if (r->size != 6 && r->size != 10) return errDataSizeMismatch;
        memcpy(g2h(r->buffer), content, (size_t)r->size);
        if (retain_on_get) ctl_content_retain(content);
        return noErr;
    }
    if (!r->buffer || (r->size != 6 && r->size != 10)) return errDataSizeMismatch;
    uint8_t fresh[10] = {0};
    memcpy(fresh, g2h(r->buffer), (size_t)r->size);
    ctl_content_retain(fresh);
    ctl_content_release(content);
    memcpy(content, fresh, 10);
    r->actual = r->size;
    return noErr;
}

int16_t ctl_size_of(struct hiobject *v)
{
    struct cview *cv = ctl_view(v);
    if (!cv) return kControlSizeNormal;
    int16_t size = kControlSizeNormal;
    for (int k = 0; k < cv->nproperties; ++k) {
        if (cv->properties[k].creator == 0x53333269 && cv->properties[k].tag == 'size') memcpy(&size, cv->properties[k].bytes, 2);
    }
    return size;
}

static void set_size_tag(struct cview *cv, int16_t size)
{
    for (int k = 0; k < cv->nproperties; ++k) {
        if (cv->properties[k].creator == 0x53333269 && cv->properties[k].tag == 'size') {
            memcpy(cv->properties[k].bytes, &size, 2);
            return;
        }
    }
    cv->properties = realloc(cv->properties, (size_t)(cv->nproperties + 1) * sizeof(*cv->properties));
    struct property *p = &cv->properties[cv->nproperties++];
    p->creator = 0x53333269;
    p->tag = 'size';
    p->size = 2;
    p->attributes = 0x80000000u;
    p->bytes = malloc(2);
    memcpy(p->bytes, &size, 2);
}

void ctl_set_size(struct hiobject *v, int16_t size)
{
    struct cview *cv = ctl_view(v);
    if (cv) set_size_tag(cv, size);
}

static int size_allowed(int sizes, int16_t size)
{
    switch ((uint16_t)size) {
    case kControlSizeNormal: return (sizes & SIZE_NORMAL) != 0;
    case kControlSizeSmall: return (sizes & SIZE_SMALL) != 0;
    case kControlSizeLarge: return (sizes & SIZE_LARGE) != 0;
    case kControlSizeMini: return (sizes & SIZE_MINI) != 0;
    case kControlSizeAuto: return (sizes & SIZE_AUTO) != 0;
    default: return 0;
    }
}

static int32_t common_data(struct hiobject *v, struct ctl_data_req *r)
{
    struct cview *cv = ctl_view(v);
    switch (r->tag) {
    case kControlKindTag: {
        if (!r->get) return errDataNotSupported;
        uint32_t kind[2] = {cv->kind_signature, cv->kind_code};
        return ctl_data_fixed(r, kind, 8);
    }
    case kControlFontStyleTag:
        if (!cv->kind || !cv->kind->has_text) return errDataNotSupported;
        if (r->get) return ctl_data_fixed(r, cv->font_style, 24);
        if (r->size != 24 || !r->buffer) return errDataSizeMismatch;
        r->actual = 24;
        memcpy(cv->font_style, g2h(r->buffer), 24);
        ctl_changed(v, 0);
        return noErr;
    case kControlSizeTag: {
        if (!cv->kind || !cv->kind->sizes) return errDataNotSupported;
        int16_t size = ctl_size_of(v);
        int32_t status = ctl_data_s16(r, &size);
        if (!r->get && status == noErr) {
            if (!size_allowed(cv->kind->sizes, size)) return errDataNotSupported;
            set_size_tag(cv, size);
            ctl_changed(v, 0);
        }
        return status;
    }
    case kControlThemeTextFontTag: {
        if (!cv->kind || !cv->kind->has_text) return errDataNotSupported;
        r->actual = 4;
        if (r->get) {
            if (!r->buffer) return noErr;
            if (r->size != 4) return errDataSizeMismatch;
            CFTypeRef font = cv->text_font ? s32_cf_from_guest(cv->text_font) : NULL;
            if (font) CFRetain(font);
            gw32(r->buffer, cv->text_font);
            return noErr;
        }
        if (r->size != 4 || !r->buffer) return errDataSizeMismatch;
        uint32_t ref = gr32(r->buffer);
        CFTypeRef font = ref ? s32_cf_from_guest(ref) : NULL;
        if (font) CFRetain(font);
        CFTypeRef old = cv->text_font ? s32_cf_from_guest(cv->text_font) : NULL;
        if (old) CFRelease(old);
        cv->text_font = font ? ref : 0;
        ctl_changed(v, 0);
        return noErr;
    }
    case kControlThemeTextHorizontalFlushTag:
    case kControlThemeTextVerticalFlushTag:
    case kControlThemeTextTruncationTag: {
        if (!cv->kind || !cv->kind->has_text) return errDataNotSupported;
        int16_t *slot = r->tag == kControlThemeTextHorizontalFlushTag ? &cv->text_hflush
                      : r->tag == kControlThemeTextVerticalFlushTag ? &cv->text_vflush
                                                                     : &cv->text_truncation;
        uint32_t value = (uint32_t)(int32_t)*slot;
        int32_t status = ctl_data_u32(r, &value);
        if (!r->get && status == noErr) {
            *slot = (int16_t)value;
            ctl_changed(v, 0);
        }
        return status;
    }
    case kControlThemeTextInfoTag: {
        if (!cv->kind || !cv->kind->has_text || !r->get) return errDataNotSupported;
        uint8_t info[36];
        memset(info, 0, sizeof(info));
        uint32_t version = 1, state = ctl_theme_state(v);
        uint16_t font = cv->text_font ? kThemeSpecifiedFont : kThemeSystemFont;
        uint32_t h = (uint32_t)(int32_t)cv->text_hflush, vv = (uint32_t)(int32_t)cv->text_vflush;
        uint32_t trunc = cv->text_truncation < 0 ? kHIThemeTextTruncationNone : (uint32_t)cv->text_truncation;
        memcpy(info, &version, 4);
        memcpy(info + 4, &state, 4);
        memcpy(info + 8, &font, 2);
        memcpy(info + 10, &h, 4);
        memcpy(info + 14, &vv, 4);
        memcpy(info + 22, &trunc, 4);
        memcpy(info + 32, &cv->text_font, 4);
        return ctl_data_fixed(r, info, 36);
    }
    default:
        return errDataNotSupported;
    }
}

static int32_t user_pane_data(struct hiobject *v, struct ctl_data_req *r)
{
    static const uint32_t tags[] = {kControlUserPaneDrawProcTag,     kControlUserPaneHitTestProcTag,
                                    kControlUserPaneTrackingProcTag, kControlUserPaneIdleProcTag,
                                    kControlUserPaneKeyDownProcTag,  kControlUserPaneActivateProcTag,
                                    kControlUserPaneFocusProcTag,    kControlUserPaneBackgroundProcTag,
                                    kControlUserItemDrawProcTag};
    struct cview *cv = ctl_view(v);
    for (int k = 0; k < 9; ++k) {
        if (r->tag != tags[k]) continue;
        int32_t status = ctl_data_u32(r, &cv->user_procs[k]);
        if (!r->get && k == UP_BACKGROUND) {
            if (cv->user_procs[k]) cv->features |= F_SPECIAL_BG;
            else cv->features &= ~F_SPECIAL_BG;
        }
        return status;
    }
    return eventNotHandledErr;
}

static int32_t data_answer(struct hiobject *v, uint32_t event, int get)
{
    struct cview *cv = ctl_view(v);
    struct ctl_data_req r;
    memset(&r, 0, sizeof(r));
    r.get = get;
    r.part = get_part(event, 0);
    carbon_event_get_param(event, kEventParamControlDataTag, typeEnumeration, 4, &r.tag);
    carbon_event_get_param(event, kEventParamControlDataBuffer, typePtr, 4, &r.buffer);
    carbon_event_get_param(event, kEventParamControlDataBufferSize, typeByteCount, 4, &r.size);
    int32_t status = eventNotHandledErr;
    if (cv->def_proc) {
        if (ctl_cdef_takes(v, F_DATA)) {
            uint32_t rec = gcalloc(1, 16);
            gw32(rec, r.tag);
            gw32(rec + 4, (uint32_t)(int32_t)r.part);
            gw32(rec + 8, (uint32_t)r.size);
            gw32(rec + 12, r.buffer);
            status = ctl_cdef(v, get ? MSG_GET_DATA : MSG_SET_DATA, (int32_t)rec);
            r.actual = (int32_t)gr32(rec + 8);
            gfree(rec);
            if (status == errDataNotSupported) status = eventNotHandledErr;
        }
    } else {
        if (is_user_pane(v)) status = user_pane_data(v, &r);
        if (status == eventNotHandledErr && cv->kind && cv->kind->data) status = cv->kind->data(v, &r);
    }
    if (status == eventNotHandledErr) status = common_data(v, &r);
    if (status == noErr && get) carbon_event_set_param(event, kEventParamControlDataBufferSize, typeByteCount, 4, &r.actual);
    return status;
}

int32_t ctl_get_data(struct hiobject *v, int16_t part, uint32_t tag, uint32_t buffer, int32_t size, int32_t *actual)
{
    if (!ctl_view(v)) return errUnknownControl;
    uint32_t event = ctl_event(kEventControlGetData, v);
    set_part(event, part);
    carbon_event_set_param(event, kEventParamControlDataTag, typeEnumeration, 4, &tag);
    carbon_event_set_param(event, kEventParamControlDataBuffer, typePtr, 4, &buffer);
    carbon_event_set_param(event, kEventParamControlDataBufferSize, typeByteCount, 4, &size);
    int32_t status = ctl_send(event, v);
    if (status == eventNotHandledErr) status = errDataNotSupported;
    int32_t got = size;
    carbon_event_get_param(event, kEventParamControlDataBufferSize, typeByteCount, 4, &got);
    if (actual) *actual = got;
    carbon_event_release(event);
    return status;
}

int32_t ctl_set_data(struct hiobject *v, int16_t part, uint32_t tag, uint32_t buffer, int32_t size)
{
    if (!ctl_view(v)) return errUnknownControl;
    uint32_t event = ctl_event(kEventControlSetData, v);
    set_part(event, part);
    carbon_event_set_param(event, kEventParamControlDataTag, typeEnumeration, 4, &tag);
    carbon_event_set_param(event, kEventParamControlDataBuffer, typePtr, 4, &buffer);
    carbon_event_set_param(event, kEventParamControlDataBufferSize, typeByteCount, 4, &size);
    int32_t status = ctl_send(event, v);
    carbon_event_release(event);
    return status == eventNotHandledErr ? errDataNotSupported : status;
}

static int16_t user_pane_hit(struct hiobject *v, uint32_t event)
{
    CGPoint p;
    if (!event_point(event, kEventParamMouseLocation, &p)) return 0;
    uint32_t r = 0;
    uint32_t args[2] = {v->ref, point_slot(p)};
    call_user_pane(v, UP_HIT, args, 2, &r);
    return (int16_t)r;
}

static int is_backdrop(struct hiobject *v)
{
    struct cview *cv = ctl_view(v);
    return cv && cv->role == ROLE_VIEW && cv->visible && cv->kind && cv->kind->draw && !cv->def_proc && !is_user_pane(v) &&
           (cv->kind->features & F_SPECIAL_BG);
}

static int overlap(struct hiobject *a, struct hiobject *b)
{
    struct qrgn *ra = wm_rgn_new(), *rb = wm_rgn_new();
    int hit = ctl_region(a, kControlStructureMetaPart, ra) == noErr && ctl_region(b, kControlStructureMetaPart, rb) == noErr;
    if (hit) {
        wm_rgn_sect(ra, rb);
        hit = !wm_rgn_empty(ra);
    }
    wm_rgn_free(ra);
    wm_rgn_free(rb);
    return hit;
}

enum { BACKDROPS = 16 };

/* The group boxes, tab panes and the like that show behind a view, back to front, up to the parent that gave the background. */
static int backdrops(struct hiobject *v, struct hiobject *target, struct hiobject *from, struct hiobject *out[BACKDROPS])
{
    struct cview *cv = v == from ? NULL : ctl_view(v);
    struct hiobject *parent = cv ? cv->superview : NULL;
    struct cview *pv = parent ? ctl_view(parent) : NULL;
    if (!pv) return 0;
    int n = backdrops(parent, target, from, out);
    if (parent != from && is_backdrop(parent) && n < BACKDROPS) out[n++] = parent;
    for (int k = 0; k < pv->nsubviews && pv->subviews[k] != v && n < BACKDROPS; ++k)
        if (is_backdrop(pv->subviews[k]) && overlap(pv->subviews[k], target)) out[n++] = pv->subviews[k];
    return n;
}

static void draw_backdrops(CGContextRef cg, struct hiobject *const list[], int n)
{
    for (int k = 0; k < n; ++k) {
        CGPoint o = ctl_local_to_event(list[k], CGPointZero);
        CGContextSaveGState(cg);
        CGContextTranslateCTM(cg, o.x, o.y);
        ctl_view(list[k])->kind->draw(list[k], cg, 0);
        CGContextRestoreGState(cg);
    }
}

static struct hiobject *special_parent(struct hiobject *v)
{
    for (struct hiobject *k = ctl_view(v)->superview; k; k = ((struct cview *)k->family)->superview) {
        struct cview *kc = ctl_view(k);
        if (!kc) break;
        if (kc->features & F_SPECIAL_BG) return k;
    }
    return NULL;
}

static int given_background(struct hiobject *v, uint32_t port, int16_t depth, int color, struct hiobject **from);
static void default_background(struct hiobject *v, uint32_t port, struct hiobject *from);

static int32_t kind_draw_default(struct hiobject *v, uint32_t event)
{
    struct cview *cv = ctl_view(v);
    int16_t part = get_part(event, 0);
    if (cv->def_proc) {
        ctl_cdef(v, MSG_DRAW, (int32_t)(uint16_t)part);
        return noErr;
    }
    if (is_user_pane(v)) {
        uint32_t args[2] = {v->ref, (uint32_t)(int32_t)part};
        call_user_pane(v, UP_DRAW, args, 2, NULL);
        return noErr;
    }
    if (!cv->kind || !cv->kind->draw) return noErr;
    uint32_t ctx = 0;
    if (carbon_event_get_param(event, kEventParamCGContextRef, typeCGContextRef, 4, &ctx) && ctx) {
        CGContextRef cg = (CGContextRef)s32_cf_from_guest(ctx);
        if (cg) {
            CGContextSaveGState(cg);
            cv->kind->draw(v, cg, part);
            CGContextRestoreGState(cg);
        }
        return noErr;
    }
    uint32_t port = 0;
    carbon_event_get_param(event, kEventParamGrafPort, typeGrafPtr, 4, &port);
    if (!port) port = ctl_current_port();
    struct qrgn *structure = wm_rgn_new();
    ctl_region(v, kControlStructureMetaPart, structure);
    struct qrgn *clip = wm_rgn_new();
    ctl_port_visible(port, clip);
    wm_rgn_sect(clip, structure);
    if (wm_rgn_empty(clip)) {
        wm_rgn_free(clip);
        wm_rgn_free(structure);
        return noErr;
    }
    struct hiobject *bg = special_parent(v), *from = NULL, *behind[BACKDROPS];
    struct cwindow *w = ctl_window(v);
    struct qrgn *erase = wm_rgn_new();
    int nbehind = 0;
    if (!(cv->features & F_DOES_NOT_DRAW)) {
        int foreign = !w || port != w->port;
        struct ctl_port_state *saved = cv->color_proc || bg || foreign ? ctl_port_save(port) : NULL;
        int given = given_background(v, port, 32, 1, &from);
        if (from == v || (!given && (cv->color_proc || (bg && !is_backdrop(bg)) || foreign))) {
            if (!given) default_background(v, port, NULL);
            ctl_erase_region(port, structure);
        } else {
            wm_rgn_copy(erase, clip);
            CGRect areas[2];
            if (cv->kind->areas && cv->kind->areas(v, areas)) {
                struct qrgn *look = wm_rgn_new(), *one = wm_rgn_new();
                for (int k = 0; k < 2; ++k) {
                    CGPoint o = ctl_local_to_event(v, areas[k].origin);
                    int16_t q[4];
                    ctl_rect_to_qd(CGRectMake(o.x, o.y, areas[k].size.width, areas[k].size.height), q);
                    wm_rgn_rect(one, q);
                    wm_rgn_union(look, one);
                }
                wm_rgn_sect(erase, look);
                wm_rgn_free(look);
                wm_rgn_free(one);
            }
            if (given) ctl_erase_region(port, erase);
            else carbon_window_erase_local(w, erase);
            nbehind = backdrops(v, v, from, behind);
        }
        if (saved) ctl_port_restore(saved, port);
        ctl_port_state_free(saved);
    }
    struct ctl_cg cgs;
    CGContextRef cg = nbehind ? ctl_cg_begin(&cgs, port, erase, 1) : NULL;
    if (cg) {
        draw_backdrops(cg, behind, nbehind);
        ctl_cg_end(&cgs);
    }
    wm_rgn_free(erase);
    cg = ctl_cg_begin(&cgs, port, clip, 1);
    if (cg) {
        CGPoint o = ctl_local_to_event(v, CGPointZero);
        CGContextTranslateCTM(cg, o.x, o.y);
        cv->kind->draw(v, cg, part);
        ctl_cg_end(&cgs);
    }
    wm_rgn_free(clip);
    wm_rgn_free(structure);
    return noErr;
}

static int32_t cdef_definition(struct hiobject *v, uint32_t event, uint32_t kind)
{
    struct cview *cv = ctl_view(v);
    switch (kind) {
    case kEventControlHitTest: {
        CGPoint p;
        if (!event_point(event, kEventParamMouseLocation, &p)) return eventNotHandledErr;
        set_part(event, (int16_t)ctl_cdef(v, MSG_TEST, (int32_t)point_slot(p)));
        return noErr;
    }
    case kEventControlGetPartRegion: {
        int16_t part = get_part(event, 0);
        uint32_t rgn = 0;
        carbon_event_get_param(event, kEventParamControlRegion, typeQDRgnHandle, 4, &rgn);
        int32_t status = cdef_region(v, part, rgn);
        return status;
    }
    case kEventControlTrack: {
        if (!ctl_cdef_takes(v, F_TRACKING)) return eventNotHandledErr;
        CGPoint p = CGPointZero;
        event_point(event, kEventParamMouseLocation, &p);
        uint32_t modifiers = 0, action = 0;
        carbon_event_get_param(event, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
        carbon_event_get_param(event, kEventParamControlAction, typeControlActionUPP, 4, &action);
        uint32_t rec = gcalloc(1, 10);
        put_point(rec, p);
        gw16(rec + 4, (uint16_t)modifiers);
        gw32(rec + 6, action);
        int16_t part = (int16_t)ctl_cdef(v, MSG_HANDLE_TRACKING, (int32_t)rec);
        gfree(rec);
        set_part(event, part);
        return noErr;
    }
    case kEventControlGetIndicatorDragConstraint: {
        uint8_t rec[18];
        if (!carbon_event_get_param(event, kEventParamControlIndicatorDragConstraint, typeIndicatorDragConstraint, 18, rec))
            return eventNotHandledErr;
        uint32_t g = gmemdup(rec, 18);
        ctl_cdef(v, MSG_THUMB, (int32_t)g);
        memcpy(rec, g2h(g), 18);
        gfree(g);
        carbon_event_set_param(event, kEventParamControlIndicatorDragConstraint, typeIndicatorDragConstraint, 18, rec);
        return noErr;
    }
    case kEventControlArbitraryMessage: {
        int16_t message = 0;
        uint32_t param = 0;
        carbon_event_get_param(event, kEventParamControlMessage, typeSInt16, 2, &message);
        carbon_event_get_param(event, kEventParamControlParam, typeRefCon, 4, &param);
        int32_t result = ctl_cdef(v, message, (int32_t)param);
        carbon_event_set_param(event, kEventParamControlResult, typeSInt32, 4, &result);
        return noErr;
    }
    case kEventControlGetOptimalBounds: {
        if (!ctl_cdef_takes(v, F_CALC_BEST)) return eventNotHandledErr;
        uint32_t rec = gcalloc(1, 6);
        int16_t baseline = (int16_t)ctl_cdef(v, MSG_CALC_BEST_RECT, (int32_t)rec);
        int16_t height = (int16_t)gr16(rec), width = (int16_t)gr16(rec + 2);
        gfree(rec);
        int16_t q[4];
        ctl_rect_to_qd(cv->frame, q);
        q[2] = (int16_t)(q[0] + height);
        q[3] = (int16_t)(q[1] + width);
        carbon_event_set_param(event, kEventParamControlOptimalBounds, typeQDRectangle, 8, q);
        carbon_event_set_param(event, kEventParamControlOptimalBaselineOffset, typeSInt16, 2, &baseline);
        return noErr;
    }
    case kEventControlActivate:
    case kEventControlDeactivate:
        if (ctl_cdef_takes(v, F_ACTIVATE)) ctl_cdef(v, MSG_ACTIVATE, kind == kEventControlActivate);
        return eventNotHandledErr;
    case kEventControlAddedSubControl:
    case kEventControlRemovingSubControl: {
        uint32_t sub = 0;
        carbon_event_get_param(event, kEventParamControlSubControl, typeControlRef, 4, &sub);
        if (ctl_cdef_takes(v, F_EMBED))
            ctl_cdef(v, kind == kEventControlAddedSubControl ? MSG_SUB_CONTROL_ADDED : MSG_SUB_CONTROL_REMOVED, (int32_t)sub);
        return eventNotHandledErr;
    }
    case kEventControlSetCursor: {
        if (!ctl_cdef_takes(v, F_SET_CURSOR)) return eventNotHandledErr;
        CGPoint p = CGPointZero;
        event_point(event, kEventParamMouseLocation, &p);
        uint32_t modifiers = 0;
        carbon_event_get_param(event, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
        uint32_t rec = gcalloc(1, 8);
        put_point(rec, p);
        gw16(rec + 4, (uint16_t)modifiers);
        ctl_cdef(v, MSG_SET_CURSOR, (int32_t)rec);
        int set = gr8(rec + 6);
        gfree(rec);
        return set ? noErr : eventNotHandledErr;
    }
    case kEventControlContextualMenuClick: {
        if (!ctl_cdef_takes(v, F_CONTEXT_MENU)) return eventNotHandledErr;
        CGPoint p = CGPointZero;
        event_point(event, kEventParamMouseLocation, &p);
        uint32_t rec = gcalloc(1, 6);
        put_point(rec, p);
        ctl_cdef(v, MSG_CONTEXTUAL_MENU_CLICK, (int32_t)rec);
        int shown = gr8(rec + 4);
        gfree(rec);
        return shown ? noErr : eventNotHandledErr;
    }
    case kEventControlGetClickActivation: {
        if (!ctl_cdef_takes(v, F_CLICK_ACTIVATION)) return eventNotHandledErr;
        CGPoint p = CGPointZero;
        event_point(event, kEventParamMouseLocation, &p);
        uint32_t modifiers = 0;
        carbon_event_get_param(event, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
        uint32_t rec = gcalloc(1, 10);
        put_point(rec, p);
        gw16(rec + 4, (uint16_t)modifiers);
        gw32(rec + 6, kActivateAndIgnoreClick);
        ctl_cdef(v, MSG_GET_CLICK_ACTIVATION, (int32_t)rec);
        uint32_t result = gr32(rec + 6);
        gfree(rec);
        carbon_event_set_param(event, kEventParamClickActivation, typeClickActivationResult, 4, &result);
        return noErr;
    }
    case kEventControlApplyBackground:
    case kEventControlApplyTextColor: {
        if (!ctl_cdef_takes(v, F_SPECIAL_BG)) return eventNotHandledErr;
        int16_t depth = 32;
        uint8_t color = 1;
        carbon_event_get_param(event, kEventParamControlDrawDepth, typeSInt16, 2, &depth);
        carbon_event_get_param(event, kEventParamControlDrawInColor, typeBoolean, 1, &color);
        uint32_t rec = gcalloc(1, 4);
        gw16(rec, (uint16_t)depth);
        gw8(rec + 2, color);
        gw8(rec + 3, (uint8_t)ctl_eff_active(v));
        int32_t status = ctl_cdef(v, kind == kEventControlApplyBackground ? MSG_SET_UP_BACKGROUND : MSG_APPLY_TEXT_COLOR,
                                  (int32_t)rec);
        gfree(rec);
        return status == noErr ? noErr : eventNotHandledErr;
    }
    case kEventControlDragEnter:
    case kEventControlDragWithin:
    case kEventControlDragLeave:
    case kEventControlDragReceive: {
        if (!ctl_cdef_takes(v, F_DRAG_DROP)) return eventNotHandledErr;
        uint32_t drag = 0;
        carbon_event_get_param(event, kEventParamDragRef, typeDragRef, 4, &drag);
        int16_t message = kind == kEventControlDragEnter    ? MSG_DRAG_ENTER
                        : kind == kEventControlDragWithin  ? MSG_DRAG_WITHIN
                        : kind == kEventControlDragLeave   ? MSG_DRAG_LEAVE
                                                           : MSG_DRAG_RECEIVE;
        int32_t result = ctl_cdef(v, message, (int32_t)drag);
        if (kind == kEventControlDragEnter) {
            uint8_t likes = result != 0;
            carbon_event_set_param(event, kEventParamControlWouldAcceptDrop, typeBoolean, 1, &likes);
            return noErr;
        }
        return kind == kEventControlDragReceive ? result : noErr;
    }
    default:
        return eventNotHandledErr;
    }
}

static int32_t default_definition(struct hiobject *v, uint32_t event, uint32_t kind)
{
    struct cview *cv = ctl_view(v);
    switch (kind) {
    case kEventControlInitialize: {
        uint32_t features = cv->features | kControlSupportsDataAccess | kControlSupportsGetRegion;
        carbon_event_set_param(event, kEventParamControlFeatures, typeUInt32, 4, &features);
        return noErr;
    }
    case kEventControlDispose:
        return noErr;
    case kEventControlDraw:
        return kind_draw_default(v, event);
    case kEventControlHitTest: {
        int16_t part = 0;
        if (is_user_pane(v)) {
            part = user_pane_hit(v, event);
        } else if (cv->kind && cv->kind->hit) {
            CGPoint p;
            if (event_point(event, kEventParamMouseLocation, &p)) part = cv->kind->hit(v, ctl_event_to_local(v, p));
        }
        set_part(event, part);
        return noErr;
    }
    case kEventControlGetPartRegion: {
        int16_t part = get_part(event, 0);
        uint32_t rgn = 0;
        carbon_event_get_param(event, kEventParamControlRegion, typeQDRgnHandle, 4, &rgn);
        struct qrgn *r = wm_rgn_new();
        int32_t status = region_default(v, part, r);
        if (status == noErr) wm_rgn_write(rgn, r);
        wm_rgn_free(r);
        return status;
    }
    case kEventControlGetPartBounds: {
        int16_t part = get_part(event, 0);
        struct qrgn *r = wm_rgn_new();
        int32_t status = ctl_region(v, part, r);
        if (status == noErr) {
            int16_t q[4];
            wm_rgn_bounds(r, q);
            carbon_event_set_param(event, kEventParamControlPartBounds, typeQDRectangle, 8, q);
        }
        wm_rgn_free(r);
        return status;
    }
    case kEventControlSimulateHit: {
        int16_t part = get_part(event, 0);
        struct cwindow *w = ctl_window(v);
        ctl_hilite(v, part);
        if (w && carbon_window_is_compositing(w)) ctl_render(w, v);
        carbon_present_dirty();
        sleep_seconds(1.0 / 30);
        if (ctl_view(v)) ctl_hilite(v, 0);
        return noErr;
    }
    case kEventControlSetFocusPart:
        return focus_answer(v, event);
    case kEventControlGetFocusPart:
        set_part(event, cv->last_part);
        return noErr;
    case kEventControlClick:
        return default_click(v, event);
    case kEventControlTrack: {
        CGPoint p = CGPointZero;
        event_point(event, kEventParamMouseLocation, &p);
        uint32_t modifiers = 0, action = 0;
        carbon_event_get_param(event, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
        carbon_event_get_param(event, kEventParamControlAction, typeControlActionUPP, 4, &action);
        int16_t part;
        if (is_user_pane(v) && cv->user_procs[UP_TRACK]) {
            uint32_t r = 0;
            uint32_t args[3] = {v->ref, point_slot(p), action};
            call_user_pane(v, UP_TRACK, args, 3, &r);
            part = (int16_t)r;
        } else {
            part = ctl_standard_track(v, p, modifiers, action);
        }
        set_part(event, part);
        return noErr;
    }
    case kEventControlGetAutoToggleValue: {
        int32_t value = cv->value == 1 ? 0 : 1;
        carbon_event_set_param(event, kEventParamControlValue, typeSInt32, 4, &value);
        return noErr;
    }
    case kEventControlGetNextFocusCandidate: {
        uint32_t from = 0;
        carbon_event_get_param(event, kEventParamStartControl, typeControlRef, 4, &from);
        int16_t direction = get_part(event, kControlFocusNextPart);
        struct hiobject *next = default_candidate(v, from ? ctl_live(from) : NULL, direction == kControlFocusPrevPart);
        uint32_t ref = next ? next->ref : 0;
        carbon_event_set_param(event, kEventParamNextControl, typeControlRef, 4, &ref);
        return next ? noErr : eventNotHandledErr;
    }
    case kEventControlInvalidateForSizeChange:
        ctl_mark(v, NULL, 1);
        return noErr;
    case kEventControlGetData:
    case kEventControlSetData:
        return data_answer(v, event, kind == kEventControlGetData);
    case kEventControlGetFrameMetrics: {
        float metrics[4] = {0, 0, 0, 0};
        carbon_event_set_param(event, kEventParamControlFrameMetrics, typeControlFrameMetrics, 16, metrics);
        return noErr;
    }
    case kEventControlArbitraryMessage: {
        int32_t result = 0;
        carbon_event_set_param(event, kEventParamControlResult, typeSInt32, 4, &result);
        return noErr;
    }
    case kEventControlActivate:
    case kEventControlDeactivate:
        if (is_user_pane(v) && cv->user_procs[UP_ACTIVATE]) {
            uint32_t args[2] = {v->ref, kind == kEventControlActivate};
            call_user_pane(v, UP_ACTIVATE, args, 2, NULL);
        }
        return eventNotHandledErr;
    case kEventControlApplyBackground:
        if (is_user_pane(v) && cv->user_procs[UP_BACKGROUND]) {
            int16_t depth = 32;
            uint8_t color = 1;
            carbon_event_get_param(event, kEventParamControlDrawDepth, typeSInt16, 2, &depth);
            carbon_event_get_param(event, kEventParamControlDrawInColor, typeBoolean, 1, &color);
            uint32_t rec = gcalloc(1, 4);
            gw16(rec, (uint16_t)depth);
            gw8(rec + 2, color);
            uint32_t args[2] = {v->ref, rec};
            call_user_pane(v, UP_BACKGROUND, args, 2, NULL);
            gfree(rec);
            return noErr;
        }
        return eventNotHandledErr;
    default:
        return eventNotHandledErr;
    }
}

static int32_t view_definition(struct hiobject *v, uint32_t event, uint32_t kind)
{
    struct cview *cv = ctl_view(v);
    int32_t status = eventNotHandledErr;
    if (cv->def_proc) {
        if (kind == kEventControlDraw) return kind_draw_default(v, event);
        if (kind == kEventControlGetData || kind == kEventControlSetData) return data_answer(v, event, kind == kEventControlGetData);
        if (kind == kEventControlSetFocusPart) return focus_answer(v, event);
        status = cdef_definition(v, event, kind);
        if (status != eventNotHandledErr) return status;
        if (kind == kEventControlHitTest || kind == kEventControlActivate || kind == kEventControlDeactivate ||
            kind == kEventControlAddedSubControl || kind == kEventControlRemovingSubControl)
            return status;
    } else if (cv->kind && cv->kind->handle) {
        status = cv->kind->handle(v, event, kind);
        if (status != eventNotHandledErr) return status;
    }
    return default_definition(v, event, kind);
}

static int is_definition_kind(uint32_t kind)
{
    switch (kind) {
    case kEventControlHit:
    case kEventControlValueFieldChanged:
    case kEventControlTitleChanged:
    case kEventControlHiliteChanged:
    case kEventControlVisibilityChanged:
    case kEventControlEnabledStateChanged:
    case kEventControlBoundsChanged:
    case kEventControlOwningWindowChanged:
    case kEventControlLayoutInfoChanged:
    case kEventControlOptimalBoundsChanged:
    case kEventControlFocusPartChanged:
    case kEventControlTrackingAreaEntered:
    case kEventControlTrackingAreaExited:
        return 0;
    default:
        return 1;
    }
}

int32_t ctl_view_builtin(uint32_t target, uint32_t event, void *data)
{
    (void)target;
    struct hiobject *o = data;
    struct cview *cv = o && !o->destroyed ? o->family : NULL;
    if (!cv) return eventNotHandledErr;
    uint32_t cls = carbon_event_class(event), kind = carbon_event_kind(event);
    if (cls == kEventClassHIObject) return hiobject_default_handler(o, event);
    if (cls == kEventClassControl) {
        uint32_t subject = 0;
        carbon_event_get_param(event, kEventParamDirectObject, typeControlRef, 4, &subject);
        if (subject && subject != o->ref) return eventNotHandledErr;
        if (cv->dying && kind != kEventControlDispose) return eventNotHandledErr;
        if (!is_definition_kind(kind)) {
            if (cv->kind && cv->kind->handle && !cv->def_proc) return cv->kind->handle(o, event, kind);
            return eventNotHandledErr;
        }
        if (kind == kEventControlActivate || kind == kEventControlDeactivate || kind == kEventControlAddedSubControl ||
            kind == kEventControlRemovingSubControl) {
            view_definition(o, event, kind);
            return eventNotHandledErr;
        }
        return view_definition(o, event, kind);
    }
    if (cv->kind && cv->kind->handle && !cv->def_proc && !cv->dying) return cv->kind->handle(o, event, kind);
    return eventNotHandledErr;
}

static int apply_backdrops(struct hiobject *v, uint32_t port, const uint16_t rgb[3], struct hiobject *from)
{
    struct hiobject *behind[BACKDROPS];
    int n = backdrops(v, v, from, behind), tw = 8, th = 8;
    CGPoint at = ctl_local_to_event(v, CGPointZero);
    CGSize size = ctl_view(v)->frame.size;
    if (!n || size.width <= 0 || size.height <= 0) return 0;
    while (tw < size.width && tw < 1024) tw <<= 1;
    while (th < size.height && th < 1024) th <<= 1;
    uint32_t pixels = 0, pp = ctl_tile_pixpat(tw, th, &pixels);
    if (!pp) return 0;
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGContextRef cg = CGBitmapContextCreate(g2h(pixels), (size_t)tw, (size_t)th, 8, (size_t)tw * 4, space,
                                            (CGBitmapInfo)kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Big);
    CGColorSpaceRelease(space);
    if (cg) {
        CGContextTranslateCTM(cg, 0, th);
        CGContextScaleCTM(cg, 1, -1);
        CGContextSetRGBFillColor(cg, rgb[0] / 65535.0, rgb[1] / 65535.0, rgb[2] / 65535.0, 1);
        CGContextFillRect(cg, CGRectMake(0, 0, tw, th));
        int16_t origin[2];
        ctl_port_pattern_origin(port, origin);
        int left = (int)lround(at.x), top = (int)lround(at.y);
        int sx = ((left + origin[0]) % tw + tw) % tw, sy = ((top + origin[1]) % th + th) % th;
        for (int dy = 0; dy < 2; ++dy)
            for (int dx = 0; dx < 2; ++dx) {
                CGContextSaveGState(cg);
                CGContextClipToRect(cg, CGRectMake(sx - dx * tw, sy - dy * th, tw, th));
                CGContextTranslateCTM(cg, sx - dx * tw - left, sy - dy * th - top);
                draw_backdrops(cg, behind, n);
                CGContextRestoreGState(cg);
            }
        CGContextRelease(cg);
    }
    ctl_port_set_bk_pixpat(port, pp, rgb);
    return 1;
}

static int given_background(struct hiobject *v, uint32_t port, int16_t depth, int color, struct hiobject **from)
{
    uint32_t old = ctl_current_port(), proc = ctl_view(v)->color_proc;
    struct hiobject *k = NULL;
    *from = NULL;
    ctl_set_current_port(port);
    if (proc) {
        uint32_t args[4] = {v->ref, MSG_SET_UP_BACKGROUND, (uint32_t)(int32_t)depth, (uint32_t)(color != 0)};
        if ((int32_t)(uint32_t)cpu_call(proc, args, 4) == noErr) *from = v;
    }
    for (struct hiobject *sub = v; !*from && (k = special_parent(sub)); sub = k) {
        uint32_t event = ctl_event(kEventControlApplyBackground, k);
        carbon_event_set_param(event, kEventParamControlSubControl, typeControlRef, 4, &sub->ref);
        carbon_event_set_param(event, kEventParamControlDrawDepth, typeSInt16, 2, &depth);
        uint8_t c8 = color != 0;
        carbon_event_set_param(event, kEventParamControlDrawInColor, typeBoolean, 1, &c8);
        carbon_event_set_param(event, kEventParamGrafPort, typeGrafPtr, 4, &port);
        int32_t status = ctl_send(event, k);
        carbon_event_release(event);
        if (status == noErr) *from = k;
        else if (!is_backdrop(k)) break;
    }
    ctl_set_current_port(old);
    return *from != NULL;
}

static void default_background(struct hiobject *v, uint32_t port, struct hiobject *from)
{
    struct cwindow *w = ctl_window(v);
    struct hiobject *k = special_parent(v);
    uint16_t rgb[3];
    if (from) ctl_port_bk(port, rgb);
    else if (w) carbon_window_back_color(w, rgb);
    else if (!ctl_theme_brush_rgb(kThemeBrushDocumentWindowBackground, rgb)) rgb[0] = rgb[1] = rgb[2] = 0xFFFF;
    if ((!k || !is_backdrop(k) || !apply_backdrops(v, port, rgb, from)) && !from) ctl_port_set_bk(port, rgb);
}

void ctl_setup_background(struct hiobject *v, uint32_t port, int16_t depth, int color)
{
    struct hiobject *from;
    if (!ctl_view(v)) return;
    if (!given_background(v, port, depth, color, &from) || (from != v && from != special_parent(v))) default_background(v, port, from);
}

void ctl_setup_text_color(struct hiobject *v, uint32_t port, int16_t depth, int color)
{
    struct cview *cv = ctl_view(v);
    if (!cv) return;
    uint32_t old = ctl_current_port();
    ctl_set_current_port(port);
    if (cv->color_proc) {
        uint32_t args[4] = {v->ref, MSG_APPLY_TEXT_COLOR, (uint32_t)(int32_t)depth, (uint32_t)(color != 0)};
        if ((int32_t)(uint32_t)cpu_call(cv->color_proc, args, 4) == noErr) {
            ctl_set_current_port(old);
            return;
        }
    }
    for (struct hiobject *k = cv->superview; k; k = ((struct cview *)k->family)->superview) {
        struct cview *kc = ctl_view(k);
        if (!kc) break;
        if (!(kc->features & F_SPECIAL_BG)) continue;
        uint32_t event = ctl_event(kEventControlApplyTextColor, k);
        carbon_event_set_param(event, kEventParamControlSubControl, typeControlRef, 4, &v->ref);
        carbon_event_set_param(event, kEventParamControlDrawDepth, typeSInt16, 2, &depth);
        uint8_t c8 = color != 0;
        carbon_event_set_param(event, kEventParamControlDrawInColor, typeBoolean, 1, &c8);
        carbon_event_set_param(event, kEventParamGrafPort, typeGrafPtr, 4, &port);
        int32_t status = ctl_send(event, k);
        carbon_event_release(event);
        if (status == noErr) {
            ctl_set_current_port(old);
            return;
        }
        break;
    }
    uint16_t rgb[3] = {0, 0, 0};
    if (!ctl_eff_active(v) || !ctl_eff_enabled(v)) rgb[0] = rgb[1] = rgb[2] = 0x7FFF;
    ctl_port_set_fg(port, rgb);
    ctl_set_current_port(old);
}

CGColorRef ctl_text_color(struct hiobject *v)
{
    double g = ctl_eff_active(v) && ctl_eff_enabled(v) ? 0.0 : 0.5;
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGFloat c[4] = {g, g, g, 1};
    CGColorRef color = CGColorCreate(space, c);
    CGColorSpaceRelease(space);
    return color;
}
