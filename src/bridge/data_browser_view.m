#import "data_browser.h"
#include "icon_internal.h"

#include "../log.h"

#include <math.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

int32_t db_set_request(struct dbrowser *b, uint32_t id, uint32_t property, struct dbvalue *value);
int32_t db_set_target(struct dbrowser *b, uint32_t t);
void db_rows_invalidate(struct dbrowser *b);

enum { SELECTION_COLUMN = 1 << 16 };

static void fill(CGContextRef cg, CGRect r, double red, double green, double blue)
{
    CGContextSetRGBFillColor(cg, red, green, blue, 1);
    CGContextFillRect(cg, r);
}

static int active_and_focused(struct dbrowser *b) { return b->focused && ctl_window_active(b->v); }

static CFStringRef date_text(int64_t mac, uint32_t flags)
{
    CFAbsoluteTime at = (CFAbsoluteTime)(mac - 3061152000LL);
    CFLocaleRef locale = CFLocaleCopyCurrent();
    CFDateFormatterStyle ds = (flags & 0x400) ? kCFDateFormatterNoStyle : kCFDateFormatterShortStyle;
    CFDateFormatterStyle ts = (flags & 0x200) ? kCFDateFormatterNoStyle
                              : (flags & 0x800) ? kCFDateFormatterMediumStyle
                                                : kCFDateFormatterShortStyle;
    CFDateFormatterRef f = CFDateFormatterCreate(NULL, locale, ds, ts);
    if (flags & 0x100) {
        CFStringRef key = CFSTR("doesRelativeDateFormatting");
        CFDateFormatterSetProperty(f, key, kCFBooleanTrue);
    }
    CFStringRef s = CFDateFormatterCreateStringWithAbsoluteTime(NULL, f, at);
    CFRelease(f);
    CFRelease(locale);
    return s;
}

static void plot_icon(CGContextRef cg, CGRect r, uint32_t icon, uint32_t transform)
{
    if (icon) icon_content_draw(cg, r, kControlContentIconRef, icon, 0, (int16_t)transform, 1);
}

static void draw_track(CGContextRef cg, CGRect r, ThemeTrackKind kind, int32_t min, int32_t max, int32_t value, int horizontal,
                       int active)
{
    HIThemeTrackDrawInfo info;
    memset(&info, 0, sizeof(info));
    info.version = 0;
    info.kind = kind;
    info.bounds = r;
    info.min = min;
    info.max = max > min ? max : min + 1;
    info.value = value;
    info.attributes = horizontal ? kThemeTrackHorizontal : 0;
    info.enableState = active ? kThemeTrackActive : kThemeTrackInactive;
    if (kind == kThemeMediumScrollBar) info.trackInfo.scrollbar.viewsize = (int32_t)(horizontal ? r.size.width : r.size.height);
    HIThemeDrawTrack(&info, NULL, cg, kHIThemeOrientationNormal);
}

static void custom_draw(struct dbrowser *b, CGContextRef cg, struct dbitem *it, uint32_t property, CGRect content)
{
    struct cwindow *w = ctl_window(b->v);
    int32_t status = eventNotHandledErr;
    uint32_t id = it->id, state = db_item_state(b, it), ref = b->v->ref;
    if (w && carbon_window_is_compositing(w)) {
        uint32_t ev = carbon_event_create('hidb', 1, nil);
        float bounds[4] = {(float)content.origin.x, (float)content.origin.y, (float)content.size.width, (float)content.size.height};
        uint32_t ctx = s32_cf_to_guest(cg);
        carbon_event_set_param(ev, '----', 'ctrl', 4, &ref);
        carbon_event_set_param(ev, 'dbid', 'dbid', 4, &id);
        carbon_event_set_param(ev, 'dbpd', 'dbpd', 4, &property);
        carbon_event_set_param(ev, 'dbis', 'dbis', 4, &state);
        carbon_event_set_param(ev, 'boun', 'hirc', 16, bounds);
        carbon_event_set_param(ev, 'cntx', 'cntx', 4, &ctx);
        CGContextSaveGState(cg);
        CGContextClipToRect(cg, content);
        status = carbon_send(ev, b->v->target, 1);
        CGContextRestoreGState(cg);
        carbon_event_release(ev);
    }
    if (status == noErr || !b->custom[0] || !w) return;
    CGContextFlush(cg);
    CGRect frame = ctl_window_rect(b->v), local = ctl_bounds(b->v);
    CGPoint origin = ctl_window_to_port(w, frame.origin);
    CGRect port_rect = CGRectOffset(content, origin.x - local.origin.x, origin.y - local.origin.y);
    int16_t q[4];
    ctl_rect_to_qd(port_rect, q);
    uint32_t saved = ctl_current_port();
    struct ctl_port_state *st = ctl_port_save(w->port);
    ctl_set_current_port(w->port);
    struct qrgn *clip = wm_rgn_new();
    wm_rgn_rect(clip, q);
    ctl_port_set_clip(w->port, clip);
    wm_rgn_free(clip);
    ctl_port_normalize(w->port);
    uint32_t rect = gmemdup(q, 8);
    uint32_t args[7] = {ref, id, property, state, rect, 32, 1};
    cpu_call(b->custom[0], args, 7);
    gfree(rect);
    ctl_port_restore(st, w->port);
    ctl_port_state_free(st);
    ctl_set_current_port(saved);
}

static int text_cell(const struct dbcolumn *col) { return col->type == T_TEXT || col->type == T_ICON_TEXT || col->type == T_DATE; }

static CFStringRef cell_text(const struct dbcolumn *col, const struct dbvalue *v)
{
    return col->type == T_DATE && (v->mask & V_DATE) ? date_text(v->date, col->flags) : v->text ? CFRetain(v->text) : NULL;
}

