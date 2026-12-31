#include <CoreGraphics/CoreGraphics.h>

#include "qd_internal.h"
#include "ctl_qd.h"

#include <stdlib.h>
#include <string.h>

uint32_t wm_copy_pixpat(uint32_t pixpat);
void wm_dispose_pixpat(uint32_t pixpat);
void wm_pixpat_to(uint32_t from, uint32_t to);

static const uint32_t pattern_fields[3] = {P_PNPAT, P_BKPAT, P_FILLPAT};

struct ctl_port_state {
    uint32_t rec;
    uint8_t pen[10];
    uint16_t pnvis;
    uint32_t pats[3];
    uint32_t copies[3];
    uint16_t fg[3], bk[3];
    uint32_t fgcolor, bkcolor;
    uint16_t text[4];
    struct qrgn clip;
};

uint32_t ctl_current_port(void) { return qt_raw_port(); }

void ctl_set_current_port(uint32_t port) { qt_set_current_port(port); }

int ctl_port_valid(uint32_t port) { return port && qd_rec(port) != 0; }

struct ctl_port_state *ctl_port_save(uint32_t port)
{
    uint32_t rec = qd_rec(port);
    if (!rec) return NULL;
    struct ctl_port_state *s = calloc(1, sizeof(*s));
    s->rec = rec;
    memcpy(s->pen, g2h(rec + P_PNLOC), 10);
    s->pnvis = gr16(rec + P_PNVIS);
    for (int k = 0; k < 3; ++k) {
        s->pats[k] = gr32(rec + pattern_fields[k]);
        s->copies[k] = s->pats[k] ? wm_copy_pixpat(s->pats[k]) : 0;
    }
    qd_port_fg_rgb(rec, s->fg);
    qd_port_bk_rgb(rec, s->bk);
    s->fgcolor = gr32(rec + P_FGCOLOR);
    s->bkcolor = gr32(rec + P_BKCOLOR);
    s->text[0] = gr16(rec + P_TXFONT);
    s->text[1] = gr16(rec + P_TXFACE);
    s->text[2] = gr16(rec + P_TXMODE);
    s->text[3] = gr16(rec + P_TXSIZE);
    qrgn_init(&s->clip);
    qd_rgn_read(gr32(rec + P_CLIP), &s->clip);
    return s;
}

void ctl_port_state_free(struct ctl_port_state *s)
{
    if (!s) return;
    for (int k = 0; k < 3; ++k) {
        if (s->copies[k]) wm_dispose_pixpat(s->copies[k]);
    }
    qrgn_free(&s->clip);
    free(s);
}

void ctl_port_restore(struct ctl_port_state *s, uint32_t port)
{
    uint32_t rec = qd_rec(port);
    if (!s || !rec) return;
    memcpy(g2h(rec + P_PNLOC), s->pen, 10);
    gw16(rec + P_PNVIS, s->pnvis);
    for (int k = 0; k < 3; ++k) {
        if (!s->pats[k]) continue;
        if (rec != s->rec) {
            qd_port_copy_pixpat(rec, k, s->copies[k]);
            continue;
        }
        if (s->copies[k]) wm_pixpat_to(s->copies[k], s->pats[k]);
        gw32(rec + pattern_fields[k], s->pats[k]);
    }
    qd_port_set_rgb(rec, 0, s->fg);
    qd_port_set_rgb(rec, 1, s->bk);
    gw32(rec + P_FGCOLOR, s->fgcolor);
    gw32(rec + P_BKCOLOR, s->bkcolor);
    gw16(rec + P_TXFONT, s->text[0]);
    gw16(rec + P_TXFACE, s->text[1]);
    gw16(rec + P_TXMODE, s->text[2]);
    gw16(rec + P_TXSIZE, s->text[3]);
    uint32_t clip = gr32(rec + P_CLIP);
    if (clip) qd_rgn_write(clip, &s->clip);
}

void ctl_port_get_clip(uint32_t port, struct qrgn *out)
{
    uint32_t rec = qd_rec(port);
    qrgn_clear(out);
    if (rec) qd_rgn_read(gr32(rec + P_CLIP), out);
}

void ctl_port_set_clip(uint32_t port, const struct qrgn *local)
{
    uint32_t rec = qd_rec(port);
    uint32_t clip = rec ? gr32(rec + P_CLIP) : 0;
    if (clip) qd_rgn_write(clip, local);
}

