#import "mlte.h"

#include "fonts.h"
#include "qd_internal.h"
#include "../log.h"

#include <math.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

CTFontRef style_font(const struct tstyle *s, int *synthetic_bold)
{
    int want = s->face & (FONT_BOLD | FONT_ITALIC), intrinsic = 0;
    uint32_t ref = s32_font_for_family(s->family, want, &intrinsic);
    int synthetic = want & ~intrinsic;
    if (synthetic_bold) *synthetic_bold = (synthetic & FONT_BOLD) != 0;
    return s32_font_create(ref, s->size > 0 ? s->size / 65536.0 : 12, synthetic & FONT_ITALIC);
}

static void object_extent(const struct tobj *o, CGFloat *w, CGFloat *ascent)
{
    *w = o->width > 0 ? o->width : 32;
    *ascent = o->height > 0 ? o->height : 32;
}

static CGFloat delegate_ascent(void *ref)
{
    CGFloat w, a;
    object_extent(ref, &w, &a);
    return a;
}

static CGFloat delegate_descent(void *ref) { return 0; }

static CGFloat delegate_width(void *ref)
{
    CGFloat w, a;
    object_extent(ref, &w, &a);
    return w;
}

static CFAttributedStringRef paragraph(struct txn *t, uint32_t p, uint32_t q)
{
    uint32_t n = q - p;
    UniChar *chars = malloc(sizeof(UniChar) * (n ? n : 1));
    for (uint32_t k = 0; k < n; ++k) chars[k] = t->echo && !t->obj[p + k] ? t->echo_char : t->text[p + k];
    CFStringRef s = CFStringCreateWithCharacters(NULL, chars, n);
    free(chars);
    CFMutableAttributedStringRef as = CFAttributedStringCreateMutable(NULL, 0);
    CFAttributedStringReplaceString(as, CFRangeMake(0, 0), s);
    CFRelease(s);
    CFAttributedStringBeginEditing(as);
    CGFloat interval = t->tab_value > 0 ? t->tab_value : 36;
    CFArrayRef stops = CFArrayCreate(NULL, NULL, 0, &kCFTypeArrayCallBacks);
    CTWritingDirection dir = t->line_dir == 1 ? kCTWritingDirectionRightToLeft : kCTWritingDirectionLeftToRight;
    CTParagraphStyleSetting settings[] = {
        {kCTParagraphStyleSpecifierDefaultTabInterval, sizeof(interval), &interval},
        {kCTParagraphStyleSpecifierTabStops, sizeof(stops), &stops},
        {kCTParagraphStyleSpecifierBaseWritingDirection, sizeof(dir), &dir},
    };
    CTParagraphStyleRef ps = CTParagraphStyleCreate(settings, 3);
    CFAttributedStringSetAttribute(as, CFRangeMake(0, n), kCTParagraphStyleAttributeName, ps);
    CFRelease(ps);
    CFRelease(stops);
    for (uint32_t k = 0; k < n;) {
        uint32_t e = k + 1;
        while (e < n && t->sid[p + e] == t->sid[p + k] && !t->obj[p + e] && !t->obj[p + k]) ++e;
        CFRange r = CFRangeMake(k, e - k);
        if (t->obj[p + k]) {
            CTRunDelegateCallbacks cb = {kCTRunDelegateVersion1, NULL, delegate_ascent, delegate_descent, delegate_width};
            CTRunDelegateRef d = CTRunDelegateCreate(&cb, t->obj[p + k]);
            CFAttributedStringSetAttribute(as, r, kCTRunDelegateAttributeName, d);
            CFRelease(d);
        }
        const struct tstyle *st = style_at((int)t->sid[p + k]);
        int bold = 0;
        CTFontRef font = style_font(st, &bold);
        if (font) {
            CFAttributedStringSetAttribute(as, r, kCTFontAttributeName, font);
            CFRelease(font);
        }
        CGFloat rgb[4] = {st->color[0] / 65535.0, st->color[1] / 65535.0, st->color[2] / 65535.0, 1};
        CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
        CGColorRef color = CGColorCreate(space, rgb);
        CGColorSpaceRelease(space);
        CFAttributedStringSetAttribute(as, r, kCTForegroundColorAttributeName, color);
        CGColorRelease(color);
        if (st->face & FONT_UNDERLINE) {
            int32_t u = kCTUnderlineStyleSingle;
            CFNumberRef un = CFNumberCreate(NULL, kCFNumberSInt32Type, &u);
            CFAttributedStringSetAttribute(as, r, kCTUnderlineStyleAttributeName, un);
            CFRelease(un);
        }
        if (bold) {
            float w = -3;
            CFNumberRef sw = CFNumberCreate(NULL, kCFNumberFloatType, &w);
            CFAttributedStringSetAttribute(as, r, kCTStrokeWidthAttributeName, sw);
            CFRelease(sw);
        }
        if (st->face & (FONT_CONDENSE | FONT_EXTEND)) {
            float kern = st->face & FONT_CONDENSE ? -1 : 1;
            CFNumberRef kn = CFNumberCreate(NULL, kCFNumberFloatType, &kern);
            CFAttributedStringSetAttribute(as, r, kCTKernAttributeName, kn);
            CFRelease(kn);
        }
        k = e;
    }
    CFAttributedStringEndEditing(as);
    return as;
}

static double wrap_width(struct txn *t)
{
    double w = t->dest.size.width - t->margins[1] - t->margins[2];
    return w > 1 ? w : 1;
}

static int justification(struct txn *t)
{
    if (t->has_flush_atsu) {
        double f = (int32_t)t->atsu_flush / 1073741824.0;
        return f >= 0.75 ? 2 : f >= 0.25 ? 4 : 1;
    }
    if (t->just) return (int)t->just;
    return t->line_dir == 1 ? 2 : 1;
}

static void add_line(struct txn *t, struct tline *l)
{
    t->lines = realloc(t->lines, sizeof(*t->lines) * (size_t)(t->nlines + 1));
    t->lines[t->nlines++] = *l;
}