static CGRect text_extent(struct dbrowser *b, struct dbitem *it, const struct dbcolumn *col)
{
    CGRect r;
    struct dbcell *cell = db_cell(it, col->property, 0);
    CFStringRef s = cell && text_cell(col) ? cell_text(col, &cell->v) : NULL;
    if (!s) return CGRectNull;
    double w = 0, h = 0, base = 0;
    ctl_text_size(s, 3, 0, &w, &h, &base);
    CFRelease(s);
    if (db_part_rect(b, it, col->property, T_TEXT, &r) != noErr) return CGRectNull;
    r.size.width = fmin(fmax(0, r.size.width), w);
    return r;
}

static void draw_text(struct dbrowser *b, CGContextRef cg, CFStringRef s, CGRect box, int truncate, int light)
{
    if (!light) {
        ctl_draw_text(b->v, cg, s, box, kHIThemeTextHorizontalFlushLeft, kHIThemeTextVerticalFlushCenter, 3, truncate);
        return;
    }
    HIThemeTextInfo info = {.version = 0, .state = kThemeStateActive, .fontID = 3,
                            .horizontalFlushness = kHIThemeTextHorizontalFlushLeft,
                            .verticalFlushness = kHIThemeTextVerticalFlushCenter,
                            .truncationPosition = truncate ? kHIThemeTextTruncationEnd : kHIThemeTextTruncationNone,
                            .truncationMaxLines = truncate ? 1 : 0};
    CGContextSetRGBFillColor(cg, 1, 1, 1, 1);
    HIThemeDrawTextBox(s, &box, &info, cg, kHIThemeOrientationNormal);
}

static void draw_cell(struct dbrowser *b, CGContextRef cg, struct dbitem *it, int index, int light)
{
    struct dbcolumn *col = &b->cols[index];
    CGRect content;
    if (db_part_rect(b, it, col->property, '----', &content) != noErr) return;
    struct dbcell *cell = db_cell(it, col->property, 0);
    struct dbvalue none;
    memset(&none, 0, sizeof(none));
    const struct dbvalue *v = cell ? &cell->v : &none;
    int dim = !b->active_items || !it->active;
    CGContextSaveGState(cg);
    if (dim) CGContextSetAlpha(cg, 0.5);
    switch (col->type) {
    case T_TEXT:
    case T_ICON_TEXT:
    case T_DATE: {
        CGRect text;
        db_part_rect(b, it, col->property, T_TEXT, &text);
        if (col->type == T_ICON_TEXT) {
            CGRect icon;
            db_part_rect(b, it, col->property, T_ICON, &icon);
            plot_icon(cg, icon, (v->mask & V_ICON) ? v->icon : 0, v->transform);
        }
        CFStringRef s = cell_text(col, v);
        if (s) {
            int truncate = ((col->flags >> 8) & 3) != 3;
            draw_text(b, cg, s, text, truncate, light);
            CFRelease(s);
        }
        break;
    }
    case T_ICON: {
        CGRect icon;
        db_part_rect(b, it, col->property, T_ICON, &icon);
        plot_icon(cg, icon, (v->mask & V_ICON) ? v->icon : 0, v->transform);
        break;
    }
    case T_CHECKBOX: {
        CGRect box;
        db_part_rect(b, it, col->property, T_CHECKBOX, &box);
        box = CGRectInset(box, 2, 2);
        int32_t value = v->button == kThemeButtonOn ? 1 : v->button == kThemeButtonMixed ? 2 : 0;
        ctl_draw_button(b->v, cg, box, kThemeCheckBoxSmall, value, 0, NULL, 0, NULL);
        break;
    }
    case T_SLIDER:
        draw_track(cg, content, kThemeSmallSlider, v->minimum, v->maximum, v->value, 1, !dim);
        break;
    case T_PROGRESS:
        draw_track(cg, CGRectInset(content, 0, fmax(0, (content.size.height - 12) / 2)), kThemeMediumProgressBar,
                   v->minimum, v->maximum, v->value, 1, !dim);
        break;
    case T_RANK:
        draw_track(cg, CGRectInset(content, 0, fmax(0, (content.size.height - 10) / 2)), kThemeRelevanceBar, v->minimum,
                   v->maximum, v->value, 1, !dim);
        break;
    case T_POPUP:
        ctl_draw_button(b->v, cg, content, kThemePopupButtonSmall, 0, 0, v->text, 3, NULL);
        break;
    case T_CUSTOM:
        custom_draw(b, cg, it, col->property, content);
        break;
    default: break;
    }
    if (b->disclosure == col->property && it->is_container) {
        CGRect tri;
        if (db_part_rect(b, it, col->property, 'disc', &tri) == noErr) {
            tri.size.width = 13;
            HIThemeButtonDrawInfo info;
            memset(&info, 0, sizeof(info));
            info.state = kThemeStateActive;
            info.kind = kThemeDisclosureTriangle;
            info.value = it->open ? kThemeDisclosureDown : kThemeDisclosureRight;
            HIThemeDrawButton(&tri, &info, cg, kHIThemeOrientationNormal, NULL);
        }
    }
    CGContextRestoreGState(cg);
}

