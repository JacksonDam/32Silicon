#include <CoreGraphics/CoreGraphics.h>

#include "qd_internal.h"

#include <math.h>
#include <pthread.h>
#include <stdlib.h>

uint32_t carbon_get_resource(uint32_t type, int16_t id);
uint32_t qd_pack_bits(const uint8_t *src, uint32_t n, uint8_t *out);

struct pic_state {
    int16_t pen_size[2];
    int pen_mode;
    uint8_t pen_pat[8], fill_pat[8], bk_pat[8];
    uint32_t pen_pixpat, fill_pixpat, bk_pixpat;
    uint16_t fg[3], bg[3], op[3], hi[3];
    int16_t oval[2];
    int16_t font, size, mode, ch_extra;
    uint8_t face;
    int32_t sp_extra;
    int clip_written;
    struct qrgn clip;
    int16_t rect[4];
    int have_rect;
    int hilite_written;
    int pen[2], have_pen;
};

struct recording {
    uint32_t pic;
    uint32_t rec;
    int16_t frame[4];
    struct pic_state st;
    int moving[2], corner[2];
    int drawn, area[4];
    struct recording *next;
};

static pthread_mutex_t lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
static struct recording *recordings;

static struct recording *recording_of(uint32_t rec)
{
    uint32_t pic = rec ? gr32(rec + P_PICSAVE) : 0;
    if (!pic) return NULL;
    pthread_mutex_lock(&lock);
    struct recording *r = recordings;
    while (r && r->pic != pic) r = r->next;
    pthread_mutex_unlock(&lock);
    return r;
}

int qd_pic_recording(uint32_t rec) { return recording_of(rec) != NULL; }

/* area: where something was drawn, from the corner of the recorded rectangle */
int qd_pic_drawn(uint32_t rec, int area[4])
{
    struct recording *r = recording_of(rec);
    if (!r || !r->drawn) return 0;
    if (area) memcpy(area, r->area, sizeof(r->area));
    return 1;
}

/* a picture does not say that the pen is 1 unit wide, and playing it larger would leave the lines at 1 pixel */
void qd_pic_state_pen(uint32_t rec)
{
    struct recording *r = recording_of(rec);
    if (r) r->st.pen_size[0] = r->st.pen_size[1] = -1;
}

void qd_pic_origin(uint32_t rec, int dh, int dv)
{
    struct recording *r = recording_of(rec);
    if (!r) return;
    r->moving[0] += dh;
    r->moving[1] += dv;
}

struct out {
    uint8_t *p;
    uint32_t n, cap;
};

static void out_bytes(struct out *o, const void *bytes, uint32_t n)
{
    if (o->n + n > o->cap) {
        while (o->n + n > o->cap) o->cap = o->cap ? o->cap * 2 : 256;
        o->p = realloc(o->p, o->cap);
    }
    memcpy(o->p + o->n, bytes, n);
    o->n += n;
}

static void out16(struct out *o, uint32_t v)
{
    uint8_t b[2] = {(uint8_t)(v >> 8), (uint8_t)v};
    out_bytes(o, b, 2);
}

static void out32(struct out *o, uint32_t v)
{
    out16(o, v >> 16);
    out16(o, v & 0xffff);
}

static void out_rect(struct out *o, const int16_t r[4])
{
    for (int k = 0; k < 4; ++k) out16(o, (uint16_t)r[k]);
}

static void out_pad(struct out *o)
{
    if (o->n & 1) out_bytes(o, "", 1);
}

static void emit(struct recording *r, struct out *o)
{
    out_pad(o);
    if (o->n) qd_put_pic_bytes(r->rec, o->p, o->n);
    free(o->p);
    memset(o, 0, sizeof(*o));
}

void qd_std_put_pic(uint32_t rec, const void *bytes, uint32_t n)
{
    uint32_t pic = rec ? gr32(rec + P_PICSAVE) : 0;
    if (!pic || !n) return;
    uint32_t size = s32_handle_size(pic);
    if (s32_handle_resize(pic, size + n)) {
        qd_set_error(memFullErr);
        return;
    }
    memcpy(g2h(gr32(pic) + size), bytes, n);
}

static void defaults(struct pic_state *st)
{
    st->pen_size[0] = st->pen_size[1] = 1;
    st->pen_mode = QD_PAT_COPY;
    memset(st->pen_pat, 0xff, 8);
    memset(st->fill_pat, 0xff, 8);
    memset(st->bk_pat, 0, 8);
    st->pen_pixpat = st->fill_pixpat = st->bk_pixpat = 0;
    memset(st->fg, 0, sizeof(st->fg));
    memset(st->bg, 0xff, sizeof(st->bg));
    memset(st->op, 0, sizeof(st->op));
    qd_hilite_rgb(st->hi);
    st->oval[0] = st->oval[1] = 0;
    st->font = st->size = st->ch_extra = 0;
    st->mode = QD_SRC_OR;
    st->face = 0;
    st->sp_extra = 0;
    st->clip_written = 0;
    qrgn_init(&st->clip);
    st->have_rect = 0;
    st->hilite_written = st->have_pen = 0;
}

