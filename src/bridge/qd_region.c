#include <CoreGraphics/CoreGraphics.h>

#include "qd_internal.h"

#include <limits.h>
#include <pthread.h>
#include <stdlib.h>

enum { RGN_LIMIT = 32766, RGN_END = 0x7fff };

int16_t qd_clamp16(int32_t v) { return (int16_t)(v < -32768 ? -32768 : v > 32767 ? 32767 : v); }

void qd_read_rect(uint32_t a, int16_t r[4])
{
    for (int k = 0; k < 4; ++k) r[k] = (int16_t)gr16(a + 2 * (uint32_t)k);
}

void qd_write_rect(uint32_t a, const int16_t r[4])
{
    for (int k = 0; k < 4; ++k) gw16(a + 2 * (uint32_t)k, (uint16_t)r[k]);
}

int qd_rect_empty(const int16_t r[4]) { return r[2] <= r[0] || r[3] <= r[1]; }

void qrgn_init(struct qrgn *r) { memset(r, 0, sizeof(*r)); }

void qrgn_free(struct qrgn *r)
{
    free(r->data);
    memset(r, 0, sizeof(*r));
}

void qrgn_clear(struct qrgn *r)
{
    r->len = 0;
    memset(r->box, 0, sizeof(r->box));
}

static void reserve(struct qrgn *r, int words)
{
    if (r->len + words <= r->cap) return;
    int cap = r->cap ? r->cap : 32;
    while (cap < r->len + words) cap *= 2;
    r->data = realloc(r->data, sizeof(int16_t) * (size_t)cap);
    r->cap = cap;
}

void qrgn_rect(struct qrgn *r, int top, int left, int bottom, int right)
{
    qrgn_clear(r);
    top = qd_clamp16(top);
    left = qd_clamp16(left);
    bottom = qd_clamp16(bottom);
    right = qd_clamp16(right);
    if (bottom <= top || right <= left) return;
    reserve(r, 5);
    int16_t *d = r->data;
    d[0] = (int16_t)top;
    d[1] = (int16_t)bottom;
    d[2] = 1;
    d[3] = (int16_t)left;
    d[4] = (int16_t)right;
    r->len = 5;
    r->box[0] = (int16_t)top;
    r->box[1] = (int16_t)left;
    r->box[2] = (int16_t)bottom;
    r->box[3] = (int16_t)right;
}

void qrgn_rect16(struct qrgn *r, const int16_t rect[4]) { qrgn_rect(r, rect[0], rect[1], rect[2], rect[3]); }

void qrgn_copy(struct qrgn *dst, const struct qrgn *src)
{
    if (dst == src) return;
    qrgn_clear(dst);
    reserve(dst, src->len);
    if (src->len) memcpy(dst->data, src->data, sizeof(int16_t) * (size_t)src->len);
    dst->len = src->len;
    memcpy(dst->box, src->box, sizeof(dst->box));
}

void qrgn_swap(struct qrgn *a, struct qrgn *b)
{
    struct qrgn t = *a;
    *a = *b;
    *b = t;
}

int qrgn_empty(const struct qrgn *r) { return r->len == 0; }

int qrgn_is_rect(const struct qrgn *r) { return r->len <= 5; }

int qrgn_equal(const struct qrgn *a, const struct qrgn *b)
{
    return a->len == b->len && (!a->len || !memcmp(a->data, b->data, sizeof(int16_t) * (size_t)a->len));
}

void qrgn_begin(struct qrgn_builder *b, struct qrgn *out)
{
    memset(b, 0, sizeof(*b));
    b->r = out;
    b->last = -1;
    qrgn_clear(out);
}

void qrgn_span(struct qrgn_builder *b, int left, int right)
{
    left = qd_clamp16(left);
    right = qd_clamp16(right);
    if (right <= left) return;
    if (b->nspans + 2 > b->capspans) {
        b->capspans = b->capspans ? b->capspans * 2 : 16;
        b->spans = realloc(b->spans, sizeof(int16_t) * (size_t)b->capspans);
    }
    b->spans[b->nspans++] = (int16_t)left;
    b->spans[b->nspans++] = (int16_t)right;
}

void qrgn_row(struct qrgn_builder *b, int top, int bottom)
{
    top = qd_clamp16(top);
    bottom = qd_clamp16(bottom);
    int n = b->nspans / 2;
    b->nspans = 0;
    if (bottom <= top || !n) return;
    int16_t *s = b->spans;
    for (int i = 1; i < n; ++i) {
        int16_t l = s[2 * i], r = s[2 * i + 1];
        int j = i - 1;
        while (j >= 0 && s[2 * j] > l) {
            s[2 * j + 2] = s[2 * j];
            s[2 * j + 3] = s[2 * j + 1];
            --j;
        }
        s[2 * j + 2] = l;
        s[2 * j + 3] = r;
    }
    int m = 0;
    for (int i = 0; i < n; ++i) {
        if (m && s[2 * i] <= s[2 * m - 1]) {
            if (s[2 * i + 1] > s[2 * m - 1]) s[2 * m - 1] = s[2 * i + 1];
            continue;
        }
        s[2 * m] = s[2 * i];
        s[2 * m + 1] = s[2 * i + 1];
        ++m;
    }
    struct qrgn *r = b->r;
    if (b->last >= 0) {
        int16_t *p = r->data + b->last;
        if (p[1] == top && p[2] == m && !memcmp(p + 3, s, sizeof(int16_t) * 2 * (size_t)m)) {
            p[1] = (int16_t)bottom;
            return;
        }
        if (top < p[1]) top = p[1];
        if (bottom <= top) return;
    }
    reserve(r, 3 + 2 * m);
    b->last = r->len;
    int16_t *p = r->data + r->len;
    p[0] = (int16_t)top;
    p[1] = (int16_t)bottom;
    p[2] = (int16_t)m;
    memcpy(p + 3, s, sizeof(int16_t) * 2 * (size_t)m);
    r->len += 3 + 2 * m;
}