static void draw_header(struct dbrowser *b, CGContextRef cg)
{
    if (b->style != DB_LIST || !b->header_height) return;
    CGRect content = db_content(b);
    CGContextSaveGState(cg);
    CGContextClipToRect(cg, CGRectMake(content.origin.x, content.origin.y, db_row_area(b).size.width, b->header_height));
    for (int k = 0; k < b->ncols; ++k) {
        struct dbcolumn *col = &b->cols[k];
        CGRect r = CGRectMake(db_column_left(b, k), content.origin.y, db_column_width(b, k), b->header_height);
        int sorted = col->property == b->sort_property;
        uint32_t adornment = sorted && col->order == 2 ? kThemeAdornmentHeaderButtonSortUp : 0;
        ctl_draw_button(b->v, cg, r, kThemeListHeaderButton, sorted ? 1 : 0, adornment, col->title, 3, NULL);
    }
    CGContextRestoreGState(cg);
}

static void draw_columns(struct dbrowser *b, CGContextRef cg)
{
    CGRect area = db_row_area(b);
    int focused = active_and_focused(b);
    CGContextSaveGState(cg);
    CGContextClipToRect(cg, area);
    for (int k = 0; k < b->npath; ++k) {
        struct dbitem *c = k == 0 ? &b->root : db_find(b, b->path[k]);
        double left = area.origin.x + k * b->column_view_width - b->scroll_left;
        if (!c || !c->open) continue;
        double y = area.origin.y;
        for (int j = 0; j < c->nkids; ++j) {
            struct dbitem *it = c->kids[j];
            CGRect row = CGRectMake(left, y, b->column_view_width, b->row_height);
            int on_path = k + 1 < b->npath && b->path[k + 1] == it->id;
            if (it->selected || on_path) fill(cg, row, focused && it->selected ? 0.22 : 0.83, focused && it->selected ? 0.46 : 0.83,
                                              focused && it->selected ? 0.84 : 0.83);
            struct dbcell *cell = db_cell(it, P_SELF, 0);
            int with_icon = b->display_type != T_TEXT, with_text = b->display_type != T_ICON;
            double shift = with_icon ? 16 + b->metrics[2] : 0;
            CGRect icon = CGRectMake(left + b->metrics[1], y + floor((b->row_height - 16) / 2), 16, 16);
            if (with_icon && cell && (cell->v.mask & V_ICON)) plot_icon(cg, icon, cell->v.icon, cell->v.transform);
            if (with_text && cell && cell->v.text) {
                CGRect text = CGRectMake(icon.origin.x + shift, y, b->column_view_width - shift - 2 * b->metrics[1] - 12,
                                         b->row_height);
                ctl_draw_text(b->v, cg, cell->v.text, text, kHIThemeTextHorizontalFlushLeft, kHIThemeTextVerticalFlushCenter, 3, 1);
            }
            if (it->is_container) {
                CGContextSetRGBFillColor(cg, 0.4, 0.4, 0.4, 1);
                double tx = left + b->column_view_width - 12, ty = y + b->row_height / 2;
                CGContextMoveToPoint(cg, tx, ty - 4);
                CGContextAddLineToPoint(cg, tx + 5, ty);
                CGContextAddLineToPoint(cg, tx, ty + 4);
                CGContextFillPath(cg);
            }
            y += b->row_height;
        }
        fill(cg, CGRectMake(left + b->column_view_width - 1, area.origin.y, 1, area.size.height), 0.85, 0.85, 0.85);
    }
    CGContextRestoreGState(cg);
}

void db_draw(struct hiobject *v, CGContextRef cg, int16_t part)
{
    struct dbrowser *b = ctl_view(v)->kd;
    if (!b || b->drawing) return;
    b->drawing = 1;
    db_prepare(b, CGContextGetClipBoundingBox(cg));
    b->drawing = 0;
    if (!ctl_view(v)) return;
    if (b->style == DB_COLUMN) {
        fill(cg, db_content(b), 1, 1, 1);
        draw_columns(b, cg);
        CGRect hb = db_hbar(b), area = db_row_area(b);
        if (!CGRectIsEmpty(hb)) draw_track(cg, hb, kThemeMediumScrollBar, 0, fmax(0, db_total_width(b) - area.size.width),
                                           (int32_t)b->scroll_left, 1, ctl_eff_active(v));
        if (b->brdr) {
            CGContextSetRGBStrokeColor(cg, 0.55, 0.55, 0.55, 1);
            CGContextStrokeRect(cg, CGRectInset(ctl_bounds(v), 2.5, 2.5));
        }
        return;
    }
    db_rows(b);
    CGRect bounds = ctl_bounds(v), content = db_content(b), area = db_row_area(b);
    fill(cg, content, 1, 1, 1);
    CGContextSaveGState(cg);
    CGContextClipToRect(cg, area);
    int alternate = (b->attributes & 2) != 0;
    double y = area.origin.y - b->scroll_top;
    int focused = active_and_focused(b);
    for (int r = 0; r < b->nrows || (alternate && y < CGRectGetMaxY(area)); ++r) {
        double h = r < b->nrows ? db_row_height(b, b->rows[r]) : b->row_height;
        if (h <= 0) h = 18;
        if (y >= CGRectGetMaxY(area)) break;
        if (y + h > area.origin.y) {
            CGRect row = CGRectMake(area.origin.x, y, area.size.width, h);
            if (alternate && (r & 1)) fill(cg, row, 0.929, 0.953, 0.996);
            if (r < b->nrows) {
                struct dbitem *it = b->rows[r];
                if (it->selected && b->hilite == 1) {
                    CGRect bar = CGRectMake(row.origin.x, y, row.size.width, h - 1);
                    if (focused) fill(cg, bar, 0.22, 0.46, 0.84);
                    else fill(cg, bar, 0.83, 0.83, 0.83);
                }
                for (int k = 0; k < b->ncols; ++k) {
                    int marked = it->selected && (b->hilite || (b->cols[k].flags & SELECTION_COLUMN));
                    if (marked && !b->hilite) {
                        CGRect cr = text_extent(b, it, &b->cols[k]);
                        if (!CGRectIsNull(cr) && focused) fill(cg, cr, 0.22, 0.46, 0.84);
                        else if (!CGRectIsNull(cr)) fill(cg, cr, 0.83, 0.83, 0.83);
                    }
                    draw_cell(b, cg, it, k, marked && focused);
                }
            }
        }
        y += h;
    }
    if (b->attributes & 4) {
        CGContextSetRGBFillColor(cg, 0.85, 0.85, 0.85, 1);
        for (int k = 1; k <= b->ncols; ++k)
            CGContextFillRect(cg, CGRectMake(db_column_left(b, k) - 1, area.origin.y, 1, area.size.height));
    }
    CGContextRestoreGState(cg);
    draw_header(b, cg);
    CGRect vb = db_vbar(b), hb = db_hbar(b);
    int active = ctl_eff_active(v);
    if (!CGRectIsEmpty(vb)) draw_track(cg, vb, kThemeMediumScrollBar, 0, fmax(0, db_total_height(b) - area.size.height),
                                       (int32_t)b->scroll_top, 0, active);
    if (!CGRectIsEmpty(hb)) draw_track(cg, hb, kThemeMediumScrollBar, 0, fmax(0, db_total_width(b) - area.size.width),
                                       (int32_t)b->scroll_left, 1, active);
    if (b->brdr) {
        CGContextSetRGBStrokeColor(cg, 0.55, 0.55, 0.55, 1);
        CGContextSetLineWidth(cg, 1);
        CGContextStrokeRect(cg, CGRectInset(bounds, 2.5, 2.5));
        if (b->focused) HIThemeDrawFocusRect(&content, true, cg, kHIThemeOrientationNormal);
    }
    (void)part;
}