static void empty_metrics(struct txn *t, uint32_t at, struct tline *l)
{
    int sid = at > 0 && at <= t->len ? (int)t->sid[at - 1] : t->len ? (int)t->sid[0] : style_for_insert(t, at);
    CTFontRef f = style_font(style_at(sid), NULL);
    l->ascent = f ? CTFontGetAscent(f) : 10;
    l->descent = f ? CTFontGetDescent(f) : 3;
    double leading = f ? CTFontGetLeading(f) : 0;
    l->height = ceil(l->ascent + l->descent + leading - 0.001);
    if (f) CFRelease(f);
}

void layout_invalidate(struct txn *t) { t->layout_valid = 0; }

void layout_ensure(struct txn *t)
{
    if (t->layout_valid) return;
    for (int k = 0; k < t->nlines; ++k)
        if (t->lines[k].ct) CFRelease(t->lines[k].ct);
    t->nlines = 0;
    double y = 0, widest = 0, ww = wrap_width(t);
    int wrap = !t->nowrap && !(t->options & O_SINGLE_LINE);
    int just = justification(t);
    uint32_t p = 0;
    for (;;) {
        uint32_t q = p;
        while (q < t->len && !is_break(t->text[q])) ++q;
        uint32_t brk = q;
        if (q < t->len) {
            brk = q + 1;
            if (t->text[q] == 0x0D && brk < t->len && t->text[brk] == 0x0A) ++brk;
        }
        if (q > p) {
            CFAttributedStringRef as = paragraph(t, p, q);
            CTTypesetterRef ts = CTTypesetterCreateWithAttributedString(as);
            CFIndex start = 0, n = (CFIndex)(q - p);
            while (start < n) {
                CFIndex count = wrap ? CTTypesetterSuggestLineBreak(ts, start, ww) : n - start;
                if (count <= 0) count = CTTypesetterSuggestClusterBreak(ts, start, ww);
                if (count <= 0) count = 1;
                CTLineRef ct = CTTypesetterCreateLine(ts, CFRangeMake(start, count));
                struct tline l;
                memset(&l, 0, sizeof(l));
                CGFloat ascent = 0, descent = 0, leading = 0;
                double width = CTLineGetTypographicBounds(ct, &ascent, &descent, &leading);
                double trailing = CTLineGetTrailingWhitespaceWidth(ct);
                int last = start + count >= n;
                if (!last && (just == 8 || just == 16)) {
                    CTLineRef j = CTLineCreateJustifiedLine(ct, 1.0, ww);
                    if (j) {
                        CFRelease(ct);
                        ct = j;
                    }
                } else if (last && just == 16) {
                    CTLineRef j = CTLineCreateJustifiedLine(ct, 1.0, ww);
                    if (j) {
                        CFRelease(ct);
                        ct = j;
                    }
                }
                l.para = p;
                l.start = p + (uint32_t)start;
                l.end = last ? brk : p + (uint32_t)(start + count);
                l.text_end = p + (uint32_t)(start + count);
                l.ascent = ascent;
                l.descent = descent;
                l.height = ceil(ascent + descent + leading - 0.001);
                l.width = width - trailing;
                l.top = y;
                l.para_last = last;
                l.ct = ct;
                double visible = (just == 8 || just == 16) && (!last || just == 16) ? ww : l.width;
                l.pen = just == 2 ? ww - visible : just == 4 ? (ww - visible) / 2 : 0;
                if (l.pen < 0) l.pen = 0;
                add_line(t, &l);
                y += l.height;
                if (l.width > widest) widest = l.width;
                start += count;
            }
            CFRelease(ts);
            CFRelease(as);
        } else {
            struct tline l;
            memset(&l, 0, sizeof(l));
            l.para = l.start = l.text_end = p;
            l.end = brk;
            l.top = y;
            l.para_last = 1;
            empty_metrics(t, p, &l);
            l.pen = just == 2 ? ww : just == 4 ? ww / 2 : 0;
            add_line(t, &l);
            y += l.height;
        }
        if (q >= t->len) break;
        p = brk;
        if (p >= t->len) {
            struct tline l;
            memset(&l, 0, sizeof(l));
            l.para = l.start = l.end = l.text_end = t->len;
            l.top = y;
            l.para_last = 1;
            empty_metrics(t, t->len, &l);
            l.pen = just == 2 ? ww : just == 4 ? ww / 2 : 0;
            add_line(t, &l);
            y += l.height;
            break;
        }
    }
    t->text_width = widest;
    t->text_height = y;
    t->layout_valid = 1;
}

