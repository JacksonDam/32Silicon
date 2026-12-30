#include <CoreGraphics/CoreGraphics.h>

#include "qd_internal.h"

#include <stdlib.h>
#include <string.h>

struct qrgn *wm_rgn_new(void)
{
    struct qrgn *r = calloc(1, sizeof(*r));
    qrgn_init(r);
    return r;
}

void wm_rgn_free(struct qrgn *r)
{
    if (!r) return;
    qrgn_free(r);
    free(r);
}

void wm_rgn_rect(struct qrgn *r, const int16_t rect[4])
{
    if (rect[2] <= rect[0] || rect[3] <= rect[1]) qrgn_clear(r);
    else qrgn_rect16(r, rect);
}

void wm_rgn_clear(struct qrgn *r) { qrgn_clear(r); }
void wm_rgn_copy(struct qrgn *dst, const struct qrgn *src) { qrgn_copy(dst, src); }
int wm_rgn_empty(const struct qrgn *r) { return !r || qrgn_empty(r); }

void wm_rgn_bounds(const struct qrgn *r, int16_t out[4])
{
    if (!r || qrgn_empty(r)) {
        memset(out, 0, 8);
        return;
    }
    memcpy(out, r->box, 8);
}

void wm_rgn_union(struct qrgn *dst, const struct qrgn *src) { qrgn_op(dst, src, RGN_UNION, dst); }
void wm_rgn_diff(struct qrgn *dst, const struct qrgn *src) { qrgn_op(dst, src, RGN_DIFF, dst); }
void wm_rgn_sect(struct qrgn *dst, const struct qrgn *src) { qrgn_op(dst, src, RGN_SECT, dst); }
void wm_rgn_sect_rect(struct qrgn *r, const int16_t rect[4]) { qrgn_sect_rect(r, rect); }
void wm_rgn_offset(struct qrgn *r, int dh, int dv) { qrgn_offset(r, dh, dv); }
int wm_rgn_contains(const struct qrgn *r, int v, int h) { return r && qrgn_contains(r, v, h); }
int wm_rgn_read(uint32_t handle, struct qrgn *out) { return qd_rgn_read(handle, out); }
void wm_rgn_write(uint32_t handle, const struct qrgn *r) { if (handle) qd_rgn_write(handle, r); }

uint32_t wm_rgn_handle(const struct qrgn *r)
{
    uint32_t h = qt_new_region();
    if (h) qd_rgn_write(h, r);
    return h;
}

int wm_rgn_rects(const struct qrgn *r, int16_t (**out)[4])
{
    int n = 0;
    *out = qrgn_rects(r, &n);
    return n;
}

uint32_t wm_port_rec(uint32_t port) { return qd_rec(port); }

void wm_port_rect(uint32_t port, int16_t out[4])
{
    uint32_t rec = qd_rec(port);
    if (rec) qd_read_rect(rec + P_RECT, out);
    else memset(out, 0, 8);
}

void wm_vis_get(uint32_t port, struct qrgn *out)
{
    uint32_t rec = qd_rec(port);
    qrgn_clear(out);
    if (rec) qd_rgn_read(gr32(rec + P_VIS), out);
}

void wm_vis_set(uint32_t port, const struct qrgn *r)
{
    uint32_t rec = qd_rec(port);
    if (rec && gr32(rec + P_VIS)) qd_rgn_write(gr32(rec + P_VIS), r);
}

static int port_area(uint32_t port, const struct qrgn *local, struct qt_pixels *px, struct qrgn *area)
{
    uint32_t rec = qd_rec(port);
    if (!rec || !local || qrgn_empty(local) || !qt_port_pixels(port, px) || !px->base) return 0;
    qrgn_init(area);
    qrgn_copy(area, local);
    int16_t r[4];
    qd_read_rect(rec + P_RECT, r);
    qrgn_sect_rect(area, r);
    qrgn_sect_rect(area, px->bounds);
    if (qrgn_empty(area)) {
        qrgn_free(area);
        return 0;
    }
    return 1;
}