static int row_at(struct dbrowser *b, double y)
{
    CGRect area = db_row_area(b);
    if (y < area.origin.y || y >= CGRectGetMaxY(area)) return -1;
    db_rows(b);
    double top = area.origin.y - b->scroll_top;
    for (int r = 0; r < b->nrows; ++r) {
        double h = db_row_height(b, b->rows[r]);
        if (y < top + h) return r;
        top += h;
    }
    return -2;
}

static int column_at(struct dbrowser *b, double x)
{
    for (int k = 0; k < b->ncols; ++k) {
        double left = db_column_left(b, k);
        if (x >= left && x < left + db_column_width(b, k)) return k;
    }
    return -1;
}

static double dbl_time(void)
{
    int ok = 0;
    uint32_t ticks = ctl_guest_call("_GetDblTime", NULL, 0, &ok);
    return ok && ticks ? ticks / 60.0 : 0.5;
}

static void select_range(struct dbrowser *b, int from, int to, int replace)
{
    db_rows(b);
    if (from > to) {
        int t = from;
        from = to;
        to = t;
    }
    uint32_t *ids = calloc((size_t)(to - from + 1), sizeof(uint32_t));
    int n = 0;
    for (int r = from; r <= to && r < b->nrows; ++r)
        if (r >= 0) ids[n++] = b->rows[r]->id;
    db_select(b, (uint32_t)n, ids, replace ? 1 : 0);
    free(ids);
}

static void toggle_container(struct dbrowser *b, struct dbitem *it, int recursive)
{
    uint32_t id = it->id;
    db_notify(b, id, N_USER_TOGGLED);
    it = db_find(b, id);
    if (!it) return;
    if (it->open) {
        db_close(b, it, 1);
    } else {
        db_open(b, it);
        if (recursive) {
            it = db_find(b, id);
            for (int k = 0; it && k < it->nkids; ++k) {
                if (db_ask(b, it->kids[k]->id, P_CONTAINER, 0)) toggle_container(b, it->kids[k], 1);
                it = db_find(b, id);
            }
        }
    }
}

static void edit_value(struct dbrowser *b, struct dbitem *it, struct dbcolumn *col)
{
    if (!(col->flags & 1)) return;
    struct dbvalue v;
    db_request(b, it, 0, P_EDITABLE, col->property, &v);
    int editable = (v.mask & V_BOOL) && v.boolean;
    db_value_clear(&v);
    if (!editable || col->type != T_CHECKBOX) return;
    db_fetch(b, it, col->property);
    struct dbcell *cell = db_cell(it, col->property, 1);
    uint32_t now = cell->v.button;
    uint32_t next = now == kThemeButtonOn ? ((col->flags & 0x100) ? kThemeButtonMixed : kThemeButtonOff) : now == kThemeButtonMixed ? kThemeButtonOff : kThemeButtonOn;
    struct dbvalue nv;
    memset(&nv, 0, sizeof(nv));
    nv.mask = V_BUTTON;
    nv.button = next;
    if (db_set_request(b, it->id, col->property, &nv) == noErr) {
        cell->v.button = next;
        cell->v.mask |= V_BUTTON;
    }
}

static void scroll_track(struct dbrowser *b, CGPoint p, int vertical)
{
    CGRect bar = vertical ? db_vbar(b) : db_hbar(b), area = db_row_area(b);
    double page = vertical ? area.size.height : area.size.width, line = vertical ? b->row_height : 16;
    double pos = vertical ? p.y - bar.origin.y : p.x - bar.origin.x, len = vertical ? bar.size.height : bar.size.width;
    double delta = pos < 16 ? -line : pos > len - 16 ? line : (pos < len / 2 ? -page : page);
    for (int round = 0; round < 1000; ++round) {
        if (vertical) b->scroll_top = (uint32_t)fmax(0, (double)b->scroll_top + delta);
        else b->scroll_left = (uint32_t)fmax(0, (double)b->scroll_left + delta);
        db_clamp_scroll(b);
        db_changed(b);
        struct track_event te;
        int k = carbon_track_next(1, 0.1, 0, 0, &te);
        if (k == TRACK_UP || k == TRACK_RELEASED || k == TRACK_CANCEL) break;
    }
}

