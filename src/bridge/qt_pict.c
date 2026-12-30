#include "qd_internal.h"
#include "qt_rest.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "carbon_files.h"

const char *s32_resource_map_path(int16_t refnum);

void qt_draw_text(const uint8_t *text, int n);

enum {
    IMAGE_DESC_SIZE = 86,
    codecBadDataErr = -8969,
    picHeaderSize = 512,
};

struct reader {
    const uint8_t *p;
    size_t n, at;
    int bad;
    uint32_t pull;
    uint8_t *own;
    size_t cap;
};

static int need(struct reader *r, size_t count)
{
    if (r->at + count <= r->n) return 1;
    if (!r->pull || r->bad) return 0;
    size_t want = r->at + count - r->n;
    if (r->n + want > r->cap) {
        size_t cap = r->cap ? r->cap : 4096;
        while (cap < r->n + want) cap *= 2;
        r->own = realloc(r->own, cap);
        r->cap = cap;
    }
    while (want) {
        uint32_t chunk = want > 32000 ? 32000 : (uint32_t)want;
        uint32_t scratch = gcalloc(1, chunk);
        uint32_t args[2] = {scratch, chunk};
        cpu_call(r->pull, args, 2);
        memcpy(r->own + r->n, g2h(scratch), chunk);
        gfree(scratch);
        r->n += chunk;
        want -= chunk;
    }
    r->p = r->own;
    return 1;
}

static uint32_t u8(struct reader *r)
{
    if (!need(r, 1)) {
        r->bad = 1;
        return 0;
    }
    return r->p[r->at++];
}

static uint32_t u16(struct reader *r)
{
    if (!need(r, 2)) {
        r->bad = 1;
        r->at = r->n;
        return 0;
    }
    uint32_t v = qt_be16(r->p + r->at);
    r->at += 2;
    return v;
}

static uint32_t u32(struct reader *r)
{
    if (!need(r, 4)) {
        r->bad = 1;
        r->at = r->n;
        return 0;
    }
    uint32_t v = qt_be32(r->p + r->at);
    r->at += 4;
    return v;
}

static void skip(struct reader *r, size_t count)
{
    if (!need(r, count)) {
        r->bad = 1;
        r->at = r->n;
    } else {
        r->at += count;
    }
}

static void rect(struct reader *r, int16_t out[4])
{
    for (int k = 0; k < 4; ++k) out[k] = (int16_t)u16(r);
}

static void skip_region(struct reader *r)
{
    uint32_t size = u16(r);
    if (size >= 2) skip(r, size - 2);
}

static size_t unpack_bits(struct reader *r, uint8_t *out, size_t want, size_t packed, int word)
{
    need(r, packed);
    size_t end = r->at + packed, got = 0;
    if (end > r->n) end = r->n;
    size_t unit = word ? 2 : 1;
    while (r->at < end && got < want) {
        int8_t flag = (int8_t)r->p[r->at++];
        if (flag >= 0) {
            size_t count = ((size_t)flag + 1) * unit;
            for (size_t k = 0; k < count && r->at < end; ++k) {
                if (got < want) out[got++] = r->p[r->at];
                r->at++;
            }
        } else if (flag != -128) {
            size_t count = (size_t)(1 - flag);
            uint8_t v[2] = {0, 0};
            for (size_t k = 0; k < unit && r->at < end; ++k) v[k] = r->p[r->at++];
            for (size_t k = 0; k < count; ++k)
                for (size_t j = 0; j < unit && got < want; ++j) out[got++] = v[j];
        }
    }
    r->at = end;
    return got;
}

static void read_row(struct reader *r, uint8_t *row, size_t n, int packed, int word, uint32_t row_bytes)
{
    if (!packed) {
        for (size_t k = 0; k < n; ++k) row[k] = (uint8_t)u8(r);
        return;
    }
    size_t count = row_bytes > 250 ? u16(r) : u8(r);
    memset(row, 0, n);
    unpack_bits(r, row, n, count, word);
}

struct canvas {
    struct qt_image *image;
    const int16_t *frame;
};

static void scale_into(struct qt_image *canvas, const int16_t frame[4], const struct qt_pixels *src, const int16_t sr[4],
                       const int16_t dst_rect[4], uint32_t mask)
{
    struct qt_pixels view;
    qt_image_view(canvas, &view);
    int16_t dr[4] = {(int16_t)(dst_rect[0] - frame[0]), (int16_t)(dst_rect[1] - frame[1]), (int16_t)(dst_rect[2] - frame[0]),
                     (int16_t)(dst_rect[3] - frame[1])};
    qt_copy_pixels(src, sr, &view, dr, 0, mask);
}

typedef void (*bits_sink)(void *ctx, const struct qt_pixels *src, const int16_t sr[4], const int16_t dr[4], int mode,
                          const struct qrgn *mask, int pixmap);

static void canvas_sink(void *ctx, const struct qt_pixels *src, const int16_t sr[4], const int16_t dr[4], int mode,
                        const struct qrgn *mask, int pixmap)
{
    const struct canvas *cv = ctx;
    scale_into(cv->image, cv->frame, src, sr, dr, 0);
}

static int bits_op(struct reader *r, int direct, int region, int packed_op, bits_sink sink, void *ctx)
{
    if (direct) skip(r, 4);
    uint32_t row_bytes = u16(r);
    int is_pixmap = direct || (row_bytes & 0x8000);
    row_bytes &= 0x3fff;
    int16_t bounds[4];
    rect(r, bounds);
    uint32_t pack_type = 0, pixel_size = 1, cmp_count = 1;
    uint32_t ctab = 0;
    if (is_pixmap) {
        u16(r);
        pack_type = u16(r);
        u32(r);
        u32(r);
        u32(r);
        u16(r);
        pixel_size = u16(r);
        cmp_count = u16(r);
        u16(r);
        u32(r);
        u32(r);
        u32(r);
        if (!direct) {
            u32(r);
            uint32_t flags = u16(r), size = u16(r) + 1;
            if (size > 256) return 0;
            ctab = s32_handle_new(8 + 8 * size, 1);
            uint32_t t = gr32(ctab);
            gw16(t + 4, (uint16_t)flags);
            gw16(t + 6, (uint16_t)(size - 1));
            for (uint32_t k = 0; k < size; ++k) {
                for (int j = 0; j < 4; ++j) gw16(t + 8 + 8 * k + 2 * (uint32_t)j, (uint16_t)u16(r));
                if (flags & 0x8000) gw16(t + 8 + 8 * k, (uint16_t)k);
            }
        }
    }
    int16_t sr[4], dr[4];
    rect(r, sr);
    rect(r, dr);
    int mode = (int16_t)u16(r);
    struct qrgn mask;
    qrgn_init(&mask);
    if (region && need(r, 2) && need(r, qt_be16(r->p + r->at))) {
        qd_rgn_from_be(r->p + r->at, r->n - r->at, &mask);
        skip_region(r);
    } else if (region) {
        r->bad = 1;
    }
    if (r->bad) {
        if (ctab) s32_handle_dispose(ctab);
        qrgn_free(&mask);
        return 0;
    }
    int width = bounds[3] - bounds[1], height = bounds[2] - bounds[0];
    if (width <= 0 || height <= 0 || width > 16384 || height > 16384) {
        if (ctab) s32_handle_dispose(ctab);
        qrgn_free(&mask);
        return 0;
    }
    struct qt_pixels src = {0};
    memcpy(src.bounds, bounds, sizeof(bounds));
    uint8_t *pixels = NULL, *line = NULL;
    int packed = packed_op && row_bytes >= 8;
    if (pixel_size == 32 || pixel_size == 24) {
        src.format = k32ARGBPixelFormat;
        src.row_bytes = width * 4;
        pixels = calloc((size_t)height, (size_t)src.row_bytes);
        int channels = pack_type == 2 ? 3 : (int)cmp_count;
        if (channels != 3 && channels != 4) channels = 3;
        size_t stored = (size_t)width * (size_t)channels;
        line = malloc(stored > row_bytes ? stored : row_bytes);
        for (int y = 0; y < height; ++y) {
            uint8_t *d = pixels + (size_t)y * (size_t)src.row_bytes;
            if (pack_type == 4 || pack_type == 0) {
                read_row(r, line, stored, packed, 0, row_bytes);
                for (int x = 0; x < width; ++x) {
                    int base = channels == 4 ? 1 : 0;
                    d[4 * x] = channels == 4 ? line[x] : 255;
                    d[4 * x + 1] = line[(size_t)(base + 0) * (size_t)width + (size_t)x];
                    d[4 * x + 2] = line[(size_t)(base + 1) * (size_t)width + (size_t)x];
                    d[4 * x + 3] = line[(size_t)(base + 2) * (size_t)width + (size_t)x];
                }
            } else if (pack_type == 2) {
                for (int x = 0; x < width; ++x) {
                    d[4 * x] = 255;
                    d[4 * x + 1] = (uint8_t)u8(r);
                    d[4 * x + 2] = (uint8_t)u8(r);
                    d[4 * x + 3] = (uint8_t)u8(r);
                }
            } else {
                for (uint32_t k = 0; k < row_bytes && k < (uint32_t)width * 4; ++k) d[k] = (uint8_t)u8(r);
                if (row_bytes > (uint32_t)width * 4) skip(r, row_bytes - (uint32_t)width * 4);
                for (int x = 0; x < width; ++x) d[4 * x] = 255;
            }
            if (r->bad) break;
        }
    } else {
        src.format = pixel_size == 16 ? k16BE555PixelFormat
                     : pixel_size == 8 ? k8IndexedPixelFormat
                     : pixel_size == 4 ? QD_K4_INDEXED
                     : pixel_size == 2 ? QD_K2_INDEXED
                                       : QD_K1_MONO;
        if (pixel_size != 16 && pixel_size != 8 && pixel_size != 4 && pixel_size != 2 && pixel_size != 1) {
            if (ctab) s32_handle_dispose(ctab);
            qrgn_free(&mask);
            return 0;
        }
        src.row_bytes = (int32_t)row_bytes;
        src.ctab = ctab;
        pixels = calloc((size_t)height, row_bytes ? row_bytes : 1);
        int word = pixel_size == 16;
        int rows_packed = word ? packed && pack_type != 1 : packed;
        for (int y = 0; y < height && !r->bad; ++y)
            read_row(r, pixels + (size_t)y * row_bytes, row_bytes, rows_packed, word, row_bytes);
    }
    src.base = pixels;
    if (!r->bad) sink(ctx, &src, sr, dr, mode, region ? &mask : NULL, is_pixmap);
    free(pixels);
    free(line);
    if (ctab) s32_handle_dispose(ctab);
    qrgn_free(&mask);
    return !r->bad;
}

static int16_t rd16_be(const uint8_t *p) { return (int16_t)qt_be16(p); }

static void native_desc(const uint8_t *be, uint32_t size, uint32_t desc)
{
    uint8_t *d = qt_handle_data(desc);
    memcpy(d, be, size);
    static const uint32_t v32[] = {0, 4, 8, 20, 24, 28, 36, 40, 44};
    for (size_t k = 0; k < sizeof(v32) / sizeof(v32[0]); ++k) {
        uint32_t v = qt_be32(be + v32[k]);
        memcpy(d + v32[k], &v, 4);
    }
    static const uint32_t v16[] = {12, 14, 16, 18, 32, 34, 48, 82, 84};
    for (size_t k = 0; k < sizeof(v16) / sizeof(v16[0]); ++k) {
        uint16_t v = qt_be16(be + v16[k]);
        memcpy(d + v16[k], &v, 2);
    }
}