void wm_fill_rgb(uint32_t port, const struct qrgn *local, const uint16_t rgb[3])
{
    struct qt_pixels px;
    struct qrgn area;
    if (!port_area(port, local, &px, &area)) return;
    uint32_t raw = qd_px_from_rgb(&px, rgb);
    int n = 0;
    int16_t (*rects)[4] = qrgn_rects(&area, &n);
    for (int k = 0; k < n; ++k) {
        for (int v = rects[k][0]; v < rects[k][2]; ++v) {
            for (int h = rects[k][1]; h < rects[k][3]; ++h) qd_px_put(&px, h - px.bounds[1], v - px.bounds[0], raw);
        }
    }
    free(rects);
    qrgn_free(&area);
}

void wm_fill_pattern(uint32_t port, const struct qrgn *local, uint32_t pixpat)
{
    uint32_t rec = qd_rec(port);
    if (!rec || !pixpat) return;
    uint32_t clip = gr32(rec + P_CLIP), vis = gr32(rec + P_VIS);
    struct qrgn saved_clip, saved_vis, wide;
    qrgn_init(&saved_clip);
    qrgn_init(&saved_vis);
    qrgn_init(&wide);
    qd_rgn_read(clip, &saved_clip);
    qd_rgn_read(vis, &saved_vis);
    qrgn_rect(&wide, -32767, -32767, 32767, 32767);
    qd_rgn_write(clip, &wide);
    qd_rgn_write(vis, &wide);
    qd_paint_region(port, local, pixpat, QD_PAT_COPY, 0);
    qd_rgn_write(clip, &saved_clip);
    qd_rgn_write(vis, &saved_vis);
    qrgn_free(&saved_clip);
    qrgn_free(&saved_vis);
    qrgn_free(&wide);
}

/* Without a color the area becomes transparent. */
static void fill_area(uint32_t port, const struct qrgn *local, CGColorRef color)
{
    struct qt_pixels px;
    struct qrgn area;
    if (!port_area(port, local, &px, &area)) return;
    if (qd_px_bits(&px) != 32) {
        qrgn_free(&area);
        return;
    }
    int width = px.bounds[3] - px.bounds[1], height = px.bounds[2] - px.bounds[0];
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGContextRef cg = CGBitmapContextCreate(px.base, (size_t)width, (size_t)height, 8, (size_t)px.row_bytes, space,
                                            kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little);
    CGColorSpaceRelease(space);
    if (cg) {
        if (color) CGContextSetFillColorWithColor(cg, color);
        int n = 0;
        int16_t (*rects)[4] = qrgn_rects(&area, &n);
        for (int k = 0; k < n; ++k) {
            CGRect r = CGRectMake(rects[k][1] - px.bounds[1], height - (rects[k][2] - px.bounds[0]),
                                  rects[k][3] - rects[k][1], rects[k][2] - rects[k][0]);
            if (color) CGContextFillRect(cg, r);
            else CGContextClearRect(cg, r);
        }
        free(rects);
        CGContextRelease(cg);
    }
    qrgn_free(&area);
}

void wm_fill_cg(uint32_t port, const struct qrgn *local, CGColorRef color)
{
    if (color) fill_area(port, local, color);
}

void wm_clear(uint32_t port, const struct qrgn *local) { fill_area(port, local, NULL); }