static void header_click(struct dbrowser *b, CGPoint p)
{
    int k = column_at(b, p.x);
    if (k < 0) return;
    struct dbcolumn *col = &b->cols[k];
    double right = db_column_left(b, k) + db_column_width(b, k);
    struct track_event te;
    if (fabs(p.x - right) <= 3 && b->var_width) {
        double start = p.x;
        uint16_t width = col->width;
        for (;;) {
            int kind = carbon_track_next(1, 0.05, 0, 0, &te);
            if (kind == TRACK_UP || kind == TRACK_RELEASED || kind == TRACK_CANCEL) break;
            if (kind != TRACK_DRAGGED && kind != TRACK_MOVED) continue;
            struct cwindow *w = ctl_window(b->v);
            if (!w) break;
            CGPoint q = ctl_window_to_local(b->v, ctl_global_to_window(w, te.h, te.v));
            int nw = (int)lround(width + q.x - start);
            if (nw < col->minimum) nw = col->minimum;
            if (col->maximum && nw > col->maximum) nw = col->maximum;
            col->width = (uint16_t)nw;
            db_changed(b);
        }
        db_notify(b, b->target, N_USER_STATE);
        return;
    }
    if (!(col->flags & (1 << 18))) return;
    if (b->sort_property == col->property) {
        col->order = col->order == 2 ? 1 : 2;
    } else {
        b->sort_property = col->property;
        db_notify(b, 0, N_SORT_PROPERTY);
        db_sort(b, &b->root);
    }
    db_changed(b);
    db_notify(b, b->target, N_USER_STATE);
}

static CGPoint local_to_global(struct dbrowser *b, CGPoint p)
{
    struct cwindow *w = ctl_window(b->v);
    CGPoint win = ctl_local_to_window(b->v, p);
    double left = 0, top = 0;
    if (w) {
        CGPoint port = ctl_window_to_port(w, win);
        carbon_window_content_origin(w, &left, &top);
        return CGPointMake(port.x + left, port.y + top);
    }
    return win;
}

static void contextual(struct dbrowser *b, struct dbitem *it, CGPoint p)
{
    if (it && !it->selected) {
        uint32_t id = it->id;
        db_select(b, 1, &id, 1);
    }
    if (!b->cb[8]) return;
    uint32_t out = gcalloc(1, 32);
    gw32(out + 4, 3);
    gw32(out + 12, 'null');
    uint32_t args[5] = {b->v->ref, out, out + 4, out + 8, out + 12};
    cpu_call(b->cb[8], args, 5);
    uint32_t menu = gr32(out), help = gr32(out + 8);
    uint32_t type = 0, menu_id = 0, item = 0;
    if (menu) {
        CGPoint g = local_to_global(b, p);
        uint32_t where = (uint32_t)(uint16_t)(int16_t)lround(g.y) | (uint32_t)(uint16_t)(int16_t)lround(g.x) << 16;
        uint32_t res = gcalloc(1, 12);
        uint32_t margs[9] = {menu, where, 0, gr32(out + 4), 0, out + 12, res, res + 4, res + 8};
        int ok = 0;
        ctl_guest_call("_ContextualMenuSelect", margs, 9, &ok);
        type = gr32(res);
        menu_id = gr16(res + 4);
        item = gr16(res + 8);
        gfree(res);
    }
    if (b->cb[9]) {
        uint32_t sargs[5] = {b->v->ref, menu, type, (uint32_t)(int32_t)(int16_t)menu_id, item};
        cpu_call(b->cb[9], sargs, 5);
    }
    if (help) {
        CFTypeRef h = s32_cf_from_guest(help);
        if (h) CFRelease(h);
    }
    uint32_t desc = out + 12;
    int ok = 0;
    ctl_guest_call("_AEDisposeDesc", &desc, 1, &ok);
    gfree(out);
}

static int start_drag(struct dbrowser *b, CGPoint p, uint32_t mods)
{
    if (!b->cb[3]) return 0;
    int ok = 0;
    uint32_t slot = gcalloc(1, 4);
    if ((int32_t)ctl_guest_call("_NewDrag", &slot, 1, &ok) != noErr || !ok) {
        gfree(slot);
        return 0;
    }
    uint32_t drag = gr32(slot);
    gfree(slot);
    db_rows(b);
    int added = 0;
    for (int r = 0; r < b->nrows; ++r) {
        if (!b->rows[r]->selected) continue;
        uint32_t ref = gcalloc(1, 4);
        gw32(ref, b->rows[r]->id);
        uint32_t args[4] = {b->v->ref, drag, b->rows[r]->id, ref};
        added += (uint8_t)cpu_call(b->cb[3], args, 4) != 0;
        gfree(ref);
    }
    if (added) {
        CGPoint g = local_to_global(b, p);
        uint32_t ev = gcalloc(1, 16), rgn = ctl_guest_call("_NewRgn", NULL, 0, &ok);
        gw16(ev, 1);
        gw16(ev + 10, (uint16_t)(int16_t)lround(g.y));
        gw16(ev + 12, (uint16_t)(int16_t)lround(g.x));
        gw16(ev + 14, (uint16_t)mods);
        uint32_t targs[3] = {drag, ev, rgn};
        int32_t result = (int32_t)ctl_guest_call("_TrackDrag", targs, 3, &ok);
        if (b->cb[6]) {
            uint32_t pargs[3] = {b->v->ref, drag, (uint32_t)result};
            cpu_call(b->cb[6], pargs, 3);
        }
        if (rgn) ctl_guest_call("_DisposeRgn", &rgn, 1, &ok);
        gfree(ev);
    }
    ctl_guest_call("_DisposeDrag", &drag, 1, &ok);
    return added != 0;
}