static int quicktime_op(struct reader *r, bits_sink sink, void *ctx)
{
    uint32_t length = u32(r);
    size_t end = r->at + length;
    if (r->bad || !need(r, length)) return 0;
    u16(r);
    int32_t matrix[9];
    for (int k = 0; k < 9; ++k) matrix[k] = (int32_t)u32(r);
    uint32_t matte = u32(r);
    skip(r, 8);
    u16(r);
    int16_t sr[4];
    rect(r, sr);
    u32(r);
    uint32_t mask = u32(r);
    if (matte) skip(r, matte);
    if (mask) skip(r, mask);
    size_t desc_at = r->at;
    uint32_t id = u32(r);
    if (r->bad || id < IMAGE_DESC_SIZE || desc_at + id > end) return 0;
    uint32_t data_size = qt_be32(r->p + desc_at + 44);
    if (desc_at + id + data_size > end) data_size = (uint32_t)(end - desc_at - id);
    uint32_t desc = s32_handle_new(id, 1);
    native_desc(r->p + desc_at, id, desc);
    struct qt_image img;
    int32_t err = qt_decode_frame(desc, r->p + desc_at + id, data_size, &img);
    s32_handle_dispose(desc);
    r->at = end;
    if (err) return 1;
    struct qt_pixels view;
    qt_image_view(&img, &view);
    int16_t full[4];
    memcpy(full, view.bounds, 8);
    int32_t box[4] = {full[1] * 65536, full[0] * 65536, full[3] * 65536, full[2] * 65536}, out[4];
    qt_matrix_transform_rect(matrix, box, out);
    int16_t dr[4] = {(int16_t)(out[1] >> 16), (int16_t)(out[0] >> 16), (int16_t)(out[3] >> 16), (int16_t)(out[2] >> 16)};
    sink(ctx, &view, full, dr, 0, NULL, 1);
    qt_image_free(&img);
    if (r->at & 1) skip(r, 1);
    return 1;
}

void qt_compressed_pixmap_set(uint32_t pixmap, uint32_t desc, uint32_t data, uint32_t size);
void qt_compressed_pixmap_clear(uint32_t pixmap);

static int quicktime_bottleneck(struct reader *r, uint32_t proc)
{
    uint32_t length = u32(r);
    size_t start = r->at, end = r->at + length;
    if (r->bad || !need(r, length)) return 0;
    u16(r);
    uint32_t matrix = gcalloc(1, 36 + 8 + 8);
    for (int k = 0; k < 9; ++k) gw32(matrix + 4 * (uint32_t)k, u32(r));
    uint32_t matte = u32(r);
    skip(r, 8);
    int mode = (int16_t)u16(r);
    int16_t sr[4];
    rect(r, sr);
    u32(r);
    uint32_t mask_size = u32(r);
    if (matte) skip(r, matte);
    uint32_t mask = 0;
    if (mask_size && need(r, mask_size)) {
        struct qrgn m;
        qrgn_init(&m);
        qd_rgn_from_be(r->p + r->at, mask_size, &m);
        mask = qt_toolbox("_NewRgn", NULL, 0);
        if (mask) qd_rgn_write(mask, &m);
        qrgn_free(&m);
        skip(r, mask_size);
    }
    size_t desc_at = r->at;
    uint32_t id = u32(r);
    if (r->bad || id < IMAGE_DESC_SIZE || desc_at + id > end) {
        gfree(matrix);
        return 0;
    }
    uint32_t data_size = qt_be32(r->p + desc_at + 44);
    if (desc_at + id + data_size > end) data_size = (uint32_t)(end - desc_at - id);
    uint32_t desc = s32_handle_new(id, 1);
    native_desc(r->p + desc_at, id, desc);
    uint32_t data = gmemdup(r->p + desc_at + id, data_size ? data_size : 1);
    uint32_t pixmap = gcalloc(1, 50);
    gw16(pixmap + 6 + 4, (uint16_t)rd16_be(r->p + desc_at + 34));
    gw16(pixmap + 6 + 6, (uint16_t)rd16_be(r->p + desc_at + 32));
    gw16(pixmap + 32, 32);
    gw32(pixmap + 38, k32ARGBPixelFormat);
    qt_compressed_pixmap_set(pixmap, desc, data, data_size);
    uint32_t src_rect = matrix + 36;
    for (int k = 0; k < 4; ++k) gw16(src_rect + 2 * (uint32_t)k, (uint16_t)sr[k]);
    uint32_t args[8] = {pixmap, src_rect, matrix, (uint32_t)mode, mask, 0, 0, 0};
    cpu_call(proc, args, 8);
    qt_compressed_pixmap_clear(pixmap);
    if (mask) qt_toolbox("_DisposeRgn", &mask, 1);
    gfree(pixmap);
    gfree(data);
    s32_handle_dispose(desc);
    gfree(matrix);
    r->at = end;
    (void)start;
    if (r->at & 1) skip(r, 1);
    return 1;
}

static size_t picture_start(const uint8_t *p, size_t n)
{
    if (n >= 10 + 2 && qt_be16(p + 10) == 0x0011) return 0;
    if (n >= 10 + 1 && p[10] == 0x11) return 0;
    if (n >= picHeaderSize + 12 && (qt_be16(p + picHeaderSize + 10) == 0x0011 || p[picHeaderSize + 10] == 0x11))
        return picHeaderSize;
    return (size_t)-1;
}

int qt_is_picture(const uint8_t *p, size_t n) { return picture_start(p, n) != (size_t)-1; }

int32_t qt_picture_frame(const uint8_t *p, size_t n, int16_t frame[4])
{
    size_t start = picture_start(p, n);
    if (start == (size_t)-1) return codecBadDataErr;
    for (int k = 0; k < 4; ++k) frame[k] = (int16_t)qt_be16(p + start + 2 + 2 * k);
    return noErr;
}

int32_t qt_picture_decode(const uint8_t *p, size_t n, struct qt_image *out)
{
    memset(out, 0, sizeof(*out));
    size_t start = picture_start(p, n);
    if (start == (size_t)-1) return codecBadDataErr;
    struct reader r = {p, n, start + 2, 0, 0, NULL, 0};
    int16_t frame[4];
    rect(&r, frame);
    int width = frame[3] - frame[1], height = frame[2] - frame[0];
    if (width <= 0 || height <= 0 || width > 16384 || height > 16384) return codecBadDataErr;
    if (!qt_image_alloc(out, width, height)) return memFullErr;
    memset(out->argb, 0xff, (size_t)out->row_bytes * (size_t)height);
    struct canvas cv = {out, frame};
    int version2 = qt_be16(p + r.at) == 0x0011;
    if (!version2) {
        skip(&r, 2);
        while (!r.bad && r.at < n) {
            uint32_t op = u8(&r);
            if (op == 0xff) break;
            if (op == 0x00) continue;
            if (op == 0x98 || op == 0x99) {
                if (!bits_op(&r, 0, op == 0x99, 1, canvas_sink, &cv)) break;
                continue;
            }
            if (op == 0xa0) {
                skip(&r, 2);
                continue;
            }
            if (op == 0x01) {
                skip_region(&r);
                continue;
            }
            break;
        }
        return noErr;
    }
    skip(&r, 4);
    while (!r.bad && r.at + 2 <= n) {
        if (r.at & 1) skip(&r, 1);
        uint32_t op = u16(&r);
        switch (op) {
        case 0x0000:
        case 0x001e:
            continue;
        case 0x0c00:
            skip(&r, 24);
            continue;
        case 0x0001:
            skip_region(&r);
            continue;
        case 0x0003:
        case 0x0004:
        case 0x0005:
        case 0x0008:
        case 0x000d:
        case 0x0015:
        case 0x0016:
            skip(&r, 2);
            continue;
        case 0x0002:
        case 0x0009:
        case 0x000a:
        case 0x0010:
            skip(&r, 8);
            continue;
        case 0x0006:
        case 0x0007:
        case 0x000b:
        case 0x000e:
        case 0x000f:
            skip(&r, 4);
            continue;
        case 0x000c: {
            int dh = (int16_t)u16(&r), dv = (int16_t)u16(&r);
            for (int k = 0; k < 4; ++k) frame[k] = (int16_t)(frame[k] + (k & 1 ? dh : dv));
            continue;
        }
        case 0x001a:
        case 0x001b:
        case 0x001d:
        case 0x001f:
            skip(&r, 6);
            continue;
        case 0x00a0:
            skip(&r, 2);
            continue;
        case 0x00a1:
            skip(&r, 2);
            skip(&r, u16(&r));
            continue;
        case 0x0098:
        case 0x0099:
            if (!bits_op(&r, 0, op == 0x0099, 1, canvas_sink, &cv)) return noErr;
            continue;
        case 0x009a:
        case 0x009b:
            if (!bits_op(&r, 1, op == 0x009b, 1, canvas_sink, &cv)) return noErr;
            continue;
        case 0x8200:
            if (!quicktime_op(&r, canvas_sink, &cv)) return noErr;
            continue;
        case 0x8201:
            skip(&r, u32(&r));
            continue;
        case 0x00ff:
            return noErr;
        default:
            if (op >= 0x0100 && op <= 0x7fff) {
                skip(&r, (op >> 8) * 2);
                continue;
            }
            if (op >= 0x8000 && op <= 0x80ff) continue;
            if (op >= 0x8100) {
                skip(&r, u32(&r));
                continue;
            }
            return noErr;
        }
    }
    return noErr;
}

static void put16(uint8_t **p, uint32_t v)
{
    qt_put16(*p, (uint16_t)v);
    *p += 2;
}

static void put32(uint8_t **p, uint32_t v)
{
    qt_put32(*p, v);
    *p += 4;
}

static void put_box(uint8_t **p, int top, int left, int height, int width)
{
    put16(p, (uint32_t)top);
    put16(p, (uint32_t)left);
    put16(p, (uint32_t)(top + height));
    put16(p, (uint32_t)(left + width));
}

uint32_t qt_picture_at(const struct qt_image *img, int top, int left)
{
    int width = img->width, height = img->height;
    uint32_t row_bytes = (uint32_t)width * 4;
    size_t size = 10 + 4 + 2 + 24 + 2 + 2 + 4 + 46 + 18 + (size_t)height * row_bytes + 2 + 2;
    uint32_t h = s32_handle_new((uint32_t)size, 1);
    uint8_t *start = qt_handle_data(h), *p = start;
    put16(&p, size > 0xffff ? 0xffff : (uint32_t)size);
    put_box(&p, top, left, height, width);
    put16(&p, 0x0011);
    put16(&p, 0x02ff);
    put16(&p, 0x0c00);
    put16(&p, 0xfffe);
    put16(&p, 0);
    put32(&p, 72 << 16);
    put32(&p, 72 << 16);
    put_box(&p, top, left, height, width);
    put32(&p, 0);
    put16(&p, 0x001e);
    put16(&p, 0x009a);
    put32(&p, 0xff);
    put16(&p, 0x8000 | row_bytes);
    put16(&p, 0);
    put16(&p, 0);
    put16(&p, (uint32_t)height);
    put16(&p, (uint32_t)width);
    put16(&p, 0);
    put16(&p, 1);
    put32(&p, 0);
    put32(&p, 72 << 16);
    put32(&p, 72 << 16);
    put16(&p, 16);
    put16(&p, 32);
    put16(&p, 3);
    put16(&p, 8);
    put32(&p, 0);
    put32(&p, 0);
    put32(&p, 0);
    put_box(&p, 0, 0, height, width);
    put_box(&p, top, left, height, width);
    put16(&p, 0);
    for (int y = 0; y < height; ++y) {
        memcpy(p, img->argb + (size_t)img->row_bytes * (size_t)y, row_bytes);
        p += row_bytes;
    }
    if ((p - start) & 1) *p++ = 0;
    put16(&p, 0x00ff);
    s32_handle_resize(h, (uint32_t)(p - start));
    return h;
}

uint32_t qt_picture_from_image(const struct qt_image *img) { return qt_picture_at(img, 0, 0); }

uint32_t qt_picture_scaled(const struct qt_image *img, const int16_t source[4], int top, int left, int height, int width)
{
    const int16_t all[4] = {0, 0, (int16_t)height, (int16_t)width};
    struct qt_image scaled;
    struct qt_pixels view;
    if (!memcmp(source, all, 8) && width == img->width && height == img->height) return qt_picture_at(img, top, left);
    if (!qt_image_alloc(&scaled, width, height)) return 0;
    qt_image_view(&scaled, &view);
    qt_draw_frame(img, source, &view, all, 0, NULL, 0, 0);
    uint32_t pic = qt_picture_at(&scaled, top, left);
    qt_image_free(&scaled);
    return pic;
}

