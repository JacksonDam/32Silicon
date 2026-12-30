#include <CoreGraphics/CoreGraphics.h>

#include "qd_internal.h"

#include <math.h>
#include <stdlib.h>

void s32_host_hilite_rgb(uint16_t out[3]);

static uint8_t hilite_mode = 0x80;
static uint16_t hilite_rgb[3];
static int hilite_rgb_known;

uint8_t qd_hilite_mode(void) { return hilite_mode; }
void qd_hilite_done(void) { hilite_mode |= 0x80; }

void qd_hilite_rgb(uint16_t out[3])
{
    if (!hilite_rgb_known) {
        hilite_rgb[0] = hilite_rgb[1] = 0xffff;
        hilite_rgb[2] = 0;
        s32_host_hilite_rgb(hilite_rgb);
        hilite_rgb_known = 1;
    }
    memcpy(out, hilite_rgb, sizeof(hilite_rgb));
}

static void read_rgb(uint32_t address, uint16_t out[3])
{
    for (int k = 0; k < 3; ++k) out[k] = gr16(address + 2 * (uint32_t)k);
}

static void write_rgb(uint32_t address, const uint16_t in[3])
{
    for (int k = 0; k < 3; ++k) gw16(address + 2 * (uint32_t)k, in[k]);
}

static int pen_mode(uint32_t rec)
{
    int m = gr16(rec + P_PNMODE) & (QD_DITHER - 1);
    if (m >= QD_BLEND + 8 && m <= QD_AD_MIN + 8) m -= 8;
    return m;
}

static void pen_size(uint32_t rec, int *pw, int *ph)
{
    *ph = (int16_t)gr16(rec + P_PNSIZE);
    *pw = (int16_t)gr16(rec + P_PNSIZE + 2);
}

static void verb_paint(uint32_t port, int verb, const struct qrgn *interior, const struct qrgn *frame)
{
    uint32_t rec = qd_rec(port);
    if (!rec) return;
    if ((int16_t)gr16(rec + P_PNVIS) < 0) {
        qd_hilite_done();
        return;
    }
    switch (verb) {
    case VERB_FRAME:
        qd_paint_region(port, frame, gr32(rec + P_PNPAT), pen_mode(rec), 0);
        break;
    case VERB_PAINT:
        qd_paint_region(port, interior, gr32(rec + P_PNPAT), pen_mode(rec), 0);
        break;
    case VERB_ERASE:
        qd_paint_region(port, interior, gr32(rec + P_BKPAT), QD_PAT_COPY, 0);
        break;
    case VERB_INVERT:
        qd_paint_region(port, interior, 0, QD_PAT_XOR, 1);
        break;
    case VERB_FILL:
        qd_paint_region(port, interior, gr32(rec + P_FILLPAT), QD_PAT_COPY, 0);
        break;
    }
}

/* The half width of an oval's row, in half pixels: 0 or 1 at the narrowest, and -1 for a row of an even oval that has no pixels. */
static int64_t oval_row(int64_t w, int64_t h, int64_t row, int64_t half)
{
    int64_t ratio = (h << 16) / w, y = 2 * row + 1 - h;
    __int128 k = (__int128)ratio * ratio, limit = (__int128)(h * h - y * y) << 32;
    while ((half + 1) * (half + 1) * k < limit) half += 2;
    while (half > 0 && half * half * k > limit + ((__int128)1 << 32)) half -= 2;
    return half;
}

static void round_region(const int16_t r[4], int ow, int oh, int inner, struct qrgn *out)
{
    int w = r[3] - r[1], h = r[2] - r[0];
    if (w <= 0 || h <= 0) {
        qrgn_clear(out);
        return;
    }
    if (ow > w) ow = w;
    if (oh > h) oh = h;
    if (oh < 0) oh = 0;
    if (ow <= 0 || (!oh && !inner)) {
        qrgn_rect16(out, r);
        return;
    }
    struct qrgn_builder b;
    qrgn_begin(&b, out);
    int64_t half = (ow & 1) - 1;
    for (int i = 0, row = 0; i < h; ++i) {
        if (i < oh / 2 || i >= h - (oh - oh / 2)) half = oval_row(ow, oh, row++, half);
        int inset = (int)((ow - 1 - half) / 2);
        if (inset < 0 && !inner) inset = 0;
        if (2 * inset < w) qrgn_span(&b, r[1] + inset, r[3] - inset);
        qrgn_row(&b, r[0] + i, r[0] + i + 1);
    }
    qrgn_end(&b);
}

static void oval_region(const int16_t r[4], int inner, struct qrgn *out)
{
    round_region(r, r[3] - r[1], r[2] - r[0], inner, out);
}

static int ray_column(const int16_t r[4], int angle, int row)
{
    double slope = trunc(tan(angle % 360 * M_PI / 180) * (r[3] - r[1]) / (r[2] - r[0]) * 65536);
    double h = floor((r[3] - r[1]) / 2 - slope * (row - (r[2] - r[0]) / 2) / 65536);
    return h < 0 ? r[1] : h > r[3] - r[1] ? r[3] : r[1] + (int)h;
}

static void keep_wedge(struct qrgn *rgn, const int16_t r[4], int start, int arc)
{
    if (arc >= 360 || arc <= -360 || qrgn_empty(rgn)) return;
    struct qrgn wedge;
    qrgn_init(&wedge);
    struct qrgn_builder b;
    qrgn_begin(&b, &wedge);
    int from = (arc >= 0 ? start : start + arc) % 360, h = r[2] - r[0];
    if (from < 0) from += 360;
    int to = from + abs(arc);
    for (int row = 0; arc && row < h; ++row) {
        int upper = row < h / 2, spans[3][2], n = 0;
        for (int side = upper ? -90 : 90; side < to; side += 360) {
            int first = from > side ? from : side, last = to < side + 180 ? to : side + 180;
            if (first >= last) continue;
            int left = upper ? first : last, right = upper ? last : first;
            spans[n][0] = left == (upper ? side : side + 180) ? r[1] : ray_column(r, left, row);
            spans[n][1] = right == (upper ? side + 180 : side) ? r[3] : ray_column(r, right, row);
            if (spans[n][0] < spans[n][1]) ++n;
        }
        for (int k = n - 1; k >= 0; --k) qrgn_span(&b, spans[k][0], spans[k][1]);
        qrgn_row(&b, r[0] + row, r[0] + row + 1);
    }
    qrgn_end(&b);
    qrgn_op(rgn, &wedge, RGN_SECT, rgn);
    qrgn_free(&wedge);
}

static void inset_rect(const int16_t r[4], int dh, int dv, int16_t out[4])
{
    out[0] = qd_clamp16(r[0] + dv);
    out[1] = qd_clamp16(r[1] + dh);
    out[2] = qd_clamp16(r[2] - dv);
    out[3] = qd_clamp16(r[3] - dh);
}

static void line_region(int h0, int v0, int h1, int v1, int pw, int ph, struct qrgn *out)
{
    if (pw < 0 || ph < 0 || !(pw | ph)) {
        qrgn_clear(out);
        return;
    }
    if (h0 == h1 || v0 == v1) {
        qrgn_rect(out, h0 < h1 ? v0 < v1 ? v0 : v1 : v0 < v1 ? v0 : v1, h0 < h1 ? h0 : h1,
                  (v0 > v1 ? v0 : v1) + ph, (h0 > h1 ? h0 : h1) + pw);
        return;
    }
    if (v0 > v1) {
        int h = h0, v = v0;
        h0 = h1, v0 = v1;
        h1 = h, v1 = v;
    }
    int ymin = v0, ymax = v1, dh = h1 - h0, dv = v1 - v0;
    int *lo = malloc(sizeof(int) * (size_t)(dv + 1)), *hi = malloc(sizeof(int) * (size_t)(dv + 1));
    for (int k = 0; k <= dv; ++k) {
        int before = k ? qd_line_column(h0, h1, dv, k - 1) : h0, here = k < dv ? qd_line_column(h0, h1, dv, k) : h1;
        if (dh < dv && -dh <= dv) {
            lo[k] = hi[k] = qd_line_column(h0, h1, dv, k);
        } else if (dh > 0) {
            lo[k] = before;
            hi[k] = k < dv ? here - 1 : h1;
        } else {
            lo[k] = k < dv ? here + 1 : h1;
            hi[k] = before;
        }
    }
    struct qrgn_builder b;
    qrgn_begin(&b, out);
    for (int row = ymin; row < ymax + ph; ++row) {
        int left = 1 << 30, right = -(1 << 30);
        for (int yy = row - ph + 1; yy <= row; ++yy) {
            if (yy < ymin || yy > ymax) continue;
            if (lo[yy - ymin] < left) left = lo[yy - ymin];
            if (hi[yy - ymin] > right) right = hi[yy - ymin];
        }
        if (right >= left) qrgn_span(&b, left, right + pw);
        qrgn_row(&b, row, row + 1);
    }
    qrgn_end(&b);
    free(lo);
    free(hi);
}

static int poly_points(uint32_t poly, int16_t (**out)[2])
{
    *out = NULL;
    if (!poly || !gr32(poly)) return 0;
    uint32_t p = gr32(poly);
    int size = gr16(p);
    uint32_t handle = s32_handle_size(poly);
    if (handle && (uint32_t)size > handle) size = (int)handle;
    int n = size > 10 ? (size - 10) / 4 : 0;
    *out = calloc((size_t)(n ? n : 1), sizeof(**out));
    for (int k = 0; k < n; ++k) {
        (*out)[k][1] = (int16_t)gr16(p + 10 + 4 * (uint32_t)k);
        (*out)[k][0] = (int16_t)gr16(p + 12 + 4 * (uint32_t)k);
    }
    return n;
}

static void poly_region(uint32_t poly, struct qrgn *out)
{
    int16_t (*pts)[2];
    int n = poly_points(poly, &pts);
    struct qcross x = {0};
    for (int k = 0; k + 1 < n; ++k) qcross_line(&x, pts[k][0], pts[k][1], pts[k + 1][0], pts[k + 1][1]);
    if (n > 2) qcross_line(&x, pts[n - 1][0], pts[n - 1][1], pts[0][0], pts[0][1]);
    qcross_region(&x, out);
    qcross_free(&x);
    free(pts);
}

static void poly_frame_region(uint32_t poly, int pw, int ph, struct qrgn *out)
{
    int16_t (*pts)[2];
    int n = poly_points(poly, &pts);
    qrgn_clear(out);
    struct qrgn line;
    qrgn_init(&line);
    for (int k = 0; k + 1 < n; ++k) {
        line_region(pts[k][0], pts[k][1], pts[k + 1][0], pts[k + 1][1], pw, ph, &line);
        qrgn_op(out, &line, RGN_UNION, out);
    }
    qrgn_free(&line);
    free(pts);
}