static uint32_t open_picture(uint32_t rec, const int16_t frame[4], const int16_t *src, int32_t hres, int32_t vres)
{
    if (!rec || gr32(rec + P_PICSAVE)) return 0;
    uint32_t pic = s32_handle_new(0, 1);
    if (!pic) return 0;
    struct recording *r = calloc(1, sizeof(*r));
    r->pic = pic;
    r->rec = rec;
    memcpy(r->frame, frame, sizeof(r->frame));
    r->corner[0] = src[1];
    r->corner[1] = src[0];
    defaults(&r->st);
    pthread_mutex_lock(&lock);
    r->next = recordings;
    recordings = r;
    pthread_mutex_unlock(&lock);
    gw32(rec + P_PICSAVE, pic);
    gw16(rec + P_PNVIS, (uint16_t)((int16_t)gr16(rec + P_PNVIS) - 1));
    struct out o = {0};
    out16(&o, 0);
    out_rect(&o, frame);
    qd_std_put_pic(rec, o.p, o.n);
    o.n = 0;
    out16(&o, 0x0011);
    out16(&o, 0x02ff);
    out16(&o, 0x0c00);
    out16(&o, 0xfffe);
    out16(&o, 0);
    out32(&o, (uint32_t)hres);
    out32(&o, (uint32_t)vres);
    out_rect(&o, src);
    out32(&o, 0);
    emit(r, &o);
    return pic;
}

BRIDGE(b_OpenPicture)
{
    int16_t frame[4] = {0, 0, 0, 0};
    if (A(c, 0)) qd_read_rect(A(c, 0), frame);
    R32(c, open_picture(qd_current_rec(), frame, frame, 72 << 16, 72 << 16));
}

BRIDGE(b_OpenCPicture)
{
    uint32_t params = A(c, 0);
    if (!params) {
        R32(c, 0);
        return;
    }
    int16_t src[4];
    qd_read_rect(params, src);
    int32_t hres = (int32_t)gr32(params + 8), vres = (int32_t)gr32(params + 12);
    if (hres <= 0) hres = 72 << 16;
    if (vres <= 0) vres = 72 << 16;
    int16_t frame[4] = {0, 0, (int16_t)((int64_t)(src[2] - src[0]) * (72 << 16) / vres),
                        (int16_t)((int64_t)(src[3] - src[1]) * (72 << 16) / hres)};
    R32(c, open_picture(qd_current_rec(), frame, src, hres, vres));
}

BRIDGE(b_ClosePicture)
{
    uint32_t rec = qd_current_rec();
    struct recording *r = recording_of(rec);
    if (!r) return;
    struct out o = {0};
    out16(&o, 0x00ff);
    emit(r, &o);
    pthread_mutex_lock(&lock);
    for (struct recording **p = &recordings; *p; p = &(*p)->next) {
        if (*p == r) {
            *p = r->next;
            break;
        }
    }
    pthread_mutex_unlock(&lock);
    uint32_t size = s32_handle_size(r->pic);
    if (size >= 10) {
        gw8(gr32(r->pic), (uint8_t)(size >> 8));
        gw8(gr32(r->pic) + 1, (uint8_t)size);
    }
    gw32(rec + P_PICSAVE, 0);
    gw16(rec + P_PNVIS, (uint16_t)((int16_t)gr16(rec + P_PNVIS) + 1));
    qrgn_free(&r->st.clip);
    free(r);
}

static void pattern_of(uint32_t pixpat, uint8_t bits[8], uint32_t *handle)
{
    memset(bits, 0xff, 8);
    *handle = 0;
    if (!pixpat || !gr32(pixpat)) return;
    memcpy(bits, g2h(gr32(pixpat) + 20), 8);
    if ((int16_t)gr16(gr32(pixpat))) *handle = pixpat;
}

static void out_pixpat(struct out *o, uint32_t pp, const uint8_t bits[8])
{
    uint32_t p = gr32(pp);
    int type = (int16_t)gr16(p);
    out16(o, (uint32_t)type);
    out_bytes(o, bits, 8);
    uint32_t map = gr32(p + 2), m = map ? gr32(map) : 0;
    if (type == 2) {
        uint16_t rgb[3] = {0, 0, 0};
        uint32_t t = m && gr32(m + 42) ? gr32(gr32(m + 42)) : 0;
        if (t) for (int k = 0; k < 3; ++k) rgb[k] = gr16(t + 10 + 2 * (uint32_t)k);
        for (int k = 0; k < 3; ++k) out16(o, rgb[k]);
        return;
    }
    if (!m) return;
    uint32_t rb = gr16(m + 4) & 0x3fff;
    int16_t bounds[4];
    qd_read_rect(m + 6, bounds);
    int height = bounds[2] - bounds[0];
    out16(o, 0x8000 | rb);
    out_rect(o, bounds);
    for (int k = 14; k < 38; k += 2) out16(o, gr16(m + (uint32_t)k));
    out32(o, 0);
    out32(o, 0);
    out32(o, 0);
    uint32_t t = gr32(m + 42) ? gr32(gr32(m + 42)) : 0;
    int n = t ? (int16_t)gr16(t + 6) + 1 : 0;
    out32(o, t ? gr32(t) : 0);
    out16(o, t ? gr16(t + 4) : 0);
    out16(o, (uint32_t)(n - 1));
    for (int k = 0; k < n; ++k)
        for (int j = 0; j < 4; ++j) out16(o, gr16(t + 8 + 8 * (uint32_t)k + 2 * (uint32_t)j));
    uint32_t data = gr32(p + 6);
    uint8_t *packed = malloc(rb + rb / 128 + 2);
    for (int y = 0; y < height; ++y) {
        const uint8_t *row = data && gr32(data) && (uint32_t)(y + 1) * rb <= s32_handle_size(data)
                                 ? (const uint8_t *)g2h(gr32(data) + (uint32_t)y * rb)
                                 : NULL;
        uint8_t zero[64] = {0};
        if (!row) row = rb <= sizeof(zero) ? zero : NULL;
        if (!row) break;
        if (rb < 8) {
            out_bytes(o, row, rb);
            continue;
        }
        uint32_t len = qd_pack_bits(row, rb, packed);
        if (rb > 250) out16(o, len);
        else out_bytes(o, (uint8_t[]){(uint8_t)len}, 1);
        out_bytes(o, packed, len);
    }
    free(packed);
}