static int custom_click(struct dbrowser *b, struct dbitem *it, struct dbcolumn *col, CGPoint p, uint32_t mods)
{
    CGRect content;
    if (db_part_rect(b, it, col->property, '----', &content) != noErr) return 1;
    int16_t q[4], m[4] = {(int16_t)floor(p.y), (int16_t)floor(p.x), (int16_t)(floor(p.y) + 1), (int16_t)(floor(p.x) + 1)};
    ctl_rect_to_qd(content, q);
    uint32_t rect = gmemdup(q, 8), mouse = gmemdup(m, 8);
    int hit = 1;
    if (b->custom[2]) {
        uint32_t args[5] = {b->v->ref, it->id, col->property, rect, mouse};
        hit = (uint8_t)cpu_call(b->custom[2], args, 5) != 0;
    }
    int result = 1;
    if (hit && b->custom[3]) {
        uint32_t start = (uint32_t)(uint16_t)m[0] | (uint32_t)(uint16_t)m[1] << 16;
        uint32_t args[6] = {b->v->ref, it->id, col->property, rect, start, mods & 0xFFFF};
        result = (int16_t)cpu_call(b->custom[3], args, 6);
    }
    gfree(rect);
    gfree(mouse);
    return hit ? result : 1;
}

static int on_content(struct dbrowser *b, struct dbitem *it, int index, CGPoint p)
{
    if (b->hilite) return 1;
    if (index < 0) return 0;
    struct dbcolumn *col = &b->cols[index];
    if (col->type == T_CUSTOM) return 1;
    CGRect icon;
    if ((col->type == T_ICON || col->type == T_ICON_TEXT) && db_part_rect(b, it, col->property, T_ICON, &icon) == noErr &&
        CGRectContainsPoint(icon, p))
        return 1;
    db_fetch(b, it, col->property);
    return CGRectContainsPoint(text_extent(b, it, col), p);
}

static int32_t column_click(struct dbrowser *b, CGPoint p)
{
    CGRect area = db_row_area(b);
    int k = (int)floor((p.x - area.origin.x + b->scroll_left) / b->column_view_width);
    int row = (int)floor((p.y - area.origin.y) / (b->row_height ? b->row_height : 18));
    if (k < 0 || k >= b->npath || row < 0) return noErr;
    struct dbitem *c = k == 0 ? &b->root : db_find(b, b->path[k]);
    if (!c || row >= c->nkids) return noErr;
    struct dbitem *it = c->kids[row];
    uint32_t id = it->id;
    uint32_t *path = calloc((size_t)k + 2, sizeof(uint32_t));
    memcpy(path, b->path, sizeof(uint32_t) * (size_t)(k + 1));
    if (it->is_container) {
        struct dbvalue v;
        db_request(b, it, 0, P_ALIAS, 0, &v);
        db_value_clear(&v);
        path[k + 1] = id;
        db_set_path(b, (uint32_t)k + 2, path);
    } else {
        if (k + 1 < b->npath) db_set_path(b, (uint32_t)k + 1, path);
        if (db_find(b, id)) db_select(b, 1, &id, 1);
        struct dbvalue v;
        if (db_find(b, id)) {
            db_request(b, NULL, id, P_PREVIEW, 0, &v);
            db_value_clear(&v);
        }
    }
    free(path);
    return noErr;
}