void wm_scroll(uint32_t port, const int16_t r[4], int dh, int dv, struct qrgn *exposed)
{
    struct qt_pixels px;
    uint32_t rec = qd_rec(port);
    int16_t area[4];
    memcpy(area, r, 8);
    if (rec) {
        int16_t pr[4];
        qd_read_rect(rec + P_RECT, pr);
        if (area[0] < pr[0]) area[0] = pr[0];
        if (area[1] < pr[1]) area[1] = pr[1];
        if (area[2] > pr[2]) area[2] = pr[2];
        if (area[3] > pr[3]) area[3] = pr[3];
    }
    if (exposed) {
        qrgn_clear(exposed);
        if (area[2] > area[0] && area[3] > area[1]) {
            struct qrgn moved;
            qrgn_init(&moved);
            qrgn_rect16(exposed, area);
            qrgn_rect16(&moved, area);
            qrgn_offset(&moved, dh, dv);
            qrgn_sect_rect(&moved, area);
            qrgn_op(exposed, &moved, RGN_DIFF, exposed);
            qrgn_free(&moved);
        }
    }
    if (!rec || area[2] <= area[0] || area[3] <= area[1] || !qt_port_pixels(port, &px) || !px.base) return;
    int bits = qd_px_bits(&px);
    if (bits < 8) return;
    int bpp = bits / 8;
    int top = area[0] - px.bounds[0], left = area[1] - px.bounds[1];
    int height = area[2] - area[0], width = area[3] - area[1];
    int pw = px.bounds[3] - px.bounds[1], ph = px.bounds[2] - px.bounds[0];
    if (top < 0 || left < 0 || top + height > ph || left + width > pw) return;
    size_t row = (size_t)width * (size_t)bpp;
    uint8_t *copy = malloc(row * (size_t)height);
    if (!copy) return;
    for (int y = 0; y < height; ++y)
        memcpy(copy + row * (size_t)y, px.base + (size_t)(top + y) * (size_t)px.row_bytes + (size_t)left * (size_t)bpp, row);
    for (int y = 0; y < height; ++y) {
        int ty = y + dv;
        if (ty < 0 || ty >= height) continue;
        int sx = 0, tx = dh, n = width;
        if (tx < 0) {
            sx = -tx;
            n -= sx;
            tx = 0;
        }
        if (tx + n > width) n = width - tx;
        if (n <= 0) continue;
        memcpy(px.base + (size_t)(top + ty) * (size_t)px.row_bytes + (size_t)(left + tx) * (size_t)bpp,
               copy + row * (size_t)y + (size_t)sx * (size_t)bpp, (size_t)n * (size_t)bpp);
    }
    free(copy);
}

void wm_draw_picture(uint32_t port, uint32_t picture, const int16_t dst[4], const struct qrgn *clip)
{
    uint32_t rec = qd_rec(port), draw = bridge_lookup("_DrawPicture");
    if (!rec || !picture || !draw) return;
    uint32_t old = qt_raw_port();
    qt_set_current_port(port);
    uint32_t clip_handle = gr32(rec + P_CLIP);
    struct qrgn saved;
    qrgn_init(&saved);
    qd_rgn_read(clip_handle, &saved);
    if (clip) qd_rgn_write(clip_handle, clip);
    uint32_t r = gcalloc(1, 8);
    qd_write_rect(r, dst);
    uint32_t args[2] = {picture, r};
    cpu_call(draw, args, 2);
    gfree(r);
    qd_rgn_write(clip_handle, &saved);
    qrgn_free(&saved);
    qt_set_current_port(old);
}

void wm_port_fg_rgb(uint32_t port, const uint16_t rgb[3])
{
    uint32_t rec = qd_rec(port);
    if (rec) qd_port_set_rgb(rec, 0, rgb);
}

uint32_t wm_copy_pixpat(uint32_t pixpat)
{
    if (!pixpat) return 0;
    uint32_t make = bridge_lookup("_NewPixPat");
    uint32_t copy = make ? (uint32_t)cpu_call(make, NULL, 0) : 0;
    if (copy) qd_copy_pixpat(pixpat, copy);
    return copy;
}

void wm_dispose_pixpat(uint32_t pixpat)
{
    if (pixpat) qd_dispose_pixpat(pixpat);
}

void wm_pixpat_to(uint32_t from, uint32_t to)
{
    if (from && to) qd_copy_pixpat(from, to);
}