static void state_pattern(struct out *o, uint32_t field, uint8_t recorded[8], uint32_t *recorded_handle, uint32_t bit_op,
                          uint32_t pix_op, uint32_t rec)
{
    uint8_t bits[8];
    uint32_t handle;
    pattern_of(gr32(rec + field), bits, &handle);
    if (handle) {
        if (handle == *recorded_handle) return;
        out16(o, pix_op);
        out_pixpat(o, handle, bits);
        out_pad(o);
        *recorded_handle = handle;
        memcpy(recorded, bits, 8);
        return;
    }
    if (!*recorded_handle && !memcmp(bits, recorded, 8)) return;
    out16(o, bit_op);
    out_bytes(o, bits, 8);
    memcpy(recorded, bits, 8);
    *recorded_handle = 0;
}

static void state_rgb(struct out *o, uint32_t op, uint16_t recorded[3], const uint16_t now[3])
{
    if (!memcmp(recorded, now, 6)) return;
    out16(o, op);
    for (int k = 0; k < 3; ++k) out16(o, now[k]);
    memcpy(recorded, now, 6);
}

static void state_clip(struct out *o, struct pic_state *st, uint32_t rec)
{
    struct qrgn now;
    qrgn_init(&now);
    qd_rgn_read(gr32(rec + P_CLIP), &now);
    if (st->clip_written && qrgn_equal(&now, &st->clip)) {
        qrgn_free(&now);
        return;
    }
    uint32_t size;
    uint8_t *be = qd_rgn_to_be(&now, &size);
    out16(o, 0x0001);
    out_bytes(o, be, size);
    out_pad(o);
    free(be);
    qrgn_swap(&now, &st->clip);
    qrgn_free(&now);
    st->clip_written = 1;
}

enum { USE_PEN_SIZE = 1, USE_PEN_MODE = 2, USE_PEN_PAT = 4, USE_FILL = 8, USE_BK = 16, USE_COLORS = 32, USE_OVAL = 64,
       USE_TEXT = 128 };

static void state_origin(struct recording *r, struct out *o)
{
    if (!r->moving[0] && !r->moving[1]) return;
    out16(o, 0x000c);
    for (int k = 0; k < 2; ++k) {
        out16(o, (uint16_t)r->moving[k]);
        r->corner[k] += r->moving[k];
        r->moving[k] = 0;
    }
    r->st.clip_written = 0;
}

static void covers(struct recording *r, int top, int left, int bottom, int right)
{
    const int16_t *clip = r->st.clip.box;
    int a[4] = {top > clip[0] ? top : clip[0], left > clip[1] ? left : clip[1], bottom < clip[2] ? bottom : clip[2],
                right < clip[3] ? right : clip[3]};
    if (a[0] >= a[2] || a[1] >= a[3]) return;
    for (int k = 0; k < 4; ++k) {
        a[k] -= r->corner[k & 1 ? 0 : 1];
        if (!r->drawn || (k < 2 ? a[k] < r->area[k] : a[k] > r->area[k])) r->area[k] = a[k];
    }
    r->drawn = 1;
}