static int32_t track(struct dbrowser *b, uint32_t event)
{
    float f[2];
    if (!carbon_event_get_param(event, 'mloc', 'hipt', 8, f)) return eventNotHandledErr;
    CGPoint p = ctl_event_to_local(b->v, CGPointMake(f[0], f[1]));
    uint32_t mods = 0;
    carbon_event_get_param(event, 'kmod', 'magn', 4, &mods);
    int16_t part = 24;
    CGRect content = db_content(b), vb = db_vbar(b), hb = db_hbar(b);
    if (b->edit.item) db_end_edit(b, 1);
    if (CGRectContainsPoint(vb, p)) scroll_track(b, p, 1);
    else if (CGRectContainsPoint(hb, p)) scroll_track(b, p, 0);
    else if (b->style == DB_COLUMN) column_click(b, p);
    else if (mods & 0x1000) {
        int row = row_at(b, p.y);
        contextual(b, row >= 0 ? b->rows[row] : NULL, p);
    } else if (b->style == DB_LIST && b->header_height && p.y >= content.origin.y && p.y < content.origin.y + b->header_height)
        header_click(b, p);
    else {
        int row = row_at(b, p.y);
        struct dbitem *it = row >= 0 ? b->rows[row] : NULL;
        if (!it || (!b->active_items || !it->active)) {
            if (!(b->sel_flags & 0x40)) db_select(b, 0, NULL, 1);
            if (!it && row == -2 && (b->sel_flags & 1) && !(b->sel_flags & 0x12)) {
                struct track_event te;
                for (;;) {
                    int k = carbon_track_next(1, 0.05, 0, 0, &te);
                    if (k == TRACK_UP || k == TRACK_RELEASED || k == TRACK_CANCEL) break;
                    struct cwindow *w = ctl_window(b->v);
                    if (!w || (k != TRACK_DRAGGED && k != TRACK_MOVED)) continue;
                    CGPoint q = ctl_window_to_local(b->v, ctl_global_to_window(w, te.h, te.v));
                    int r = row_at(b, q.y);
                    db_rows(b);
                    if (r >= 0) select_range(b, r, b->nrows - 1, 1);
                }
            }
        } else {
            uint32_t id = it->id;
            int k = column_at(b, p.x);
            struct dbcolumn *col = k >= 0 ? &b->cols[k] : NULL;
            CGRect tri;
            if (col && b->disclosure == col->property && it->is_container &&
                db_part_rect(b, it, col->property, 'disc', &tri) == noErr && CGRectContainsPoint(tri, p)) {
                toggle_container(b, it, (mods & 0x800) != 0);
            } else if (col && col->type == T_CHECKBOX && (col->flags & 1)) {
                edit_value(b, it, col);
                db_changed(b);
            } else if (col && col->type == T_CUSTOM && custom_click(b, it, col, p, mods) != 1) {
            } else if (!on_content(b, it, k, p)) {
                if (!(b->sel_flags & 0x40)) db_select(b, 0, NULL, 1);
            } else {
                int was_selected = it->selected;
                double now = carbon_event_time(event);
                {
                    if (b->sel_flags & 2) {
                        db_select(b, 1, &id, 1);
                    } else if ((mods & 0x100) && (b->sel_flags & 8)) {
                        db_select(b, 1, &id, 2);
                    } else if (mods & 0x200) {
                        struct dbitem *anchor = db_find(b, b->anchor);
                        int from = anchor ? db_row_of(b, anchor) : row;
                        select_range(b, from < 0 ? row : from, row, (b->sel_flags & 0x10) != 0);
                    } else if (b->sel_flags & 0x20) {
                        db_select(b, 1, &id, 0);
                    } else if (!was_selected) {
                        if (b->sel_flags & 4) db_select(b, 0, NULL, 1);
                        db_select(b, 1, &id, 1);
                    }
                }
                struct track_event te;
                int dragged = 0;
                for (;;) {
                    int kind = carbon_track_next(1, 0.05, 0, 0, &te);
                    if (kind == TRACK_UP || kind == TRACK_RELEASED || kind == TRACK_CANCEL) break;
                    if (kind != TRACK_DRAGGED && kind != TRACK_MOVED) continue;
                    struct cwindow *w = ctl_window(b->v);
                    if (!w) continue;
                    CGPoint q = ctl_window_to_local(b->v, ctl_global_to_window(w, te.h, te.v));
                    struct dbitem *now_it = db_find(b, id);
                    if (now_it && now_it->selected && b->cb[3] && (fabs(q.x - p.x) >= 3 || fabs(q.y - p.y) >= 3)) {
                        if (start_drag(b, p, mods)) {
                            dragged = 1;
                            break;
                        }
                    }
                    if ((b->sel_flags & 1) && !(b->sel_flags & 0x12) && !was_selected) {
                        int r = row_at(b, q.y);
                        if (r >= 0) select_range(b, row, r, 1);
                    }
                }
                if (dragged) {
                    part = 25;
                    carbon_event_set_param(event, 'cprt', 'cprt', 2, &part);
                    return noErr;
                }
                if (b->click_item == id && now - b->click_time < dbl_time()) {
                    db_notify(b, id, N_DOUBLE_CLICKED);
                    b->click_item = 0;
                } else {
                    b->click_item = id;
                    b->click_time = now;
                }
            }
        }
    }
    carbon_event_set_param(event, 'cprt', 'cprt', 2, &part);
    return noErr;
}

int32_t db_track(struct dbrowser *b, uint32_t event)
{
    uint32_t ref = b->v->ref;
    ++b->tracking;
    int32_t e = track(b, event);
    if (db_of(ref) == b) --b->tracking;
    return e;
}

static int selected_rows(struct dbrowser *b, int *first, int *last)
{
    db_rows(b);
    *first = *last = -1;
    for (int r = 0; r < b->nrows; ++r) {
        if (!b->rows[r]->selected) continue;
        if (*first < 0) *first = r;
        *last = r;
    }
    return *first >= 0;
}