static void poly_bbox(uint32_t poly)
{
    if (!poly || !gr32(poly)) return;
    int16_t (*pts)[2];
    int n = poly_points(poly, &pts);
    int16_t box[4] = {0, 0, 0, 0};
    for (int k = 0; k < n; ++k) {
        if (!k || pts[k][1] < box[0]) box[0] = pts[k][1];
        if (!k || pts[k][0] < box[1]) box[1] = pts[k][0];
        if (!k || pts[k][1] > box[2]) box[2] = pts[k][1];
        if (!k || pts[k][0] > box[3]) box[3] = pts[k][0];
    }
    qd_write_rect(gr32(poly) + 2, box);
    free(pts);
}

static void poly_add(uint32_t poly, int h, int v)
{
    uint32_t size = gr16(gr32(poly));
    if (size + 4 > 32766) return;
    if (s32_handle_size(poly) < size + 4 && s32_handle_resize(poly, size + 4)) return;
    uint32_t p = gr32(poly);
    gw16(p + size, (uint16_t)v);
    gw16(p + size + 2, (uint16_t)h);
    gw16(p, (uint16_t)(size + 4));
}

static void frame_of(struct qrgn *shape, const struct qrgn *inner, struct qrgn *out)
{
    qrgn_op(shape, inner, RGN_DIFF, out);
}

void qd_std_rect(int verb, const int16_t r[4])
{
    uint32_t port = qt_current_port(), rec = qd_rec(port);
    if (!rec) return;
    struct qrgn shape, frame;
    qrgn_init(&shape);
    qrgn_init(&frame);
    qrgn_rect16(&shape, r);
    if (verb == VERB_FRAME && qd_collecting(rec)) {
        qd_collect_region(rec, &shape);
        qrgn_free(&shape);
        return;
    }
    qd_pic_shape(rec, 0, verb, r, 0, 0);
    if (verb == VERB_FRAME) {
        int pw, ph;
        int16_t in[4];
        pen_size(rec, &pw, &ph);
        inset_rect(r, pw, ph, in);
        struct qrgn inner;
        qrgn_init(&inner);
        qrgn_rect16(&inner, in);
        frame_of(&shape, &inner, &frame);
        qrgn_free(&inner);
    }
    verb_paint(port, verb, &shape, &frame);
    qrgn_free(&shape);
    qrgn_free(&frame);
}

void qd_std_oval(int verb, const int16_t r[4])
{
    uint32_t port = qt_current_port(), rec = qd_rec(port);
    if (!rec) return;
    struct qrgn shape, frame;
    qrgn_init(&shape);
    qrgn_init(&frame);
    oval_region(r, 0, &shape);
    if (verb == VERB_FRAME && qd_collecting(rec)) {
        qd_collect_region(rec, &shape);
        qrgn_free(&shape);
        return;
    }
    qd_pic_shape(rec, 2, verb, r, 0, 0);
    if (verb == VERB_FRAME) {
        int pw, ph;
        int16_t in[4];
        pen_size(rec, &pw, &ph);
        inset_rect(r, pw, ph, in);
        struct qrgn inner;
        qrgn_init(&inner);
        oval_region(in, 1, &inner);
        frame_of(&shape, &inner, &frame);
        qrgn_free(&inner);
    }
    verb_paint(port, verb, &shape, &frame);
    qrgn_free(&shape);
    qrgn_free(&frame);
}

void qd_std_rrect(int verb, const int16_t r[4], int ow, int oh)
{
    uint32_t port = qt_current_port(), rec = qd_rec(port);
    if (!rec) return;
    struct qrgn shape, frame;
    qrgn_init(&shape);
    qrgn_init(&frame);
    round_region(r, ow, oh, 0, &shape);
    if (verb == VERB_FRAME && qd_collecting(rec)) {
        qd_collect_region(rec, &shape);
        qrgn_free(&shape);
        return;
    }
    qd_pic_shape(rec, 1, verb, r, ow, oh);
    if (verb == VERB_FRAME) {
        int pw, ph;
        int16_t in[4];
        pen_size(rec, &pw, &ph);
        inset_rect(r, pw, ph, in);
        struct qrgn inner;
        qrgn_init(&inner);
        round_region(in, ow - 2 * pw, oh - 2 * ph, ow > 0 && oh > 0, &inner);
        frame_of(&shape, &inner, &frame);
        qrgn_free(&inner);
    }
    verb_paint(port, verb, &shape, &frame);
    qrgn_free(&shape);
    qrgn_free(&frame);
}

void qd_std_arc(int verb, const int16_t r[4], int start, int arc)
{
    uint32_t port = qt_current_port(), rec = qd_rec(port);
    if (!rec) return;
    struct qrgn shape, frame;
    qrgn_init(&shape);
    qrgn_init(&frame);
    qd_pic_shape(rec, 3, verb, r, start, arc);
    oval_region(r, 0, &shape);
    if (verb == VERB_FRAME) {
        int pw, ph;
        int16_t in[4];
        pen_size(rec, &pw, &ph);
        inset_rect(r, pw, ph, in);
        struct qrgn inner;
        qrgn_init(&inner);
        oval_region(in, 1, &inner);
        frame_of(&shape, &inner, &frame);
        qrgn_free(&inner);
        keep_wedge(&frame, r, start, arc);
    } else {
        keep_wedge(&shape, r, start, arc);
    }
    verb_paint(port, verb, &shape, &frame);
    qrgn_free(&shape);
    qrgn_free(&frame);
}

void qd_std_poly(int verb, uint32_t poly)
{
    uint32_t port = qt_current_port(), rec = qd_rec(port);
    if (!rec || !poly || !gr32(poly)) return;
    struct qrgn shape, frame;
    qrgn_init(&shape);
    qrgn_init(&frame);
    if (verb == VERB_FRAME && qd_collecting(rec)) {
        int16_t (*pts)[2];
        int n = poly_points(poly, &pts);
        for (int k = 0; k + 1 < n; ++k) qd_collect_line(rec, pts[k][0], pts[k][1], pts[k + 1][0], pts[k + 1][1]);
        free(pts);
        return;
    }
    qd_pic_poly(rec, verb, poly);
    if (verb == VERB_FRAME) {
        int pw, ph;
        pen_size(rec, &pw, &ph);
        poly_frame_region(poly, pw, ph, &frame);
    } else {
        poly_region(poly, &shape);
    }
    verb_paint(port, verb, &shape, &frame);
    qrgn_free(&shape);
    qrgn_free(&frame);
}

void qd_std_rgn(int verb, uint32_t rgn)
{
    uint32_t port = qt_current_port(), rec = qd_rec(port);
    if (!rec || !rgn) return;
    struct qrgn shape, frame;
    qrgn_init(&shape);
    qrgn_init(&frame);
    qd_rgn_read(rgn, &shape);
    if (verb == VERB_FRAME && qd_collecting(rec)) {
        qd_collect_region(rec, &shape);
        qrgn_free(&shape);
        return;
    }
    qd_pic_rgn(rec, verb, rgn);
    if (verb == VERB_FRAME) {
        int pw, ph;
        pen_size(rec, &pw, &ph);
        struct qrgn inner;
        qrgn_init(&inner);
        qrgn_copy(&inner, &shape);
        qrgn_inset(&inner, pw, ph);
        frame_of(&shape, &inner, &frame);
        qrgn_free(&inner);
    }
    verb_paint(port, verb, &shape, &frame);
    qrgn_free(&shape);
    qrgn_free(&frame);
}

void qd_std_line(int h1, int v1)
{
    uint32_t port = qt_current_port(), rec = qd_rec(port);
    if (!rec) return;
    int h0 = (int16_t)gr16(rec + P_PNLOC + 2), v0 = (int16_t)gr16(rec + P_PNLOC);
    qd_collect_line(rec, h0, v0, h1, v1);
    uint32_t poly = gr32(rec + P_POLYSAVE);
    if (!qd_collecting(rec) && !poly) qd_pic_line(rec, h0, v0, h1, v1);
    if (poly && gr32(poly)) {
        if (gr16(gr32(poly)) <= 10) poly_add(poly, h0, v0);
        poly_add(poly, h1, v1);
    }
    int pw, ph;
    pen_size(rec, &pw, &ph);
    if ((int16_t)gr16(rec + P_PNVIS) >= 0) {
        struct qrgn line;
        qrgn_init(&line);
        line_region(h0, v0, h1, v1, pw, ph, &line);
        qd_paint_region(port, &line, gr32(rec + P_PNPAT), pen_mode(rec), 0);
        qrgn_free(&line);
    }
    gw16(rec + P_PNLOC, (uint16_t)v1);
    gw16(rec + P_PNLOC + 2, (uint16_t)h1);
}

uint32_t qd_port_proc(uint32_t rec, uint32_t offset, const char *standard)
{
    uint32_t procs = rec ? gr32(rec + P_PROCS) : 0;
    uint32_t proc = procs ? gr32(procs + offset) : 0;
    if (!proc || proc == bridge_lookup(standard)) return 0;
    return proc;
}

static uint32_t guest_rect(const int16_t r[4])
{
    uint32_t g = gcalloc(1, 8);
    if (g) qd_write_rect(g, r);
    return g;
}

static void call_shape(uint32_t proc, int verb, const int16_t r[4], int count, uint32_t a, uint32_t b)
{
    uint32_t rect = guest_rect(r);
    uint32_t args[4] = {(uint32_t)verb, rect, a, b};
    cpu_call(proc, args, (unsigned)count);
    gfree(rect);
}

void qd_do_rect(int verb, const int16_t r[4])
{
    uint32_t proc = qd_port_proc(qd_current_rec(), 8, "_StdRect");
    if (proc) call_shape(proc, verb, r, 2, 0, 0);
    else qd_std_rect(verb, r);
}

void qd_do_rrect(int verb, const int16_t r[4], int ow, int oh)
{
    if (ow > r[3] - r[1]) ow = r[3] - r[1];
    if (oh > r[2] - r[0]) oh = r[2] - r[0];
    uint32_t proc = qd_port_proc(qd_current_rec(), 12, "_StdRRect");
    if (proc) call_shape(proc, verb, r, 4, (uint32_t)ow, (uint32_t)oh);
    else qd_std_rrect(verb, r, ow, oh);
}

void qd_do_oval(int verb, const int16_t r[4])
{
    uint32_t proc = qd_port_proc(qd_current_rec(), 16, "_StdOval");
    if (proc) call_shape(proc, verb, r, 2, 0, 0);
    else qd_std_oval(verb, r);
}

void qd_do_arc(int verb, const int16_t r[4], int start, int arc)
{
    uint32_t proc = qd_port_proc(qd_current_rec(), 20, "_StdArc");
    if (proc) call_shape(proc, verb, r, 4, (uint32_t)start, (uint32_t)arc);
    else qd_std_arc(verb, r, start, arc);
}

void qd_do_poly(int verb, uint32_t poly)
{
    uint32_t proc = qd_port_proc(qd_current_rec(), 24, "_StdPoly");
    uint32_t args[2] = {(uint32_t)verb, poly};
    if (proc) cpu_call(proc, args, 2);
    else qd_std_poly(verb, poly);
}