void qrgn_end(struct qrgn_builder *b)
{
    struct qrgn *r = b->r;
    free(b->spans);
    b->spans = NULL;
    memset(r->box, 0, sizeof(r->box));
    if (!r->len) return;
    int left = INT_MAX, right = INT_MIN, bottom = 0;
    for (int at = 0; at < r->len; at += 3 + 2 * r->data[at + 2]) {
        int n = r->data[at + 2];
        if (r->data[at + 3] < left) left = r->data[at + 3];
        if (r->data[at + 2 + 2 * n] > right) right = r->data[at + 2 + 2 * n];
        bottom = r->data[at + 1];
    }
    r->box[0] = r->data[0];
    r->box[1] = (int16_t)left;
    r->box[2] = (int16_t)bottom;
    r->box[3] = (int16_t)right;
}

static int combine(int op, int a, int b)
{
    switch (op) {
    case RGN_UNION: return a || b;
    case RGN_SECT: return a && b;
    case RGN_DIFF: return a && !b;
    default: return a != b;
    }
}

static void combine_spans(struct qrgn_builder *bld, const int16_t *sa, int na, const int16_t *sb, int nb, int op)
{
    int i = 0, j = 0, ina = 0, inb = 0, inside = 0, start = 0;
    while (i < 2 * na || j < 2 * nb) {
        int xa = i < 2 * na ? sa[i] : INT_MAX, xb = j < 2 * nb ? sb[j] : INT_MAX;
        int x = xa < xb ? xa : xb;
        if (xa == x) {
            ina = !ina;
            ++i;
        }
        if (xb == x) {
            inb = !inb;
            ++j;
        }
        int now = combine(op, ina, inb);
        if (now && !inside) start = x;
        else if (!now && inside) qrgn_span(bld, start, x);
        inside = now;
    }
}

void qrgn_op(const struct qrgn *a, const struct qrgn *b, int op, struct qrgn *out)
{
    if (op == RGN_SECT && (qrgn_empty(a) || qrgn_empty(b))) {
        qrgn_clear(out);
        return;
    }
    if (qrgn_empty(b) && op != RGN_SECT) {
        qrgn_copy(out, a);
        return;
    }
    if (qrgn_empty(a)) {
        if (op == RGN_DIFF) qrgn_clear(out);
        else qrgn_copy(out, b);
        return;
    }
    if (op == RGN_SECT && qrgn_is_rect(a) && qrgn_is_rect(b)) {
        int top = a->box[0] > b->box[0] ? a->box[0] : b->box[0], left = a->box[1] > b->box[1] ? a->box[1] : b->box[1];
        int bottom = a->box[2] < b->box[2] ? a->box[2] : b->box[2],
            right = a->box[3] < b->box[3] ? a->box[3] : b->box[3];
        qrgn_rect(out, top, left, bottom, right);
        return;
    }
    struct qrgn result;
    qrgn_init(&result);
    struct qrgn_builder bld;
    qrgn_begin(&bld, &result);
    int ia = 0, ib = 0;
    int y = a->data[0] < b->data[0] ? a->data[0] : b->data[0];
    for (;;) {
        while (ia < a->len && a->data[ia + 1] <= y) ia += 3 + 2 * a->data[ia + 2];
        while (ib < b->len && b->data[ib + 1] <= y) ib += 3 + 2 * b->data[ib + 2];
        if (ia >= a->len && ib >= b->len) break;
        int active_a = ia < a->len && a->data[ia] <= y, active_b = ib < b->len && b->data[ib] <= y;
        int next = INT_MAX;
        if (ia < a->len) next = active_a ? a->data[ia + 1] : a->data[ia];
        if (ib < b->len) {
            int nb = active_b ? b->data[ib + 1] : b->data[ib];
            if (nb < next) next = nb;
        }
        if (active_a || active_b) {
            combine_spans(&bld, active_a ? a->data + ia + 3 : NULL, active_a ? a->data[ia + 2] : 0,
                          active_b ? b->data + ib + 3 : NULL, active_b ? b->data[ib + 2] : 0, op);
            qrgn_row(&bld, y, next);
        }
        y = next;
    }
    qrgn_end(&bld);
    qrgn_swap(&result, out);
    qrgn_free(&result);
}

void qrgn_sect_rect(struct qrgn *r, const int16_t rect[4])
{
    struct qrgn box;
    qrgn_init(&box);
    qrgn_rect16(&box, rect);
    qrgn_op(r, &box, RGN_SECT, r);
    qrgn_free(&box);
}

static void rebuild(struct qrgn *r, int dh_left, int dh_right, int dv)
{
    struct qrgn result;
    qrgn_init(&result);
    struct qrgn_builder bld;
    qrgn_begin(&bld, &result);
    for (int at = 0; at < r->len; at += 3 + 2 * r->data[at + 2]) {
        int n = r->data[at + 2];
        for (int k = 0; k < n; ++k) qrgn_span(&bld, r->data[at + 3 + 2 * k] + dh_left, r->data[at + 4 + 2 * k] + dh_right);
        qrgn_row(&bld, r->data[at] + dv, r->data[at + 1] + dv);
    }
    qrgn_end(&bld);
    qrgn_swap(&result, r);
    qrgn_free(&result);
}