int txn_line_of(struct txn *t, uint32_t offset)
{
    layout_ensure(t);
    int lo = 0, hi = t->nlines - 1, found = 0;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (t->lines[mid].start <= offset) {
            found = mid;
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    return t->nlines ? found : -1;
}

CGRect vbar_rect(struct txn *t)
{
    if (!(t->options & O_VSCROLL)) return CGRectZero;
    double short_by = (t->options & (O_HSCROLL | O_GROW)) ? SB_WIDTH : 0;
    return CGRectMake(CGRectGetMaxX(t->view) - SB_WIDTH + 1, t->view.origin.y, SB_WIDTH - 1,
                      fmax(0, t->view.size.height - short_by));
}

CGRect hbar_rect(struct txn *t)
{
    if (!(t->options & O_HSCROLL)) return CGRectZero;
    double short_by = (t->options & (O_VSCROLL | O_GROW)) ? SB_WIDTH : 0;
    return CGRectMake(t->view.origin.x, CGRectGetMaxY(t->view) - SB_WIDTH, fmax(0, t->view.size.width - short_by), SB_WIDTH);
}

CGRect text_area(struct txn *t)
{
    CGRect r = t->view;
    if (t->options & O_VSCROLL) r.size.width = fmax(0, r.size.width - SB_WIDTH);
    if (t->options & O_HSCROLL) r.size.height = fmax(0, r.size.height - SB_WIDTH);
    return r;
}

static double origin_x(struct txn *t) { return t->dest.origin.x + t->margins[1] - t->scroll_h; }
static double origin_y(struct txn *t) { return t->dest.origin.y + t->margins[0] - t->scroll_v; }

void txn_offset_point(struct txn *t, uint32_t offset, CGPoint *out)
{
    layout_ensure(t);
    int k = txn_line_of(t, offset);
    if (k < 0) {
        *out = CGPointMake(origin_x(t), origin_y(t));
        return;
    }
    const struct tline *l = &t->lines[k];
    double x = l->ct ? CTLineGetOffsetForStringIndex(l->ct, (CFIndex)(offset - l->para), NULL) : 0;
    *out = CGPointMake(origin_x(t) + l->pen + x, origin_y(t) + l->top + l->ascent);
}

uint32_t txn_point_offset(struct txn *t, CGPoint p)
{
    layout_ensure(t);
    if (!t->nlines) return 0;
    double y = p.y - origin_y(t);
    int k = 0;
    while (k < t->nlines - 1 && y >= t->lines[k].top + t->lines[k].height) ++k;
    const struct tline *l = &t->lines[k];
    if (!l->ct) return l->start;
    double x = p.x - origin_x(t) - l->pen;
    CFIndex i = CTLineGetStringIndexForPosition(l->ct, CGPointMake(x, 0));
    uint32_t off = i == kCFNotFound ? l->start : l->para + (uint32_t)i;
    if (off < l->start) off = l->start;
    if (off > l->text_end) off = l->text_end;
    return txn_clamp(t, off);
}

static double max_scroll_v(struct txn *t)
{
    layout_ensure(t);
    double over = t->text_height + t->margins[0] - text_area(t).size.height + (t->dest.origin.y - t->view.origin.y);
    return over > 0 ? over : 0;
}

static double max_scroll_h(struct txn *t)
{
    layout_ensure(t);
    double total = fmax(t->dest.size.width, t->text_width + t->margins[1] + t->margins[2]);
    double over = total + (t->dest.origin.x - t->view.origin.x) - text_area(t).size.width;
    return over > 0 ? over : 0;
}

static void report_scroll(struct txn *t)
{
    if (!t->scroll_proc) return;
    int32_t values[2][2] = {{(int32_t)lround(t->scroll_v), (int32_t)lround(max_scroll_v(t))},
                            {(int32_t)lround(t->scroll_h), (int32_t)lround(max_scroll_h(t))}};
    for (int o = 0; o < 2; ++o) {
        if (t->has_reported[o] && !memcmp(t->reported[o], values[o], sizeof(values[o]))) continue;
        memcpy(t->reported[o], values[o], sizeof(values[o]));
        t->has_reported[o] = 1;
        uint32_t args[4] = {(uint32_t)values[o][0], (uint32_t)values[o][1], o == 0 ? 1u : 0u, t->scroll_refcon};
        cpu_call(t->scroll_proc, args, 4);
    }
}

static void clamp_scroll(struct txn *t)
{
    double mv = max_scroll_v(t), mh = max_scroll_h(t);
    if (t->scroll_v > mv) t->scroll_v = mv;
    if (t->scroll_h > mh) t->scroll_h = mh;
    if (t->scroll_v < 0) t->scroll_v = 0;
    if (t->scroll_h < 0) t->scroll_h = 0;
}

void txn_scroll_by(struct txn *t, double dv, double dh, double *moved_v, double *moved_h)
{
    double v = t->scroll_v, h = t->scroll_h;
    t->scroll_v -= dv;
    t->scroll_h -= dh;
    clamp_scroll(t);
    if (moved_v) *moved_v = v - t->scroll_v;
    if (moved_h) *moved_h = h - t->scroll_h;
    txn_sync_scrollbars(t);
    report_scroll(t);
    txn_redraw(t);
}

void txn_show_offset(struct txn *t, uint32_t offset)
{
    layout_ensure(t);
    int k = txn_line_of(t, offset);
    if (k < 0) return;
    CGRect area = text_area(t);
    const struct tline *l = &t->lines[k];
    double top = origin_y(t) + l->top, bottom = top + l->height;
    double dv = 0, dh = 0;
    if (top < area.origin.y) dv = area.origin.y - top;
    else if (bottom > CGRectGetMaxY(area)) dv = CGRectGetMaxY(area) - bottom;
    CGPoint p;
    txn_offset_point(t, offset, &p);
    if (p.x < area.origin.x) dh = area.origin.x - p.x;
    else if (p.x > CGRectGetMaxX(area) - 1) dh = CGRectGetMaxX(area) - 1 - p.x;
    if (dv || dh) txn_scroll_by(t, dv, dh, NULL, NULL);
}

static struct txn *txn_for_bar(uint32_t control)
{
    for (struct txn *t = mlte_objects; t; t = t->next) {
        if (t->vbar == control || t->hbar == control) return t;
    }
    return NULL;
}

static int32_t control_value(uint32_t control)
{
    struct hiobject *v = ctl_live(control);
    return v ? ctl_view(v)->value : 0;
}

static void bar_action(struct gcall *c)
{
    uint32_t control = A(c, 0);
    int16_t part = (int16_t)A(c, 1);
    struct txn *t = txn_for_bar(control);
    if (!t) return;
    int vertical = control == t->vbar;
    CGRect area = text_area(t);
    double line = 16, page = vertical ? area.size.height : area.size.width;
    if (vertical) {
        layout_ensure(t);
        int k = t->nlines ? txn_line_of(t, txn_point_offset(t, CGPointMake(area.origin.x, area.origin.y))) : -1;
        if (k >= 0) line = t->lines[k].height;
    }
    double delta = 0;
    switch (part) {
    case 20: delta = line; break;
    case 21: delta = -line; break;
    case 22: delta = page - line; break;
    case 23: delta = -(page - line); break;
    default: {
        double now = control_value(control);
        delta = (vertical ? t->scroll_v : t->scroll_h) - now;
    }
    }
    if (vertical) txn_scroll_by(t, delta, 0, NULL, NULL);
    else txn_scroll_by(t, 0, delta, NULL, NULL);
}

static uint32_t bar_proc(void)
{
    static uint32_t proc;
    if (!proc) proc = bridge_callback(bar_action, "MLTE scroll bar action");
    return proc;
}

static uint32_t make_bar(struct txn *t, CGRect r)
{
    int16_t q[4];
    ctl_rect_to_qd(r, q);
    uint32_t rect = gmemdup(q, 8), out = gcalloc(1, 4);
    uint32_t args[9] = {t->window, rect, 0, 0, 0, 0, 1, bar_proc(), out};
    int ok = 0;
    ctl_guest_call("_CreateScrollBarControl", args, 9, &ok);
    uint32_t control = gr32(out);
    gfree(rect);
    gfree(out);
    return control;
}

void txn_make_scrollbars(struct txn *t)
{
    if (!t->window || t->owner) return;
    if ((t->options & O_VSCROLL) && !t->vbar) t->vbar = make_bar(t, vbar_rect(t));
    if ((t->options & O_HSCROLL) && !t->hbar) t->hbar = make_bar(t, hbar_rect(t));
    txn_sync_scrollbars(t);
}

void txn_drop_scrollbars(struct txn *t)
{
    uint32_t bars[2] = {t->vbar, t->hbar};
    t->vbar = t->hbar = 0;
    for (int k = 0; k < 2; ++k) {
        if (!bars[k] || !ctl_live(bars[k])) continue;
        int ok = 0;
        ctl_guest_call("_DisposeControl", &bars[k], 1, &ok);
    }
}

void txn_sync_scrollbars(struct txn *t)
{
    uint32_t bars[2] = {t->vbar, t->hbar};
    CGRect rects[2] = {vbar_rect(t), hbar_rect(t)};
    CGRect area = text_area(t);
    for (int k = 0; k < 2; ++k) {
        struct hiobject *v = bars[k] ? ctl_live(bars[k]) : NULL;
        if (!v) continue;
        double max = k == 0 ? max_scroll_v(t) : max_scroll_h(t), value = k == 0 ? t->scroll_v : t->scroll_h;
        ctl_set_frame(v, rects[k]);
        ctl_set_range(v, (int32_t)lround(value), 0, (int32_t)lround(max));
        ctl_set_view_size(v, (int32_t)lround(k == 0 ? area.size.height : area.size.width));
        ctl_set_active(v, t->focused || t->sb_always);
    }
}

static int window_visible(struct txn *t)
{
    struct cwindow *w = carbon_window(t->window);
    return w && w->visible && !w->collapsed;
}

static void highlight(CGContextRef cg, struct txn *t, CGRect area)
{
    uint32_t s = t->sel[0], e = t->sel[1];
    CGContextSaveGState(cg);
    CGContextSetRGBFillColor(cg, 0.71, 0.835, 1.0, 1);
    for (int k = 0; k < t->nlines; ++k) {
        const struct tline *l = &t->lines[k];
        if (l->end <= s && !(l->start == s && l->end == s) && k + 1 < t->nlines) continue;
        if (l->start >= e) break;
        uint32_t a = s > l->start ? s : l->start, b = e < l->end ? e : l->end;
        if (a >= b && !(k + 1 == t->nlines && a == b)) continue;
        double x0 = l->ct && a <= l->text_end ? CTLineGetOffsetForStringIndex(l->ct, (CFIndex)(a - l->para), NULL) : l->width;
        double x1 = l->ct && b <= l->text_end ? CTLineGetOffsetForStringIndex(l->ct, (CFIndex)(b - l->para), NULL) : l->width;
        if (b > l->text_end) x1 = fmax(x1, area.size.width);
        CGContextFillRect(cg, CGRectMake(origin_x(t) + l->pen + x0, origin_y(t) + l->top, fmax(1, x1 - x0), l->height));
    }
    CGContextRestoreGState(cg);
}

static void draw_objects(struct txn *t, uint32_t port, const struct tline *l, const struct qrgn *clip)
{
    for (uint32_t k = l->start; k < l->text_end; ++k) {
        struct tobj *o = t->obj[k];
        if (!o) continue;
        double x = CTLineGetOffsetForStringIndex(l->ct, (CFIndex)(k - l->para), NULL);
        double left = origin_x(t) + l->pen + x, bottom = origin_y(t) + l->top + l->ascent;
        int16_t r[4] = {(int16_t)floor(bottom - o->height), (int16_t)floor(left), (int16_t)floor(bottom),
                        (int16_t)floor(left + o->width)};
        if (o->type == X_PICT && port) {
            uint32_t h = s32_handle_new(o->size, 0);
            memcpy(g2h(gr32(h)), o->data, o->size);
            wm_draw_picture(port, h, r, clip);
            s32_handle_dispose(h);
        }
    }
}

static void draw_into(struct txn *t, CGContextRef cg, uint32_t port, int selection, const struct qrgn *clip, int fill)
{
    layout_ensure(t);
    CGRect area = text_area(t);
    struct cwindow *w = carbon_window(t->window);
    int active = !w || w->hilited || s32_headless();
    CGContextSaveGState(cg);
    CGContextClipToRect(cg, area);
    if (fill) {
        CGContextSetRGBFillColor(cg, t->bg[0] / 65535.0, t->bg[1] / 65535.0, t->bg[2] / 65535.0, 1);
        CGContextFillRect(cg, area);
    }
    if (selection && t->sel_on && t->sel[0] != t->sel[1] && ((t->focused && active) || t->sel_inactive)) highlight(cg, t, area);
    CGContextSetTextMatrix(cg, CGAffineTransformMakeScale(1, -1));
    for (int k = 0; k < t->nlines; ++k) {
        const struct tline *l = &t->lines[k];
        double top = origin_y(t) + l->top;
        if (top > CGRectGetMaxY(area)) break;
        if (top + l->height < area.origin.y || !l->ct) continue;
        CGContextSetTextPosition(cg, origin_x(t) + l->pen, top + l->ascent);
        CTLineDraw(l->ct, cg);
    }
    if (selection && t->sel_on && t->focused && active && t->sel[0] == t->sel[1]) {
        CGPoint p;
        txn_offset_point(t, t->sel[0], &p);
        int k = txn_line_of(t, t->sel[0]);
        if (k >= 0) {
            const struct tline *l = &t->lines[k];
            CGContextSetRGBFillColor(cg, 0, 0, 0, 1);
            CGContextFillRect(cg, CGRectMake(floor(p.x), origin_y(t) + l->top, 1, l->height));
        }
    }
    CGContextRestoreGState(cg);
    (void)port;
    (void)clip;
}

void txn_draw(struct txn *t, uint32_t port, int selection, int scrollbars, const CGRect *clip)
{
    if (!t->visb) return;
    if (!port && t->cg) {
        CGContextSaveGState(t->cg);
        if (clip) CGContextClipToRect(t->cg, *clip);
        draw_into(t, t->cg, 0, selection, NULL, 1);
        CGContextRestoreGState(t->cg);
        return;
    }
    int own = !port;
    if (!port) {
        struct cwindow *w = carbon_window(t->window);
        if (w) {
            if (!window_visible(t)) return;
            port = w->port;
        } else {
            port = t->gworld;
        }
    }
    if (!port) return;
    if (own == 0) selection = 0;
    CGRect area = text_area(t);
    if (clip) area = CGRectIntersection(area, *clip);
    if (CGRectIsEmpty(area)) return;
    int16_t r[4];
    ctl_rect_to_qd(area, r);
    struct qrgn *region = wm_rgn_new();
    wm_rgn_rect(region, r);
    struct ctl_cg s;
    CGContextRef cg = ctl_cg_begin(&s, port, region, 1);
    if (cg) {
        draw_into(t, cg, port, selection, region, 1);
        ctl_cg_end(&s);
    }
    layout_ensure(t);
    for (int k = 0; k < t->nlines; ++k) draw_objects(t, port, &t->lines[k], region);
    wm_rgn_free(region);
    if (scrollbars) {
        uint32_t bars[2] = {t->vbar, t->hbar};
        for (int k = 0; k < 2; ++k) {
            struct hiobject *v = bars[k] ? ctl_live(bars[k]) : NULL;
            if (v) ctl_draw(v, 0);
        }
    }
}

static void follow_view(struct txn *t);

void mlte_follow_owner(struct txn *t)
{
    if (!t->owner || !t->visb) return;
    CGRect b = ctl_bounds(t->owner);
    if (CGRectEqualToRect(b, t->view)) return;
    t->view = b;
    follow_view(t);
    layout_invalidate(t);
}

void mlte_view_draw(uint32_t ref, CGContextRef cg)
{
    struct txn *t = txn_of(ref);
    if (!t || !t->visb) return;
    mlte_follow_owner(t);
    draw_into(t, cg, 0, 1, NULL, 0);
}

void txn_redraw(struct txn *t)
{
    if (!t->visb) return;
    if (t->owner) {
        ctl_changed(t->owner, 0);
        return;
    }
    struct cwindow *w = carbon_window(t->window);
    if (!w || !window_visible(t)) return;
    if (carbon_window_is_compositing(w)) {
        ctl_mark_window_rect(w, t->view);
        return;
    }
    txn_draw(t, 0, 1, 0, NULL);
}

void txn_after_change(struct txn *t)
{
    if (!t->visb) return;
    layout_invalidate(t);
    layout_ensure(t);
    clamp_scroll(t);
    txn_sync_scrollbars(t);
    report_scroll(t);
    txn_redraw(t);
}

#define OBJ(var)                                                                                                       \
    struct txn *var = txn_of(A(c, 0));                                                                                 \
    if (!var) {                                                                                                        \
        R32(c, (uint32_t)paramErr);                                                                                    \
        return;                                                                                                        \
    }

#define OBJ_VOID(var)                                                                                                  \
    struct txn *var = txn_of(A(c, 0));                                                                                 \
    if (!var) return;

static CGRect guest_hirect(uint32_t p)
{
    float f[4];
    memcpy(f, g2h(p), 16);
    return CGRectMake(f[0], f[1], f[2], f[3]);
}

static void put_hirect(uint32_t p, CGRect r)
{
    float f[4] = {(float)r.origin.x, (float)r.origin.y, (float)r.size.width, (float)r.size.height};
    memcpy(g2h(p), f, 16);
}

static CGRect qd_rect(uint32_t p)
{
    int16_t r[4];
    memcpy(r, g2h(p), 8);
    return ctl_rect_from_qd(r);
}

static void put_qd_rect(uint32_t p, CGRect r)
{
    int16_t q[4] = {(int16_t)floor(r.origin.y), (int16_t)floor(r.origin.x), (int16_t)floor(CGRectGetMaxY(r)),
                    (int16_t)floor(CGRectGetMaxX(r))};
    memcpy(g2h(p), q, 8);
}

static void put_long_rect(uint32_t p, CGRect r)
{
    int32_t q[4] = {(int32_t)floor(r.origin.y), (int32_t)floor(r.origin.x), (int32_t)floor(CGRectGetMaxY(r)),
                    (int32_t)floor(CGRectGetMaxX(r))};
    memcpy(g2h(p), q, 16);
}

static CGRect long_rect(uint32_t p)
{
    int32_t q[4];
    memcpy(q, g2h(p), 16);
    return CGRectMake(q[1], q[0], q[3] - q[1], q[2] - q[0]);
}

static void follow_view(struct txn *t)
{
    if (!t->wrap_view) return;
    t->dest = t->view;
    t->dest.size.width = fmax(0, t->view.size.width - ((t->options & O_VSCROLL) ? SB_WIDTH - 1 : 0));
}

static void geometry_changed(struct txn *t, int now)
{
    t->framed = 1;
    if (now) txn_after_change(t);
    else layout_invalidate(t);
}

static CGRect rect_for_key(struct txn *t, uint32_t key, int *ok)
{
    mlte_follow_owner(t);
    layout_ensure(t);
    *ok = 1;
    switch (key) {
    case 0: return t->view;
    case 1: return CGRectMake(t->dest.origin.x, t->dest.origin.y, t->dest.size.width, t->dest_height ? t->dest_height : 0x40000000);
    case 2: return CGRectMake(t->dest.origin.x, t->dest.origin.y, t->text_width, t->text_height);
    case 3: return vbar_rect(t);
    case 4: return hbar_rect(t);
    }
    *ok = 0;
    return CGRectZero;
}

BRIDGE(b_TXNGetHIRect)
{
    OBJ(t);
    int ok = 0;
    CGRect r = rect_for_key(t, A(c, 1), &ok);
    if (!ok || !A(c, 2)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (t->owner && A(c, 1) == 0) r = ctl_bounds(t->owner);
    put_hirect(A(c, 2), r);
    R32(c, noErr);
}

BRIDGE(b_TXNGetViewRect)
{
    OBJ_VOID(t);
    if (A(c, 1)) put_qd_rect(A(c, 1), t->view);
}

BRIDGE(b_TXNGetRectBounds)
{
    OBJ(t);
    int ok;
    if (A(c, 1)) put_qd_rect(A(c, 1), t->view);
    if (A(c, 2)) put_long_rect(A(c, 2), rect_for_key(t, 1, &ok));
    if (A(c, 3)) put_long_rect(A(c, 3), rect_for_key(t, 2, &ok));
    R32(c, noErr);
}

BRIDGE(b_TXNSetHIRectBounds)
{
    OBJ_VOID(t);
    if (A(c, 1) && !t->owner) {
        t->view = guest_hirect(A(c, 1));
        follow_view(t);
    }
    if (A(c, 2)) {
        t->dest = guest_hirect(A(c, 2));
        t->dest_height = t->dest.size.height;
        if (t->owner) t->wrap_view = 0;
    }
    geometry_changed(t, (uint8_t)A(c, 3) != 0);
}

BRIDGE(b_TXNSetRectBounds)
{
    OBJ_VOID(t);
    if (A(c, 1) && !t->owner) {
        t->view = qd_rect(A(c, 1));
        follow_view(t);
    }
    if (A(c, 2)) {
        t->dest = long_rect(A(c, 2));
        t->dest_height = t->dest.size.height;
    }
    geometry_changed(t, (uint8_t)A(c, 3) != 0);
}

BRIDGE(b_TXNSetViewRect)
{
    OBJ_VOID(t);
    if (t->owner || !A(c, 1)) return;
    t->view = qd_rect(A(c, 1));
    follow_view(t);
    geometry_changed(t, 1);
}

BRIDGE(b_TXNSetFrameBounds)
{
    OBJ_VOID(t);
    if (t->owner) return;
    int32_t top = (int32_t)A(c, 1), left = (int32_t)A(c, 2), bottom = (int32_t)A(c, 3), right = (int32_t)A(c, 4);
    t->view = CGRectMake(left, top, right - left, bottom - top);
    t->dest.origin = t->view.origin;
    follow_view(t);
    geometry_changed(t, 1);
}

BRIDGE(b_TXNResizeFrame)
{
    OBJ_VOID(t);
    if (t->owner) return;
    t->view.size = CGSizeMake(A(c, 1), A(c, 2));
    t->dest.size.width = fmax(0, (double)A(c, 1) - ((t->options & O_VSCROLL) ? SB_WIDTH - 1 : 0));
    follow_view(t);
    geometry_changed(t, 1);
}

BRIDGE(b_TXNRecalcTextLayout)
{
    OBJ_VOID(t);
    txn_after_change(t);
    struct cwindow *w = carbon_window(t->window);
    if (w) {
        int16_t r[4];
        ctl_rect_to_qd(t->view, r);
        struct qrgn *g = wm_rgn_new();
        wm_rgn_rect(g, r);
        carbon_window_inval_local(w, g);
        wm_rgn_free(g);
    }
}

BRIDGE(b_TXNGetLineCount)
{
    OBJ(t);
    layout_ensure(t);
    if (A(c, 1)) gw32(A(c, 1), (uint32_t)t->nlines);
    R32(c, noErr);
}

BRIDGE(b_TXNGetLineMetrics)
{
    OBJ(t);
    layout_ensure(t);
    uint32_t k = A(c, 1);
    if (k >= (uint32_t)t->nlines) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (A(c, 2)) gw32(A(c, 2), (uint32_t)(int32_t)lround(t->lines[k].width * 65536.0));
    if (A(c, 3)) gw32(A(c, 3), (uint32_t)(int32_t)lround((t->lines[k].ascent + t->lines[k].descent) * 65536.0));
    R32(c, noErr);
}

static CGPoint offset_corner(struct txn *t, uint32_t offset)
{
    if (offset == 0xFFFFFFFFu) offset = t->sel[0];
    CGPoint p;
    txn_offset_point(t, txn_clamp(t, offset), &p);
    int k = txn_line_of(t, txn_clamp(t, offset));
    if (k >= 0) p.y -= t->lines[k].ascent;
    return CGPointMake(floor(p.x + 0.5), floor(p.y));
}

static int32_t point_to_offset(struct txn *t, CGPoint p, uint32_t out)
{
    layout_ensure(t);
    int below = p.y >= origin_y(t) + t->text_height;
    gw32(out, below ? t->len : txn_point_offset(t, p));
    CGRect area = text_area(t);
    double right = CGRectGetMaxX(area) + (t->options & O_VSCROLL ? 1 : 0);
    if (p.x < area.origin.x || p.x > right || p.y < area.origin.y) return TE_OUTSIDE_FRAME;
    return below ? TE_OUTSIDE_LINE : noErr;
}

BRIDGE(b_TXNOffsetToHIPoint)
{
    OBJ(t);
    if (!A(c, 2)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    CGPoint p = offset_corner(t, A(c, 1));
    float f[2] = {(float)p.x, (float)p.y};
    memcpy(g2h(A(c, 2)), f, 8);
    R32(c, noErr);
}

BRIDGE(b_TXNHIPointToOffset)
{
    OBJ(t);
    if (!A(c, 1) || !A(c, 2)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    float f[2];
    memcpy(f, g2h(A(c, 1)), 8);
    R32(c, (uint32_t)point_to_offset(t, CGPointMake(f[0], f[1]), A(c, 2)));
}

BRIDGE(b_TXNOffsetToPoint)
{
    OBJ(t);
    if (!A(c, 2) || A(c, 1) > t->len) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    CGPoint p = offset_corner(t, A(c, 1));
    gw16(A(c, 2), (uint16_t)(int16_t)floor(p.y));
    gw16(A(c, 2) + 2, (uint16_t)(int16_t)floor(p.x));
    R32(c, noErr);
}

BRIDGE(b_TXNPointToOffset)
{
    OBJ(t);
    int16_t v = (int16_t)(A(c, 1) & 0xFFFF), h = (int16_t)(A(c, 1) >> 16);
    if (!A(c, 2)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    R32(c, (uint32_t)point_to_offset(t, CGPointMake(h, v), A(c, 2)));
}

static double units(struct txn *t, uint32_t unit, int32_t n, int vertical)
{
    CGRect area = text_area(t);
    if (unit == 0) return n;
    if (unit == 2) return n * (vertical ? area.size.height : area.size.width);
    if (!vertical) return n * 16.0;
    layout_ensure(t);
    int k = txn_line_of(t, txn_point_offset(t, CGPointMake(area.origin.x, area.origin.y)));
    double total = 0;
    for (int i = 0; i < abs(n); ++i) {
        int j = n > 0 ? k - 1 - i : k + i;
        if (j < 0 || j >= t->nlines) break;
        total += t->lines[j].height;
    }
    return n > 0 ? total : -total;
}

BRIDGE(b_TXNScroll)
{
    OBJ(t);
    int32_t dv = A(c, 3) ? (int32_t)gr32(A(c, 3)) : 0, dh = A(c, 4) ? (int32_t)gr32(A(c, 4)) : 0;
    double mv = 0, mh = 0;
    txn_scroll_by(t, units(t, A(c, 1), dv, 1), units(t, A(c, 2), dh, 0), &mv, &mh);
    if (A(c, 3)) gw32(A(c, 3), (uint32_t)(int32_t)lround(mv));
    if (A(c, 4)) gw32(A(c, 4), (uint32_t)(int32_t)lround(mh));
    R32(c, noErr);
}

BRIDGE(b_TXNRegisterScrollInfoProc)
{
    OBJ_VOID(t);
    t->scroll_proc = A(c, 1);
    t->scroll_refcon = A(c, 2);
    t->has_reported[0] = t->has_reported[1] = 0;
    report_scroll(t);
}

BRIDGE(b_TXNSetScrollbarState)
{
    OBJ(t);
    if (t->owner) {
        R32(c, (uint32_t)TE_DISABLED);
        return;
    }
    t->sb_always = A(c, 1) == 1;
    txn_sync_scrollbars(t);
    R32(c, noErr);
}

BRIDGE(b_TXNActivate)
{
    OBJ(t);
    if (A(c, 1) != 0) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    t->sb_always = A(c, 2) == 1;
    txn_sync_scrollbars(t);
    R32(c, noErr);
}

BRIDGE(b_TXNDraw)
{
    OBJ_VOID(t);
    if (t->owner) return;
    txn_draw(t, A(c, 1), 1, 1, NULL);
}

BRIDGE(b_TXNDrawObject)
{
    OBJ(t);
    if (t->owner) {
        R32(c, (uint32_t)TE_DISABLED);
        return;
    }
    uint32_t items = A(c, 2);
    CGRect clip = A(c, 1) ? CGRectIntersection(guest_hirect(A(c, 1)), t->view) : t->view;
    if (items & 6) txn_draw(t, 0, (items & 4) != 0, (items & 1) != 0, &clip);
    else if (items & 1) txn_draw(t, 0, 0, 1, &clip);
    R32(c, noErr);
}

BRIDGE(b_TXNUpdate)
{
    OBJ_VOID(t);
    if (t->owner || !t->window) return;
    int ok = 0;
    uint32_t w = t->window;
    ctl_guest_call("_BeginUpdate", &w, 1, &ok);
    txn_draw(t, 0, 1, 1, NULL);
    ctl_guest_call("_EndUpdate", &w, 1, &ok);
}

BRIDGE(b_TXNForceUpdate)
{
    OBJ_VOID(t);
    struct cwindow *w = carbon_window(t->window);
    if (t->owner || !w) return;
    if (carbon_window_is_compositing(w)) {
        ctl_mark_window_rect(w, t->view);
        return;
    }
    int16_t r[4];
    ctl_rect_to_qd(t->view, r);
    struct qrgn *g = wm_rgn_new();
    wm_rgn_rect(g, r);
    carbon_window_inval_local(w, g);
    wm_rgn_free(g);
}

static int32_t text_box(CFStringRef text, uint32_t box, uint32_t atsu, uint32_t options)
{
    if (!text || !box) return paramErr;
    uint32_t tags = options ? gr32(options) : 0;
    int32_t flush = options ? (int32_t)gr32(options + 4) : 0;
    double rotation = options && (tags & 8) ? (int32_t)gr32(options + 12) / 65536.0 : 0;
    CGContextRef given = options && (tags & 0x80) ? (CGContextRef)s32_cf_from_guest(gr32(options + 16)) : NULL;
    int16_t r[4];
    memcpy(r, g2h(box), 8);
    struct txn tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.tab_value = 36;
    tmp.nowrap = (tags & 0x200) != 0;
    tmp.dest = CGRectMake(r[1], r[0], r[3] - r[1], r[2] - r[0]);
    tmp.view = tmp.dest;
    if (tags & 1) {
        tmp.has_flush_atsu = 1;
        tmp.atsu_flush = (uint32_t)flush;
    }
    if ((tags & 2) && options && (int32_t)gr32(options + 8) > 0) tmp.just = 8;
    uint32_t port = ctl_current_port();
    struct tstyle st;
    memset(&st, 0, sizeof(st));
    st.encoding = 0x100;
    int16_t font = 0, face = 0, size = 12, mode = 0;
    if (port) ctl_port_text(port, &font, &face, &size, &mode);
    st.family = font ? font : s32_font_app_family();
    st.face = (uint8_t)face;
    st.size = (size > 0 ? size : 12) << 16;
    if (port) ctl_port_fg(port, st.color);
    int sid = style_intern(&st);
    if (atsu) sid = mlte_style_from_atsu(atsu, sid);
    CFIndex n = CFStringGetLength(text);
    UniChar *u = malloc(sizeof(UniChar) * (size_t)(n ? n : 1));
    CFStringGetCharacters(text, CFRangeMake(0, n), u);
    tmp.text = u;
    tmp.len = tmp.cap = (uint32_t)n;
    tmp.sid = malloc(sizeof(uint32_t) * (size_t)(n ? n : 1));
    tmp.obj = calloc((size_t)(n ? n : 1), sizeof(struct tobj *));
    for (CFIndex k = 0; k < n; ++k) tmp.sid[k] = (uint32_t)sid;
    tmp.bg[0] = tmp.bg[1] = tmp.bg[2] = 0xFFFF;
    layout_ensure(&tmp);
    if (!(tags & 0x40)) {
        CGContextRef cg = given;
        struct ctl_cg s;
        memset(&s, 0, sizeof(s));
        if (!cg && port) {
            struct qrgn *g = NULL;
            if (!rotation) {
                g = wm_rgn_new();
                wm_rgn_rect(g, r);
            }
            cg = ctl_cg_begin(&s, port, g, 1);
            if (g) wm_rgn_free(g);
        }
        if (cg) {
            CGContextSaveGState(cg);
            if (given) {
                CGContextTranslateCTM(cg, 0, 0);
            }
            if (rotation) {
                CGPoint mid = CGPointMake(CGRectGetMidX(tmp.dest), CGRectGetMidY(tmp.dest));
                CGContextTranslateCTM(cg, mid.x, mid.y);
                CGContextRotateCTM(cg, -rotation * M_PI / 180);
                CGContextTranslateCTM(cg, -mid.x, -mid.y);
                tmp.view = CGRectInfinite;
            }
            tmp.sel_on = 0;
            draw_into(&tmp, cg, port, 0, NULL, 0);
            CGContextRestoreGState(cg);
            if (!given) ctl_cg_end(&s);
        }
    }
    if (!(tags & 0x20)) {
        r[3] = (int16_t)(r[1] + (int16_t)ceil(tmp.text_width - 0.001));
        r[2] = (int16_t)(r[0] + (int16_t)ceil(tmp.text_height - 0.001));
        memcpy(g2h(box), r, 8);
    }
    for (int k = 0; k < tmp.nlines; ++k)
        if (tmp.lines[k].ct) CFRelease(tmp.lines[k].ct);
    free(tmp.lines);
    free(u);
    free(tmp.sid);
    free(tmp.obj);
    return noErr;
}

BRIDGE(b_TXNDrawUnicodeTextBox)
{
    if (!A(c, 0) || !A(c, 2)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    CFStringRef s = CFStringCreateWithCharacters(NULL, AP(c, 0), (CFIndex)A(c, 1));
    R32(c, (uint32_t)text_box(s, A(c, 2), A(c, 3), A(c, 4)));
    if (s) CFRelease(s);
}

BRIDGE(b_TXNDrawCFStringTextBox)
{
    CFTypeRef s = A(c, 0) ? s32_cf_from_guest(A(c, 0)) : NULL;
    if (!s || CFGetTypeID(s) != CFStringGetTypeID()) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    R32(c, (uint32_t)text_box(s, A(c, 1), A(c, 2), A(c, 3)));
}

static const struct bridge_def defs[] = {
    BFN("_TXNGetHIRect", b_TXNGetHIRect),
    BFN("_TXNGetViewRect", b_TXNGetViewRect),
    BFN("_TXNGetRectBounds", b_TXNGetRectBounds),
    BFN("_TXNSetHIRectBounds", b_TXNSetHIRectBounds),
    BFN("_TXNSetRectBounds", b_TXNSetRectBounds),
    BFN("_TXNSetViewRect", b_TXNSetViewRect),
    BFN("_TXNSetFrameBounds", b_TXNSetFrameBounds),
    BFN("_TXNResizeFrame", b_TXNResizeFrame),
    BFN("_TXNRecalcTextLayout", b_TXNRecalcTextLayout),
    BFN("_TXNGetLineCount", b_TXNGetLineCount),
    BFN("_TXNGetLineMetrics", b_TXNGetLineMetrics),
    BFN("_TXNOffsetToHIPoint", b_TXNOffsetToHIPoint),
    BFN("_TXNHIPointToOffset", b_TXNHIPointToOffset),
    BFN("_TXNOffsetToPoint", b_TXNOffsetToPoint),
    BFN("_TXNPointToOffset", b_TXNPointToOffset),
    BFN("_TXNScroll", b_TXNScroll),
    BFN("_TXNRegisterScrollInfoProc", b_TXNRegisterScrollInfoProc),
    BFN("_TXNSetScrollbarState", b_TXNSetScrollbarState),
    BFN("_TXNActivate", b_TXNActivate),
    BFN("_TXNDraw", b_TXNDraw),
    BFN("_TXNDrawObject", b_TXNDrawObject),
    BFN("_TXNUpdate", b_TXNUpdate),
    BFN("_TXNForceUpdate", b_TXNForceUpdate),
    BFN("_TXNDrawUnicodeTextBox", b_TXNDrawUnicodeTextBox),
    BFN("_TXNDrawCFStringTextBox", b_TXNDrawCFStringTextBox),
};

void mlte_layout_register(void) { bridge_register(defs, sizeof(defs) / sizeof(defs[0])); }