void qd_do_rgn(int verb, uint32_t rgn)
{
    uint32_t proc = qd_port_proc(qd_current_rec(), 28, "_StdRgn");
    uint32_t args[2] = {(uint32_t)verb, rgn};
    if (proc) cpu_call(proc, args, 2);
    else qd_std_rgn(verb, rgn);
}

void qd_do_line(int h, int v)
{
    uint32_t rec = qd_current_rec();
    uint32_t proc = qd_port_proc(rec, 4, "_StdLine");
    if (!proc) {
        qd_std_line(h, v);
        return;
    }
    uint32_t args[1] = {(uint32_t)(uint16_t)h << 16 | (uint16_t)v};
    cpu_call(proc, args, 1);
    rec = qd_current_rec();
    if (rec) {
        gw16(rec + P_PNLOC, (uint16_t)v);
        gw16(rec + P_PNLOC + 2, (uint16_t)h);
    }
}

void qd_do_comment(int kind, int size, uint32_t handle)
{
    uint32_t rec = qd_current_rec();
    uint32_t proc = qd_port_proc(rec, 36, "_StdComment");
    uint32_t args[3] = {(uint32_t)kind, (uint32_t)size, handle};
    if (proc) cpu_call(proc, args, 3);
    else qd_std_comment(rec, kind, size, handle);
}

void qd_put_pic_bytes(uint32_t rec, const void *bytes, uint32_t n)
{
    uint32_t proc = qd_port_proc(rec, 48, "_StdPutPic");
    if (!proc) {
        qd_std_put_pic(rec, bytes, n);
        return;
    }
    const uint8_t *p = bytes;
    while (n) {
        uint32_t chunk = n > 32000 ? 32000 : n;
        uint32_t scratch = gmemdup(p, chunk);
        uint32_t args[2] = {scratch, chunk};
        cpu_call(proc, args, 2);
        gfree(scratch);
        p += chunk;
        n -= chunk;
    }
}

void qd_set_pattern_bits(uint32_t rec, int which, const uint8_t bits[8])
{
    static const uint32_t fields[3] = {P_PNPAT, P_BKPAT, P_FILLPAT};
    uint32_t own = rec ? qd_port_own_pixpat(rec, which) : 0;
    if (!own || !gr32(own)) return;
    uint32_t p = gr32(own);
    gw16(p, 0);
    gw16(p + 14, 0xffff);
    memcpy(g2h(p + 20), bits, 8);
    gw32(rec + fields[which], own);
}

static void set_bit_pattern(uint32_t rec, int which, uint32_t field, uint32_t pattern)
{
    if (!rec || !pattern) return;
    uint32_t own = qd_port_own_pixpat(rec, which);
    if (!own || !gr32(own)) return;
    uint32_t p = gr32(own);
    gw16(p, 0);
    gw16(p + 14, 0xffff);
    memcpy(g2h(p + 20), g2h(pattern), 8);
    gw32(rec + field, own);
}

void qd_set_pen_pattern(uint32_t rec, uint32_t pattern) { set_bit_pattern(rec, 0, P_PNPAT, pattern); }

static void rect_arg(uint32_t address, int16_t r[4])
{
    if (address) qd_read_rect(address, r);
    else memset(r, 0, 8);
}

BRIDGE(b_FrameRect)
{
    int16_t r[4];
    rect_arg(A(c, 0), r);
    qd_do_rect(VERB_FRAME, r);
}

BRIDGE(b_PaintRect)
{
    int16_t r[4];
    rect_arg(A(c, 0), r);
    qd_do_rect(VERB_PAINT, r);
}

BRIDGE(b_EraseRect)
{
    int16_t r[4];
    rect_arg(A(c, 0), r);
    qd_do_rect(VERB_ERASE, r);
}

BRIDGE(b_InvertRect)
{
    int16_t r[4];
    rect_arg(A(c, 0), r);
    qd_do_rect(VERB_INVERT, r);
}

BRIDGE(b_FillRect)
{
    int16_t r[4];
    rect_arg(A(c, 0), r);
    set_bit_pattern(qd_current_rec(), 2, P_FILLPAT, A(c, 1));
    qd_do_rect(VERB_FILL, r);
}

static void oval_verb(struct gcall *c, int verb, uint32_t pattern)
{
    int16_t r[4];
    rect_arg(A(c, 0), r);
    if (verb == VERB_FILL) set_bit_pattern(qd_current_rec(), 2, P_FILLPAT, pattern);
    qd_do_oval(verb, r);
}

BRIDGE(b_FrameOval) { oval_verb(c, VERB_FRAME, 0); }
BRIDGE(b_PaintOval) { oval_verb(c, VERB_PAINT, 0); }
BRIDGE(b_EraseOval) { oval_verb(c, VERB_ERASE, 0); }
BRIDGE(b_InvertOval) { oval_verb(c, VERB_INVERT, 0); }
BRIDGE(b_FillOval) { oval_verb(c, VERB_FILL, A(c, 1)); }

static void rrect_verb(struct gcall *c, int verb, uint32_t pattern)
{
    int16_t r[4];
    rect_arg(A(c, 0), r);
    if (verb == VERB_FILL) set_bit_pattern(qd_current_rec(), 2, P_FILLPAT, pattern);
    qd_do_rrect(verb, r, (int16_t)A(c, 1), (int16_t)A(c, 2));
}

BRIDGE(b_FrameRoundRect) { rrect_verb(c, VERB_FRAME, 0); }
BRIDGE(b_PaintRoundRect) { rrect_verb(c, VERB_PAINT, 0); }
BRIDGE(b_EraseRoundRect) { rrect_verb(c, VERB_ERASE, 0); }
BRIDGE(b_InvertRoundRect) { rrect_verb(c, VERB_INVERT, 0); }
BRIDGE(b_FillRoundRect) { rrect_verb(c, VERB_FILL, A(c, 3)); }

static void arc_verb(struct gcall *c, int verb, uint32_t pattern)
{
    int16_t r[4];
    rect_arg(A(c, 0), r);
    if (verb == VERB_FILL) set_bit_pattern(qd_current_rec(), 2, P_FILLPAT, pattern);
    qd_do_arc(verb, r, (int16_t)A(c, 1), (int16_t)A(c, 2));
}

BRIDGE(b_FrameArc) { arc_verb(c, VERB_FRAME, 0); }
BRIDGE(b_PaintArc) { arc_verb(c, VERB_PAINT, 0); }
BRIDGE(b_EraseArc) { arc_verb(c, VERB_ERASE, 0); }
BRIDGE(b_InvertArc) { arc_verb(c, VERB_INVERT, 0); }
BRIDGE(b_FillArc) { arc_verb(c, VERB_FILL, A(c, 3)); }

static void poly_verb(struct gcall *c, int verb, uint32_t pattern)
{
    if (verb == VERB_FILL) set_bit_pattern(qd_current_rec(), 2, P_FILLPAT, pattern);
    qd_do_poly(verb, A(c, 0));
}

BRIDGE(b_FramePoly) { poly_verb(c, VERB_FRAME, 0); }
BRIDGE(b_PaintPoly) { poly_verb(c, VERB_PAINT, 0); }
BRIDGE(b_ErasePoly) { poly_verb(c, VERB_ERASE, 0); }
BRIDGE(b_InvertPoly) { poly_verb(c, VERB_INVERT, 0); }
BRIDGE(b_FillPoly) { poly_verb(c, VERB_FILL, A(c, 1)); }

static void hide_pen(uint32_t rec, int delta)
{
    if (rec) gw16(rec + P_PNVIS, (uint16_t)((int16_t)gr16(rec + P_PNVIS) + delta));
}

BRIDGE(b_OpenPoly)
{
    uint32_t rec = qd_current_rec();
    uint32_t poly = s32_handle_new(10, 1);
    if (!rec || !poly) {
        R32(c, poly);
        return;
    }
    gw16(gr32(poly), 10);
    gw32(rec + P_POLYSAVE, poly);
    hide_pen(rec, -1);
    R32(c, poly);
}

BRIDGE(b_ClosePoly)
{
    uint32_t rec = qd_current_rec();
    if (!rec) return;
    uint32_t poly = gr32(rec + P_POLYSAVE);
    if (!poly) return;
    gw32(rec + P_POLYSAVE, 0);
    hide_pen(rec, 1);
    poly_bbox(poly);
}

BRIDGE(b_KillPoly) { s32_handle_dispose(A(c, 0)); }

BRIDGE(b_OffsetPoly)
{
    uint32_t poly = A(c, 0);
    if (!poly || !gr32(poly)) return;
    int dh = (int16_t)A(c, 1), dv = (int16_t)A(c, 2);
    uint32_t p = gr32(poly);
    int n = gr16(p) > 10 ? (gr16(p) - 10) / 4 : 0;
    for (int k = 0; k < n; ++k) {
        uint32_t at = p + 10 + 4 * (uint32_t)k;
        gw16(at, (uint16_t)((int16_t)gr16(at) + dv));
        gw16(at + 2, (uint16_t)((int16_t)gr16(at + 2) + dh));
    }
    int16_t box[4];
    qd_read_rect(p + 2, box);
    box[0] = (int16_t)(box[0] + dv);
    box[2] = (int16_t)(box[2] + dv);
    box[1] = (int16_t)(box[1] + dh);
    box[3] = (int16_t)(box[3] + dh);
    qd_write_rect(p + 2, box);
}

int qd_map_coordinate(int v, int from0, int from1, int to0, int to1)
{
    int64_t from = from1 - from0, to = (int64_t)(v - from0) * (to1 - to0);
    if (!from) return to0;
    if (from < 0) from = -from, to = -to;
    return (int)(to0 + (2 * to + (to < 0 ? -from : from)) / (2 * from));
}

BRIDGE(b_MapPoly)
{
    uint32_t poly = A(c, 0);
    if (!poly || !gr32(poly) || !A(c, 1) || !A(c, 2)) return;
    int16_t from[4], to[4];
    qd_read_rect(A(c, 1), from);
    qd_read_rect(A(c, 2), to);
    if (from[0] >= from[2] || from[1] >= from[3] || to[0] >= to[2] || to[1] >= to[3]) return;
    uint32_t p = gr32(poly);
    int n = gr16(p) > 10 ? (gr16(p) - 10) / 4 : 0;
    for (int k = 0; k < n; ++k) {
        uint32_t at = p + 10 + 4 * (uint32_t)k;
        int v = (int16_t)gr16(at), h = (int16_t)gr16(at + 2);
        gw16(at, (uint16_t)qd_clamp16(qd_map_coordinate(v, from[0], from[2], to[0], to[2])));
        gw16(at + 2, (uint16_t)qd_clamp16(qd_map_coordinate(h, from[1], from[3], to[1], to[3])));
    }
    poly_bbox(poly);
}