static void write_state(struct recording *r, struct out *o, unsigned use)
{
    struct pic_state *st = &r->st;
    uint32_t rec = r->rec;
    if (!st->hilite_written) out16(o, 0x001e);
    st->hilite_written = 1;
    state_origin(r, o);
    if (use & USE_COLORS) {
        uint16_t rgb[3];
        qd_port_fg_rgb(rec, rgb);
        state_rgb(o, 0x001a, st->fg, rgb);
        qd_port_bk_rgb(rec, rgb);
        state_rgb(o, 0x001b, st->bg, rgb);
    }
    state_clip(o, st, rec);
    if (use & USE_PEN_SIZE) {
        int16_t v = (int16_t)gr16(rec + P_PNSIZE), h = (int16_t)gr16(rec + P_PNSIZE + 2);
        if (v != st->pen_size[0] || h != st->pen_size[1]) {
            out16(o, 0x0007);
            out16(o, (uint16_t)v);
            out16(o, (uint16_t)h);
            st->pen_size[0] = v;
            st->pen_size[1] = h;
        }
    }
    int mode = (int16_t)gr16(rec + P_PNMODE);
    if ((use & USE_PEN_MODE) && mode != st->pen_mode) {
        out16(o, 0x0008);
        out16(o, (uint16_t)mode);
        st->pen_mode = mode;
    }
    if (use & USE_PEN_PAT) state_pattern(o, P_PNPAT, st->pen_pat, &st->pen_pixpat, 0x0009, 0x0013, rec);
    if (use & USE_FILL) state_pattern(o, P_FILLPAT, st->fill_pat, &st->fill_pixpat, 0x000a, 0x0014, rec);
    if (use & USE_BK) state_pattern(o, P_BKPAT, st->bk_pat, &st->bk_pixpat, 0x0002, 0x0012, rec);
    if (use & USE_COLORS) {
        uint16_t rgb[3];
        int m = mode >= 40 && mode <= 47 ? mode - 8 : mode;
        if ((use & USE_PEN_MODE) && m >= QD_BLEND && m <= QD_AD_MIN) {
            qd_port_op_rgb(rec, 0, rgb);
            state_rgb(o, 0x001f, st->op, rgb);
        }
        if ((use & USE_PEN_MODE) && m == QD_HILITE) {
            qd_port_op_rgb(rec, 1, rgb);
            state_rgb(o, 0x001d, st->hi, rgb);
        }
    }
    if (use & USE_TEXT) {
        int16_t font = (int16_t)gr16(rec + P_TXFONT), size = (int16_t)gr16(rec + P_TXSIZE);
        int16_t tmode = (int16_t)gr16(rec + P_TXMODE), ch = (int16_t)gr16(rec + P_CHEXTRA);
        uint8_t face = gr8(rec + P_TXFACE);
        int32_t sp = (int32_t)gr32(rec + P_SPEXTRA);
        if (font != st->font) out16(o, 0x0003), out16(o, (uint16_t)font), st->font = font;
        if (face != st->face) out16(o, 0x0004), out_bytes(o, &face, 1), out_pad(o), st->face = face;
        if (tmode != st->mode) out16(o, 0x0005), out16(o, (uint16_t)tmode), st->mode = tmode;
        if (sp != st->sp_extra) out16(o, 0x0006), out32(o, (uint32_t)sp), st->sp_extra = sp;
        if (size != st->size) out16(o, 0x000d), out16(o, (uint16_t)size), st->size = size;
        if (ch != st->ch_extra) out16(o, 0x0016), out16(o, (uint16_t)ch), st->ch_extra = ch;
    }
}

static unsigned verb_uses(int verb)
{
    switch (verb) {
    case VERB_FRAME: return USE_PEN_SIZE | USE_PEN_MODE | USE_PEN_PAT | USE_COLORS;
    case VERB_PAINT: return USE_PEN_MODE | USE_PEN_PAT | USE_COLORS;
    case VERB_ERASE: return USE_BK | USE_COLORS;
    case VERB_FILL: return USE_FILL | USE_COLORS;
    }
    return 0;
}

void qd_pic_shape(uint32_t rec, int kind, int verb, const int16_t r[4], int a, int b)
{
    struct recording *rr = recording_of(rec);
    if (!rr) return;
    struct out o = {0};
    unsigned use = verb_uses(verb);
    if (kind == 1) {
        if (a != rr->st.oval[1] || b != rr->st.oval[0]) {
            write_state(rr, &o, use);
            out16(&o, 0x000b);
            out16(&o, (uint16_t)b);
            out16(&o, (uint16_t)a);
            rr->st.oval[0] = (int16_t)b;
            rr->st.oval[1] = (int16_t)a;
        }
    }
    write_state(rr, &o, use);
    covers(rr, r[0], r[1], r[2], r[3]);
    static const uint32_t base[4] = {0x0030, 0x0040, 0x0050, 0x0060};
    int same = rr->st.have_rect && !memcmp(rr->st.rect, r, 8);
    out16(&o, base[kind] + (uint32_t)verb + (same ? 8 : 0));
    if (!same) out_rect(&o, r);
    if (kind == 3) {
        out16(&o, (uint16_t)a);
        out16(&o, (uint16_t)b);
    }
    memcpy(rr->st.rect, r, 8);
    rr->st.have_rect = 1;
    emit(rr, &o);
}

void qd_pic_poly(uint32_t rec, int verb, uint32_t poly)
{
    struct recording *rr = recording_of(rec);
    if (!rr || !poly || !gr32(poly)) return;
    struct out o = {0};
    write_state(rr, &o, verb_uses(verb));
    out16(&o, 0x0070 + (uint32_t)verb);
    uint32_t p = gr32(poly), size = gr16(p);
    int16_t box[4];
    qd_read_rect(p + 2, box);
    covers(rr, box[0], box[1], box[2] + (int16_t)gr16(rec + P_PNSIZE) + 1, box[3] + (int16_t)gr16(rec + P_PNSIZE + 2) + 1);
    if (size < 10) size = 10;
    for (uint32_t k = 0; k + 1 < size; k += 2) out16(&o, gr16(p + k));
    emit(rr, &o);
}

void qd_pic_rgn(uint32_t rec, int verb, uint32_t rgn)
{
    struct recording *rr = recording_of(rec);
    if (!rr || !rgn) return;
    struct out o = {0};
    write_state(rr, &o, verb_uses(verb));
    out16(&o, 0x0080 + (uint32_t)verb);
    struct qrgn s;
    qrgn_init(&s);
    qd_rgn_read(rgn, &s);
    covers(rr, s.box[0], s.box[1], s.box[2], s.box[3]);
    uint32_t size;
    uint8_t *be = qd_rgn_to_be(&s, &size);
    out_bytes(&o, be, size);
    free(be);
    qrgn_free(&s);
    emit(rr, &o);
}