static uint32_t empty_picture(void)
{
    const struct qt_image nothing = {0};
    return qt_picture_at(&nothing, 0, 0);
}

static uint32_t movie_picture(struct qt_movie *m, int64_t at, int select)
{
    int32_t natural[4], box[4];
    struct qt_image img;
    if (!m) return 0;
    qt_movie_natural_bounds(m, natural);
    qt_matrix_transform_rect(m->matrix, natural, box);
    for (int k = 0; k < 4; ++k) box[k] = (box[k] + 0x8000) >> 16;
    if (box[2] <= box[0] || box[3] <= box[1] || at < 0 || at > qt_movie_duration(m) ||
        qt_movie_frame_ex(m, at, m->scale, box[2] - box[0], box[3] - box[1], &img, select))
        return empty_picture();
    uint32_t pic = qt_picture_at(&img, box[1], box[0]);
    qt_image_free(&img);
    return pic;
}

BRIDGE(b_GetMoviePict)
{
    struct qt_movie *m = qt_movie_of(A(c, 0));
    qt_set_error(m ? noErr : invalidMovie);
    R32(c, movie_picture(m, (int32_t)A(c, 1), QT_SELECT_ALL));
}

BRIDGE(b_GetMoviePosterPict)
{
    struct qt_movie *m = qt_movie_of(A(c, 0));
    qt_set_error(m ? noErr : invalidMovie);
    R32(c, m ? movie_picture(m, m->poster, QT_SELECT_POSTER) : 0);
}

BRIDGE(b_GetTrackPict)
{
    struct qt_track *t = qt_track_of(A(c, 0));
    struct qt_image img;
    qt_set_error(t ? noErr : invalidTrack);
    if (!t) {
        R32(c, 0);
        return;
    }
    int32_t in[4] = {0, 0, 0, 0}, own[4], box[4];
    qt_track_size(t, &in[2], &in[3]);
    qt_matrix_transform_rect(t->matrix, in, own);
    qt_matrix_transform_rect(t->movie->matrix, own, box);
    for (int k = 0; k < 4; ++k) box[k] = (box[k] + 0x8000) >> 16;
    int width = box[2] - box[0], height = box[3] - box[1];
    if (width <= 0 || height <= 0 || qt_track_frame(t, (int32_t)A(c, 1), &img)) {
        R32(c, empty_picture());
        return;
    }
    const int16_t whole[4] = {0, 0, (int16_t)img.height, (int16_t)img.width};
    R32(c, qt_picture_scaled(&img, whole, box[1], box[0], height, width));
    qt_image_free(&img);
}

BRIDGE(b_KillPicture)
{
    if (A(c, 0)) s32_handle_dispose(A(c, 0));
}

enum { INFO_TEXT, INFO_LINE, INFO_RECT, INFO_RRECT, INFO_OVAL, INFO_ARC, INFO_POLY, INFO_RGN, INFO_BITMAP, INFO_PIXMAP,
       INFO_COMMENT, INFO_COUNTS };

struct color_count {
    uint64_t rgb;
    uint32_t count;
};

struct font_seen {
    int16_t id;
    uint32_t sizes[4];
    int16_t style;
    char name[64];
};

struct pinfo {
    uint32_t counts[INFO_COUNTS];
    int depth;
    struct color_count *colors;
    int ncolors, capcolors;
    int16_t comment_kind[256];
    uint32_t comment_count[256];
    int ncomments;
    struct font_seen fonts[64];
    int nfonts;
    int32_t hres, vres;
    int16_t source[4];
    int have_source;
};

struct player {
    struct reader r;
    int v2;
    int16_t from[4], to[4];
    int origin[2];
    int pen[2];
    uint32_t port, rec;
    struct qrgn base_clip;
    int16_t last[4];
    int16_t oval[2];
    int text[2];
    int16_t font_map[64][2];
    int nfont_map;
    int text_font, text_size, text_face;
    uint32_t pixpats[3];
    struct pinfo *info;
    struct rewrite *rw;
};

struct rewrite {
    uint8_t *out;
    size_t n, cap;
    int captured;
    struct qt_image image;
    int16_t dr[4];
    int mode;
    uint8_t *mask;
    uint32_t mask_size;
    uint32_t type, quality, codec;
    int depth, again;
    uint32_t ctab;
    int32_t err;
};

static void rewrite_bits(struct rewrite *rw, const struct qt_pixels *src, const int16_t sr[4], const int16_t dr[4], int mode,
                         const struct qrgn *mask);

static void add_color(struct pinfo *in, const uint16_t rgb[3])
{
    uint64_t key = (uint64_t)rgb[0] << 32 | (uint64_t)rgb[1] << 16 | rgb[2];
    for (int k = 0; k < in->ncolors; ++k) {
        if (in->colors[k].rgb == key) {
            ++in->colors[k].count;
            return;
        }
    }
    if (in->ncolors == in->capcolors) {
        in->capcolors = in->capcolors ? in->capcolors * 2 : 64;
        in->colors = realloc(in->colors, sizeof(*in->colors) * (size_t)in->capcolors);
    }
    in->colors[in->ncolors].rgb = key;
    in->colors[in->ncolors].count = 1;
    ++in->ncolors;
}

static void info_pixels(struct pinfo *in, const struct qt_pixels *src)
{
    int bits = qd_px_bits(src);
    if (bits > in->depth) in->depth = bits;
    for (int y = 0; y < src->bounds[2] - src->bounds[0]; ++y) {
        for (int x = 0; x < src->bounds[3] - src->bounds[1]; ++x) {
            uint16_t rgb[3];
            qd_px_rgb(src, qd_px_get(src, x, y), rgb);
            add_color(in, rgb);
        }
    }
}

static int map_h(const struct player *pl, int h)
{
    return qd_clamp16(qd_map_coordinate(h - pl->origin[0], pl->from[1], pl->from[3], pl->to[1], pl->to[3]));
}

static int map_v(const struct player *pl, int v)
{
    return qd_clamp16(qd_map_coordinate(v - pl->origin[1], pl->from[0], pl->from[2], pl->to[0], pl->to[2]));
}

static void map_rect(const struct player *pl, const int16_t in[4], int16_t out[4])
{
    out[0] = (int16_t)map_v(pl, in[0]);
    out[1] = (int16_t)map_h(pl, in[1]);
    out[2] = (int16_t)map_v(pl, in[2]);
    out[3] = (int16_t)map_h(pl, in[3]);
}

static int scale_size(int v, int from, int to)
{
    if (v <= 0 || from <= 0) return v;
    int s = (int)((int64_t)v * to / from);
    return s < 1 ? 1 : s;
}

static void map_region(const struct player *pl, struct qrgn *rgn)
{
    qrgn_offset(rgn, -pl->origin[0], -pl->origin[1]);
    qrgn_map(rgn, pl->from, pl->to);
}

static void player_sink(void *ctx, const struct qt_pixels *src, const int16_t sr[4], const int16_t dr[4], int mode,
                        const struct qrgn *mask, int pixmap)
{
    struct player *pl = ctx;
    if (pl->rw) {
        rewrite_bits(pl->rw, src, sr, dr, mode, mask);
        return;
    }
    if (pl->info) {
        ++pl->info->counts[pixmap ? INFO_PIXMAP : INFO_BITMAP];
        info_pixels(pl->info, src);
        return;
    }
    int16_t d[4];
    map_rect(pl, dr, d);
    struct qrgn m;
    qrgn_init(&m);
    if (mask) {
        qrgn_copy(&m, mask);
        map_region(pl, &m);
    }
    qd_do_bits(src, 0, sr, d, mode & ~QD_DITHER, mask ? &m : NULL, 0);
    qrgn_free(&m);
}

static void set_rgb(struct player *pl, int background, const uint16_t rgb[3])
{
    if (pl->info) {
        add_color(pl->info, rgb);
        return;
    }
    qd_port_set_rgb(pl->rec, background, rgb);
}

static void set_pattern(struct player *pl, int which, const uint8_t bits[8])
{
    if (!pl->info) qd_set_pattern_bits(pl->rec, which, bits);
}

static void read_pattern(struct reader *r, uint8_t bits[8])
{
    for (int k = 0; k < 8; ++k) bits[k] = (uint8_t)u8(r);
}

static void pixpat_op(struct player *pl, int which)
{
    static const uint32_t fields[3] = {P_PNPAT, P_BKPAT, P_FILLPAT};
    struct reader *r = &pl->r;
    int type = (int16_t)u16(r);
    uint8_t bits[8];
    read_pattern(r, bits);
    if (type == 2) {
        uint16_t rgb[3] = {(uint16_t)u16(r), (uint16_t)u16(r), (uint16_t)u16(r)};
        if (pl->info) {
            add_color(pl->info, rgb);
            return;
        }
        uint32_t make = bridge_lookup("_NewPixPat"), rgbpat = bridge_lookup("_MakeRGBPat");
        uint32_t pp = make ? (uint32_t)cpu_call(make, NULL, 0) : 0;
        if (!pp) return;
        uint32_t color = gcalloc(1, 6);
        for (int k = 0; k < 3; ++k) gw16(color + 2 * (uint32_t)k, rgb[k]);
        uint32_t args[2] = {pp, color};
        if (rgbpat) cpu_call(rgbpat, args, 2);
        gfree(color);
        if (pl->pixpats[which]) qd_dispose_pixpat(pl->pixpats[which]);
        pl->pixpats[which] = pp;
        gw32(pl->rec + fields[which], pp);
        return;
    }
    if (type != 1) {
        set_pattern(pl, which, bits);
        return;
    }
    uint32_t row_bytes = u16(r) & 0x3fff;
    int16_t bounds[4];
    rect(r, bounds);
    uint16_t fields16[12];
    for (int k = 0; k < 12; ++k) fields16[k] = (uint16_t)u16(r);
    u32(r);
    u32(r);
    u32(r);
    u32(r);
    u16(r);
    int n = (int16_t)u16(r) + 1;
    if (n < 0 || n > 256 || r->bad) return;
    uint32_t table = s32_handle_new(8 + 8 * (uint32_t)n, 1);
    for (int k = 0; k < n; ++k)
        for (int j = 0; j < 4; ++j) gw16(gr32(table) + 8 + 8 * (uint32_t)k + 2 * (uint32_t)j, (uint16_t)u16(r));
    gw16(gr32(table) + 6, (uint16_t)(n - 1));
    int height = bounds[2] - bounds[0];
    uint32_t data = s32_handle_new(row_bytes * (uint32_t)(height > 0 ? height : 0), 1);
    for (int y = 0; y < height && !r->bad; ++y)
        read_row(r, (uint8_t *)g2h(gr32(data)) + (size_t)y * row_bytes, row_bytes, row_bytes >= 8, 0, row_bytes);
    if (r->at & 1) skip(r, 1);
    if (pl->info) {
        s32_handle_dispose(table);
        s32_handle_dispose(data);
        return;
    }
    uint32_t pp = s32_handle_new(PIXPAT_SIZE, 1), pm = s32_handle_new(PIXMAP_RECORD_SIZE, 1);
    uint32_t p = gr32(pp), m = gr32(pm);
    gw16(p, 1);
    gw32(p + 2, pm);
    gw32(p + 6, data);
    gw16(p + 14, 0xffff);
    memcpy(g2h(p + 20), bits, 8);
    gw16(m + 4, (uint16_t)(0x8000 | row_bytes));
    qd_write_rect(m + 6, bounds);
    for (int k = 0; k < 12; ++k) gw16(m + 14 + 2 * (uint32_t)k, fields16[k]);
    gw32(m + 42, table);
    if (pl->pixpats[which]) qd_dispose_pixpat(pl->pixpats[which]);
    pl->pixpats[which] = pp;
    gw32(pl->rec + fields[which], pp);
}