void qrgn_offset(struct qrgn *r, int dh, int dv)
{
    if (!r->len || (!dh && !dv)) return;
    int safe = r->box[0] + dv >= -32768 && r->box[2] + dv <= 32767 && r->box[1] + dh >= -32768 && r->box[3] + dh <= 32767;
    if (!safe) {
        rebuild(r, dh, dh, dv);
        return;
    }
    for (int at = 0; at < r->len; at += 3 + 2 * r->data[at + 2]) {
        r->data[at] = (int16_t)(r->data[at] + dv);
        r->data[at + 1] = (int16_t)(r->data[at + 1] + dv);
        for (int k = 0; k < 2 * r->data[at + 2]; ++k) r->data[at + 3 + k] = (int16_t)(r->data[at + 3 + k] + dh);
    }
    r->box[0] = (int16_t)(r->box[0] + dv);
    r->box[2] = (int16_t)(r->box[2] + dv);
    r->box[1] = (int16_t)(r->box[1] + dh);
    r->box[3] = (int16_t)(r->box[3] + dh);
}

static void vertical_window(struct qrgn *r, int n, int op)
{
    struct qrgn power, acc, shifted;
    qrgn_init(&power);
    qrgn_init(&acc);
    qrgn_init(&shifted);
    qrgn_copy(&power, r);
    int acc_len = 0, power_len = 1;
    while (n) {
        if (n & 1) {
            if (!acc_len) {
                qrgn_copy(&acc, &power);
            } else {
                qrgn_copy(&shifted, &power);
                qrgn_offset(&shifted, 0, -acc_len);
                qrgn_op(&acc, &shifted, op, &acc);
            }
            acc_len += power_len;
        }
        n >>= 1;
        if (!n) break;
        qrgn_copy(&shifted, &power);
        qrgn_offset(&shifted, 0, -power_len);
        qrgn_op(&power, &shifted, op, &power);
        power_len *= 2;
    }
    qrgn_swap(&acc, r);
    qrgn_free(&power);
    qrgn_free(&acc);
    qrgn_free(&shifted);
}

void qrgn_inset(struct qrgn *r, int dh, int dv)
{
    if (!r->len) return;
    if (dh) rebuild(r, dh, -dh, 0);
    if (dv && r->len) {
        int d = dv > 0 ? dv : -dv;
        if (d > 32767) d = 32767;
        vertical_window(r, 2 * d + 1, dv > 0 ? RGN_SECT : RGN_UNION);
        qrgn_offset(r, 0, d);
    }
}

void qrgn_map(struct qrgn *r, const int16_t from[4], const int16_t to[4])
{
    if (!r->len) return;
    struct qrgn result;
    qrgn_init(&result);
    struct qrgn_builder bld;
    qrgn_begin(&bld, &result);
    for (int at = 0; at < r->len; at += 3 + 2 * r->data[at + 2]) {
        int n = r->data[at + 2];
        for (int k = 0; k < n; ++k) {
            int l = qd_map_coordinate(r->data[at + 3 + 2 * k], from[1], from[3], to[1], to[3]);
            int rr = qd_map_coordinate(r->data[at + 4 + 2 * k], from[1], from[3], to[1], to[3]);
            if (rr < l) {
                int t = l;
                l = rr;
                rr = t;
            }
            qrgn_span(&bld, l, rr);
        }
        int top = qd_map_coordinate(r->data[at], from[0], from[2], to[0], to[2]);
        int bottom = qd_map_coordinate(r->data[at + 1], from[0], from[2], to[0], to[2]);
        if (bottom < top) {
            int t = top;
            top = bottom;
            bottom = t;
        }
        qrgn_row(&bld, top, bottom);
    }
    qrgn_end(&bld);
    qrgn_swap(&result, r);
    qrgn_free(&result);
}

int qrgn_contains(const struct qrgn *r, int v, int h)
{
    if (!r->len || v < r->box[0] || v >= r->box[2] || h < r->box[1] || h >= r->box[3]) return 0;
    for (int at = 0; at < r->len; at += 3 + 2 * r->data[at + 2]) {
        if (v >= r->data[at + 1]) continue;
        if (v < r->data[at]) return 0;
        int n = r->data[at + 2];
        for (int k = 0; k < n; ++k) {
            if (h < r->data[at + 3 + 2 * k]) return 0;
            if (h < r->data[at + 4 + 2 * k]) return 1;
        }
        return 0;
    }
    return 0;
}

int qrgn_count_rects(const struct qrgn *r)
{
    int n = 0;
    for (int at = 0; at < r->len; at += 3 + 2 * r->data[at + 2]) n += r->data[at + 2];
    return n;
}

int16_t (*qrgn_rects(const struct qrgn *r, int *count))[4]
{
    int n = qrgn_count_rects(r), i = 0;
    int16_t (*out)[4] = calloc((size_t)(n ? n : 1), sizeof(*out));
    for (int at = 0; at < r->len; at += 3 + 2 * r->data[at + 2]) {
        for (int k = 0; k < r->data[at + 2]; ++k, ++i) {
            out[i][0] = r->data[at];
            out[i][1] = r->data[at + 3 + 2 * k];
            out[i][2] = r->data[at + 1];
            out[i][3] = r->data[at + 4 + 2 * k];
        }
    }
    *count = n;
    return out;
}

/* The column of a line's pen, or for a flat line the column where it leaves the row, in the row k below its upper end. */
int qd_line_column(int h0, int h1, int dv, int k)
{
    int64_t slope = ((int64_t)(h1 - h0) << 16) / dv;
    int h = (int)((((int64_t)(2 * h0 + 1) << 16) + slope * (2 * k + 1)) >> 17), low = h0 < h1 ? h0 : h1, high = h0 < h1 ? h1 : h0;
    return h < low ? low : h > high ? high : h;
}