void qd_pic_line(uint32_t rec, int h0, int v0, int h1, int v1)
{
    struct recording *rr = recording_of(rec);
    if (!rr) return;
    struct out o = {0};
    write_state(rr, &o, USE_PEN_SIZE | USE_PEN_MODE | USE_PEN_PAT | USE_COLORS);
    covers(rr, v0 < v1 ? v0 : v1, h0 < h1 ? h0 : h1, (v0 < v1 ? v1 : v0) + rr->st.pen_size[0] + 1,
           (h0 < h1 ? h1 : h0) + rr->st.pen_size[1] + 1);
    int joined = rr->st.have_pen && rr->st.pen[0] == v0 && rr->st.pen[1] == h0;
    int dh = h1 - h0, dv = v1 - v0, near = dh == (int8_t)dh && dv == (int8_t)dv;
    out16(&o, 0x0020 + (uint32_t)(near ? 2 : 0) + (uint32_t)joined);
    if (!joined) {
        out16(&o, (uint16_t)v0);
        out16(&o, (uint16_t)h0);
    }
    if (near) {
        out16(&o, (uint32_t)((dh & 255) << 8 | (dv & 255)));
    } else {
        out16(&o, (uint16_t)v1);
        out16(&o, (uint16_t)h1);
    }
    rr->st.pen[0] = v1;
    rr->st.pen[1] = h1;
    rr->st.have_pen = 1;
    emit(rr, &o);
}

void qd_pic_text(uint32_t port, int h, int v, const uint8_t *text, int n, int advance)
{
    struct recording *rr = recording_of(qd_rec(port));
    if (!rr || n <= 0) return;
    struct out o = {0};
    write_state(rr, &o, USE_TEXT | USE_COLORS);
    int size = rr->st.size > 0 ? rr->st.size : 12;
    covers(rr, v - 3 * size, h - 2 * size, v + 2 * size, h + advance + 2 * size + n);
    while (n > 0) {
        int count = n > 255 ? 255 : n;
        out16(&o, 0x0028);
        out16(&o, (uint16_t)v);
        out16(&o, (uint16_t)h);
        uint8_t len = (uint8_t)count;
        out_bytes(&o, &len, 1);
        out_bytes(&o, text, (uint32_t)count);
        out_pad(&o);
        text += count;
        n -= count;
    }
    emit(rr, &o);
}

void qd_std_comment(uint32_t rec, int kind, int size, uint32_t handle)
{
    struct recording *rr = recording_of(rec);
    if (!rr) return;
    struct out o = {0};
    if (!size && !handle) {
        out16(&o, 0x00a0);
        out16(&o, (uint16_t)kind);
    } else {
        if (size < 0) size = 0;
        uint32_t have = handle && gr32(handle) ? s32_handle_size(handle) : 0;
        out16(&o, 0x00a1);
        out16(&o, (uint16_t)kind);
        out16(&o, (uint16_t)size);
        for (int k = 0; k < size; ++k) {
            uint8_t b = (uint32_t)k < have ? gr8(gr32(handle) + (uint32_t)k) : 0;
            out_bytes(&o, &b, 1);
        }
    }
    emit(rr, &o);
}

void qd_pic_bits(uint32_t rec, const struct qt_pixels *src, const int16_t sr[4], const int16_t dr[4], int mode,
                 const struct qrgn *mask)
{
    struct recording *rr = recording_of(rec);
    if (!rr || !src->base) return;
    struct out o = {0};
    write_state(rr, &o, USE_COLORS);
    covers(rr, dr[0], dr[1], dr[2], dr[3]);
    int bits = qd_px_bits(src), direct = bits >= 16, components = bits == 32 ? 4 : 3;
    int width = src->bounds[3] - src->bounds[1], height = src->bounds[2] - src->bounds[0];
    uint32_t rb = direct ? (uint32_t)width * 4 : (uint32_t)((width * bits + 15) / 16 * 2);
    int bitmap = bits == 1 && !src->ctab;
    if (direct) {
        out16(&o, mask ? 0x009b : 0x009a);
        out32(&o, 0x000000ff);
    } else {
        out16(&o, (rb < 8 ? 0x0090 : 0x0098) + (mask ? 1 : 0));
    }
    out16(&o, (bitmap ? 0 : 0x8000) | rb);
    out_rect(&o, src->bounds);
    if (!bitmap) {
        out16(&o, 0);
        out16(&o, direct ? 4 : 0);
        out32(&o, 0);
        out32(&o, 72 << 16);
        out32(&o, 72 << 16);
        out16(&o, direct ? 16 : 0);
        out16(&o, direct ? 32 : (uint32_t)bits);
        out16(&o, direct ? (uint32_t)components : 1);
        out16(&o, direct ? 8 : (uint32_t)bits);
        out32(&o, 0);
        out32(&o, 0);
        out32(&o, 0);
    }
    if (!direct && !bitmap) {
        int n = 1 << bits;
        out32(&o, 0);
        out16(&o, 0x8000);
        out16(&o, (uint32_t)(n - 1));
        for (int k = 0; k < n; ++k) {
            uint16_t rgb[3];
            qd_px_rgb(src, (uint32_t)k, rgb);
            out16(&o, (uint32_t)k);
            for (int j = 0; j < 3; ++j) out16(&o, rgb[j]);
        }
    }
    out_rect(&o, sr);
    out_rect(&o, dr);
    out16(&o, (uint16_t)mode);
    if (mask) {
        uint32_t size;
        uint8_t *be = qd_rgn_to_be(mask, &size);
        out_bytes(&o, be, size);
        free(be);
    }
    uint8_t *row = malloc(rb + 1), *packed = malloc(rb + rb / 128 + 4);
    for (int y = 0; y < height; ++y) {
        memset(row, 0, rb);
        for (int x = 0; x < width; ++x) {
            uint32_t raw = qd_px_get(src, x, y);
            if (direct) {
                uint16_t rgb[3];
                qd_px_rgb(src, raw, rgb);
                if (components == 4) row[x] = (uint8_t)(raw >> 24);
                for (int k = 0; k < 3; ++k)
                    row[(size_t)(k + components - 3) * (size_t)width + (size_t)x] = (uint8_t)(rgb[k] >> 8);
            } else {
                int shift = 8 - bits - (x * bits) % 8;
                row[(size_t)(x * bits / 8)] |= (uint8_t)((raw & ((1u << bits) - 1)) << shift);
            }
        }
        uint32_t len = direct ? (uint32_t)(width * components) : rb;
        if (rb < 8) {
            out_bytes(&o, row, len);
            continue;
        }
        uint32_t packed_len = qd_pack_bits(row, len, packed);
        if (rb > 250) out16(&o, packed_len);
        else out_bytes(&o, (uint8_t[]){(uint8_t)packed_len}, 1);
        out_bytes(&o, packed, packed_len);
    }
    free(row);
    free(packed);
    emit(rr, &o);
}