static void draw_shape(struct player *pl, int op, const int16_t r[4], int a, int b)
{
    int kind = (op >> 4) - 3, verb = op & 7;
    if (pl->info) {
        static const int which[4] = {INFO_RECT, INFO_RRECT, INFO_OVAL, INFO_ARC};
        ++pl->info->counts[which[kind]];
        return;
    }
    if (verb > VERB_FILL) return;
    int16_t m[4];
    map_rect(pl, r, m);
    switch (kind) {
    case 0: qd_do_rect(verb, m); break;
    case 1:
        qd_do_rrect(verb, m, scale_size(pl->oval[1], pl->from[3] - pl->from[1], pl->to[3] - pl->to[1]),
                    scale_size(pl->oval[0], pl->from[2] - pl->from[0], pl->to[2] - pl->to[0]));
        break;
    case 2: qd_do_oval(verb, m); break;
    default: qd_do_arc(verb, m, a, b); break;
    }
}

static void poly_op(struct player *pl, int verb)
{
    struct reader *r = &pl->r;
    size_t at = r->at;
    uint32_t size = u16(r);
    if (size < 10 || !need(r, size - 2)) {
        r->bad = 1;
        return;
    }
    if (pl->info) {
        ++pl->info->counts[INFO_POLY];
        r->at = at + size;
        return;
    }
    uint32_t poly = s32_handle_new(size, 1), p = gr32(poly);
    gw16(p, (uint16_t)size);
    int16_t box[4];
    rect(r, box);
    int16_t mb[4];
    map_rect(pl, box, mb);
    qd_write_rect(p + 2, mb);
    for (uint32_t k = 10; k + 3 < size; k += 4) {
        int v = (int16_t)u16(r), h = (int16_t)u16(r);
        gw16(p + k, (uint16_t)map_v(pl, v));
        gw16(p + k + 2, (uint16_t)map_h(pl, h));
    }
    r->at = at + size;
    if (verb <= VERB_FILL) qd_do_poly(verb, poly);
    s32_handle_dispose(poly);
}

static void rgn_op(struct player *pl, int verb)
{
    struct reader *r = &pl->r;
    size_t at = r->at;
    uint32_t size = u16(r);
    if (size < 10 || !need(r, size - 2)) {
        r->bad = 1;
        return;
    }
    r->at = at + size;
    if (pl->info) {
        ++pl->info->counts[INFO_RGN];
        return;
    }
    struct qrgn s;
    qrgn_init(&s);
    qd_rgn_from_be(r->p + at, size, &s);
    map_region(pl, &s);
    uint32_t rgn = qt_new_region();
    qd_rgn_write(rgn, &s);
    qrgn_free(&s);
    if (verb <= VERB_FILL) qd_do_rgn(verb, rgn);
    qt_dispose_region(rgn);
}

static void clip_op(struct player *pl)
{
    struct reader *r = &pl->r;
    size_t at = r->at;
    uint32_t size = u16(r);
    if (size < 10 || !need(r, size - 2)) {
        r->bad = 1;
        return;
    }
    r->at = at + size;
    if (pl->info) return;
    struct qrgn s;
    qrgn_init(&s);
    qd_rgn_from_be(r->p + at, size, &s);
    map_region(pl, &s);
    qrgn_op(&s, &pl->base_clip, RGN_SECT, &s);
    qd_rgn_write(gr32(pl->rec + P_CLIP), &s);
    qrgn_free(&s);
}

static int mapped_font(struct player *pl, int id)
{
    for (int k = 0; k < pl->nfont_map; ++k)
        if (pl->font_map[k][0] == id) return pl->font_map[k][1];
    return id;
}

static void note_font(struct pinfo *in, int id, int size, int face, const char *name)
{
    struct font_seen *f = NULL;
    for (int k = 0; k < in->nfonts && !f; ++k)
        if (in->fonts[k].id == id) f = &in->fonts[k];
    if (!f && in->nfonts < 64) {
        f = &in->fonts[in->nfonts++];
        memset(f, 0, sizeof(*f));
        f->id = (int16_t)id;
    }
    if (!f) return;
    if (size > 0) f->sizes[size > 127 ? 0 : size / 32] |= 1u << (size > 127 ? 0 : size % 32);
    f->style = (int16_t)(f->style | face);
    if (name) snprintf(f->name, sizeof(f->name), "%s", name);
}

static void text_op(struct player *pl, int dh, int dv, int absolute)
{
    struct reader *r = &pl->r;
    if (absolute) {
        pl->text[1] = (int16_t)u16(r);
        pl->text[0] = (int16_t)u16(r);
    } else {
        pl->text[0] += dh;
        pl->text[1] += dv;
    }
    uint32_t n = u8(r);
    if (!need(r, n)) {
        r->bad = 1;
        return;
    }
    const uint8_t *text = r->p + r->at;
    r->at += n;
    if (pl->info) {
        ++pl->info->counts[INFO_TEXT];
        note_font(pl->info, pl->text_font, pl->text_size, pl->text_face, NULL);
        return;
    }
    gw16(pl->rec + P_TXFONT, (uint16_t)mapped_font(pl, pl->text_font));
    gw16(pl->rec + P_TXSIZE, (uint16_t)scale_size(pl->text_size, pl->from[2] - pl->from[0], pl->to[2] - pl->to[0]));
    gw16(pl->rec + P_PNLOC, (uint16_t)map_v(pl, pl->text[1]));
    gw16(pl->rec + P_PNLOC + 2, (uint16_t)map_h(pl, pl->text[0]));
    qt_draw_text(text, (int)n);
}

static void comment_op(struct player *pl, int is_long)
{
    struct reader *r = &pl->r;
    int kind = (int16_t)u16(r), size = 0;
    const uint8_t *data = NULL;
    if (is_long) {
        size = (int16_t)u16(r);
        if (size < 0 || !need(r, (size_t)size)) {
            r->bad = 1;
            return;
        }
        data = r->p + r->at;
        r->at += (size_t)size;
    }
    if (pl->info) {
        struct pinfo *in = pl->info;
        ++in->counts[INFO_COMMENT];
        int k = 0;
        while (k < in->ncomments && in->comment_kind[k] != kind) ++k;
        if (k == in->ncomments && k < 256) in->comment_kind[in->ncomments++] = (int16_t)kind;
        if (k < 256) ++in->comment_count[k];
        return;
    }
    uint32_t h = data ? qt_handle_from(data, (uint32_t)size) : 0;
    qd_do_comment(kind, size, h);
    if (h) s32_handle_dispose(h);
}

static size_t skip_size(struct reader *r, uint32_t op, int *ok)
{
    *ok = 1;
    if (op >= 0x0017 && op <= 0x0019) return 0;
    if ((op >= 0x0024 && op <= 0x0027) || (op >= 0x002d && op <= 0x002f) || (op >= 0x0092 && op <= 0x0097) ||
        (op >= 0x009c && op <= 0x009f) || (op >= 0x00a2 && op <= 0x00af))
        return u16(r);
    if (op >= 0x00b0 && op <= 0x00cf) return 0;
    if (op >= 0x00d0 && op <= 0x00fe) return u32(r);
    if (op >= 0x0100 && op <= 0x7fff) return (op >> 8) * 2;
    if (op >= 0x8000 && op <= 0x80ff) return 0;
    if (op >= 0x8100) return u32(r);
    *ok = 0;
    return 0;
}

static void rewrite_flush(struct player *pl, uint32_t op, size_t start, size_t end);