void ctl_port_clip_to(uint32_t port, const struct qrgn *local)
{
    uint32_t rec = qd_rec(port);
    uint32_t clip = rec ? gr32(rec + P_CLIP) : 0;
    if (!clip || !local) return;
    struct qrgn r;
    qrgn_init(&r);
    qd_rgn_read(clip, &r);
    qrgn_op(&r, local, RGN_SECT, &r);
    qd_rgn_write(clip, &r);
    qrgn_free(&r);
}

void ctl_port_visible(uint32_t port, struct qrgn *out) { qd_port_clip(port, out); }

void ctl_port_bounds(uint32_t port, int16_t out[4])
{
    uint32_t rec = qd_rec(port);
    if (rec) qd_read_rect(rec + P_RECT, out);
    else memset(out, 0, 8);
}

void ctl_port_reach(uint32_t port, int left, int top)
{
    uint32_t rec = qd_rec(port);
    int16_t r[4];
    if (!rec) return;
    qd_read_rect(rec + P_RECT, r);
    r[0] = qd_clamp16(r[0] - top);
    r[1] = qd_clamp16(r[1] - left);
    qd_write_rect(rec + P_RECT, r);
}

void ctl_erase_region(uint32_t port, const struct qrgn *local)
{
    if (!qd_rec(port) || !local || qrgn_empty(local)) return;
    uint32_t old = qt_raw_port();
    qt_set_current_port(port);
    uint32_t rgn = qt_new_region();
    if (rgn) {
        qd_rgn_write(rgn, local);
        qd_do_rgn(VERB_ERASE, rgn);
        qt_dispose_region(rgn);
    }
    qt_set_current_port(old);
}

void ctl_port_fg(uint32_t port, uint16_t out[3])
{
    uint32_t rec = qd_rec(port);
    if (rec) qd_port_fg_rgb(rec, out);
    else memset(out, 0, 6);
}

void ctl_port_bk(uint32_t port, uint16_t out[3])
{
    uint32_t rec = qd_rec(port);
    if (rec) qd_port_bk_rgb(rec, out);
    else memset(out, 0xff, 6);
}

void ctl_port_set_fg(uint32_t port, const uint16_t rgb[3])
{
    uint32_t rec = qd_rec(port);
    if (rec) qd_port_set_rgb(rec, 0, rgb);
}