void qcross_line(struct qcross *x, int h0, int v0, int h1, int v1)
{
    if (v0 == v1) return;
    int top = v0 < v1 ? v0 : v1, bottom = v0 < v1 ? v1 : v0;
    if (x->n + (bottom - top) > x->cap) {
        while (x->n + (bottom - top) > x->cap) x->cap = x->cap ? x->cap * 2 : 64;
        x->c = realloc(x->c, sizeof(*x->c) * (size_t)x->cap);
    }
    int from = v0 < v1 ? h0 : h1, to = v0 < v1 ? h1 : h0, dh = to - from, dv = bottom - top;
    for (int v = top; v < bottom; ++v) {
        int c = qd_line_column(from, to, dv, v - top);
        if (dh < dv && -dh <= dv) {
            int next = qd_line_column(from, to, dv, v - top + 1);
            if (next > c) c = next;
        } else if (dh < 0) {
            ++c;
        }
        x->c[x->n][0] = v;
        x->c[x->n][1] = c;
        ++x->n;
    }
}

static int compare_cross(const void *a, const void *b)
{
    const int32_t *p = a, *q = b;
    if (p[0] != q[0]) return p[0] < q[0] ? -1 : 1;
    return p[1] < q[1] ? -1 : p[1] > q[1];
}

void qcross_region(struct qcross *x, struct qrgn *out)
{
    struct qrgn_builder bld;
    qrgn_begin(&bld, out);
    qsort(x->c, (size_t)x->n, sizeof(*x->c), compare_cross);
    for (int i = 0; i < x->n;) {
        int v = x->c[i][0], j = i;
        while (j < x->n && x->c[j][0] == v) ++j;
        for (int k = i; k + 1 < j; k += 2) qrgn_span(&bld, x->c[k][1], x->c[k + 1][1]);
        qrgn_row(&bld, v, v + 1);
        i = j;
    }
    qrgn_end(&bld);
}

void qcross_free(struct qcross *x)
{
    free(x->c);
    memset(x, 0, sizeof(*x));
}

static int parse_bands(const uint8_t *p, uint32_t words, struct qrgn *out)
{
    struct qrgn_builder bld;
    qrgn_begin(&bld, out);
    uint32_t at = 0;
    int previous = INT_MIN;
    while (at < words) {
        int16_t top;
        memcpy(&top, p + 2 * at, 2);
        if (top == RGN_END) break;
        if (at + 3 > words) goto bad;
        int16_t bottom, n;
        memcpy(&bottom, p + 2 * at + 2, 2);
        memcpy(&n, p + 2 * at + 4, 2);
        if (bottom <= top || top < previous || n < 1 || at + 3 + 2 * (uint32_t)n > words) goto bad;
        int last = INT_MIN;
        for (int k = 0; k < 2 * n; ++k) {
            int16_t x;
            memcpy(&x, p + 2 * (at + 3 + (uint32_t)k), 2);
            if (x <= last) goto bad;
            last = x;
        }
        for (int k = 0; k < n; ++k) {
            int16_t l, r;
            memcpy(&l, p + 2 * (at + 3 + 2 * (uint32_t)k), 2);
            memcpy(&r, p + 2 * (at + 4 + 2 * (uint32_t)k), 2);
            qrgn_span(&bld, l, r);
        }
        qrgn_row(&bld, top, bottom);
        previous = bottom;
        at += 3 + 2 * (uint32_t)n;
    }
    if (at >= words) goto bad;
    qrgn_end(&bld);
    return 1;
bad:
    qrgn_end(&bld);
    return 0;
}

int qd_rgn_read(uint32_t rgn, struct qrgn *out)
{
    qrgn_clear(out);
    if (!rgn || !gr32(rgn)) return 0;
    uint32_t base = gr32(rgn), handle_size = s32_handle_size(rgn);
    if (handle_size && handle_size < 10) return 0;
    int16_t box[4];
    qd_read_rect(base + 2, box);
    uint32_t size = gr16(base);
    if (size > 10 && (!handle_size || size <= handle_size) &&
        parse_bands((const uint8_t *)g2h(base + 10), (size - 10) / 2, out))
        return 1;
    qrgn_rect16(out, box);
    return 1;
}

int32_t qd_rgn_write(uint32_t rgn, const struct qrgn *r)
{
    if (!rgn) return nilHandleErr;
    if (qrgn_is_rect(r)) {
        if (s32_handle_size(rgn) != 10 && s32_handle_resize(rgn, 10)) return memFullErr;
        uint32_t base = gr32(rgn);
        gw16(base, 10);
        qd_write_rect(base + 2, r->box);
        return noErr;
    }
    uint32_t size = 10 + 2 * (uint32_t)r->len + 2;
    if (size > RGN_LIMIT) {
        struct qrgn empty;
        qrgn_init(&empty);
        qd_rgn_write(rgn, &empty);
        qd_set_error(regionTooBigError);
        return regionTooBigError;
    }
    if (s32_handle_size(rgn) != size && s32_handle_resize(rgn, size)) return memFullErr;
    uint32_t base = gr32(rgn);
    gw16(base, (uint16_t)size);
    qd_write_rect(base + 2, r->box);
    memcpy(g2h(base + 10), r->data, 2 * (size_t)r->len);
    gw16(base + size - 2, RGN_END);
    return noErr;
}

uint32_t qt_new_region(void)
{
    uint32_t h = s32_handle_new(10, 1);
    if (h) gw16(gr32(h), 10);
    return h;
}

void qt_dispose_region(uint32_t rgn) { s32_handle_dispose(rgn); }

void qt_region_set_rect(uint32_t rgn, const int16_t r[4])
{
    struct qrgn s;
    qrgn_init(&s);
    qrgn_rect16(&s, r);
    qd_rgn_write(rgn, &s);
    qrgn_free(&s);
}