BRIDGE(b_PenPat) { qd_set_pen_pattern(qd_current_rec(), A(c, 0)); }
BRIDGE(b_BackPat) { set_bit_pattern(qd_current_rec(), 1, P_BKPAT, A(c, 0)); }
BRIDGE(b_HidePen) { hide_pen(qd_current_rec(), -1); }
BRIDGE(b_ShowPen) { hide_pen(qd_current_rec(), 1); }

BRIDGE(b_GetPortPenSize)
{
    uint32_t rec = qd_rec(A(c, 0));
    if (A(c, 1)) gw32(A(c, 1), rec ? gr32(rec + P_PNSIZE) : 0x00010001);
    R32(c, A(c, 1));
}

BRIDGE(b_SetPortPenSize)
{
    uint32_t rec = qd_rec(A(c, 0));
    if (rec) gw32(rec + P_PNSIZE, A(c, 1));
}

BRIDGE(b_GetPortPenMode)
{
    uint32_t rec = qd_rec(A(c, 0));
    R32(c, rec ? (uint32_t)(int32_t)(int16_t)gr16(rec + P_PNMODE) : QD_PAT_COPY);
}

BRIDGE(b_SetPortPenMode)
{
    uint32_t rec = qd_rec(A(c, 0));
    if (rec) gw16(rec + P_PNMODE, (uint16_t)A(c, 1));
}

BRIDGE(b_GetPortPenVisibility)
{
    uint32_t rec = qd_rec(A(c, 0));
    R32(c, rec ? (uint32_t)(int32_t)(int16_t)gr16(rec + P_PNVIS) : 0);
}

BRIDGE(b_OpColor)
{
    uint16_t v[3];
    if (!A(c, 0)) return;
    read_rgb(A(c, 0), v);
    qd_port_set_op_rgb(qd_current_rec(), 0, v);
}

BRIDGE(b_HiliteColor)
{
    uint16_t v[3];
    if (!A(c, 0)) return;
    read_rgb(A(c, 0), v);
    qd_port_set_op_rgb(qd_current_rec(), 1, v);
}

BRIDGE(b_GetPortOpColor)
{
    uint16_t v[3];
    qd_port_op_rgb(qd_rec(A(c, 0)), 0, v);
    if (A(c, 1)) write_rgb(A(c, 1), v);
    R32(c, A(c, 1));
}

BRIDGE(b_SetPortOpColor)
{
    uint16_t v[3];
    if (!A(c, 1)) return;
    read_rgb(A(c, 1), v);
    qd_port_set_op_rgb(qd_rec(A(c, 0)), 0, v);
}

BRIDGE(b_GetPortHiliteColor)
{
    uint16_t v[3];
    qd_port_op_rgb(qd_rec(A(c, 0)), 1, v);
    if (A(c, 1)) write_rgb(A(c, 1), v);
    R32(c, A(c, 1));
}

static int local_pixel(int h, int v, struct qt_pixels *px, uint32_t *port)
{
    *port = qt_current_port();
    if (!qt_port_pixels(*port, px)) return 0;
    return v >= px->bounds[0] && v < px->bounds[2] && h >= px->bounds[1] && h < px->bounds[3];
}

BRIDGE(b_GetCPixel)
{
    struct qt_pixels px;
    uint32_t port;
    int h = (int16_t)A(c, 0), v = (int16_t)A(c, 1);
    if (!A(c, 2) || !local_pixel(h, v, &px, &port)) return;
    uint16_t rgb[3];
    qd_px_rgb(&px, qd_px_get(&px, h - px.bounds[1], v - px.bounds[0]), rgb);
    write_rgb(A(c, 2), rgb);
}

BRIDGE(b_SetCPixel)
{
    struct qt_pixels px;
    uint32_t port;
    int h = (int16_t)A(c, 0), v = (int16_t)A(c, 1);
    if (!A(c, 2) || !local_pixel(h, v, &px, &port)) return;
    uint16_t rgb[3];
    read_rgb(A(c, 2), rgb);
    qd_px_put(&px, h - px.bounds[1], v - px.bounds[0], qd_px_from_rgb(&px, rgb));
    int16_t r[4] = {(int16_t)v, (int16_t)h, (int16_t)(v + 1), (int16_t)(h + 1)};
    qt_port_drawn(port, r);
}

BRIDGE(b_GetPixel)
{
    struct qt_pixels px;
    uint32_t port;
    int h = (int16_t)A(c, 0), v = (int16_t)A(c, 1);
    if (!local_pixel(h, v, &px, &port)) {
        R32(c, 0);
        return;
    }
    uint16_t rgb[3];
    qd_px_rgb(&px, qd_px_get(&px, h - px.bounds[1], v - px.bounds[0]), rgb);
    R32(c, !rgb[0] && !rgb[1] && !rgb[2]);
}

BRIDGE(b_QDSetPatternOrigin)
{
    int16_t o[2] = {(int16_t)(A(c, 0) >> 16), (int16_t)(A(c, 0) & 0xffff)};
    qd_port_set_pattern_origin(qd_current_rec(), o);
}

BRIDGE(b_QDGetPatternOrigin)
{
    int16_t o[2];
    qd_port_pattern_origin(qd_current_rec(), o);
    if (A(c, 0)) {
        gw16(A(c, 0), (uint16_t)o[1]);
        gw16(A(c, 0) + 2, (uint16_t)o[0]);
    }
}

BRIDGE(b_QDSwapPort)
{
    uint32_t old = qt_raw_port();
    qt_set_current_port(A(c, 0));
    if (A(c, 1)) gw32(A(c, 1), old);
    R32(c, old != A(c, 0));
}

static const uint16_t qd_colors[8][3] = {
    {0x0000, 0x0000, 0x0000}, {0xfc00, 0xf37d, 0x052f}, {0xf2d7, 0x0856, 0x84ec}, {0xdd6b, 0x08c2, 0x06a2},
    {0x0241, 0xab54, 0xeaff}, {0x0000, 0x8000, 0x11b0}, {0x0000, 0x0000, 0xd400}, {0xffff, 0xffff, 0xffff},
};

void qd_classic_rgb(int32_t value, uint16_t out[3])
{
    int index = ((value >> 8) & 1) * 4 + ((value >> 7) & 1) * 2 + ((value >> 6) & 1);
    if (!index) index = (value & 2) && !(value & 32) ? 7 : 0;
    memcpy(out, qd_colors[index], 6);
}

const uint16_t (*qd_qdcolors(void))[3] { return qd_colors; }

BRIDGE(b_ForeColor)
{
    uint16_t v[3];
    qd_classic_rgb((int32_t)A(c, 0), v);
    qd_port_set_rgb(qd_current_rec(), 0, v);
}

BRIDGE(b_BackColor)
{
    uint16_t v[3];
    qd_classic_rgb((int32_t)A(c, 0), v);
    qd_port_set_rgb(qd_current_rec(), 1, v);
}

static void move_pen(int16_t h, int16_t v, int relative)
{
    uint32_t rec = qd_current_rec();
    if (!rec) return;
    if (relative) {
        h = (int16_t)(h + (int16_t)gr16(rec + P_PNLOC + 2));
        v = (int16_t)(v + (int16_t)gr16(rec + P_PNLOC));
    }
    gw16(rec + P_PNLOC, (uint16_t)v);
    gw16(rec + P_PNLOC + 2, (uint16_t)h);
}

BRIDGE(b_MoveTo) { move_pen((int16_t)A(c, 0), (int16_t)A(c, 1), 0); }
BRIDGE(b_Move) { move_pen((int16_t)A(c, 0), (int16_t)A(c, 1), 1); }

BRIDGE(b_GetPen)
{
    uint32_t rec = qd_current_rec();
    if (A(c, 0)) gw32(A(c, 0), rec ? gr32(rec + P_PNLOC) : 0);
}

BRIDGE(b_PenMode)
{
    uint32_t rec = qd_current_rec();
    if (rec) gw16(rec + P_PNMODE, (uint16_t)A(c, 0));
}

BRIDGE(b_PenSize)
{
    uint32_t rec = qd_current_rec();
    if (!rec) return;
    gw16(rec + P_PNSIZE, (uint16_t)A(c, 1));
    gw16(rec + P_PNSIZE + 2, (uint16_t)A(c, 0));
}

static const uint8_t black_pattern[8] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};

static void pen_normal(uint32_t rec)
{
    if (!rec) return;
    gw16(rec + P_PNSIZE, 1);
    gw16(rec + P_PNSIZE + 2, 1);
    gw16(rec + P_PNMODE, QD_PAT_COPY);
    uint32_t scratch = gmemdup(black_pattern, 8);
    qd_set_pen_pattern(rec, scratch);
    gfree(scratch);
}

BRIDGE(b_PenNormal) { pen_normal(qd_current_rec()); }

BRIDGE(b_GetPenState)
{
    uint32_t out = A(c, 0), rec = qd_current_rec();
    if (!out || !rec) return;
    memcpy(g2h(out), g2h(rec + P_PNLOC), 10);
    uint32_t pat = gr32(rec + P_PNPAT);
    if (pat && gr32(pat)) memcpy(g2h(out + 10), g2h(gr32(pat) + 20), 8);
    else memset(g2h(out + 10), 0xff, 8);
}

BRIDGE(b_SetPenState)
{
    uint32_t in = A(c, 0), rec = qd_current_rec();
    if (!in || !rec) return;
    memcpy(g2h(rec + P_PNLOC), g2h(in), 10);
    qd_set_pen_pattern(rec, in + 10);
}

BRIDGE(b_LineTo) { qd_do_line((int16_t)A(c, 0), (int16_t)A(c, 1)); }

BRIDGE(b_Line)
{
    uint32_t rec = qd_current_rec();
    if (!rec) return;
    qd_do_line((int16_t)((int16_t)gr16(rec + P_PNLOC + 2) + (int16_t)A(c, 0)),
               (int16_t)((int16_t)gr16(rec + P_PNLOC) + (int16_t)A(c, 1)));
}

BRIDGE(b_GrafDevice)
{
    uint32_t rec = qd_current_rec();
    if (rec) gw16(rec + P_DEVICE, (uint16_t)A(c, 0));
}

BRIDGE(b_ColorBit)
{
    uint32_t rec = qd_current_rec();
    if (rec) gw16(rec + P_COLRBIT, (uint16_t)A(c, 0));
}

BRIDGE(b_QDDone) { R32(c, 1); }

BRIDGE(b_IsPortColor)
{
    uint32_t rec = qd_rec(A(c, 0));
    R32(c, rec ? (gr16(rec + P_VERSION) & 0xc000) == 0xc000 : A(c, 0) != 0);
}

BRIDGE(b_LMGetHiliteMode) { R32(c, hilite_mode); }
BRIDGE(b_LMSetHiliteMode) { hilite_mode = (uint8_t)A(c, 0); }

BRIDGE(b_LMGetHiliteRGB)
{
    uint16_t v[3];
    qd_hilite_rgb(v);
    if (A(c, 0)) write_rgb(A(c, 0), v);
}

BRIDGE(b_LMSetHiliteRGB)
{
    if (!A(c, 0)) return;
    qd_hilite_rgb(hilite_rgb);
    read_rgb(A(c, 0), hilite_rgb);
}