static void play_ops(struct player *pl)
{
    struct reader *r = &pl->r;
    int16_t rect_buf[4];
    uint32_t prev_op = 0;
    size_t prev_start = 0;
    int have_prev = 0;
    while (!r->bad && (r->pull || r->at < r->n)) {
        if (pl->rw && have_prev) rewrite_flush(pl, prev_op, prev_start, r->at);
        if (pl->v2 && (r->at & 1)) skip(r, 1);
        prev_start = r->at;
        uint32_t op = pl->v2 ? u16(r) : u8(r);
        prev_op = op;
        have_prev = op != 0x00ff;
        if (r->bad) break;
        if (op == 0x00ff) break;
        if (op >= 0x0030 && op <= 0x006f) {
            int same = op & 8;
            if (!same) {
                rect(r, rect_buf);
                memcpy(pl->last, rect_buf, sizeof(rect_buf));
            }
            int a = 0, b = 0;
            if (op >= 0x0060) {
                a = (int16_t)u16(r);
                b = (int16_t)u16(r);
            }
            draw_shape(pl, (int)(op & ~8u), pl->last, a, b);
            continue;
        }
        if (op >= 0x0070 && op <= 0x0077) {
            poly_op(pl, op & 7);
            continue;
        }
        if (op >= 0x0080 && op <= 0x0087) {
            rgn_op(pl, op & 7);
            continue;
        }
        if ((op >= 0x0078 && op <= 0x007f) || (op >= 0x0088 && op <= 0x008f)) continue;
        uint8_t bits[8];
        uint16_t rgb[3];
        switch (op) {
        case 0x0000: break;
        case 0x0001: clip_op(pl); break;
        case 0x0002:
            read_pattern(r, bits);
            set_pattern(pl, 1, bits);
            break;
        case 0x0003:
            pl->text_font = (int16_t)u16(r);
            if (pl->info) note_font(pl->info, pl->text_font, 0, 0, NULL);
            break;
        case 0x0004:
            pl->text_face = (uint8_t)u8(r);
            if (!pl->info) {
                gw8(pl->rec + P_TXFACE, (uint8_t)pl->text_face);
                gw8(pl->rec + P_TXFACE + 1, 0);
            }
            break;
        case 0x0005: {
            int mode = (int16_t)u16(r);
            if (!pl->info) gw16(pl->rec + P_TXMODE, (uint16_t)mode);
            break;
        }
        case 0x0006: {
            uint32_t v = u32(r);
            if (!pl->info) gw32(pl->rec + P_SPEXTRA, v);
            break;
        }
        case 0x0007: {
            int v = (int16_t)u16(r), h = (int16_t)u16(r);
            if (!pl->info) {
                gw16(pl->rec + P_PNSIZE, (uint16_t)scale_size(v, pl->from[2] - pl->from[0], pl->to[2] - pl->to[0]));
                gw16(pl->rec + P_PNSIZE + 2, (uint16_t)scale_size(h, pl->from[3] - pl->from[1], pl->to[3] - pl->to[1]));
            }
            break;
        }
        case 0x0008: {
            int mode = (int16_t)u16(r);
            if (!pl->info) gw16(pl->rec + P_PNMODE, (uint16_t)mode);
            break;
        }
        case 0x0009:
            read_pattern(r, bits);
            set_pattern(pl, 0, bits);
            break;
        case 0x000a:
            read_pattern(r, bits);
            set_pattern(pl, 2, bits);
            break;
        case 0x000b:
            pl->oval[0] = (int16_t)u16(r);
            pl->oval[1] = (int16_t)u16(r);
            break;
        case 0x000c:
            pl->origin[0] += (int16_t)u16(r);
            pl->origin[1] += (int16_t)u16(r);
            break;
        case 0x000d: pl->text_size = (int16_t)u16(r); break;
        case 0x000e:
        case 0x000f:
            qd_classic_rgb((int32_t)u32(r), rgb);
            set_rgb(pl, op == 0x000f, rgb);
            break;
        case 0x0010: skip(r, 8); break;
        case 0x0011: skip(r, pl->v2 ? 2 : 1); break;
        case 0x0012: pixpat_op(pl, 1); break;
        case 0x0013: pixpat_op(pl, 0); break;
        case 0x0014: pixpat_op(pl, 2); break;
        case 0x0015: {
            uint32_t v = u16(r);
            if (!pl->info) gw16(pl->rec + P_HFRAC, (uint16_t)v);
            break;
        }
        case 0x0016: {
            uint32_t v = u16(r);
            if (!pl->info) gw16(pl->rec + P_CHEXTRA, (uint16_t)v);
            break;
        }
        case 0x001a:
        case 0x001b:
            for (int k = 0; k < 3; ++k) rgb[k] = (uint16_t)u16(r);
            set_rgb(pl, op == 0x001b, rgb);
            break;
        case 0x001c:
            if (!pl->info) {
                uint32_t set = bridge_lookup("_LMSetHiliteMode"), get = bridge_lookup("_LMGetHiliteMode");
                uint32_t args[1] = {get ? (uint32_t)(cpu_call(get, NULL, 0) & 0xfe) : 0xfe};
                if (set) cpu_call(set, args, 1);
            }
            break;
        case 0x001d:
        case 0x001f:
            for (int k = 0; k < 3; ++k) rgb[k] = (uint16_t)u16(r);
            if (pl->info) add_color(pl->info, rgb);
            else qd_port_set_op_rgb(pl->rec, op == 0x001d, rgb);
            break;
        case 0x001e:
            if (!pl->info) {
                qd_hilite_rgb(rgb);
                qd_port_set_op_rgb(pl->rec, 1, rgb);
            }
            break;
        case 0x0020:
        case 0x0021:
        case 0x0022:
        case 0x0023: {
            int from_pen = op == 0x0021 || op == 0x0023;
            int h0 = pl->pen[0], v0 = pl->pen[1], h1, v1;
            if (!from_pen) {
                v0 = (int16_t)u16(r);
                h0 = (int16_t)u16(r);
            }
            if (op == 0x0020 || op == 0x0021) {
                v1 = (int16_t)u16(r);
                h1 = (int16_t)u16(r);
            } else {
                h1 = h0 + (int8_t)u8(r);
                v1 = v0 + (int8_t)u8(r);
            }
            pl->pen[0] = h1;
            pl->pen[1] = v1;
            if (pl->info) {
                ++pl->info->counts[INFO_LINE];
                break;
            }
            if (!from_pen) {
                gw16(pl->rec + P_PNLOC, (uint16_t)map_v(pl, v0));
                gw16(pl->rec + P_PNLOC + 2, (uint16_t)map_h(pl, h0));
            }
            qd_do_line(map_h(pl, h1), map_v(pl, v1));
            break;
        }
        case 0x0028: text_op(pl, 0, 0, 1); break;
        case 0x0029: text_op(pl, (uint8_t)u8(r), 0, 0); break;
        case 0x002a: text_op(pl, 0, (uint8_t)u8(r), 0); break;
        case 0x002b: {
            int dh = (uint8_t)u8(r), dv = (uint8_t)u8(r);
            text_op(pl, dh, dv, 0);
            break;
        }
        case 0x002c: {
            size_t at = r->at;
            uint32_t len = u16(r);
            int old = (int16_t)u16(r);
            uint32_t name_len = u8(r);
            if (!need(r, name_len)) {
                r->bad = 1;
                break;
            }
            char name[64];
            snprintf(name, sizeof(name), "%.*s", (int)name_len, (const char *)r->p + r->at);
            if (pl->info) {
                note_font(pl->info, old, 0, 0, name);
            } else {
                uint32_t getfnum = bridge_lookup("_GetFNum"), scratch = gcalloc(1, 260);
                gw8(scratch, (uint8_t)name_len);
                memcpy(g2h(scratch + 1), r->p + r->at, name_len);
                uint32_t args[2] = {scratch, scratch + 258};
                if (getfnum) cpu_call(getfnum, args, 2);
                int id = (int16_t)gr16(scratch + 258);
                gfree(scratch);
                if (pl->nfont_map < 64 && id) {
                    pl->font_map[pl->nfont_map][0] = (int16_t)old;
                    pl->font_map[pl->nfont_map][1] = (int16_t)id;
                    ++pl->nfont_map;
                }
            }
            skip(r, at + 2 + len > r->at ? at + 2 + len - r->at : 0);
            break;
        }
        case 0x0090:
        case 0x0091:
        case 0x0098:
        case 0x0099:
            if (!bits_op(r, 0, op & 1, op >= 0x0098, player_sink, pl)) r->bad = 1;
            break;
        case 0x009a:
        case 0x009b:
            if (!bits_op(r, 1, op & 1, 1, player_sink, pl)) r->bad = 1;
            break;
        case 0x00a0: comment_op(pl, 0); break;
        case 0x00a1: comment_op(pl, 1); break;
        case 0x0c00: skip(r, 24); break;
        case 0x8200:
            if (pl->info && !pl->rw) ++pl->info->counts[INFO_PIXMAP];
            if (pl->info && !(pl->rw && pl->rw->again)) {
                skip(r, u32(r));
            } else if (!pl->info && qd_port_proc(pl->rec, 56, "_StdPix")) {
                if (!quicktime_bottleneck(r, qd_port_proc(pl->rec, 56, "_StdPix"))) r->bad = 1;
            } else if (!quicktime_op(r, player_sink, pl)) {
                r->bad = 1;
            }
            break;
        default: {
            uint32_t proc = pl->v2 && !pl->info ? qd_port_proc(pl->rec, 52, "_StdOpcode") : 0;
            if (proc) {
                uint32_t rects = gcalloc(2, 8);
                qd_write_rect(rects, pl->from);
                qd_write_rect(rects + 8, pl->to);
                uint32_t args[4] = {rects, rects + 8, op, 2};
                cpu_call(proc, args, 4);
                gfree(rects);
                break;
            }
            int ok;
            size_t n = skip_size(r, op, &ok);
            if (!ok) {
                r->bad = 1;
                break;
            }
            skip(r, n);
            break;
        }
        }
    }
    if (pl->rw && have_prev && !r->bad) rewrite_flush(pl, prev_op, prev_start, r->at);
}

static int player_open(struct player *pl, const uint8_t *p, size_t n, uint32_t pull)
{
    memset(pl, 0, sizeof(*pl));
    if (n < 10) return 0;
    for (int k = 0; k < 4; ++k) pl->from[k] = (int16_t)qt_be16(p + 2 + 2 * k);
    struct reader *r = &pl->r;
    if (pull) {
        r->pull = pull;
        r->own = malloc(4096);
        r->cap = 4096;
        memcpy(r->own, p, 10);
        r->p = r->own;
        r->n = 10;
    } else {
        r->p = p;
        r->n = n;
    }
    r->at = 10;
    if (!need(r, 2)) return 0;
    if (qt_be16(r->p + 10) == 0x0011) {
        if (!need(r, 4) || qt_be16(r->p + 12) != 0x02ff) return 0;
        pl->v2 = 1;
        r->at = 14;
        if (need(r, 6) && qt_be16(r->p + 14) == 0x0c00 && qt_be16(r->p + 16) == 0xfffe && need(r, 26))
            for (int k = 0; k < 4; ++k) pl->from[k] = (int16_t)qt_be16(r->p + 28 + 2 * k);
    } else if (r->p[10] == 0x11 && r->p[11] == 0x01) {
        r->at = 12;
    } else {
        return 0;
    }
    return !qd_rect_empty(pl->from);
}

static _Thread_local struct player *playing;
static _Thread_local const uint8_t *playing_raw;
static _Thread_local size_t playing_raw_n, playing_raw_at;

BRIDGE(b_StdGetPic)
{
    int n = (int16_t)A(c, 1);
    if (!A(c, 0) || n <= 0) return;
    struct player *pl = playing;
    if (!pl) {
        memset(g2h(A(c, 0)), 0, (size_t)n);
        return;
    }
    if (pl->r.pull) {
        size_t have = playing_raw_at < playing_raw_n ? playing_raw_n - playing_raw_at : 0;
        size_t take = (size_t)n < have ? (size_t)n : have;
        memcpy(g2h(A(c, 0)), playing_raw + playing_raw_at, take);
        if (take < (size_t)n) memset((uint8_t *)g2h(A(c, 0)) + take, 0, (size_t)n - take);
        playing_raw_at += (size_t)n;
        return;
    }
    struct reader *r = &pl->r;
    size_t have = r->at < r->n ? r->n - r->at : 0;
    size_t take = (size_t)n < have ? (size_t)n : have;
    memcpy(g2h(A(c, 0)), r->p + r->at, take);
    if (take < (size_t)n) memset((uint8_t *)g2h(A(c, 0)) + take, 0, (size_t)n - take);
    r->at += (size_t)n;
}

BRIDGE(b_StdOpcode)
{
    struct player *pl = playing;
    if (!pl) return;
    int ok;
    size_t n = skip_size(&pl->r, A(c, 2) & 0xffff, &ok);
    if (ok) skip(&pl->r, n);
}

void qt_play_picture(const uint8_t *p, size_t n, const int16_t dst[4])
{
    struct player pl;
    uint32_t pull = qd_port_proc(qd_current_rec(), 44, "_StdGetPic");
    struct player *outer = playing;
    const uint8_t *outer_raw = playing_raw;
    size_t outer_n = playing_raw_n, outer_at = playing_raw_at;
    playing = &pl;
    playing_raw = p;
    playing_raw_n = n;
    playing_raw_at = 10;
    if (!player_open(&pl, p, n, pull)) {
        free(pl.r.own);
        playing = outer;
        playing_raw = outer_raw;
        playing_raw_n = outer_n;
        playing_raw_at = outer_at;
        return;
    }
    memcpy(pl.to, dst, sizeof(pl.to));
    pl.port = qt_current_port();
    pl.rec = qd_rec(pl.port);
    if (!pl.rec) return;
    uint8_t saved[PORT_RECORD_SIZE], vars[GRAFVARS_SIZE], own[3][PIXPAT_SIZE];
    memcpy(saved, g2h(pl.rec), sizeof(saved));
    uint32_t grafvars = gr32(pl.rec + P_GRAFVARS);
    if (grafvars && gr32(grafvars)) memcpy(vars, g2h(gr32(grafvars)), sizeof(vars));
    for (int k = 0; k < 3; ++k) {
        uint32_t h = qd_port_own_pixpat(pl.rec, k);
        if (h && gr32(h)) memcpy(own[k], g2h(gr32(h)), PIXPAT_SIZE);
    }
    qrgn_init(&pl.base_clip);
    qd_rgn_read(gr32(pl.rec + P_CLIP), &pl.base_clip);
    static const uint8_t black[8] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff}, white[8] = {0};
    gw16(pl.rec + P_PNSIZE, 1);
    gw16(pl.rec + P_PNSIZE + 2, 1);
    gw16(pl.rec + P_PNMODE, QD_PAT_COPY);
    qd_set_pattern_bits(pl.rec, 0, black);
    qd_set_pattern_bits(pl.rec, 1, white);
    qd_set_pattern_bits(pl.rec, 2, black);
    const uint16_t fg[3] = {0, 0, 0}, bg[3] = {0xffff, 0xffff, 0xffff}, op[3] = {0, 0, 0};
    qd_port_set_rgb(pl.rec, 0, fg);
    qd_port_set_rgb(pl.rec, 1, bg);
    qd_port_set_op_rgb(pl.rec, 0, op);
    uint16_t hi[3];
    qd_hilite_rgb(hi);
    qd_port_set_op_rgb(pl.rec, 1, hi);
    gw16(pl.rec + P_TXFONT, 0);
    gw16(pl.rec + P_TXFACE, 0);
    gw16(pl.rec + P_TXMODE, QD_SRC_OR);
    gw16(pl.rec + P_TXSIZE, 0);
    gw32(pl.rec + P_SPEXTRA, 0);
    gw16(pl.rec + P_CHEXTRA, 0);
    play_ops(&pl);
    playing = outer;
    playing_raw = outer_raw;
    playing_raw_n = outer_n;
    playing_raw_at = outer_at;
    free(pl.r.own);
    if (pl.r.bad) qd_set_error(noMemForPictPlaybackErr);
    uint32_t keep[3] = {gr32(pl.rec + P_PICSAVE), gr32(pl.rec + P_RGNSAVE), gr32(pl.rec + P_POLYSAVE)};
    memcpy(g2h(pl.rec), saved, sizeof(saved));
    gw32(pl.rec + P_PICSAVE, keep[0]);
    gw32(pl.rec + P_RGNSAVE, keep[1]);
    gw32(pl.rec + P_POLYSAVE, keep[2]);
    if (grafvars && gr32(grafvars)) memcpy(g2h(gr32(grafvars)), vars, sizeof(vars));
    for (int k = 0; k < 3; ++k) {
        uint32_t h = qd_port_own_pixpat(pl.rec, k);
        if (h && gr32(h)) memcpy(g2h(gr32(h)), own[k], PIXPAT_SIZE);
        if (pl.pixpats[k]) qd_dispose_pixpat(pl.pixpats[k]);
    }
    qd_rgn_write(gr32(pl.rec + P_CLIP), &pl.base_clip);
    qrgn_free(&pl.base_clip);
}