void qt_region_bounds(uint32_t rgn, int16_t r[4])
{
    if (rgn && gr32(rgn)) qd_read_rect(gr32(rgn) + 2, r);
    else memset(r, 0, 8);
}

void qt_region_copy(uint32_t from, uint32_t to)
{
    if (!to || from == to) return;
    struct qrgn s;
    qrgn_init(&s);
    qd_rgn_read(from, &s);
    qd_rgn_write(to, &s);
    qrgn_free(&s);
}

int qt_region_contains(uint32_t rgn, int v, int h)
{
    struct qrgn s;
    qrgn_init(&s);
    qd_rgn_read(rgn, &s);
    int in = qrgn_contains(&s, v, h);
    qrgn_free(&s);
    return in;
}

static void region_op(uint32_t ra, uint32_t rb, uint32_t dst, int op)
{
    if (!dst) return;
    struct qrgn a, b;
    qrgn_init(&a);
    qrgn_init(&b);
    qd_rgn_read(ra, &a);
    qd_rgn_read(rb, &b);
    qrgn_op(&a, &b, op, &a);
    qd_rgn_write(dst, &a);
    qrgn_free(&a);
    qrgn_free(&b);
}

BRIDGE(b_NewRgn) { R32(c, qt_new_region()); }
BRIDGE(b_DisposeRgn) { qt_dispose_region(A(c, 0)); }

BRIDGE(b_SetEmptyRgn)
{
    int16_t r[4] = {0, 0, 0, 0};
    qt_region_set_rect(A(c, 0), r);
}

BRIDGE(b_SetRectRgn)
{
    int16_t r[4] = {(int16_t)A(c, 2), (int16_t)A(c, 1), (int16_t)A(c, 4), (int16_t)A(c, 3)};
    qt_region_set_rect(A(c, 0), r);
    if (A(c, 0)) qd_write_rect(gr32(A(c, 0)) + 2, r);
}

BRIDGE(b_RectRgn)
{
    int16_t r[4] = {0, 0, 0, 0};
    if (A(c, 1)) qd_read_rect(A(c, 1), r);
    qt_region_set_rect(A(c, 0), r);
    if (A(c, 0)) qd_write_rect(gr32(A(c, 0)) + 2, r);
}

BRIDGE(b_CopyRgn) { qt_region_copy(A(c, 0), A(c, 1)); }
BRIDGE(b_UnionRgn) { region_op(A(c, 0), A(c, 1), A(c, 2), RGN_UNION); }
BRIDGE(b_SectRgn) { region_op(A(c, 0), A(c, 1), A(c, 2), RGN_SECT); }
BRIDGE(b_DiffRgn) { region_op(A(c, 0), A(c, 1), A(c, 2), RGN_DIFF); }
BRIDGE(b_XorRgn) { region_op(A(c, 0), A(c, 1), A(c, 2), RGN_XOR); }

BRIDGE(b_EmptyRgn)
{
    struct qrgn s;
    qrgn_init(&s);
    qd_rgn_read(A(c, 0), &s);
    R32(c, (uint32_t)qrgn_empty(&s));
    qrgn_free(&s);
}

BRIDGE(b_EqualRgn)
{
    struct qrgn a, b;
    qrgn_init(&a);
    qrgn_init(&b);
    qd_rgn_read(A(c, 0), &a);
    qd_rgn_read(A(c, 1), &b);
    R32(c, (uint32_t)qrgn_equal(&a, &b));
    qrgn_free(&a);
    qrgn_free(&b);
}

BRIDGE(b_IsRegionRectangular)
{
    struct qrgn s;
    qrgn_init(&s);
    qd_rgn_read(A(c, 0), &s);
    R32(c, (uint32_t)qrgn_is_rect(&s));
    qrgn_free(&s);
}

BRIDGE(b_RectInRgn)
{
    int16_t a[4] = {0, 0, 0, 0};
    if (A(c, 0)) qd_read_rect(A(c, 0), a);
    struct qrgn s;
    qrgn_init(&s);
    if (A(c, 1)) qd_rgn_read(A(c, 1), &s);
    qrgn_sect_rect(&s, a);
    R32(c, !qrgn_empty(&s));
    qrgn_free(&s);
}

BRIDGE(b_PtInRgn)
{
    int16_t v = (int16_t)(A(c, 0) & 0xffff), h = (int16_t)(A(c, 0) >> 16);
    R32(c, (uint32_t)qt_region_contains(A(c, 1), v, h));
}

static void transform_region(uint32_t rgn, int dh, int dv, int inset)
{
    if (!rgn) return;
    struct qrgn s;
    qrgn_init(&s);
    qd_rgn_read(rgn, &s);
    int fits = s.box[0] + dv >= -32768 && s.box[2] + dv <= 32767 && s.box[1] + dh >= -32768 && s.box[3] + dh <= 32767;
    if (inset) qrgn_inset(&s, dh, dv);
    else if (fits) qrgn_offset(&s, dh, dv);
    qd_rgn_write(rgn, &s);
    qrgn_free(&s);
}

BRIDGE(b_OffsetRgn) { transform_region(A(c, 0), (int16_t)A(c, 1), (int16_t)A(c, 2), 0); }
BRIDGE(b_InsetRgn) { transform_region(A(c, 0), (int16_t)A(c, 1), (int16_t)A(c, 2), 1); }

BRIDGE(b_GetRegionBounds)
{
    int16_t r[4];
    qt_region_bounds(A(c, 0), r);
    if (A(c, 1)) qd_write_rect(A(c, 1), r);
    R32(c, A(c, 1));
}