static void rgn_verb(struct gcall *c, int verb, uint32_t pattern)
{
    if (verb == VERB_FILL) set_bit_pattern(qd_current_rec(), 2, P_FILLPAT, pattern);
    qd_do_rgn(verb, A(c, 0));
}

BRIDGE(b_FrameRgn) { rgn_verb(c, VERB_FRAME, 0); }
BRIDGE(b_PaintRgn) { rgn_verb(c, VERB_PAINT, 0); }
BRIDGE(b_EraseRgn) { rgn_verb(c, VERB_ERASE, 0); }
BRIDGE(b_InvertRgn) { rgn_verb(c, VERB_INVERT, 0); }
BRIDGE(b_FillRgn) { rgn_verb(c, VERB_FILL, A(c, 1)); }

BRIDGE(b_ScrollRect)
{
    uint32_t port = qt_current_port(), rec = qd_rec(port);
    int dh = (int16_t)A(c, 1), dv = (int16_t)A(c, 2);
    uint32_t update = A(c, 3);
    struct qt_pixels px;
    struct qrgn area, moved, vacated;
    qrgn_init(&area);
    qrgn_init(&moved);
    qrgn_init(&vacated);
    if (rec && A(c, 0) && qt_port_pixels(port, &px) && px.base) {
        int16_t r[4];
        qd_read_rect(A(c, 0), r);
        qd_port_clip(port, &area);
        qrgn_sect_rect(&area, r);
        qrgn_copy(&moved, &area);
        qrgn_offset(&moved, dh, dv);
        qrgn_op(&moved, &area, RGN_SECT, &moved);
        qrgn_op(&area, &moved, RGN_DIFF, &vacated);
        if (!qrgn_empty(&moved)) {
            int16_t *b = area.box;
            int w = b[3] - b[1], h = b[2] - b[0];
            uint32_t *saved = malloc(sizeof(uint32_t) * (size_t)w * (size_t)h);
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x)
                    saved[(size_t)y * (size_t)w + (size_t)x] = qd_px_get(&px, b[1] + x - px.bounds[1], b[0] + y - px.bounds[0]);
            for (int at = 0; at < moved.len; at += 3 + 2 * moved.data[at + 2]) {
                for (int k = 0; k < moved.data[at + 2]; ++k) {
                    for (int y = moved.data[at]; y < moved.data[at + 1]; ++y) {
                        for (int x = moved.data[at + 3 + 2 * k]; x < moved.data[at + 4 + 2 * k]; ++x) {
                            uint32_t v = saved[(size_t)(y - dv - b[0]) * (size_t)w + (size_t)(x - dh - b[1])];
                            qd_px_put(&px, x - px.bounds[1], y - px.bounds[0], v);
                        }
                    }
                }
            }
            free(saved);
            qt_port_drawn(port, moved.box);
        }
        qd_paint_region(port, &vacated, gr32(rec + P_BKPAT), QD_PAT_COPY, 0);
    }
    if (update) qd_rgn_write(update, &vacated);
    qrgn_free(&area);
    qrgn_free(&moved);
    qrgn_free(&vacated);
}

static void flood(const uint8_t *open, uint8_t *reached, int w, int h, const int *seeds, int nseeds)
{
    int *stack = malloc(sizeof(int) * (size_t)(w * h + nseeds + 1));
    int top = 0;
    for (int k = 0; k < nseeds; ++k) {
        int p = seeds[k];
        if (open[p] && !reached[p]) {
            reached[p] = 1;
            stack[top++] = p;
        }
    }
    while (top) {
        int p = stack[--top], x = p % w, y = p / w;
        int next[4] = {x > 0 ? p - 1 : -1, x + 1 < w ? p + 1 : -1, y > 0 ? p - w : -1, y + 1 < h ? p + w : -1};
        for (int k = 0; k < 4; ++k) {
            int q = next[k];
            if (q >= 0 && open[q] && !reached[q]) {
                reached[q] = 1;
                stack[top++] = q;
            }
        }
    }
    free(stack);
}

static int edge_seeds(int w, int h, int **out)
{
    int *s = malloc(sizeof(int) * (size_t)(2 * (w + h) + 1)), n = 0;
    for (int x = 0; x < w; ++x) {
        s[n++] = x;
        s[n++] = (h - 1) * w + x;
    }
    for (int y = 0; y < h; ++y) {
        s[n++] = y * w;
        s[n++] = y * w + w - 1;
    }
    *out = s;
    return n;
}

static void bits_mask(uint32_t src, uint32_t dst, int src_row, int dst_row, int height, int words, int seed_h,
                      int seed_v, int calc)
{
    int w = words * 16, h = height;
    if (!src || !dst || w <= 0 || h <= 0) return;
    uint8_t *open = malloc((size_t)w * (size_t)h), *reached = calloc((size_t)w * (size_t)h, 1);
    for (int y = 0; y < h; ++y) {
        const uint8_t *row = (const uint8_t *)g2h(src + (uint32_t)(y * src_row));
        for (int x = 0; x < w; ++x) open[y * w + x] = !((row[x / 8] >> (7 - (x & 7))) & 1);
    }
    if (calc) {
        int *seeds;
        int n = edge_seeds(w, h, &seeds);
        flood(open, reached, w, h, seeds, n);
        free(seeds);
    } else if (seed_h >= 0 && seed_h < w && seed_v >= 0 && seed_v < h) {
        int seed = seed_v * w + seed_h;
        flood(open, reached, w, h, &seed, 1);
    }
    for (int y = 0; y < h; ++y) {
        uint8_t *row = (uint8_t *)g2h(dst + (uint32_t)(y * dst_row));
        memset(row, 0, (size_t)words * 2);
        for (int x = 0; x < w; ++x) {
            int on = calc ? !reached[y * w + x] : reached[y * w + x];
            if (on) row[x / 8] |= (uint8_t)(0x80 >> (x & 7));
        }
    }
    free(open);
    free(reached);
}

BRIDGE(b_SeedFill)
{
    bits_mask(A(c, 0), A(c, 1), (int16_t)A(c, 2), (int16_t)A(c, 3), (int16_t)A(c, 4), (int16_t)A(c, 5), (int16_t)A(c, 6),
              (int16_t)A(c, 7), 0);
}

BRIDGE(b_CalcMask)
{
    bits_mask(A(c, 0), A(c, 1), (int16_t)A(c, 2), (int16_t)A(c, 3), (int16_t)A(c, 4), (int16_t)A(c, 5), 0, 0, 1);
}

static int color_matches(uint32_t proc, uint32_t scratch, const uint16_t rgb[3], const uint16_t want[3])
{
    if (!proc) return rgb[0] == want[0] && rgb[1] == want[1] && rgb[2] == want[2];
    write_rgb(scratch, rgb);
    gw32(scratch + 8, 0);
    uint32_t args[2] = {scratch, scratch + 8};
    return (uint8_t)cpu_call(proc, args, 2) != 0;
}

static void color_mask(struct gcall *c, int calc)
{
    struct qt_pixels src, dst;
    uint32_t sr_address = A(c, 2), dr_address = A(c, 3);
    if (!sr_address || !dr_address || !qt_bitmap_pixels(A(c, 0), &src) || !qt_bitmap_pixels(A(c, 1), &dst)) return;
    int16_t sr[4], dr[4];
    qd_read_rect(sr_address, sr);
    qd_read_rect(dr_address, dr);
    int w = sr[3] - sr[1], h = sr[2] - sr[0];
    if (w <= 0 || h <= 0) return;
    uint32_t proc = calc ? A(c, 5) : A(c, 6), data = calc ? A(c, 6) : A(c, 7);
    uint32_t gd = bridge_lookup("_GetGDevice") ? (uint32_t)cpu_call(bridge_lookup("_GetGDevice"), NULL, 0) : 0;
    uint32_t saved_refcon = gd && gr32(gd) ? gr32(gr32(gd) + 26) : 0;
    if (proc && gd && gr32(gd)) gw32(gr32(gd) + 26, data);
    uint32_t scratch = gcalloc(1, 16);
    uint16_t want[3] = {0, 0, 0};
    if (calc) {
        if (A(c, 4)) read_rgb(A(c, 4), want);
    } else {
        int sx = (int16_t)A(c, 4), sy = (int16_t)A(c, 5);
        if (sx >= src.bounds[1] && sx < src.bounds[3] && sy >= src.bounds[0] && sy < src.bounds[2])
            qd_px_rgb(&src, qd_px_get(&src, sx - src.bounds[1], sy - src.bounds[0]), want);
    }
    uint8_t *open = calloc((size_t)w * (size_t)h, 1), *reached = calloc((size_t)w * (size_t)h, 1);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            int hh = sr[1] + x, vv = sr[0] + y;
            if (hh < src.bounds[1] || hh >= src.bounds[3] || vv < src.bounds[0] || vv >= src.bounds[2]) continue;
            uint16_t rgb[3];
            qd_px_rgb(&src, qd_px_get(&src, hh - src.bounds[1], vv - src.bounds[0]), rgb);
            int match = color_matches(proc, scratch, rgb, want);
            open[y * w + x] = (uint8_t)(calc ? !match : match);
        }
    }
    if (calc) {
        int *seeds;
        int n = edge_seeds(w, h, &seeds);
        flood(open, reached, w, h, seeds, n);
        free(seeds);
    } else {
        int sx = (int16_t)A(c, 4) - sr[1], sy = (int16_t)A(c, 5) - sr[0];
        if (sx >= 0 && sx < w && sy >= 0 && sy < h) {
            int seed = sy * w + sx;
            flood(open, reached, w, h, &seed, 1);
        }
    }
    for (int y = 0; y < h && y < dr[2] - dr[0]; ++y) {
        for (int x = 0; x < w && x < dr[3] - dr[1]; ++x) {
            int hh = dr[1] + x, vv = dr[0] + y;
            if (hh < dst.bounds[1] || hh >= dst.bounds[3] || vv < dst.bounds[0] || vv >= dst.bounds[2]) continue;
            int on = calc ? !reached[y * w + x] : reached[y * w + x];
            qd_px_put(&dst, hh - dst.bounds[1], vv - dst.bounds[0], (uint32_t)on);
        }
    }
    free(open);
    free(reached);
    gfree(scratch);
    if (proc && gd && gr32(gd)) gw32(gr32(gd) + 26, saved_refcon);
}

BRIDGE(b_SeedCFill) { color_mask(c, 0); }
BRIDGE(b_CalcCMask) { color_mask(c, 1); }

BRIDGE(b_ClipRect)
{
    uint32_t rec = qd_current_rec();
    if (!rec || !A(c, 0)) return;
    int16_t r[4];
    qd_read_rect(A(c, 0), r);
    qt_region_set_rect(gr32(rec + P_CLIP), r);
}