BRIDGE(b_DrawPicture)
{
    uint32_t pic = A(c, 0);
    if (!pic || !gr32(pic)) return;
    uint32_t size = s32_handle_size(pic);
    const uint8_t *p = qt_handle_data(pic);
    int16_t dr[4];
    if (A(c, 1)) {
        for (int k = 0; k < 4; ++k) dr[k] = (int16_t)gr16(A(c, 1) + 2 * (uint32_t)k);
    } else {
        for (int k = 0; k < 4; ++k) dr[k] = size >= 10 ? (int16_t)qt_be16(p + 2 + 2 * k) : 0;
    }
    qt_play_picture(p, size, dr);
}

static void rw_put(struct rewrite *rw, const void *bytes, size_t n)
{
    if (rw->n + n > rw->cap) {
        size_t cap = rw->cap ? rw->cap : 4096;
        while (cap < rw->n + n) cap *= 2;
        rw->out = realloc(rw->out, cap);
        rw->cap = cap;
    }
    if (n) memcpy(rw->out + rw->n, bytes, n);
    rw->n += n;
}

static void rw_put16(struct rewrite *rw, uint32_t v)
{
    uint8_t b[2];
    qt_put16(b, (uint16_t)v);
    rw_put(rw, b, 2);
}

static void rw_put32(struct rewrite *rw, uint32_t v)
{
    uint8_t b[4];
    qt_put32(b, v);
    rw_put(rw, b, 4);
}

static void rewrite_bits(struct rewrite *rw, const struct qt_pixels *src, const int16_t sr[4], const int16_t dr[4], int mode,
                         const struct qrgn *mask)
{
    if (rw->captured) qt_image_free(&rw->image);
    free(rw->mask);
    rw->mask = NULL;
    rw->mask_size = 0;
    rw->captured = 0;
    int w = sr[3] - sr[1], h = sr[2] - sr[0];
    if (w <= 0 || h <= 0 || !qt_image_alloc(&rw->image, w, h)) return;
    struct qt_pixels to;
    qt_image_view(&rw->image, &to);
    qt_copy_pixels(src, sr, &to, to.bounds, 0, 0);
    memcpy(rw->dr, dr, sizeof(rw->dr));
    rw->mode = mode;
    if (mask) rw->mask = qd_rgn_to_be(mask, &rw->mask_size);
    rw->captured = 1;
}

static void be_desc(const uint8_t *native, uint32_t size, uint8_t *out)
{
    memcpy(out, native, size);
    static const uint32_t v32[] = {0, 4, 8, 20, 24, 28, 36, 40, 44};
    for (size_t k = 0; k < sizeof(v32) / sizeof(v32[0]); ++k) {
        uint32_t v;
        memcpy(&v, native + v32[k], 4);
        qt_put32(out + v32[k], v);
    }
    static const uint32_t v16[] = {12, 14, 16, 18, 32, 34, 48, 82, 84};
    for (size_t k = 0; k < sizeof(v16) / sizeof(v16[0]); ++k) {
        uint16_t v;
        memcpy(&v, native + v16[k], 2);
        qt_put16(out + v16[k], v);
    }
}

static void grey_image(struct qt_image *img)
{
    for (int y = 0; y < img->height; ++y) {
        uint8_t *p = img->argb + (size_t)y * (size_t)img->row_bytes;
        for (int x = 0; x < img->width; ++x, p += 4) {
            uint8_t l = (uint8_t)((p[1] * 30 + p[2] * 59 + p[3] * 11) / 100);
            p[1] = p[2] = p[3] = l;
        }
    }
}

static int emit_compressed(struct rewrite *rw)
{
    struct qt_image *img = &rw->image;
    if (rw->depth == 34 || rw->depth == 36 || rw->depth == 40) grey_image(img);
    int depth = rw->depth == 34 || rw->depth == 36 || rw->depth == 40 || !rw->depth ? 32 : rw->depth;
    uint32_t type = rw->type ? rw->type : QT_FOURCC('r', 'a', 'w', ' ');
    uint32_t desc = s32_handle_new(0, 0);
    uint8_t *bytes = NULL;
    uint32_t size = 0;
    int sync = 1;
    int32_t err = qt_encode_image(type, img, depth, rw->quality, 0, NULL, 1, &bytes, &size, desc, &sync, 0);
    if (err) {
        s32_handle_dispose(desc);
        rw->err = err;
        return 0;
    }
    uint32_t id = s32_handle_size(desc);
    uint8_t *be = malloc(id);
    be_desc(qt_handle_data(desc), id, be);
    s32_handle_dispose(desc);
    uint32_t length = 2 + 36 + 4 + 8 + 2 + 8 + 4 + 4 + rw->mask_size + id + size;
    if (rw->n & 1) rw_put(rw, "", 1);
    rw_put16(rw, 0x8200);
    rw_put32(rw, length);
    rw_put16(rw, 0);
    int w = img->width, h = img->height;
    int32_t a = (int32_t)llround((double)(rw->dr[3] - rw->dr[1]) / w * 65536.0);
    int32_t d = (int32_t)llround((double)(rw->dr[2] - rw->dr[0]) / h * 65536.0);
    uint32_t matrix[9] = {(uint32_t)a, 0, 0, 0, (uint32_t)d, 0, (uint32_t)(rw->dr[1] * 65536), (uint32_t)(rw->dr[0] * 65536),
                          0x40000000};
    for (int k = 0; k < 9; ++k) rw_put32(rw, matrix[k]);
    rw_put32(rw, 0);
    for (int k = 0; k < 4; ++k) rw_put16(rw, 0);
    rw_put16(rw, (uint32_t)rw->mode);
    rw_put16(rw, 0);
    rw_put16(rw, 0);
    rw_put16(rw, (uint32_t)h);
    rw_put16(rw, (uint32_t)w);
    rw_put32(rw, 0);
    rw_put32(rw, rw->mask_size);
    if (rw->mask_size) rw_put(rw, rw->mask, rw->mask_size);
    rw_put(rw, be, id);
    rw_put(rw, bytes, size);
    free(be);
    free(bytes);
    return 1;
}

static void rewrite_flush(struct player *pl, uint32_t op, size_t start, size_t end)
{
    struct rewrite *rw = pl->rw;
    int bits = op == 0x0090 || op == 0x0091 || op == 0x0098 || op == 0x0099 || op == 0x009a || op == 0x009b ||
               (op == 0x8200 && rw->again);
    if (bits && rw->captured && emit_compressed(rw)) {
        qt_image_free(&rw->image);
        rw->captured = 0;
        return;
    }
    if (rw->captured) {
        qt_image_free(&rw->image);
        rw->captured = 0;
    }
    if (pl->v2 && (rw->n & 1)) rw_put(rw, "", 1);
    rw_put(rw, pl->r.p + start, end - start);
}

static int32_t compress_picture_bytes(const uint8_t *p, size_t n, uint32_t type, uint32_t quality, int depth, int again,
                                      uint8_t **out, size_t *out_size)
{
    struct player pl;
    if (!player_open(&pl, p, n, 0)) return paramErr;
    if (!pl.v2) {
        *out = malloc(n);
        memcpy(*out, p, n);
        *out_size = n;
        return noErr;
    }
    struct pinfo info;
    memset(&info, 0, sizeof(info));
    struct rewrite rw;
    memset(&rw, 0, sizeof(rw));
    rw.type = type;
    rw.quality = quality;
    rw.depth = depth;
    rw.again = again;
    pl.info = &info;
    pl.rw = &rw;
    rw_put(&rw, p, pl.r.at);
    play_ops(&pl);
    free(info.colors);
    free(rw.mask);
    if (rw.captured) qt_image_free(&rw.image);
    if (pl.r.bad || rw.err) {
        free(rw.out);
        return rw.err ? rw.err : paramErr;
    }
    if (rw.n & 1) rw_put(&rw, "", 1);
    rw_put16(&rw, 0x00ff);
    qt_put16(rw.out, (uint16_t)(rw.n > 0xffff ? 0xffff : rw.n));
    *out = rw.out;
    *out_size = rw.n;
    return noErr;
}

static int32_t compress_into(uint32_t src, uint32_t dst, uint32_t type, uint32_t quality, int depth, int again)
{
    if (!src || !gr32(src) || !dst) return paramErr;
    uint8_t *out = NULL;
    size_t size = 0;
    int32_t err = compress_picture_bytes(qt_handle_data(src), s32_handle_size(src), type, quality, depth, again, &out,
                                         &size);
    if (!err) err = qt_handle_set(dst, out, (uint32_t)size);
    free(out);
    return err;
}

BRIDGE(b_CompressPicture) { R32(c, (uint32_t)compress_into(A(c, 0), A(c, 1), A(c, 3), A(c, 2), 0, 0)); }

static uint32_t codec_type(uint32_t type, uint32_t codec)
{
    if (type || !codec) return type;
    uint32_t cd = gcalloc(1, 20);
    uint32_t args[5] = {codec, cd, 0, 0, 0};
    qt_toolbox("_GetComponentInfo", args, 5);
    type = gr32(cd + 4);
    gfree(cd);
    return type;
}

static int32_t picture_progress(uint32_t record, int16_t message, int32_t percent)
{
    if (!record || !gr32(record)) return noErr;
    uint32_t args[3] = {(uint32_t)(int32_t)message, (uint32_t)percent, gr32(record + 4)};
    return (int16_t)cpu_call(gr32(record), args, 3);
}

BRIDGE(b_FCompressPicture)
{
    uint32_t progress = A(c, 7);
    if (picture_progress(progress, 0, 0)) {
        R32(c, (uint32_t)-8967);
        return;
    }
    int32_t err = compress_into(A(c, 0), A(c, 1), codec_type(A(c, 8), A(c, 9)), A(c, 4), (int16_t)A(c, 2), (uint8_t)A(c, 6));
    picture_progress(progress, 1, 0x10000);
    picture_progress(progress, 2, 0x10000);
    R32(c, (uint32_t)err);
}

static uint8_t *read_picture_file(int16_t refnum, size_t *size)
{
    int fd = s32_fork_fd(refnum);
    if (fd < 0) return NULL;
    off_t end = lseek(fd, 0, SEEK_END);
    if (end <= picHeaderSize + 10) return NULL;
    size_t n = (size_t)end - picHeaderSize;
    uint8_t *p = malloc(n);
    if (pread(fd, p, n, picHeaderSize) != (ssize_t)n) {
        free(p);
        return NULL;
    }
    *size = n;
    return p;
}

static int32_t write_picture_file(int16_t refnum, const uint8_t *p, size_t n)
{
    int fd = s32_fork_fd(refnum);
    if (fd < 0) return paramErr;
    uint8_t header[picHeaderSize];
    memset(header, 0, sizeof(header));
    if (pwrite(fd, header, sizeof(header), 0) != (ssize_t)sizeof(header) ||
        pwrite(fd, p, n, picHeaderSize) != (ssize_t)n || ftruncate(fd, (off_t)(picHeaderSize + n)))
        return ioErr;
    return noErr;
}

static int32_t compress_file(int16_t from, int16_t to, uint32_t type, uint32_t quality, int depth, int again)
{
    size_t n;
    uint8_t *p = read_picture_file(from, &n);
    if (!p) return paramErr;
    uint8_t *out = NULL;
    size_t size = 0;
    int32_t err = compress_picture_bytes(p, n, type, quality, depth, again, &out, &size);
    free(p);
    if (!err) err = write_picture_file(to, out, size);
    free(out);
    return err;
}

BRIDGE(b_CompressPictureFile)
{
    R32(c, (uint32_t)compress_file((int16_t)A(c, 0), (int16_t)A(c, 1), A(c, 3), A(c, 2), 0, 0));
}