BRIDGE(b_GetPicture) { R32(c, carbon_get_resource('PICT', (int16_t)A(c, 0))); }

BRIDGE(b_QDGetPictureBounds)
{
    uint32_t pic = A(c, 0), out = A(c, 1);
    if (out) {
        int16_t r[4] = {0, 0, 0, 0};
        if (pic && gr32(pic) && s32_handle_size(pic) >= 10) {
            const uint8_t *p = g2h(gr32(pic));
            for (int k = 0; k < 4; ++k) r[k] = (int16_t)qt_be16(p + 2 + 2 * k);
        }
        qd_write_rect(out, r);
    }
    R32(c, out);
}

BRIDGE(b_SwapPortPicSaveHandle)
{
    uint32_t rec = qd_rec(A(c, 0));
    if (!rec) {
        R32(c, 0);
        return;
    }
    uint32_t old = gr32(rec + P_PICSAVE);
    gw32(rec + P_PICSAVE, A(c, 1));
    pthread_mutex_lock(&lock);
    for (struct recording *r = recordings; r; r = r->next) {
        if (r->pic == A(c, 1)) r->rec = rec;
    }
    pthread_mutex_unlock(&lock);
    R32(c, old);
}

BRIDGE(b_IsPortPictureBeingDefined)
{
    uint32_t rec = qd_rec(A(c, 0));
    R32(c, rec && gr32(rec + P_PICSAVE) != 0);
}

struct qd_pict {
    uint32_t refs;
    uint8_t *bytes;
    size_t size;
};

static int picture_at(const uint8_t *bytes, size_t n, size_t at)
{
    return n >= at + 12 && (qt_be16(bytes + at + 10) == 0x0011 || bytes[at + 10] == 0x11);
}

static uint32_t make_pict(const uint8_t *bytes, size_t n)
{
    size_t start;
    if (picture_at(bytes, n, 0)) start = 0;
    else if (picture_at(bytes, n, 512)) start = 512;
    else return 0;
    const uint8_t *p = bytes + start;
    int16_t frame[4];
    for (int k = 0; k < 4; ++k) frame[k] = (int16_t)qt_be16(p + 2 + 2 * k);
    if (qd_rect_empty(frame)) return 0;
    struct qd_pict *q = calloc(1, sizeof(*q));
    q->refs = 1;
    q->size = n - start;
    q->bytes = malloc(q->size);
    memcpy(q->bytes, p, q->size);
    return handle_for_opaque(q);
}

static struct qd_pict *pict_of(uint32_t ref) { return ref && handle_is(ref) ? handle_host(ref) : NULL; }

BRIDGE(b_QDPictCreateWithProvider)
{
    CGDataProviderRef provider = (CGDataProviderRef)s32_cf_from_guest(A(c, 0));
    CFDataRef data = provider ? CGDataProviderCopyData(provider) : NULL;
    uint32_t ref = data ? make_pict(CFDataGetBytePtr(data), (size_t)CFDataGetLength(data)) : 0;
    if (data) CFRelease(data);
    R32(c, ref);
}

BRIDGE(b_QDPictCreateWithURL)
{
    CFURLRef url = (CFURLRef)s32_cf_from_guest(A(c, 0));
    char path[1024];
    uint32_t ref = 0;
    if (url && CFGetTypeID(url) == CFURLGetTypeID() &&
        CFURLGetFileSystemRepresentation(url, true, (UInt8 *)path, sizeof(path))) {
        FILE *f = fopen(path, "rb");
        if (f) {
            fseek(f, 0, SEEK_END);
            long n = ftell(f);
            fseek(f, 0, SEEK_SET);
            uint8_t *bytes = n > 0 ? malloc((size_t)n) : NULL;
            if (bytes && fread(bytes, 1, (size_t)n, f) == (size_t)n) ref = make_pict(bytes, (size_t)n);
            free(bytes);
            fclose(f);
        }
    }
    R32(c, ref);
}

BRIDGE(b_QDPictRetain)
{
    struct qd_pict *q = pict_of(A(c, 0));
    if (q) __atomic_add_fetch(&q->refs, 1, __ATOMIC_RELAXED);
    R32(c, A(c, 0));
}