static void offset_rect_at(uint32_t address, int dh, int dv)
{
    int16_t r[4];
    qd_read_rect(address, r);
    r[0] = qd_clamp16(r[0] + dv);
    r[2] = qd_clamp16(r[2] + dv);
    r[1] = qd_clamp16(r[1] + dh);
    r[3] = qd_clamp16(r[3] + dh);
    qd_write_rect(address, r);
}

BRIDGE(b_SetOrigin)
{
    uint32_t port = qt_current_port(), rec = qd_rec(port);
    if (!rec) return;
    int16_t r[4];
    qd_read_rect(rec + P_RECT, r);
    int dh = (int16_t)A(c, 0) - r[1], dv = (int16_t)A(c, 1) - r[0];
    if (!dh && !dv) return;
    offset_rect_at(rec + P_RECT, dh, dv);
    uint32_t pm = gr32(rec + P_PIXMAP);
    if (pm && gr32(pm)) offset_rect_at(gr32(pm) + 6, dh, dv);
    struct qrgn vis;
    qrgn_init(&vis);
    qd_rgn_read(gr32(rec + P_VIS), &vis);
    qrgn_offset(&vis, dh, dv);
    qd_rgn_write(gr32(rec + P_VIS), &vis);
    qrgn_free(&vis);
    qd_pic_origin(rec, dh, dv);
}

BRIDGE(b_PortSize)
{
    uint32_t rec = qd_current_rec();
    if (!rec) return;
    int16_t r[4];
    qd_read_rect(rec + P_RECT, r);
    r[3] = qd_clamp16(r[1] + (int16_t)A(c, 0));
    r[2] = qd_clamp16(r[0] + (int16_t)A(c, 1));
    qd_write_rect(rec + P_RECT, r);
}

BRIDGE(b_MovePortTo)
{
    uint32_t rec = qd_current_rec();
    if (!rec) return;
    uint32_t pm = gr32(rec + P_PIXMAP);
    if (!pm || !gr32(pm)) return;
    int16_t r[4], b[4];
    qd_read_rect(gr32(pm) + 6, b);
    qd_read_rect(rec + P_RECT, r);
    int height = b[2] - b[0], width = b[3] - b[1];
    b[0] = qd_clamp16(r[0] - (int16_t)A(c, 1));
    b[1] = qd_clamp16(r[1] - (int16_t)A(c, 0));
    b[2] = qd_clamp16(b[0] + height);
    b[3] = qd_clamp16(b[1] + width);
    qd_write_rect(gr32(pm) + 6, b);
}

BRIDGE(b_SetPortPix)
{
    uint32_t rec = qd_current_rec();
    if (rec) gw32(rec + P_PIXMAP, A(c, 0));
}

BRIDGE(b_GetPortSpExtra)
{
    uint32_t rec = qd_rec(A(c, 0));
    R32(c, rec ? gr32(rec + P_SPEXTRA) : 0);
}

BRIDGE(b_GetPortChExtra)
{
    uint32_t rec = qd_rec(A(c, 0));
    R32(c, rec ? (uint32_t)(int32_t)(int16_t)gr16(rec + P_CHEXTRA) : 0);
}

BRIDGE(b_GetPortFracHPenLocation)
{
    uint32_t rec = qd_rec(A(c, 0));
    R32(c, rec ? (uint32_t)(int32_t)(int16_t)gr16(rec + P_HFRAC) : 0);
}

BRIDGE(b_SetPortFracHPenLocation)
{
    uint32_t rec = qd_rec(A(c, 0));
    if (rec) gw16(rec + P_HFRAC, (uint16_t)A(c, 1));
}

static uint32_t port_field(uint32_t port, uint32_t offset)
{
    uint32_t rec = qd_rec(port);
    return rec ? gr32(rec + offset) : 0;
}

BRIDGE(b_IsPortRegionBeingDefined) { R32(c, port_field(A(c, 0), P_RGNSAVE) != 0); }
BRIDGE(b_IsPortPolyBeingDefined) { R32(c, port_field(A(c, 0), P_POLYSAVE) != 0); }

static int region_empty(uint32_t rgn)
{
    struct qrgn s;
    qrgn_init(&s);
    qd_rgn_read(rgn, &s);
    int empty = qrgn_empty(&s);
    qrgn_free(&s);
    return empty;
}

BRIDGE(b_IsPortVisibleRegionEmpty) { R32(c, (uint32_t)region_empty(port_field(A(c, 0), P_VIS))); }
BRIDGE(b_IsPortClipRegionEmpty) { R32(c, (uint32_t)region_empty(port_field(A(c, 0), P_CLIP))); }

static void sect_with(uint32_t port, uint32_t offset, uint32_t rgn)
{
    uint32_t other = port_field(port, offset);
    if (!rgn || !other) return;
    struct qrgn a, b;
    qrgn_init(&a);
    qrgn_init(&b);
    qd_rgn_read(rgn, &a);
    qd_rgn_read(other, &b);
    qrgn_op(&a, &b, RGN_SECT, &a);
    qd_rgn_write(rgn, &a);
    qrgn_free(&a);
    qrgn_free(&b);
}

BRIDGE(b_SectRegionWithPortClipRegion) { sect_with(A(c, 0), P_CLIP, A(c, 1)); }
BRIDGE(b_SectRegionWithPortVisibleRegion) { sect_with(A(c, 0), P_VIS, A(c, 1)); }

static void swap_field(struct gcall *c, uint32_t offset)
{
    uint32_t rec = qd_rec(A(c, 0));
    if (!rec) {
        R32(c, 0);
        return;
    }
    uint32_t old = gr32(rec + offset);
    gw32(rec + offset, A(c, 1));
    R32(c, old);
}

BRIDGE(b_SwapPortRegionSaveHandle) { swap_field(c, P_RGNSAVE); }
BRIDGE(b_SwapPortPolySaveHandle) { swap_field(c, P_POLYSAVE); }

static void convert_point(uint32_t port, uint32_t pt, int to_global)
{
    if (!pt) return;
    int dh, dv;
    qd_global_offset(port, &dh, &dv);
    if (!to_global) {
        dh = -dh;
        dv = -dv;
    }
    gw16(pt, (uint16_t)qd_clamp16((int16_t)gr16(pt) + dv));
    gw16(pt + 2, (uint16_t)qd_clamp16((int16_t)gr16(pt + 2) + dh));
}

static void convert_region(uint32_t port, uint32_t rgn, int to_global)
{
    if (!rgn) return;
    int dh, dv;
    qd_global_offset(port, &dh, &dv);
    if (!to_global) {
        dh = -dh;
        dv = -dv;
    }
    struct qrgn s;
    qrgn_init(&s);
    qd_rgn_read(rgn, &s);
    qrgn_offset(&s, dh, dv);
    qd_rgn_write(rgn, &s);
    qrgn_free(&s);
}

BRIDGE(b_GlobalToLocal) { convert_point(qt_current_port(), A(c, 0), 0); }
BRIDGE(b_LocalToGlobal) { convert_point(qt_current_port(), A(c, 0), 1); }

BRIDGE(b_QDGlobalToLocalPoint)
{
    convert_point(A(c, 0), A(c, 1), 0);
    R32(c, A(c, 1));
}

BRIDGE(b_QDLocalToGlobalPoint)
{
    convert_point(A(c, 0), A(c, 1), 1);
    R32(c, A(c, 1));
}

BRIDGE(b_QDGlobalToLocalRect)
{
    if (A(c, 1)) {
        convert_point(A(c, 0), A(c, 1), 0);
        convert_point(A(c, 0), A(c, 1) + 4, 0);
    }
    R32(c, A(c, 1));
}

BRIDGE(b_QDLocalToGlobalRect)
{
    if (A(c, 1)) {
        convert_point(A(c, 0), A(c, 1), 1);
        convert_point(A(c, 0), A(c, 1) + 4, 1);
    }
    R32(c, A(c, 1));
}

BRIDGE(b_QDGlobalToLocalRegion)
{
    convert_region(A(c, 0), A(c, 1), 0);
    R32(c, A(c, 1));
}

BRIDGE(b_QDLocalToGlobalRegion)
{
    convert_region(A(c, 0), A(c, 1), 1);
    R32(c, A(c, 1));
}

struct region_bits {
    int16_t box[4];
    uint32_t *raw;
};

BRIDGE(b_QDSaveRegionBits)
{
    uint32_t port = qt_current_port();
    struct qt_pixels px;
    if (!A(c, 0) || !qt_port_pixels(port, &px) || !px.base) {
        R32(c, 0);
        return;
    }
    struct region_bits *bits = calloc(1, sizeof(*bits));
    qt_region_bounds(A(c, 0), bits->box);
    int w = bits->box[3] - bits->box[1], h = bits->box[2] - bits->box[0];
    if (w < 0) w = 0;
    if (h < 0) h = 0;
    bits->raw = calloc((size_t)(w * h ? w * h : 1), sizeof(uint32_t));
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            int hh = bits->box[1] + x, vv = bits->box[0] + y;
            if (hh < px.bounds[1] || hh >= px.bounds[3] || vv < px.bounds[0] || vv >= px.bounds[2]) continue;
            bits->raw[y * w + x] = qd_px_get(&px, hh - px.bounds[1], vv - px.bounds[0]);
        }
    }
    R32(c, handle_for_opaque(bits));
}

static void dispose_bits(uint32_t ref)
{
    struct region_bits *bits = handle_host(ref);
    if (!bits) return;
    handle_drop(ref);
    free(bits->raw);
    free(bits);
}

BRIDGE(b_QDRestoreRegionBits)
{
    struct region_bits *bits = A(c, 1) && handle_is(A(c, 1)) ? handle_host(A(c, 1)) : NULL;
    if (!A(c, 0) || !bits) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint32_t port = qt_current_port();
    struct qt_pixels px;
    if (qt_port_pixels(port, &px) && px.base) {
        struct qrgn s;
        qrgn_init(&s);
        qd_rgn_read(A(c, 0), &s);
        qrgn_sect_rect(&s, bits->box);
        qrgn_sect_rect(&s, px.bounds);
        int w = bits->box[3] - bits->box[1];
        for (int at = 0; at < s.len; at += 3 + 2 * s.data[at + 2]) {
            for (int k = 0; k < s.data[at + 2]; ++k) {
                for (int y = s.data[at]; y < s.data[at + 1]; ++y) {
                    for (int x = s.data[at + 3 + 2 * k]; x < s.data[at + 4 + 2 * k]; ++x)
                        qd_px_put(&px, x - px.bounds[1], y - px.bounds[0],
                                  bits->raw[(y - bits->box[0]) * w + (x - bits->box[1])]);
                }
            }
        }
        if (!qrgn_empty(&s)) qt_port_drawn(port, s.box);
        qrgn_free(&s);
    }
    dispose_bits(A(c, 1));
    R32(c, noErr);
}

BRIDGE(b_QDDisposeRegionBits)
{
    if (!A(c, 0) || !handle_is(A(c, 0)) || !handle_host(A(c, 0))) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    dispose_bits(A(c, 0));
    R32(c, noErr);
}