BRIDGE(b_FCompressPictureFile)
{
    uint32_t progress = A(c, 7);
    if (picture_progress(progress, 0, 0)) {
        R32(c, (uint32_t)-8967);
        return;
    }
    int32_t err = compress_file((int16_t)A(c, 0), (int16_t)A(c, 1), codec_type(A(c, 8), A(c, 9)), A(c, 4),
                                (int16_t)A(c, 2), (uint8_t)A(c, 6));
    picture_progress(progress, 1, 0x10000);
    picture_progress(progress, 2, 0x10000);
    R32(c, (uint32_t)err);
}

static void draw_bytes(const uint8_t *p, size_t n, uint32_t frame)
{
    int16_t dr[4];
    if (frame) {
        for (int k = 0; k < 4; ++k) dr[k] = (int16_t)gr16(frame + 2 * (uint32_t)k);
    } else {
        for (int k = 0; k < 4; ++k) dr[k] = n >= 10 ? (int16_t)qt_be16(p + 2 + 2 * k) : 0;
    }
    qt_play_picture(p, n, dr);
}

BRIDGE(b_DrawPictureFile)
{
    size_t n;
    uint8_t *p = read_picture_file((int16_t)A(c, 0), &n);
    if (!p) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    draw_bytes(p, n, A(c, 1));
    free(p);
    R32(c, noErr);
}

static void draw_trimmed(const uint8_t *p, size_t n, uint32_t frame, uint32_t mask)
{
    uint32_t saved = 0, clip = 0;
    if (mask) {
        saved = qt_toolbox("_NewRgn", NULL, 0);
        clip = qt_toolbox("_NewRgn", NULL, 0);
        qt_toolbox("_GetClip", &saved, 1);
        uint32_t sect[3] = {saved, mask, clip};
        qt_toolbox("_SectRgn", sect, 3);
        qt_toolbox("_SetClip", &clip, 1);
    }
    draw_bytes(p, n, frame);
    if (mask) {
        qt_toolbox("_SetClip", &saved, 1);
        qt_toolbox("_DisposeRgn", &saved, 1);
        qt_toolbox("_DisposeRgn", &clip, 1);
    }
}