struct collector {
    uint32_t handle;
    struct qrgn shapes;
    struct qcross lines;
    struct collector *next;
};

static pthread_mutex_t collect_lock = PTHREAD_MUTEX_INITIALIZER;
static struct collector *collectors;

static struct collector *collector_of(uint32_t rec)
{
    uint32_t h = rec ? gr32(rec + P_RGNSAVE) : 0;
    if (!h) return NULL;
    pthread_mutex_lock(&collect_lock);
    struct collector *c = collectors;
    while (c && c->handle != h) c = c->next;
    pthread_mutex_unlock(&collect_lock);
    return c;
}

int qd_collecting(uint32_t rec) { return collector_of(rec) != NULL; }

void qd_collect_region(uint32_t rec, const struct qrgn *shape)
{
    struct collector *c = collector_of(rec);
    if (c) qrgn_op(&c->shapes, shape, RGN_XOR, &c->shapes);
}

void qd_collect_line(uint32_t rec, int h0, int v0, int h1, int v1)
{
    struct collector *c = collector_of(rec);
    if (c) qcross_line(&c->lines, h0, v0, h1, v1);
}

static void hide_pen(uint32_t rec, int delta)
{
    gw16(rec + P_PNVIS, (uint16_t)((int16_t)gr16(rec + P_PNVIS) + delta));
}

BRIDGE(b_OpenRgn)
{
    uint32_t rec = qd_current_rec();
    if (!rec) return;
    struct collector *col = calloc(1, sizeof(*col));
    col->handle = s32_handle_new(4, 1);
    pthread_mutex_lock(&collect_lock);
    col->next = collectors;
    collectors = col;
    pthread_mutex_unlock(&collect_lock);
    gw32(rec + P_RGNSAVE, col->handle);
    hide_pen(rec, -1);
}

BRIDGE(b_CloseRgn)
{
    uint32_t rec = qd_current_rec();
    struct collector *col = collector_of(rec);
    if (!col) return;
    pthread_mutex_lock(&collect_lock);
    for (struct collector **p = &collectors; *p; p = &(*p)->next) {
        if (*p == col) {
            *p = col->next;
            break;
        }
    }
    pthread_mutex_unlock(&collect_lock);
    gw32(rec + P_RGNSAVE, 0);
    hide_pen(rec, 1);
    struct qrgn lines;
    qrgn_init(&lines);
    qcross_region(&col->lines, &lines);
    qrgn_op(&col->shapes, &lines, RGN_XOR, &lines);
    if (A(c, 0)) qd_rgn_write(A(c, 0), &lines);
    qrgn_free(&lines);
    qrgn_free(&col->shapes);
    qcross_free(&col->lines);
    s32_handle_dispose(col->handle);
    free(col);
}

BRIDGE(b_MapRgn)
{
    if (!A(c, 0) || !A(c, 1) || !A(c, 2)) return;
    int16_t from[4], to[4];
    qd_read_rect(A(c, 1), from);
    qd_read_rect(A(c, 2), to);
    struct qrgn s;
    qrgn_init(&s);
    qd_rgn_read(A(c, 0), &s);
    int16_t box[4];
    int flat = to[0] >= to[2] || to[1] >= to[3], empty = qrgn_empty(&s);
    for (int k = 0; k < 4; ++k) box[k] = flat ? to[k & 1] : (int16_t)qd_clamp16(qd_map_coordinate(s.box[k], from[k & 1], from[(k & 1) + 2], to[k & 1], to[(k & 1) + 2]));
    qrgn_map(&s, from, to);
    if (flat) qrgn_clear(&s);
    qd_rgn_write(A(c, 0), &s);
    if (qrgn_empty(&s) && !empty && gr32(A(c, 0))) qd_write_rect(gr32(A(c, 0)) + 2, box);
    qrgn_free(&s);
}

BRIDGE(b_BitMapToRegion)
{
    uint32_t rgn = A(c, 0), bm = A(c, 1);
    if (!rgn || !bm) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint32_t base = gr32(bm);
    uint16_t rb = gr16(bm + 4);
    int16_t bounds[4];
    qd_read_rect(bm + 6, bounds);
    if (rb & 0x8000) {
        uint32_t pm = (rb & 0xc000) == 0xc000 ? (base ? gr32(base) : 0) : bm;
        if (!pm || gr16(pm + 32) != 1) {
            qd_set_error(paramErr);
            R32(c, (uint32_t)paramErr);
            return;
        }
        base = gr32(pm);
        rb = gr16(pm + 4);
        qd_read_rect(pm + 6, bounds);
    }
    uint32_t row_bytes = rb & 0x3fff;
    struct qrgn out;
    qrgn_init(&out);
    struct qrgn_builder b;
    qrgn_begin(&b, &out);
    int width = bounds[3] - bounds[1];
    for (int y = 0; base && y < bounds[2] - bounds[0]; ++y) {
        const uint8_t *row = (const uint8_t *)g2h(base + (uint32_t)y * row_bytes);
        int run = -1;
        for (int x = 0; x < width; ++x) {
            int on = (row[x / 8] >> (7 - (x & 7))) & 1;
            if (on && run < 0) run = x;
            if (!on && run >= 0) {
                qrgn_span(&b, bounds[1] + run, bounds[1] + x);
                run = -1;
            }
        }
        if (run >= 0) qrgn_span(&b, bounds[1] + run, bounds[1] + width);
        qrgn_row(&b, bounds[0] + y, bounds[0] + y + 1);
    }
    qrgn_end(&b);
    int32_t err = noErr;
    if (10 + 2 * (uint32_t)out.len + 2 > RGN_LIMIT && !qrgn_is_rect(&out)) {
        qrgn_clear(&out);
        err = rgnTooBigErr;
        qd_set_error(err);
    }
    qd_rgn_write(rgn, &out);
    qrgn_free(&out);
    R32(c, (uint32_t)err);
}