static void set_pixpat(uint32_t rec, uint32_t field, uint32_t pp)
{
    if (rec && pp) gw32(rec + field, pp);
}

/* which: 0 the pen's pattern, 1 the background's, 2 the fill pattern */
void qd_port_copy_pixpat(uint32_t rec, int which, uint32_t pp)
{
    static const uint32_t fields[3] = {P_PNPAT, P_BKPAT, P_FILLPAT};
    uint32_t mine = rec ? qd_port_own_pixpat(rec, which) : 0;
    if (!mine || !gr32(mine) || !pp || !gr32(pp)) return;
    if (pp != mine) qd_copy_pixpat(pp, mine);
    gw32(rec + fields[which], mine);
}

BRIDGE(b_PenPixPat) { set_pixpat(qd_current_rec(), P_PNPAT, A(c, 0)); }
BRIDGE(b_BackPixPat) { set_pixpat(qd_current_rec(), P_BKPAT, A(c, 0)); }
BRIDGE(b_SetPortPenPixPat) { qd_port_copy_pixpat(qd_rec(A(c, 0)), 0, A(c, 1)); }
BRIDGE(b_SetPortBackPixPat) { qd_port_copy_pixpat(qd_rec(A(c, 0)), 1, A(c, 1)); }
BRIDGE(b_SetPortFillPixPat) { qd_port_copy_pixpat(qd_rec(A(c, 0)), 2, A(c, 1)); }

static void get_pixpat(struct gcall *c, uint32_t field)
{
    uint32_t rec = qd_rec(A(c, 0));
    if (rec && A(c, 1)) qd_copy_pixpat(gr32(rec + field), A(c, 1));
    R32(c, A(c, 1));
}

BRIDGE(b_GetPortPenPixPat) { get_pixpat(c, P_PNPAT); }
BRIDGE(b_GetPortBackPixPat) { get_pixpat(c, P_BKPAT); }
BRIDGE(b_GetPortFillPixPat) { get_pixpat(c, P_FILLPAT); }

BRIDGE(b_FillCRect)
{
    int16_t r[4];
    rect_arg(A(c, 0), r);
    set_pixpat(qd_current_rec(), P_FILLPAT, A(c, 1));
    qd_do_rect(VERB_FILL, r);
}

BRIDGE(b_FillCOval)
{
    int16_t r[4];
    rect_arg(A(c, 0), r);
    set_pixpat(qd_current_rec(), P_FILLPAT, A(c, 1));
    qd_do_oval(VERB_FILL, r);
}

BRIDGE(b_FillCRoundRect)
{
    int16_t r[4];
    rect_arg(A(c, 0), r);
    set_pixpat(qd_current_rec(), P_FILLPAT, A(c, 3));
    qd_do_rrect(VERB_FILL, r, (int16_t)A(c, 1), (int16_t)A(c, 2));
}

BRIDGE(b_FillCArc)
{
    int16_t r[4];
    rect_arg(A(c, 0), r);
    set_pixpat(qd_current_rec(), P_FILLPAT, A(c, 3));
    qd_do_arc(VERB_FILL, r, (int16_t)A(c, 1), (int16_t)A(c, 2));
}

BRIDGE(b_FillCRgn)
{
    set_pixpat(qd_current_rec(), P_FILLPAT, A(c, 1));
    qd_do_rgn(VERB_FILL, A(c, 0));
}

BRIDGE(b_FillCPoly)
{
    set_pixpat(qd_current_rec(), P_FILLPAT, A(c, 1));
    qd_do_poly(VERB_FILL, A(c, 0));
}

BRIDGE(b_PicComment) { qd_do_comment((int16_t)A(c, 0), (int16_t)A(c, 1), A(c, 2)); }

BRIDGE(b_StdRect)
{
    int16_t r[4];
    rect_arg(A(c, 1), r);
    qd_std_rect((int8_t)A(c, 0), r);
}

BRIDGE(b_StdRRect)
{
    int16_t r[4];
    rect_arg(A(c, 1), r);
    qd_std_rrect((int8_t)A(c, 0), r, (int16_t)A(c, 2), (int16_t)A(c, 3));
}

BRIDGE(b_StdOval)
{
    int16_t r[4];
    rect_arg(A(c, 1), r);
    qd_std_oval((int8_t)A(c, 0), r);
}

BRIDGE(b_StdArc)
{
    int16_t r[4];
    rect_arg(A(c, 1), r);
    qd_std_arc((int8_t)A(c, 0), r, (int16_t)A(c, 2), (int16_t)A(c, 3));
}

BRIDGE(b_StdPoly) { qd_std_poly((int8_t)A(c, 0), A(c, 1)); }
BRIDGE(b_StdRgn) { qd_std_rgn((int8_t)A(c, 0), A(c, 1)); }
BRIDGE(b_StdLine) { qd_std_line((int16_t)(A(c, 0) >> 16), (int16_t)(A(c, 0) & 0xffff)); }
BRIDGE(b_StdComment) { qd_std_comment(qd_current_rec(), (int16_t)A(c, 0), (int16_t)A(c, 1), A(c, 2)); }

BRIDGE(b_StdPutPic)
{
    int n = (int16_t)A(c, 1);
    if (A(c, 0) && n > 0) qd_std_put_pic(qd_current_rec(), g2h(A(c, 0)), (uint32_t)n);
}

BRIDGE(b_StdBits)
{
    struct qt_pixels src;
    if (!A(c, 1) || !A(c, 2) || !qt_bitmap_pixels(A(c, 0), &src)) return;
    int16_t sr[4], dr[4];
    qd_read_rect(A(c, 1), sr);
    qd_read_rect(A(c, 2), dr);
    struct qrgn mask;
    qrgn_init(&mask);
    if (A(c, 4)) qd_rgn_read(A(c, 4), &mask);
    qd_std_bits(&src, sr, dr, (int16_t)A(c, 3), A(c, 4) ? &mask : NULL);
    qrgn_free(&mask);
}

static const char *const std_names[14] = {"_StdText", "_StdLine", "_StdRect", "_StdRRect", "_StdOval", "_StdArc",
                                          "_StdPoly", "_StdRgn", "_StdBits", "_StdComment", "_StdTxMeas", "_StdGetPic",
                                          "_StdPutPic", "_StdOpcode"};

static void std_procs(uint32_t procs, int count)
{
    if (!procs) return;
    for (int k = 0; k < count; ++k) gw32(procs + 4 * (uint32_t)k, bridge_lookup(std_names[k]));
}

BRIDGE(b_SetStdProcs) { std_procs(A(c, 0), 13); }

BRIDGE(b_SetStdCProcs)
{
    if (!A(c, 0)) return;
    memset(g2h(A(c, 0)), 0, 80);
    std_procs(A(c, 0), 14);
}

BRIDGE(b_GetPortGrafProcs)
{
    uint32_t rec = qd_rec(A(c, 0));
    R32(c, rec ? gr32(rec + P_PROCS) : 0);
}

BRIDGE(b_SetPortGrafProcs)
{
    uint32_t rec = qd_rec(A(c, 0));
    if (rec) gw32(rec + P_PROCS, A(c, 1));
}

BRIDGE(b_UppIdentity) { R32(c, A(c, 0)); }
BRIDGE(b_UppDispose) { (void)c; }

static void invoke_upp(struct gcall *c, unsigned count)
{
    uint32_t args[5];
    for (unsigned k = 0; k < count; ++k) args[k] = A(c, k);
    uint32_t upp = A(c, count);
    R64(c, upp ? cpu_call(upp, args, count) : 0);
}

BRIDGE(b_Invoke0) { invoke_upp(c, 0); }
BRIDGE(b_Invoke1) { invoke_upp(c, 1); }
BRIDGE(b_Invoke2) { invoke_upp(c, 2); }
BRIDGE(b_Invoke3) { invoke_upp(c, 3); }
BRIDGE(b_Invoke4) { invoke_upp(c, 4); }
BRIDGE(b_Invoke5) { invoke_upp(c, 5); }