BRIDGE(b_QDPictRelease)
{
    struct qd_pict *q = pict_of(A(c, 0));
    if (!q || __atomic_sub_fetch(&q->refs, 1, __ATOMIC_RELAXED)) return;
    handle_drop(A(c, 0));
    free(q->bytes);
    free(q);
}

static void pict_geometry(const struct qd_pict *q, double bounds[2], double res[2])
{
    const uint8_t *p = q->bytes;
    int16_t frame[4];
    for (int k = 0; k < 4; ++k) frame[k] = (int16_t)qt_be16(p + 2 + 2 * k);
    bounds[0] = frame[3] - frame[1];
    bounds[1] = frame[2] - frame[0];
    res[0] = res[1] = 72;
    if (q->size >= 40 && qt_be16(p + 10) == 0x0011 && qt_be16(p + 14) == 0x0c00 && qt_be16(p + 16) == 0xfffe) {
        double hres = (int32_t)qt_be32(p + 20) / 65536.0, vres = (int32_t)qt_be32(p + 24) / 65536.0;
        int16_t src[4];
        for (int k = 0; k < 4; ++k) src[k] = (int16_t)qt_be16(p + 28 + 2 * k);
        if (hres > 0 && vres > 0) {
            res[0] = hres;
            res[1] = vres;
            bounds[0] = (src[3] - src[1]) * 72 / hres;
            bounds[1] = (src[2] - src[0]) * 72 / vres;
        }
    }
}

BRIDGE(b_QDPictGetBounds)
{
    struct qd_pict *q = pict_of(A(c, 1));
    float v[4] = {0, 0, 0, 0};
    if (q) {
        double bounds[2], res[2];
        pict_geometry(q, bounds, res);
        v[2] = (float)bounds[0];
        v[3] = (float)bounds[1];
    }
    if (A(c, 0)) memcpy(g2h(A(c, 0)), v, sizeof(v));
    c->pop = 4;
    R32(c, A(c, 0));
}

BRIDGE(b_QDPictGetResolution)
{
    struct qd_pict *q = pict_of(A(c, 0));
    double bounds[2], res[2] = {72, 72};
    if (q) pict_geometry(q, bounds, res);
    float x = (float)res[0], y = (float)res[1];
    if (A(c, 1)) memcpy(g2h(A(c, 1)), &x, 4);
    if (A(c, 2)) memcpy(g2h(A(c, 2)), &y, 4);
}

void qt_play_picture(const uint8_t *p, size_t n, const int16_t dst[4]);

/* part: which pixels of the picture at width x height to draw, or NULL; rect is where the whole picture belongs */
int qd_picture_part_to_cg(CGContextRef ctx, CGRect rect, const uint8_t *bytes, size_t size, int width, int height,
                          const int part[4])
{
    if (width <= 0 || height <= 0 || width > 16384 || height > 16384) return 0;
    int16_t whole[4] = {0, 0, (int16_t)height, (int16_t)width};
    if (part) {
        whole[0] = (int16_t)-part[0];
        whole[1] = (int16_t)-part[1];
        whole[2] = (int16_t)(height - part[0]);
        whole[3] = (int16_t)(width - part[1]);
        double across = rect.size.width / width, down = rect.size.height / height;
        rect = CGRectMake(rect.origin.x + part[1] * across, rect.origin.y + (height - part[2]) * down,
                          (part[3] - part[1]) * across, (part[2] - part[0]) * down);
        width = part[3] - part[1];
        height = part[2] - part[0];
        if (width <= 0 || height <= 0) return 0;
    }
    uint32_t slot = gcalloc(1, 16);
    int16_t bounds[4] = {0, 0, (int16_t)height, (int16_t)width};
    qd_write_rect(slot + 4, bounds);
    uint32_t new_gworld = bridge_lookup("_NewGWorld"), set = bridge_lookup("_SetGWorld"), get = bridge_lookup("_GetGWorld");
    uint32_t args[6] = {slot, 32, slot + 4, 0, 0, 0};
    if (!new_gworld || (int16_t)cpu_call(new_gworld, args, 6) || !gr32(slot)) {
        gfree(slot);
        return 0;
    }
    uint32_t gw = gr32(slot), saved = gcalloc(1, 8);
    uint32_t get_args[2] = {saved, saved + 4}, set_args[2] = {gw, 0};
    cpu_call(get, get_args, 2);
    cpu_call(set, set_args, 2);
    struct qt_pixels px;
    int have = qt_port_pixels(gw, &px) && px.base;
    size_t pixels = have ? (size_t)px.row_bytes / 4 * (size_t)height : 0;
    uint32_t *all = have ? (uint32_t *)px.base : NULL;
    for (size_t k = 0; k < pixels; ++k) all[k] = CFSwapInt32HostToBig(0x00ffffff);
    qd_opaque_blits = 1;
    qt_play_picture(bytes, size, whole);
    qd_opaque_blits = 0;
    for (size_t k = 0; k < pixels; ++k)
        if (!(all[k] & CFSwapInt32HostToBig(0xff000000u))) all[k] = 0;
    set_args[0] = gr32(saved);
    set_args[1] = gr32(saved + 4);
    cpu_call(set, set_args, 2);
    int drawn = 0;
    if (have) {
        CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
        CGContextRef bitmap = CGBitmapContextCreate(px.base, (size_t)width, (size_t)height, 8, (size_t)px.row_bytes, space,
                                                    kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Big);
        CGColorSpaceRelease(space);
        CGImageRef image = bitmap ? CGBitmapContextCreateImage(bitmap) : NULL;
        if (image) CGContextDrawImage(ctx, rect, image), drawn = 1;
        if (image) CGImageRelease(image);
        if (bitmap) CGContextRelease(bitmap);
    }
    uint32_t dispose = bridge_lookup("_DisposeGWorld"), dispose_args[1] = {gw};
    if (dispose) cpu_call(dispose, dispose_args, 1);
    gfree(saved);
    gfree(slot);
    return drawn;
}