BRIDGE(b_RgnToHandle)
{
    uint32_t rgn = A(c, 0), h = A(c, 1), size;
    if (!rgn || !gr32(rgn) || !h) return;
    struct qrgn s;
    qrgn_init(&s);
    qd_rgn_read(rgn, &s);
    uint8_t *flat = qd_rgn_to_be(&s, &size);
    if (!s32_handle_resize(h, size)) memcpy(g2h(gr32(h)), flat, size);
    free(flat);
    qrgn_free(&s);
}

BRIDGE(b_HandleToRgn)
{
    uint32_t h = A(c, 0), rgn = A(c, 1);
    if (!h || !gr32(h) || !rgn) return;
    struct qrgn s;
    qrgn_init(&s);
    if (qd_rgn_from_be((const uint8_t *)g2h(gr32(h)), s32_handle_size(h), &s)) qd_rgn_write(rgn, &s);
    qrgn_free(&s);
}

int qd_rgn_valid(uint32_t rgn)
{
    if (!rgn || !gr32(rgn)) return 0;
    uint32_t base = gr32(rgn), size = gr16(base);
    if (size < 10 || size != s32_handle_size(rgn)) return 0;
    if (size == 10) return 1;
    struct qrgn s;
    qrgn_init(&s);
    int ok = parse_bands((const uint8_t *)g2h(base + 10), (size - 10) / 2, &s);
    if (ok) {
        int16_t box[4];
        qd_read_rect(base + 2, box);
        ok = !memcmp(box, s.box, sizeof(box)) && 10 + 2 * (uint32_t)s.len + 2 == size;
    }
    qrgn_free(&s);
    return ok;
}

BRIDGE(b_IsValidRgnHandle) { R32(c, (uint32_t)qd_rgn_valid(A(c, 0))); }

enum { kQDParseRegionFromBottom = 1 << 1, kQDParseRegionFromRight = 1 << 3 };

BRIDGE(b_QDRegionToRects)
{
    uint32_t rgn = A(c, 0), dir = A(c, 1), proc = A(c, 2), data = A(c, 3);
    if (!rgn || !proc) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    struct qrgn s;
    qrgn_init(&s);
    qd_rgn_read(rgn, &s);
    int n;
    int16_t (*rects)[4] = qrgn_rects(&s, &n);
    qrgn_free(&s);
    uint32_t rect = gcalloc(1, 8);
    uint32_t args[4] = {1, rgn, 0, data};
    int32_t status = (int32_t)cpu_call(proc, args, 4);
    int bottom = (dir & kQDParseRegionFromBottom) != 0, right = (dir & kQDParseRegionFromRight) != 0;
    int bands = 0;
    for (int k = 0; k < n; ++k) bands += !k || rects[k][0] != rects[k - 1][0];
    int *start = calloc((size_t)bands + 1, sizeof(int));
    for (int k = 0, b = 0; k < n; ++k) {
        if (!k || rects[k][0] != rects[k - 1][0]) start[b++] = k;
    }
    start[bands] = n;
    for (int i = 0; !status && i < bands; ++i) {
        int band = bottom ? bands - 1 - i : i;
        int count = start[band + 1] - start[band];
        for (int j = 0; !status && j < count; ++j) {
            int k = start[band] + (right ? count - 1 - j : j);
            qd_write_rect(rect, rects[k]);
            args[0] = 2;
            args[2] = rect;
            status = (int32_t)cpu_call(proc, args, 4);
        }
    }
    if (!status) {
        args[0] = 3;
        args[2] = 0;
        status = (int32_t)cpu_call(proc, args, 4);
    }
    free(start);
    free(rects);
    gfree(rect);
    R32(c, (uint32_t)status);
}

BRIDGE(b_NewRegionToRectsUPP) { R32(c, A(c, 0)); }
BRIDGE(b_DisposeRegionToRectsUPP) { (void)c; }

BRIDGE(b_InvokeRegionToRectsUPP)
{
    uint32_t args[4] = {A(c, 0) & 0xffff, A(c, 1), A(c, 2), A(c, 3)};
    R32(c, A(c, 4) ? (uint32_t)cpu_call(A(c, 4), args, 4) : (uint32_t)paramErr);
}

extern void CGContextResetClip(CGContextRef context);