static const struct bridge_def defs[] = {
    BFN("_FrameRect", b_FrameRect),
    BFN("_PaintRect", b_PaintRect),
    BFN("_EraseRect", b_EraseRect),
    BFN("_InvertRect", b_InvertRect),
    BFN("_FillRect", b_FillRect),
    BFN("_FrameOval", b_FrameOval),
    BFN("_PaintOval", b_PaintOval),
    BFN("_EraseOval", b_EraseOval),
    BFN("_InvertOval", b_InvertOval),
    BFN("_FillOval", b_FillOval),
    BFN("_FrameRoundRect", b_FrameRoundRect),
    BFN("_PaintRoundRect", b_PaintRoundRect),
    BFN("_EraseRoundRect", b_EraseRoundRect),
    BFN("_InvertRoundRect", b_InvertRoundRect),
    BFN("_FillRoundRect", b_FillRoundRect),
    BFN("_FrameArc", b_FrameArc),
    BFN("_PaintArc", b_PaintArc),
    BFN("_EraseArc", b_EraseArc),
    BFN("_InvertArc", b_InvertArc),
    BFN("_FillArc", b_FillArc),
    BFN("_OpenPoly", b_OpenPoly),
    BFN("_ClosePoly", b_ClosePoly),
    BFN("_KillPoly", b_KillPoly),
    BFN("_OffsetPoly", b_OffsetPoly),
    BFN("_MapPoly", b_MapPoly),
    BFN("_FramePoly", b_FramePoly),
    BFN("_PaintPoly", b_PaintPoly),
    BFN("_ErasePoly", b_ErasePoly),
    BFN("_InvertPoly", b_InvertPoly),
    BFN("_FillPoly", b_FillPoly),
    BFN("_PenPat", b_PenPat),
    BFN("_BackPat", b_BackPat),
    BFN("_HidePen", b_HidePen),
    BFN("_ShowPen", b_ShowPen),
    BFN("_GetPortPenSize", b_GetPortPenSize),
    BFN("_SetPortPenSize", b_SetPortPenSize),
    BFN("_GetPortPenMode", b_GetPortPenMode),
    BFN("_SetPortPenMode", b_SetPortPenMode),
    BFN("_GetPortPenVisibility", b_GetPortPenVisibility),
    BFN("_OpColor", b_OpColor),
    BFN("_HiliteColor", b_HiliteColor),
    BFN("_GetPortOpColor", b_GetPortOpColor),
    BFN("_SetPortOpColor", b_SetPortOpColor),
    BFN("_GetPortHiliteColor", b_GetPortHiliteColor),
    BFN("_GetCPixel", b_GetCPixel),
    BFN("_SetCPixel", b_SetCPixel),
    BFN("_GetPixel", b_GetPixel),
    BFN("_QDSetPatternOrigin", b_QDSetPatternOrigin),
    BFN("_QDGetPatternOrigin", b_QDGetPatternOrigin),
    BFN("_QDSwapPort", b_QDSwapPort),
    BFN("_ForeColor", b_ForeColor),
    BFN("_BackColor", b_BackColor),
    BFN("_MoveTo", b_MoveTo),
    BFN("_Move", b_Move),
    BFN("_GetPen", b_GetPen),
    BFN("_PenMode", b_PenMode),
    BFN("_PenSize", b_PenSize),
    BFN("_PenNormal", b_PenNormal),
    BFN("_GetPenState", b_GetPenState),
    BFN("_SetPenState", b_SetPenState),
    BFN("_LineTo", b_LineTo),
    BFN("_Line", b_Line),
    BFN("_GrafDevice", b_GrafDevice),
    BFN("_ColorBit", b_ColorBit),
    BFN("_QDDone", b_QDDone),
    BFN("_IsPortColor", b_IsPortColor),
    BFN("_LMGetHiliteMode", b_LMGetHiliteMode),
    BFN("_LMSetHiliteMode", b_LMSetHiliteMode),
    BFN("_LMGetHiliteRGB", b_LMGetHiliteRGB),
    BFN("_LMSetHiliteRGB", b_LMSetHiliteRGB),
    BFN("_FrameRgn", b_FrameRgn),
    BFN("_PaintRgn", b_PaintRgn),
    BFN("_EraseRgn", b_EraseRgn),
    BFN("_InvertRgn", b_InvertRgn),
    BFN("_FillRgn", b_FillRgn),
    BFN("_ScrollRect", b_ScrollRect),
    BFN("_SeedFill", b_SeedFill),
    BFN("_CalcMask", b_CalcMask),
    BFN("_SeedCFill", b_SeedCFill),
    BFN("_CalcCMask", b_CalcCMask),
    BFN("_ClipRect", b_ClipRect),
    BFN("_SetOrigin", b_SetOrigin),
    BFN("_PortSize", b_PortSize),
    BFN("_MovePortTo", b_MovePortTo),
    BFN("_SetPortPix", b_SetPortPix),
    BFN("_GetPortSpExtra", b_GetPortSpExtra),
    BFN("_GetPortChExtra", b_GetPortChExtra),
    BFN("_GetPortFracHPenLocation", b_GetPortFracHPenLocation),
    BFN("_SetPortFracHPenLocation", b_SetPortFracHPenLocation),
    BFN("_IsPortRegionBeingDefined", b_IsPortRegionBeingDefined),
    BFN("_IsPortPolyBeingDefined", b_IsPortPolyBeingDefined),
    BFN("_IsPortVisibleRegionEmpty", b_IsPortVisibleRegionEmpty),
    BFN("_IsPortClipRegionEmpty", b_IsPortClipRegionEmpty),
    BFN("_SectRegionWithPortClipRegion", b_SectRegionWithPortClipRegion),
    BFN("_SectRegionWithPortVisibleRegion", b_SectRegionWithPortVisibleRegion),
    BFN("_SwapPortRegionSaveHandle", b_SwapPortRegionSaveHandle),
    BFN("_SwapPortPolySaveHandle", b_SwapPortPolySaveHandle),
    BFN("_GlobalToLocal", b_GlobalToLocal),
    BFN("_LocalToGlobal", b_LocalToGlobal),
    BFN("_QDGlobalToLocalPoint", b_QDGlobalToLocalPoint),
    BFN("_QDLocalToGlobalPoint", b_QDLocalToGlobalPoint),
    BFN("_QDGlobalToLocalRect", b_QDGlobalToLocalRect),
    BFN("_QDLocalToGlobalRect", b_QDLocalToGlobalRect),
    BFN("_QDGlobalToLocalRegion", b_QDGlobalToLocalRegion),
    BFN("_QDLocalToGlobalRegion", b_QDLocalToGlobalRegion),
    BFN("_QDSaveRegionBits", b_QDSaveRegionBits),
    BFN("_QDRestoreRegionBits", b_QDRestoreRegionBits),
    BFN("_QDDisposeRegionBits", b_QDDisposeRegionBits),
    BFN("_PenPixPat", b_PenPixPat),
    BFN("_BackPixPat", b_BackPixPat),
    BFN("_SetPortPenPixPat", b_SetPortPenPixPat),
    BFN("_SetPortBackPixPat", b_SetPortBackPixPat),
    BFN("_SetPortFillPixPat", b_SetPortFillPixPat),
    BFN("_GetPortPenPixPat", b_GetPortPenPixPat),
    BFN("_GetPortBackPixPat", b_GetPortBackPixPat),
    BFN("_GetPortFillPixPat", b_GetPortFillPixPat),
    BFN("_FillCRect", b_FillCRect),
    BFN("_FillCOval", b_FillCOval),
    BFN("_FillCRoundRect", b_FillCRoundRect),
    BFN("_FillCArc", b_FillCArc),
    BFN("_FillCRgn", b_FillCRgn),
    BFN("_FillCPoly", b_FillCPoly),
    BFN("_PicComment", b_PicComment),
    BFN("_StdRect", b_StdRect),
    BFN("_StdRRect", b_StdRRect),
    BFN("_StdOval", b_StdOval),
    BFN("_StdArc", b_StdArc),
    BFN("_StdPoly", b_StdPoly),
    BFN("_StdRgn", b_StdRgn),
    BFN("_StdLine", b_StdLine),
    BFN("_StdComment", b_StdComment),
    BFN("_StdPutPic", b_StdPutPic),
    BFN("_StdBits", b_StdBits),
    BFN("_SetStdProcs", b_SetStdProcs),
    BFN("_SetStdCProcs", b_SetStdCProcs),
    BFN("_GetPortGrafProcs", b_GetPortGrafProcs),
    BFN("_SetPortGrafProcs", b_SetPortGrafProcs),
    BFN("_NewQDTextUPP", b_UppIdentity),
    BFN("_DisposeQDTextUPP", b_UppDispose),
    BFN("_InvokeQDTextUPP", b_Invoke4),
    BFN("_NewQDLineUPP", b_UppIdentity),
    BFN("_DisposeQDLineUPP", b_UppDispose),
    BFN("_InvokeQDLineUPP", b_Invoke1),
    BFN("_NewQDRectUPP", b_UppIdentity),
    BFN("_DisposeQDRectUPP", b_UppDispose),
    BFN("_InvokeQDRectUPP", b_Invoke2),
    BFN("_NewQDRRectUPP", b_UppIdentity),
    BFN("_DisposeQDRRectUPP", b_UppDispose),
    BFN("_InvokeQDRRectUPP", b_Invoke4),
    BFN("_NewQDOvalUPP", b_UppIdentity),
    BFN("_DisposeQDOvalUPP", b_UppDispose),
    BFN("_InvokeQDOvalUPP", b_Invoke2),
    BFN("_NewQDArcUPP", b_UppIdentity),
    BFN("_DisposeQDArcUPP", b_UppDispose),
    BFN("_InvokeQDArcUPP", b_Invoke4),
    BFN("_NewQDPolyUPP", b_UppIdentity),
    BFN("_DisposeQDPolyUPP", b_UppDispose),
    BFN("_InvokeQDPolyUPP", b_Invoke2),
    BFN("_NewQDRgnUPP", b_UppIdentity),
    BFN("_DisposeQDRgnUPP", b_UppDispose),
    BFN("_InvokeQDRgnUPP", b_Invoke2),
    BFN("_NewQDBitsUPP", b_UppIdentity),
    BFN("_DisposeQDBitsUPP", b_UppDispose),
    BFN("_InvokeQDBitsUPP", b_Invoke5),
    BFN("_NewQDCommentUPP", b_UppIdentity),
    BFN("_DisposeQDCommentUPP", b_UppDispose),
    BFN("_InvokeQDCommentUPP", b_Invoke3),
    BFN("_NewQDTxMeasUPP", b_UppIdentity),
    BFN("_DisposeQDTxMeasUPP", b_UppDispose),
    BFN("_InvokeQDTxMeasUPP", b_Invoke5),
    BFN("_NewQDGetPicUPP", b_UppIdentity),
    BFN("_DisposeQDGetPicUPP", b_UppDispose),
    BFN("_InvokeQDGetPicUPP", b_Invoke2),
    BFN("_NewQDPutPicUPP", b_UppIdentity),
    BFN("_DisposeQDPutPicUPP", b_UppDispose),
    BFN("_InvokeQDPutPicUPP", b_Invoke2),
    BFN("_NewQDOpcodeUPP", b_UppIdentity),
    BFN("_DisposeQDOpcodeUPP", b_UppDispose),
    BFN("_InvokeQDOpcodeUPP", b_Invoke4),
    BFN("_NewQDStdGlyphsUPP", b_UppIdentity),
    BFN("_DisposeQDStdGlyphsUPP", b_UppDispose),
    BFN("_InvokeQDStdGlyphsUPP", b_Invoke2),
    BFN("_NewQDJShieldCursorUPP", b_UppIdentity),
    BFN("_DisposeQDJShieldCursorUPP", b_UppDispose),
    BFN("_InvokeQDJShieldCursorUPP", b_Invoke4),
    BFN("_NewDragGrayRgnUPP", b_UppIdentity),
    BFN("_DisposeDragGrayRgnUPP", b_UppDispose),
    BFN("_InvokeDragGrayRgnUPP", b_Invoke0),
    BFN("_InvokeColorSearchUPP", b_Invoke2),
    BFN("_InvokeColorComplementUPP", b_Invoke1),
    BFN("_InvokeDeviceLoopDrawingUPP", b_Invoke4),
    BFN("_NewCMBitmapCallBackUPP", b_UppIdentity),
    BFN("_DisposeCMBitmapCallBackUPP", b_UppDispose),
    BFN("_InvokeCMBitmapCallBackUPP", b_Invoke2),
    BFN("_NewCMConcatCallBackUPP", b_UppIdentity),
    BFN("_DisposeCMConcatCallBackUPP", b_UppDispose),
    BFN("_InvokeCMConcatCallBackUPP", b_Invoke2),
    BFN("_NewCMProfileFilterUPP", b_UppIdentity),
    BFN("_DisposeCMProfileFilterUPP", b_UppDispose),
    BFN("_InvokeCMProfileFilterUPP", b_Invoke2),
    BFN("_NewCMProfileIterateUPP", b_UppIdentity),
    BFN("_DisposeCMProfileIterateUPP", b_UppDispose),
    BFN("_InvokeCMProfileIterateUPP", b_Invoke2),
    BFN("_NewCMMIterateUPP", b_UppIdentity),
    BFN("_DisposeCMMIterateUPP", b_UppDispose),
    BFN("_InvokeCMMIterateUPP", b_Invoke2),
    BFN("_NewCMFlattenUPP", b_UppIdentity),
    BFN("_DisposeCMFlattenUPP", b_UppDispose),
    BFN("_InvokeCMFlattenUPP", b_Invoke4),
    BFN("_NewCMProfileAccessUPP", b_UppIdentity),
    BFN("_DisposeCMProfileAccessUPP", b_UppDispose),
    BFN("_InvokeCMProfileAccessUPP", bridge_upp_invoke5),
};

void qd_draw_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