void ctl_port_set_bk(uint32_t port, const uint16_t rgb[3])
{
    uint32_t rec = qd_rec(port);
    if (!rec) return;
    qd_port_set_rgb(rec, 1, rgb);
    static const uint8_t white[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    qd_set_pattern_bits(rec, 1, white);
}

void ctl_port_text(uint32_t port, int16_t *font, int16_t *face, int16_t *size, int16_t *mode)
{
    uint32_t rec = qd_rec(port);
    if (font) *font = rec ? (int16_t)gr16(rec + P_TXFONT) : 0;
    if (face) *face = rec ? (int16_t)(gr16(rec + P_TXFACE) & 0xff) : 0;
    if (size) *size = rec ? (int16_t)gr16(rec + P_TXSIZE) : 0;
    if (mode) *mode = rec ? (int16_t)gr16(rec + P_TXMODE) : 0;
}

enum { TEXT_GRAYISH = 49 };

/* The foreground colour, halfway to the background in the grayishTextOr mode */
void ctl_port_text_rgb(uint32_t port, double rgb[3])
{
    uint32_t rec = qd_rec(port);
    uint16_t fore[3] = {0, 0, 0}, back[3] = {0xffff, 0xffff, 0xffff};
    if (rec) {
        qd_port_fg_rgb(rec, fore);
        qd_port_bk_rgb(rec, back);
    }
    int grey = rec && gr16(rec + P_TXMODE) == TEXT_GRAYISH;
    for (int k = 0; k < 3; ++k) rgb[k] = (grey ? (fore[k] + back[k]) / 2.0 : fore[k]) / 65535.0;
}

void ctl_port_set_text(uint32_t port, int16_t font, int16_t face, int16_t size, int16_t mode)
{
    uint32_t rec = qd_rec(port);
    if (!rec) return;
    if (font >= 0) gw16(rec + P_TXFONT, (uint16_t)font);
    if (face >= 0) {
        uint8_t *p = g2h(rec + P_TXFACE);
        p[0] = (uint8_t)face;
    }
    if (size >= 0) gw16(rec + P_TXSIZE, (uint16_t)size);
    if (mode >= 0) gw16(rec + P_TXMODE, (uint16_t)mode);
}

void ctl_port_normalize(uint32_t port)
{
    uint32_t rec = qd_rec(port);
    if (!rec) return;
    static const uint16_t white[3] = {0xffff, 0xffff, 0xffff};
    static const uint16_t none[3] = {0, 0, 0};
    static const uint8_t black[8] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
    qd_port_set_rgb(rec, 0, none);
    qd_port_set_rgb(rec, 1, white);
    gw16(rec + P_PNSIZE, 1);
    gw16(rec + P_PNSIZE + 2, 1);
    gw16(rec + P_PNMODE, QD_PAT_COPY);
    qd_set_pattern_bits(rec, 0, black);
    gw16(rec + P_TXMODE, QD_SRC_OR);
}

void ctl_port_drawn(uint32_t port, const int16_t r[4]) { qt_port_drawn(port, r); }

struct cg_priv {
    struct qt_pixels px;
    uint8_t *temp;
    int16_t area[4];
    struct qrgn clip;
};

static CGBitmapInfo direct_info(uint32_t format, int *ok)
{
    *ok = 1;
    switch (format) {
    case k32ARGBPixelFormat: return (CGBitmapInfo)kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Big;
    case k32BGRAPixelFormat: return (CGBitmapInfo)kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little;
    case k32RGBAPixelFormat: return (CGBitmapInfo)kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big;
    default: *ok = 0; return 0;
    }
}

CGContextRef ctl_cg_begin(struct ctl_cg *s, uint32_t port, const struct qrgn *clip, int port_clip)
{
    memset(s, 0, sizeof(*s));
    s->port = port;
    if (!qd_rec(port)) return NULL;
    struct cg_priv *p = calloc(1, sizeof(*p));
    if (!qt_port_pixels(port, &p->px) || !p->px.base) {
        free(p);
        return NULL;
    }
    qrgn_init(&p->clip);
    if (port_clip) qd_port_clip(port, &p->clip);
    else qrgn_rect16(&p->clip, p->px.bounds);
    if (clip) qrgn_op(&p->clip, clip, RGN_SECT, &p->clip);
    if (qrgn_empty(&p->clip)) {
        qrgn_free(&p->clip);
        free(p);
        return NULL;
    }
    int direct = 0;
    CGBitmapInfo info = direct_info(p->px.format, &direct);
    const int16_t *b = p->px.bounds;
    int width = b[3] - b[1], height = b[2] - b[0];
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGContextRef cg = NULL;
    if (direct) {
        p->area[0] = b[0];
        p->area[1] = b[1];
        p->area[2] = b[2];
        p->area[3] = b[3];
        cg = CGBitmapContextCreate(p->px.base, (size_t)width, (size_t)height, 8, (size_t)p->px.row_bytes, space, info);
    } else {
        memcpy(p->area, p->clip.box, 8);
        int aw = p->area[3] - p->area[1], ah = p->area[2] - p->area[0];
        if (aw > 0 && ah > 0) {
            p->temp = calloc((size_t)aw * (size_t)ah, 4);
            for (int v = 0; v < ah; ++v)
                for (int h = 0; h < aw; ++h) {
                    uint16_t rgb[3];
                    qd_px_rgb(&p->px, qd_px_get(&p->px, p->area[1] + h - b[1], p->area[0] + v - b[0]), rgb);
                    uint8_t *d = p->temp + ((size_t)v * (size_t)aw + (size_t)h) * 4;
                    d[0] = (uint8_t)(rgb[2] >> 8);
                    d[1] = (uint8_t)(rgb[1] >> 8);
                    d[2] = (uint8_t)(rgb[0] >> 8);
                    d[3] = 0xff;
                }
            cg = CGBitmapContextCreate(p->temp, (size_t)aw, (size_t)ah, 8, (size_t)aw * 4, space,
                                       (CGBitmapInfo)kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little);
        }
    }
    CGColorSpaceRelease(space);
    if (!cg) {
        free(p->temp);
        qrgn_free(&p->clip);
        free(p);
        return NULL;
    }
    int ah = p->area[2] - p->area[0];
    CGContextTranslateCTM(cg, 0, ah);
    CGContextScaleCTM(cg, 1, -1);
    CGContextTranslateCTM(cg, -p->area[1], -p->area[0]);
    int n = 0;
    int16_t (*rects)[4] = qrgn_rects(&p->clip, &n);
    CGRect *cr = calloc((size_t)(n ? n : 1), sizeof(CGRect));
    for (int k = 0; k < n; ++k)
        cr[k] = CGRectMake(rects[k][1], rects[k][0], rects[k][3] - rects[k][1], rects[k][2] - rects[k][0]);
    CGContextClipToRects(cg, cr, (size_t)n);
    free(cr);
    free(rects);
    s->cg = cg;
    s->priv = p;
    return cg;
}

void ctl_cg_end(struct ctl_cg *s)
{
    struct cg_priv *p = s->priv;
    if (!p) return;
    if (s->cg) CGContextFlush(s->cg);
    if (p->temp) {
        int aw = p->area[3] - p->area[1];
        const int16_t *b = p->px.bounds;
        int n = 0;
        int16_t (*rects)[4] = qrgn_rects(&p->clip, &n);
        for (int k = 0; k < n; ++k)
            for (int v = rects[k][0]; v < rects[k][2]; ++v)
                for (int h = rects[k][1]; h < rects[k][3]; ++h) {
                    const uint8_t *d = p->temp + ((size_t)(v - p->area[0]) * (size_t)aw + (size_t)(h - p->area[1])) * 4;
                    uint16_t rgb[3] = {(uint16_t)(d[2] * 257), (uint16_t)(d[1] * 257), (uint16_t)(d[0] * 257)};
                    qd_px_put(&p->px, h - b[1], v - b[0], qd_px_from_rgb(&p->px, rgb));
                }
        free(rects);
        free(p->temp);
    }
    if (s->cg) CGContextRelease(s->cg);
    qt_port_drawn(s->port, p->clip.box);
    qrgn_free(&p->clip);
    free(p);
    s->cg = NULL;
    s->priv = NULL;
}

uint32_t ctl_tile_pixpat(int width, int height, uint32_t *pixels)
{
    uint32_t row = (uint32_t)width * 4;
    uint32_t pm = qd_new_pixmap(), data = s32_handle_new(row * (uint32_t)height, 1), pp = s32_handle_new(PIXPAT_SIZE, 1);
    if (!pm || !data || !pp) {
        qd_dispose_pixmap(pm);
        s32_handle_dispose(data);
        s32_handle_dispose(pp);
        return 0;
    }
    uint32_t m = gr32(pm);
    gw16(m + 4, (uint16_t)(0x8000 | row));
    int16_t b[4] = {0, 0, (int16_t)height, (int16_t)width};
    qd_write_rect(m + 6, b);
    gw16(m + 16, 0);
    gw32(m + 18, 0);
    gw16(m + 30, 16);
    gw16(m + 32, 32);
    gw16(m + 34, 3);
    gw16(m + 36, 8);
    gw32(m + 38, k32ARGBPixelFormat);
    uint32_t p = gr32(pp);
    gw16(p, 1);
    gw32(p + 2, pm);
    gw32(p + 6, data);
    gw16(p + 14, 0xffff);
    if (pixels) *pixels = gr32(data);
    return pp;
}

void ctl_port_set_bk_pixpat(uint32_t port, uint32_t pp, const uint16_t rgb[3])
{
    uint32_t rec = qd_rec(port);
    if (rec && pp) {
        qd_port_set_rgb(rec, 1, rgb);
        uint32_t own = qd_port_own_pixpat(rec, 1);
        if (own && gr32(own)) {
            qd_copy_pixpat(pp, own);
            gw32(rec + P_BKPAT, own);
        }
    }
    if (pp) qd_dispose_pixpat(pp);
}

void ctl_port_pattern_origin(uint32_t port, int16_t out[2])
{
    uint32_t rec = qd_rec(port);
    out[0] = out[1] = 0;
    if (rec) qd_port_pattern_origin(rec, out);
}

void ctl_port_set_pen_black(uint32_t port)
{
    static const uint8_t black[8] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
    uint32_t rec = qd_rec(port);
    if (rec) qd_set_pattern_bits(rec, 0, black);
}