BRIDGE(b_ClipCGContextToRegion)
{
    CGContextRef gc = (CGContextRef)s32_cf_from_guest(A(c, 0));
    if (!gc || CFGetTypeID(gc) != CGContextGetTypeID() || !A(c, 1) || !A(c, 2)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    int16_t port[4];
    qd_read_rect(A(c, 1), port);
    struct qrgn s;
    qrgn_init(&s);
    qd_rgn_read(A(c, 2), &s);
    int n;
    int16_t (*rects)[4] = qrgn_rects(&s, &n);
    CGRect *clip = calloc((size_t)(n ? n : 1), sizeof(CGRect));
    for (int k = 0; k < n; ++k)
        clip[k] = CGRectMake(rects[k][1], port[2] - port[0] - rects[k][2], rects[k][3] - rects[k][1],
                             rects[k][2] - rects[k][0]);
    CGContextResetClip(gc);
    if (n) CGContextClipToRects(gc, clip, (size_t)n);
    else CGContextClipToRect(gc, CGRectZero);
    free(clip);
    free(rects);
    qrgn_free(&s);
    R32(c, noErr);
}

static int16_t be16(const uint8_t *p) { return (int16_t)(p[0] << 8 | p[1]); }

static int toggle_edges(const int16_t *a, int na, const int16_t *b, int nb, int16_t *out)
{
    int n = 0;
    for (int i = 0, j = 0; i < na || j < nb;) {
        if (j >= nb || (i < na && a[i] < b[j])) {
            out[n++] = a[i++];
        } else if (i >= na || b[j] < a[i]) {
            out[n++] = b[j++];
        } else {
            ++i;
            ++j;
        }
    }
    return n;
}

static int parse_inversions(const uint8_t *p, uint32_t words, struct qrgn *out)
{
    struct qrgn_builder bld;
    qrgn_begin(&bld, out);
    int16_t *edges = malloc(3 * sizeof(int16_t) * (words + 1)), *row = edges + words + 1, *next = row + words + 1;
    int count = 0, top = 0, ok = 0;
    for (uint32_t at = 0; at < words;) {
        int y = be16(p + 2 * at++);
        if (y == RGN_END) {
            ok = !count;
            break;
        }
        if (count && y <= top) break;
        for (int k = 0; k + 1 < count; k += 2) qrgn_span(&bld, edges[k], edges[k + 1]);
        if (count) qrgn_row(&bld, top, y);
        int n = 0;
        while (at < words && be16(p + 2 * at) != RGN_END) row[n++] = be16(p + 2 * at++);
        ++at;
        count = toggle_edges(edges, count, row, n, next);
        memcpy(edges, next, sizeof(int16_t) * (size_t)count);
        top = y;
    }
    free(edges);
    qrgn_end(&bld);
    return ok;
}

int qd_rgn_from_be(const uint8_t *p, uint32_t avail, struct qrgn *out)
{
    qrgn_clear(out);
    if (avail < 10) return 0;
    uint32_t size = (uint16_t)be16(p);
    if (size > 10 && size <= avail && parse_inversions(p + 10, (size - 10) / 2, out)) return 1;
    int16_t box[4];
    for (int k = 0; k < 4; ++k) box[k] = be16(p + 2 + 2 * k);
    qrgn_rect16(out, box);
    return 1;
}

static uint8_t *put_be16(uint8_t *p, int v)
{
    p[0] = (uint8_t)((uint16_t)v >> 8);
    p[1] = (uint8_t)v;
    return p + 2;
}

uint8_t *qd_rgn_to_be(const struct qrgn *r, uint32_t *size)
{
    uint8_t *out = malloc(16 + 6 * (size_t)r->len), *p = out + 2;
    for (int k = 0; k < 4; ++k) p = put_be16(p, r->box[k]);
    if (!qrgn_is_rect(r)) {
        int16_t *points = malloc(sizeof(int16_t) * (size_t)r->len);
        int bottom = 0, previous = 0;
        for (int at = 0, first = 1;; first = 0) {
            int more = at < r->len;
            if (!first && (!more || r->data[at] != bottom)) {
                p = put_be16(p, bottom);
                for (int k = 0; k < 2 * r->data[previous + 2]; ++k) p = put_be16(p, r->data[previous + 3 + k]);
                p = put_be16(p, RGN_END);
            }
            if (!more) break;
            int joined = !first && r->data[at] == bottom;
            int n = toggle_edges(r->data + previous + 3, joined ? 2 * r->data[previous + 2] : 0, r->data + at + 3,
                                 2 * r->data[at + 2], points);
            p = put_be16(p, r->data[at]);
            for (int k = 0; k < n; ++k) p = put_be16(p, points[k]);
            p = put_be16(p, RGN_END);
            previous = at;
            bottom = r->data[at + 1];
            at += 3 + 2 * r->data[at + 2];
        }
        p = put_be16(p, RGN_END);
        free(points);
    }
    *size = (uint32_t)(p - out);
    put_be16(out, (int)*size);
    return out;
}

static const struct bridge_def defs[] = {
    BFN("_NewRgn", b_NewRgn),
    BFN("_DisposeRgn", b_DisposeRgn),
    BFN("_SetEmptyRgn", b_SetEmptyRgn),
    BFN("_SetRectRgn", b_SetRectRgn),
    BFN("_RectRgn", b_RectRgn),
    BFN("_CopyRgn", b_CopyRgn),
    BFN("_UnionRgn", b_UnionRgn),
    BFN("_SectRgn", b_SectRgn),
    BFN("_DiffRgn", b_DiffRgn),
    BFN("_XorRgn", b_XorRgn),
    BFN("_EmptyRgn", b_EmptyRgn),
    BFN("_EqualRgn", b_EqualRgn),
    BFN("_IsRegionRectangular", b_IsRegionRectangular),
    BFN("_RectInRgn", b_RectInRgn),
    BFN("_PtInRgn", b_PtInRgn),
    BFN("_OffsetRgn", b_OffsetRgn),
    BFN("_InsetRgn", b_InsetRgn),
    BFN("_GetRegionBounds", b_GetRegionBounds),
    BFN("_OpenRgn", b_OpenRgn),
    BFN("_CloseRgn", b_CloseRgn),
    BFN("_MapRgn", b_MapRgn),
    BFN("_BitMapToRegion", b_BitMapToRegion),
    BFN("_RgnToHandle", b_RgnToHandle),
    BFN("_HandleToRgn", b_HandleToRgn),
    BFN("_IsValidRgnHandle", b_IsValidRgnHandle),
    BFN("_QDRegionToRects", b_QDRegionToRects),
    BFN("_NewRegionToRectsUPP", b_NewRegionToRectsUPP),
    BFN("_DisposeRegionToRectsUPP", b_DisposeRegionToRectsUPP),
    BFN("_InvokeRegionToRectsUPP", b_InvokeRegionToRectsUPP),
    BFN("_ClipCGContextToRegion", b_ClipCGContextToRegion),
};

void qd_rgn_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