int32_t db_key(struct dbrowser *b, UniChar ch, uint32_t mods)
{
    db_rows(b);
    int shift = (mods & 0x200) != 0, cmd = (mods & 0x100) != 0;
    int first, last;
    int any = selected_rows(b, &first, &last);
    CGRect area = db_row_area(b);
    switch (ch) {
    case 0x1E:
    case 0x1F: {
        if (!b->nrows) return noErr;
        int to = ch == 0x1E ? (any ? first - 1 : b->nrows - 1) : (any ? last + 1 : 0), column = b->hilite || !any;
        for (int k = 0; k < b->ncols; ++k) column |= (b->cols[k].flags & SELECTION_COLUMN) != 0;
        if (to < 0 || to >= b->nrows || !column) return noErr;
        uint32_t id = b->rows[to]->id;
        db_select(b, 1, &id, shift && !(b->sel_flags & 2) ? 0 : 1);
        int top = db_row_top(b, to) + (int)b->scroll_top - (int)area.origin.y, h = db_row_height(b, b->rows[to]);
        if (top < (int)b->scroll_top) b->scroll_top = (uint32_t)(top < 0 ? 0 : top);
        else if (top + h > (int)b->scroll_top + (int)area.size.height) b->scroll_top = (uint32_t)(top + h - (int)area.size.height);
        db_clamp_scroll(b);
        db_changed(b);
        return noErr;
    }
    case 0x01: b->scroll_top = 0; db_changed(b); return noErr;
    case 0x04: b->scroll_top = 0x7FFFFFFF; db_clamp_scroll(b); db_changed(b); return noErr;
    case 0x0B:
        b->scroll_top = b->scroll_top > area.size.height ? b->scroll_top - (uint32_t)area.size.height : 0;
        db_changed(b);
        return noErr;
    case 0x0C:
        b->scroll_top += (uint32_t)area.size.height;
        db_clamp_scroll(b);
        db_changed(b);
        return noErr;
    case 0x1C:
    case 0x1D: {
        if (!any) return noErr;
        struct dbitem *it = b->rows[first];
        if (b->style == DB_LIST) {
            if (!it->is_container) return noErr;
            if (ch == 0x1D && !it->open) db_open(b, it);
            else if (ch == 0x1C && it->open) db_close(b, it, 1);
            return noErr;
        }
        if (ch == 0x1D && it->is_container) db_set_target(b, it->id);
        else if (ch == 0x1C && b->target) {
            uint32_t back = b->npath >= 2 ? b->path[b->npath - 2] : 0, from = b->target;
            db_set_target(b, back);
            if (db_find(b, from)) db_select(b, 1, &from, 1);
        }
        return noErr;
    }
    }
    if (cmd || ch < 0x20 || ch == 0x7F) return eventNotHandledErr;
    struct dbcolumn *col = NULL;
    for (int k = 0; k < b->ncols && !col; ++k)
        if (b->cols[k].flags & (1 << 19)) col = &b->cols[k];
    if (!col) return eventNotHandledErr;
    double now = CFAbsoluteTimeGetCurrent();
    if (!b->type_select || now - b->type_time > 1.0) {
        if (b->type_select) CFRelease(b->type_select);
        b->type_select = CFStringCreateMutable(NULL, 0);
    }
    b->type_time = now;
    CFStringAppendCharacters(b->type_select, &ch, 1);
    uint32_t property = col->property;
    for (int r = 0; r < b->nrows; ++r) {
        db_fetch(b, b->rows[r], property);
        db_rows(b);
        if (r >= b->nrows) break;
        struct dbcell *cell = db_cell(b->rows[r], property, 0);
        if (!cell || !cell->v.text) continue;
        CFIndex n = CFStringGetLength(b->type_select);
        if (CFStringGetLength(cell->v.text) >= n &&
            CFStringCompareWithOptions(cell->v.text, b->type_select, CFRangeMake(0, n), kCFCompareCaseInsensitive) ==
                kCFCompareEqualTo) {
            uint32_t id = b->rows[r]->id;
            db_select(b, 1, &id, 1);
            break;
        }
    }
    return noErr;
}


static struct dbitem *item_at_drag(struct dbrowser *b, uint32_t drag, CGPoint *local)
{
    uint32_t mouse = gcalloc(1, 8);
    uint32_t args[3] = {drag, mouse, 0};
    int ok = 0;
    ctl_guest_call("_GetDragMouse", args, 3, &ok);
    int16_t v = (int16_t)gr16(mouse), h = (int16_t)gr16(mouse + 2);
    gfree(mouse);
    struct cwindow *w = ctl_window(b->v);
    if (!w) return NULL;
    *local = ctl_window_to_local(b->v, ctl_global_to_window(w, h, v));
    int row = row_at(b, local->y);
    return row >= 0 ? b->rows[row] : NULL;
}

static void clear_drag_targets(struct dbrowser *b)
{
    db_rows(b);
    for (int r = 0; r < b->nrows; ++r) b->rows[r]->drag_target = 0;
}

int32_t db_drag(struct dbrowser *b, uint32_t event, uint32_t kind)
{
    uint32_t drag = 0;
    carbon_event_get_param(event, 'drag', 'drag', 4, &drag);
    if (!drag) return eventNotHandledErr;
    CGPoint local;
    struct dbitem *it = item_at_drag(b, drag, &local);
    uint32_t id = it ? it->id : b->target;
    int k = column_at(b, local.x);
    struct dbcolumn *col = it && k >= 0 && b->cols[k].type == T_CUSTOM ? &b->cols[k] : NULL;
    CGRect content = CGRectZero;
    if (col) db_part_rect(b, it, col->property, '----', &content);
    int16_t q[4];
    ctl_rect_to_qd(content, q);
    uint32_t rect = gmemdup(q, 8);
    int32_t result = noErr;
    if (kind == 20) {
        clear_drag_targets(b);
    } else if (kind == 21) {
        int accepted = 0;
        if (col && b->custom[6]) {
            uint32_t args[5] = {b->v->ref, id, col->property, it->drag_target ? 4u : 0u, drag};
            accepted = (uint8_t)cpu_call(b->custom[6], args, 5) != 0;
        } else if (b->cb[5]) {
            uint32_t args[3] = {b->v->ref, drag, id};
            accepted = (uint8_t)cpu_call(b->cb[5], args, 3) != 0;
        }
        clear_drag_targets(b);
        result = accepted ? noErr : -5402;
    } else {
        int accepted = 0;
        if (col && b->custom[5]) {
            uint32_t args[5] = {b->v->ref, id, col->property, rect, drag};
            accepted = (cpu_call(b->custom[5], args, 5) & 4) != 0;
        } else if (b->cb[4]) {
            uint32_t args[3] = {b->v->ref, drag, id};
            accepted = (uint8_t)cpu_call(b->cb[4], args, 3) != 0;
        }
        clear_drag_targets(b);
        if (accepted && (it = db_find(b, id))) it->drag_target = 1;
        if (kind == 18) {
            uint8_t likes = (uint8_t)(accepted || b->cb[4] || b->custom[5]);
            carbon_event_set_param(event, 'cldg', 'bool', 1, &likes);
        }
    }
    gfree(rect);
    db_changed(b);
    return result;
}