BRIDGE(b_DrawTrimmedPicture)
{
    uint32_t pic = A(c, 0);
    if (!pic || !gr32(pic)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    size_t n = s32_handle_size(pic);
    uint8_t *copy = malloc(n);
    memcpy(copy, qt_handle_data(pic), n);
    draw_trimmed(copy, n, A(c, 1), A(c, 2));
    free(copy);
    R32(c, noErr);
}

BRIDGE(b_DrawTrimmedPictureFile)
{
    size_t n;
    uint8_t *p = read_picture_file((int16_t)A(c, 0), &n);
    if (!p) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    draw_trimmed(p, n, A(c, 1), A(c, 2));
    free(p);
    R32(c, noErr);
}

BRIDGE(b_GetPictureFileHeader)
{
    size_t n;
    uint8_t *p = read_picture_file((int16_t)A(c, 0), &n);
    if (!p) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    int16_t frame[4];
    for (int k = 0; k < 4; ++k) frame[k] = (int16_t)qt_be16(p + 2 + 2 * k);
    int32_t hres = 72 << 16, vres = 72 << 16;
    int16_t source[4];
    memcpy(source, frame, sizeof(source));
    if (n >= 40 && qt_be16(p + 10) == 0x0011 && qt_be16(p + 14) == 0x0c00) {
        if (qt_be16(p + 16) == 0xfffe) {
            hres = (int32_t)qt_be32(p + 20);
            vres = (int32_t)qt_be32(p + 24);
            for (int k = 0; k < 4; ++k) source[k] = (int16_t)qt_be16(p + 28 + 2 * k);
        }
    }
    free(p);
    if (A(c, 1))
        for (int k = 0; k < 4; ++k) gw16(A(c, 1) + 2 * (uint32_t)k, (uint16_t)frame[k]);
    uint32_t h = A(c, 2);
    if (h) {
        for (int k = 0; k < 4; ++k) gw16(h + 2 * (uint32_t)k, (uint16_t)source[k]);
        gw32(h + 8, (uint32_t)hres);
        gw32(h + 12, (uint32_t)vres);
        gw16(h + 16, (uint16_t)-2);
        gw16(h + 18, 0);
        gw32(h + 20, 0);
    }
    R32(c, noErr);
}

static int32_t thumbnail_from_image(const struct qt_image *src, int depth, uint32_t thumb)
{
    if (!thumb) return paramErr;
    int largest = src->width > src->height ? src->width : src->height;
    double scale = largest > 80 ? 80.0 / largest : 1;
    int w = (int)lround(src->width * scale), h = (int)lround(src->height * scale);
    if (!w || !h) return paramErr;
    struct qt_image t;
    if (!qt_image_alloc(&t, w, h)) return memFullErr;
    struct qt_pixels from, to;
    qt_image_view(src, &from);
    qt_image_view(&t, &to);
    qt_copy_pixels(&from, from.bounds, &to, to.bounds, 0, 0);
    if (depth == 34 || depth == 36 || depth == 40) grey_image(&t);
    uint32_t pic = qt_picture_from_image(&t);
    qt_image_free(&t);
    int32_t err = qt_handle_set(thumb, qt_handle_data(pic), s32_handle_size(pic));
    s32_handle_dispose(pic);
    return err;
}

static int32_t thumbnail_from_bytes(const uint8_t *p, size_t n, int depth, uint32_t thumb)
{
    struct qt_image img;
    int32_t err = qt_picture_decode(p, n, &img);
    if (err) return err;
    err = thumbnail_from_image(&img, depth, thumb);
    qt_image_free(&img);
    return err;
}

BRIDGE(b_MakeThumbnailFromPicture)
{
    uint32_t pic = A(c, 0);
    if (!pic || !gr32(pic)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    R32(c, (uint32_t)thumbnail_from_bytes(qt_handle_data(pic), s32_handle_size(pic), (int16_t)A(c, 1), A(c, 2)));
}

BRIDGE(b_MakeThumbnailFromPictureFile)
{
    size_t n;
    uint8_t *p = read_picture_file((int16_t)A(c, 0), &n);
    if (!p) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    int32_t err = thumbnail_from_bytes(p, n, (int16_t)A(c, 1), A(c, 2));
    free(p);
    R32(c, (uint32_t)err);
}

BRIDGE(b_MakeThumbnailFromPixMap)
{
    struct qt_pixels src;
    if (!qt_pixmap_pixels(A(c, 0), &src)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    int16_t r[4];
    if (A(c, 1)) {
        for (int k = 0; k < 4; ++k) r[k] = (int16_t)gr16(A(c, 1) + 2 * (uint32_t)k);
    } else {
        memcpy(r, src.bounds, sizeof(r));
    }
    struct qt_image img;
    int w = r[3] - r[1], h = r[2] - r[0];
    if (w <= 0 || h <= 0 || !qt_image_alloc(&img, w, h)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    struct qt_pixels to;
    qt_image_view(&img, &to);
    qt_copy_pixels(&src, r, &to, to.bounds, 0, 0);
    int32_t err = thumbnail_from_image(&img, (int16_t)A(c, 2), A(c, 3));
    qt_image_free(&img);
    R32(c, (uint32_t)err);
}

static uint32_t res_call(const char *name, const uint32_t *args, unsigned n) { return qt_toolbox(name, args, n); }

static int32_t res_error(void) { return (int16_t)qt_toolbox("_ResError", NULL, 0); }

BRIDGE(b_AddFilePreview)
{
    int16_t file = (int16_t)A(c, 0);
    uint32_t type = A(c, 1), data = A(c, 2);
    int16_t saved = (int16_t)qt_toolbox("_CurResFile", NULL, 0);
    uint32_t use[1] = {(uint32_t)(int32_t)file};
    res_call("_UseResFile", use, 1);
    int32_t err = res_error();
    if (err) {
        R32(c, (uint32_t)err);
        return;
    }
    uint32_t get[2] = {QT_FOURCC('p', 'n', 'o', 't'), 0};
    uint32_t old = res_call("_Get1Resource", get, 2);
    if (old && gr32(old) && s32_handle_size(old) >= 12) {
        uint8_t *pn = qt_handle_data(old);
        uint32_t old_type = qt_be32(pn + 6);
        int16_t old_id = (int16_t)qt_be16(pn + 10), version = (int16_t)qt_be16(pn + 4);
        if (!(version & 1)) {
            uint32_t g[2] = {old_type, (uint32_t)(int32_t)old_id};
            uint32_t previous = res_call("_Get1Resource", g, 2);
            if (previous) res_call("_RemoveResource", &previous, 1);
        }
        res_call("_RemoveResource", &old, 1);
    }
    if (type && data) {
        int16_t id = 256;
        for (;; ++id) {
            uint32_t g[2] = {type, (uint32_t)(int32_t)id};
            if (!res_call("_Get1Resource", g, 2)) break;
        }
        uint32_t copy = qt_handle_from(qt_handle_data(data), s32_handle_size(data));
        uint32_t name = gcalloc(1, 4);
        uint32_t add[4] = {copy, type, (uint32_t)(int32_t)id, name};
        res_call("_AddResource", add, 4);
        err = res_error();
        if (!err) {
            uint8_t pnot[12];
            qt_put32(pnot, qt_mac_time());
            qt_put16(pnot + 4, 0);
            qt_put32(pnot + 6, type);
            qt_put16(pnot + 10, (uint16_t)id);
            uint32_t ph = qt_handle_from(pnot, 12);
            uint32_t addp[4] = {ph, QT_FOURCC('p', 'n', 'o', 't'), 0, name};
            res_call("_AddResource", addp, 4);
            err = res_error();
        }
        gfree(name);
    }
    res_call("_UpdateResFile", use, 1);
    if (!err) err = res_error();
    uint32_t back[1] = {(uint32_t)(int32_t)saved};
    res_call("_UseResFile", back, 1);
    R32(c, (uint32_t)err);
}

BRIDGE(b_MakeFilePreview)
{
    int16_t file = (int16_t)A(c, 0);
    const char *path = s32_resource_map_path(file);
    if (!path) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint32_t thumb = s32_handle_new(0, 0);
    int32_t err = paramErr;
    if (qt_path_is_movie(path)) {
        uint32_t movie = 0;
        if (!qt_movie_from_file(path, 0, NULL, 0, 0, &movie)) {
            struct qt_movie *m = qt_movie_of(movie);
            uint32_t pic = m ? qt_toolbox("_GetMoviePosterPict", &movie, 1) : 0;
            if (pic) {
                err = thumbnail_from_bytes(qt_handle_data(pic), s32_handle_size(pic), 0, thumb);
                s32_handle_dispose(pic);
            }
            if (m) qt_movie_dispose(m);
        }
    } else {
        FILE *f = fopen(path, "rb");
        if (f) {
            fseek(f, 0, SEEK_END);
            long n = ftell(f);
            if (n > picHeaderSize + 10) {
                uint8_t *p = malloc((size_t)n - picHeaderSize);
                fseek(f, picHeaderSize, SEEK_SET);
                if (fread(p, 1, (size_t)n - picHeaderSize, f) == (size_t)n - picHeaderSize && qt_is_picture(p, (size_t)n - picHeaderSize))
                    err = thumbnail_from_bytes(p, (size_t)n - picHeaderSize, 0, thumb);
                free(p);
            }
            fclose(f);
        }
    }
    if (!err) {
        uint32_t args[3] = {(uint32_t)(int32_t)file, QT_FOURCC('P', 'I', 'C', 'T'), thumb};
        err = (int16_t)qt_toolbox("_AddFilePreview", args, 3);
    }
    s32_handle_dispose(thumb);
    R32(c, (uint32_t)err);
}

enum { returnColorTable = 1, returnPalette = 2, recordComments = 4, recordFontInfo = 8, suppressBlackAndWhite = 16,
       medianMethod = 2 };

struct pinfo_id {
    int verb, colors, method;
    struct pinfo info;
};

static void info_header(struct pinfo *in, const uint8_t *p, size_t n)
{
    in->hres = in->vres = 72 << 16;
    for (int k = 0; k < 4; ++k) in->source[k] = n >= 10 ? (int16_t)qt_be16(p + 2 + 2 * k) : 0;
    if (n >= 40 && qt_be16(p + 10) == 0x0011 && qt_be16(p + 14) == 0x0c00 && qt_be16(p + 16) == 0xfffe) {
        in->hres = (int32_t)qt_be32(p + 20);
        in->vres = (int32_t)qt_be32(p + 24);
        for (int k = 0; k < 4; ++k) in->source[k] = (int16_t)qt_be16(p + 28 + 2 * k);
    }
    in->have_source = 1;
}

static int scan_picture(struct pinfo *in, uint32_t pic)
{
    if (!pic || !gr32(pic)) return paramErr;
    const uint8_t *p = qt_handle_data(pic);
    size_t n = s32_handle_size(pic);
    struct player pl;
    if (!player_open(&pl, p, n, 0)) return paramErr;
    if (!in->have_source) info_header(in, p, n);
    pl.info = in;
    play_ops(&pl);
    if (!in->depth) in->depth = 1;
    return noErr;
}

static int compare_popular(const void *a, const void *b)
{
    const struct color_count *x = a, *y = b;
    if (x->count != y->count) return x->count > y->count ? -1 : 1;
    return x->rgb < y->rgb ? -1 : x->rgb > y->rgb;
}

static uint32_t luminance(uint64_t rgb)
{
    return (uint32_t)(((rgb >> 32) & 0xffff) * 30 + ((rgb >> 16) & 0xffff) * 59 + (rgb & 0xffff) * 11);
}

static int compare_light(const void *a, const void *b)
{
    uint32_t x = luminance(((const struct color_count *)a)->rgb), y = luminance(((const struct color_count *)b)->rgb);
    return x < y ? -1 : x > y;
}

static void fill_info(struct pinfo *in, uint32_t out, int verb, int colors, int method)
{
    memset(g2h(out), 0, 104);
    int unique = 0;
    struct color_count *pick = malloc(sizeof(*pick) * (size_t)(in->ncolors ? in->ncolors : 1));
    for (int k = 0; k < in->ncolors; ++k) {
        uint64_t rgb = in->colors[k].rgb;
        if ((verb & suppressBlackAndWhite) && (rgb == 0 || rgb == 0xffffffffffffull)) continue;
        pick[unique++] = in->colors[k];
    }
    gw32(out + 2, (uint32_t)in->ncolors);
    gw32(out + 14, (uint32_t)in->hres);
    gw32(out + 18, (uint32_t)in->vres);
    gw16(out + 22, (uint16_t)(in->depth ? in->depth : 1));
    qd_write_rect(out + 24, in->source);
    for (int k = 0; k < INFO_COUNTS; ++k) gw32(out + 32 + 4 * (uint32_t)k, in->counts[k]);
    int count = colors < unique ? colors : unique;
    if (count < 0) count = 0;
    if (method == medianMethod) qsort(pick, (size_t)unique, sizeof(*pick), compare_light);
    else qsort(pick, (size_t)unique, sizeof(*pick), compare_popular);
    if (verb & (returnColorTable | returnPalette)) {
        uint32_t table = s32_handle_new(8 + 8 * (uint32_t)count, 1);
        uint32_t t = gr32(table);
        gw32(t, qd_new_seed());
        gw16(t + 6, (uint16_t)(count - 1));
        for (int k = 0; k < count; ++k) {
            int from = method == medianMethod && count > 1 ? (int)((int64_t)k * (unique - 1) / (count - 1)) : k;
            uint64_t rgb = pick[from].rgb;
            uint32_t e = t + 8 + 8 * (uint32_t)k;
            gw16(e, (uint16_t)k);
            gw16(e + 2, (uint16_t)(rgb >> 32));
            gw16(e + 4, (uint16_t)(rgb >> 16));
            gw16(e + 6, (uint16_t)rgb);
        }
        if (verb & returnColorTable) gw32(out + 10, table);
        if (verb & returnPalette) {
            uint32_t make = bridge_lookup("_CTab2Palette"), newp = bridge_lookup("_NewPalette");
            uint32_t args[4] = {0, 0, 0, 0};
            uint32_t pal = newp ? (uint32_t)cpu_call(newp, args, 4) : 0;
            uint32_t cargs[4] = {table, pal, 0, 0};
            if (pal && make) cpu_call(make, cargs, 4);
            gw32(out + 6, pal);
            if (!(verb & returnColorTable)) s32_handle_dispose(table);
        }
    }
    free(pick);
    if (verb & recordComments) {
        uint32_t h = s32_handle_new(4 * (uint32_t)in->ncomments, 1);
        for (int k = 0; k < in->ncomments; ++k) {
            gw16(gr32(h) + 4 * (uint32_t)k, (uint16_t)in->comment_count[k]);
            gw16(gr32(h) + 4 * (uint32_t)k + 2, (uint16_t)in->comment_kind[k]);
        }
        gw32(out + 76, (uint32_t)in->ncomments);
        gw32(out + 80, h);
    }
    if (verb & recordFontInfo) {
        uint32_t fonts = s32_handle_new(26 * (uint32_t)in->nfonts, 1), names = s32_handle_new(0, 1);
        uint32_t offset = 0;
        for (int k = 0; k < in->nfonts; ++k) {
            uint32_t f = gr32(fonts) + 26 * (uint32_t)k;
            gw16(f, (uint16_t)in->fonts[k].id);
            gw16(f + 2, (uint16_t)in->fonts[k].id);
            for (int j = 0; j < 4; ++j) gw32(f + 4 + 4 * (uint32_t)j, in->fonts[k].sizes[j]);
            gw16(f + 20, (uint16_t)in->fonts[k].style);
            gw32(f + 22, offset);
            uint8_t len = (uint8_t)strlen(in->fonts[k].name);
            s32_handle_resize(names, offset + 1 + len);
            gw8(gr32(names) + offset, len);
            memcpy(g2h(gr32(names) + offset + 1), in->fonts[k].name, len);
            offset += 1u + len;
        }
        gw32(out + 84, (uint32_t)in->nfonts);
        gw32(out + 88, fonts);
        gw32(out + 92, names);
    }
}

static void info_free(struct pinfo *in)
{
    free(in->colors);
    memset(in, 0, sizeof(*in));
}

static int custom_method(int method) { return method > 127; }

BRIDGE(b_GetPictInfo)
{
    if (!A(c, 1) || custom_method((int16_t)A(c, 4))) {
        R32(c, (uint32_t)(A(c, 1) ? pictInfoIDErr : paramErr));
        return;
    }
    struct pinfo in;
    memset(&in, 0, sizeof(in));
    int err = scan_picture(&in, A(c, 0));
    if (!err) fill_info(&in, A(c, 1), (int16_t)A(c, 2), (int16_t)A(c, 3), (int16_t)A(c, 4));
    info_free(&in);
    R32(c, (uint32_t)err);
}

static int scan_pixmap(struct pinfo *in, uint32_t pm)
{
    struct qt_pixels px;
    if (!qt_pixmap_pixels(pm, &px)) return paramErr;
    info_pixels(in, &px);
    ++in->counts[INFO_PIXMAP];
    if (!in->have_source) {
        memcpy(in->source, px.bounds, sizeof(in->source));
        in->hres = (int32_t)gr32(gr32(pm) + 22);
        in->vres = (int32_t)gr32(gr32(pm) + 26);
        in->have_source = 1;
    }
    return noErr;
}

BRIDGE(b_GetPixMapInfo)
{
    if (!A(c, 1) || custom_method((int16_t)A(c, 4))) {
        R32(c, (uint32_t)(A(c, 1) ? pictInfoIDErr : paramErr));
        return;
    }
    struct pinfo in;
    memset(&in, 0, sizeof(in));
    int err = scan_pixmap(&in, A(c, 0));
    if (!err) fill_info(&in, A(c, 1), (int16_t)A(c, 2), (int16_t)A(c, 3), (int16_t)A(c, 4));
    info_free(&in);
    R32(c, (uint32_t)err);
}

BRIDGE(b_NewPictInfo)
{
    if (!A(c, 0) || custom_method((int16_t)A(c, 3))) {
        R32(c, (uint32_t)(A(c, 0) ? pictInfoIDErr : paramErr));
        return;
    }
    struct pinfo_id *id = calloc(1, sizeof(*id));
    id->verb = (int16_t)A(c, 1);
    id->colors = (int16_t)A(c, 2);
    id->method = (int16_t)A(c, 3);
    gw32(A(c, 0), handle_for_opaque(id));
    R32(c, noErr);
}

static struct pinfo_id *pinfo_of(uint32_t ref) { return ref && handle_is(ref) ? handle_host(ref) : NULL; }

BRIDGE(b_RecordPictInfo)
{
    struct pinfo_id *id = pinfo_of(A(c, 0));
    R32(c, (uint32_t)(id ? scan_picture(&id->info, A(c, 1)) : pictInfoIDErr));
}

BRIDGE(b_RecordPixMapInfo)
{
    struct pinfo_id *id = pinfo_of(A(c, 0));
    R32(c, (uint32_t)(id ? scan_pixmap(&id->info, A(c, 1)) : pictInfoIDErr));
}

BRIDGE(b_RetrievePictInfo)
{
    struct pinfo_id *id = pinfo_of(A(c, 0));
    if (!id || !A(c, 1)) {
        R32(c, (uint32_t)(id ? paramErr : pictInfoIDErr));
        return;
    }
    if (!id->info.depth) id->info.depth = 1;
    fill_info(&id->info, A(c, 1), id->verb, (int16_t)A(c, 2), id->method);
    R32(c, noErr);
}

BRIDGE(b_DisposePictInfo)
{
    struct pinfo_id *id = pinfo_of(A(c, 0));
    if (!id) {
        R32(c, (uint32_t)pictInfoIDErr);
        return;
    }
    handle_drop(A(c, 0));
    info_free(&id->info);
    free(id);
    R32(c, noErr);
}

static const struct bridge_def defs[] = {
    BFN("_GetMoviePict", b_GetMoviePict),
    BFN("_GetMoviePosterPict", b_GetMoviePosterPict),
    BFN("_GetTrackPict", b_GetTrackPict),
    BFN("_KillPicture", b_KillPicture),
    BFN("_DrawPicture", b_DrawPicture),
    BFN("_GetPictInfo", b_GetPictInfo),
    BFN("_GetPixMapInfo", b_GetPixMapInfo),
    BFN("_NewPictInfo", b_NewPictInfo),
    BFN("_RecordPictInfo", b_RecordPictInfo),
    BFN("_RecordPixMapInfo", b_RecordPixMapInfo),
    BFN("_RetrievePictInfo", b_RetrievePictInfo),
    BFN("_DisposePictInfo", b_DisposePictInfo),
    BFN("_StdGetPic", b_StdGetPic),
    BFN("_CompressPicture", b_CompressPicture),
    BFN("_FCompressPicture", b_FCompressPicture),
    BFN("_CompressPictureFile", b_CompressPictureFile),
    BFN("_FCompressPictureFile", b_FCompressPictureFile),
    BFN("_DrawPictureFile", b_DrawPictureFile),
    BFN("_DrawTrimmedPicture", b_DrawTrimmedPicture),
    BFN("_DrawTrimmedPictureFile", b_DrawTrimmedPictureFile),
    BFN("_GetPictureFileHeader", b_GetPictureFileHeader),
    BFN("_MakeThumbnailFromPicture", b_MakeThumbnailFromPicture),
    BFN("_MakeThumbnailFromPictureFile", b_MakeThumbnailFromPictureFile),
    BFN("_MakeThumbnailFromPixMap", b_MakeThumbnailFromPixMap),
    BFN("_AddFilePreview", b_AddFilePreview),
    BFN("_MakeFilePreview", b_MakeFilePreview),
    BFN("_StdOpcode", b_StdOpcode),
};

void qt_pict_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