int qd_picture_to_cg(CGContextRef ctx, CGRect rect, const uint8_t *bytes, size_t size, int width, int height)
{
    return qd_picture_part_to_cg(ctx, rect, bytes, size, width, height, NULL);
}

BRIDGE(b_QDPictDrawToCGContext)
{
    CGContextRef ctx = (CGContextRef)s32_cf_from_guest(A(c, 0));
    float rf[4];
    memcpy(rf, &c->args[1], sizeof(rf));
    struct qd_pict *q = pict_of(A(c, 5));
    if (!ctx || CFGetTypeID(ctx) != CGContextGetTypeID() || !q) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    CGRect rect = CGRectMake(rf[0], rf[1], rf[2], rf[3]);
    CGRect device = CGContextConvertRectToDeviceSpace(ctx, rect);
    int width = (int)ceil(fabs(device.size.width)), height = (int)ceil(fabs(device.size.height));
    qd_picture_to_cg(ctx, rect, q->bytes, q->size, width, height);
    R32(c, noErr);
}

BRIDGE(b_NCMBeginMatching)
{
    static int token;
    if (A(c, 2)) gw32(A(c, 2), handle_for_opaque(&token));
    R32(c, noErr);
}

BRIDGE(b_Nothing) { (void)c; }
BRIDGE(b_NoError) { R32(c, noErr); }

BRIDGE(b_NCMDrawMatchedPicture)
{
    uint32_t draw = bridge_lookup("_DrawPicture");
    uint32_t args[2] = {A(c, 0), A(c, 2)};
    if (draw) cpu_call(draw, args, 2);
}

BRIDGE(b_ReturnFirst) { R32(c, A(c, 0)); }

static void invoke(struct gcall *c, unsigned count)
{
    uint32_t proc = A(c, count), args[4];
    for (unsigned k = 0; k < count; ++k) args[k] = A(c, k);
    R32(c, proc ? (uint32_t)(int32_t)(int16_t)cpu_call(proc, args, count) : (uint32_t)paramErr);
}

BRIDGE(b_InvokeInitPickMethodUPP) { invoke(c, 3); }
BRIDGE(b_InvokeRecordColorsUPP) { invoke(c, 4); }
BRIDGE(b_InvokeCalcColorTableUPP) { invoke(c, 4); }
BRIDGE(b_InvokeDisposeColorPickMethodUPP) { invoke(c, 1); }

static const struct bridge_def defs[] = {
    BFN("_OpenPicture", b_OpenPicture),
    BFN("_OpenCPicture", b_OpenCPicture),
    BFN("_ClosePicture", b_ClosePicture),
    BFN("_GetPicture", b_GetPicture),
    BFN("_QDGetPictureBounds", b_QDGetPictureBounds),
    BFN("_SwapPortPicSaveHandle", b_SwapPortPicSaveHandle),
    BFN("_IsPortPictureBeingDefined", b_IsPortPictureBeingDefined),
    BFN("_QDPictCreateWithProvider", b_QDPictCreateWithProvider),
    BFN("_QDPictCreateWithURL", b_QDPictCreateWithURL),
    BFN("_QDPictRetain", b_QDPictRetain),
    BFN("_QDPictRelease", b_QDPictRelease),
    BFN("_QDPictGetBounds", b_QDPictGetBounds),
    BFN("_QDPictGetResolution", b_QDPictGetResolution),
    BFN("_QDPictDrawToCGContext", b_QDPictDrawToCGContext),
    BFN("_NCMBeginMatching", b_NCMBeginMatching),
    BFN("_CMEndMatching", b_Nothing),
    BFN("_CMEnableMatchingComment", b_Nothing),
    BFN("_NCMUseProfileComment", b_NoError),
    BFN("_NCMDrawMatchedPicture", b_NCMDrawMatchedPicture),
    BFN("_NewInitPickMethodUPP", b_ReturnFirst),
    BFN("_NewRecordColorsUPP", b_ReturnFirst),
    BFN("_NewCalcColorTableUPP", b_ReturnFirst),
    BFN("_NewDisposeColorPickMethodUPP", b_ReturnFirst),
    BFN("_DisposeInitPickMethodUPP", b_Nothing),
    BFN("_DisposeRecordColorsUPP", b_Nothing),
    BFN("_DisposeCalcColorTableUPP", b_Nothing),
    BFN("_DisposeDisposeColorPickMethodUPP", b_Nothing),
    BFN("_InvokeInitPickMethodUPP", b_InvokeInitPickMethodUPP),
    BFN("_InvokeRecordColorsUPP", b_InvokeRecordColorsUPP),
    BFN("_InvokeCalcColorTableUPP", b_InvokeCalcColorTableUPP),
    BFN("_InvokeDisposeColorPickMethodUPP", b_InvokeDisposeColorPickMethodUPP),
};

void qd_picture_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
