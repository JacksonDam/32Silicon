#define GL_DO_NOT_WARN_IF_MULTI_GL_VERSION_HEADERS_INCLUDED
#include "fixed.h"
#include "transfer.h"

#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "api.h"

/* Pixel transfer: scale and bias, pixel maps, color tables, convolution, the color matrix, histogram and minmax. */

#define CTX                                                                                                            \
    struct mgl_ctx *ctx = mgl_current;                                                                                 \
    if (!ctx || !ctx->ffp) return
#define OUTSIDE                                                                                                        \
    CTX;                                                                                                               \
    if (ctx->ffp->imm.active) {                                                                                        \
        mgl_error(ctx, GL_INVALID_OPERATION);                                                                          \
        return;                                                                                                        \
    }
#define FAIL(e)                                                                                                        \
    do {                                                                                                               \
        mgl_error(ctx, e);                                                                                             \
        return;                                                                                                        \
    } while (0)

enum { MAX_TABLE = 16384, MAX_HISTOGRAM = 65536, MAX_FILTER = 11, MAX_MAP = 256 };

struct table {
    GLenum base;
    int width;
    mgl_pixel *v;
    GLfloat scale[4], bias[4];
};

struct filter {
    GLenum internal, border;
    int w, h;
    mgl_pixel *v, *column;
    GLfloat color[4], scale[4], bias[4];
};

struct mgl_imaging {
    struct {
        int size;
        GLfloat v[MAX_MAP];
    } map[10];
    struct table table[4];
    struct filter filter[3];
    struct {
        GLenum internal;
        int width, sink;
        GLuint (*v)[4];
    } histogram[2];
    GLenum minmax;
    int minmax_sink;
    double low[4], high[4];
};

static double unit(double v) { return v >= 0 ? v <= 1 ? v : 1 : 0; }

static struct mgl_imaging *imaging(struct mgl_ctx *ctx)
{
    struct mgl_ffp *f = ctx->ffp;
    if (f->imaging) return f->imaging;
    struct mgl_imaging *m = f->imaging = calloc(1, sizeof(*m));
    for (int k = 0; k < 10; ++k) m->map[k].size = 1;
    for (int k = 0; k < 4; ++k) {
        m->table[k].base = GL_RGBA;
        for (int c = 0; c < 4; ++c) m->table[k].scale[c] = 1;
    }
    for (int k = 0; k < 3; ++k) {
        m->filter[k].internal = GL_RGBA;
        m->filter[k].border = GL_REDUCE;
        for (int c = 0; c < 4; ++c) m->filter[k].scale[c] = 1;
    }
    m->histogram[0].internal = m->histogram[1].internal = m->minmax = GL_RGBA;
    for (int c = 0; c < 4; ++c) m->low[c] = 1;
    return m;
}

void mgl_imaging_release(struct mgl_ctx *ctx)
{
    struct mgl_imaging *m = ctx->ffp->imaging;
    if (!m) return;
    for (int k = 0; k < 4; ++k) free(m->table[k].v);
    for (int k = 0; k < 3; ++k) {
        free(m->filter[k].v);
        free(m->filter[k].column);
    }
    free(m->histogram[0].v);
    free(m);
    ctx->ffp->imaging = NULL;
}

/* pixel store modes */

static int swapped(GLenum type)
{
    switch (type) {
    case GL_UNSIGNED_BYTE: case GL_BYTE: case GL_BITMAP: case GL_UNSIGNED_BYTE_3_3_2: case GL_UNSIGNED_BYTE_2_3_3_REV: return 1;
    case GL_UNSIGNED_SHORT: case GL_SHORT: case GL_HALF_FLOAT_ARB: case GL_UNSIGNED_SHORT_5_6_5: case GL_UNSIGNED_SHORT_5_6_5_REV:
    case GL_UNSIGNED_SHORT_4_4_4_4: case GL_UNSIGNED_SHORT_4_4_4_4_REV: case GL_UNSIGNED_SHORT_5_5_5_1: case GL_UNSIGNED_SHORT_1_5_5_5_REV:
        return 2;
    default: return 4;
    }
}

static void swap_units(GLenum type, uint8_t *p, size_t bytes)
{
    int n = swapped(type);
    for (size_t k = 0; n > 1 && k + (size_t)n <= bytes; k += (size_t)n)
        for (int i = 0; i < n / 2; ++i) {
            uint8_t t = p[k + (size_t)i];
            p[k + (size_t)i] = p[k + (size_t)(n - 1 - i)];
            p[k + (size_t)(n - 1 - i)] = t;
        }
}

static size_t aligned(size_t bytes, GLint alignment)
{
    size_t a = (size_t)(alignment > 0 ? alignment : 1);
    return (bytes + a - 1) / a * a;
}

static int known(GLenum type)
{
    switch (type) {
    case GL_UNSIGNED_INT: case GL_INT: case GL_FLOAT: case GL_UNSIGNED_INT_8_8_8_8: case GL_UNSIGNED_INT_8_8_8_8_REV: case GL_UNSIGNED_INT_10_10_10_2:
    case GL_UNSIGNED_INT_2_10_10_10_REV: case GL_UNSIGNED_INT_10F_11F_11F_REV_EXT: case GL_UNSIGNED_INT_5_9_9_9_REV_EXT:
        return 1;
    default: return swapped(type) < 4;
    }
}

static int bit_of(struct mgl_ctx *ctx, const uint8_t *row, int x)
{
    x += ctx->unpack_skip_pixels;
    return row[x / 8] >> (ctx->unpack_lsb ? x % 8 : 7 - x % 8) & 1;
}

static mgl_pixel *unpack_image(struct mgl_ctx *ctx, GLsizei w, GLsizei h, GLsizei d, GLenum format, GLenum type, const GLvoid *pixels)
{
    const uint8_t *in = mgl_unpack_source(ctx, pixels);
    if (!in || w <= 0 || h <= 0 || d <= 0 || !known(type)) return NULL;
    int bits = type == GL_BITMAP, length = ctx->unpack_row_length > 0 ? ctx->unpack_row_length : w;
    int rows = d > 1 && ctx->unpack_image_height > 0 ? ctx->unpack_image_height : h;
    if (format == GL_COLOR_INDEX || format == GL_STENCIL_INDEX) format = GL_RED_INTEGER_EXT;
    size_t size = bits ? 0 : (size_t)mgl_pixel_size(format, type), row = aligned(bits ? ((size_t)length + 7) / 8 : (size_t)length * size, ctx->unpack_alignment);
    in += (size_t)ctx->unpack_skip_rows * row + (size_t)ctx->unpack_skip_pixels * size + (d > 1 ? (size_t)ctx->unpack_skip_images * row * (size_t)rows : 0);
    mgl_pixel *v = malloc(sizeof(*v) * (size_t)w * (size_t)h * (size_t)d);
    uint8_t *copy = malloc((size_t)w * size + 1);
    int ok = 1;
    for (int z = 0; z < d && ok; ++z)
        for (int y = 0; y < h && ok; ++y) {
            const uint8_t *from = in + ((size_t)z * (size_t)rows + (size_t)y) * row;
            mgl_pixel *to = v + ((size_t)z * (size_t)h + (size_t)y) * (size_t)w;
            if (bits) {
                for (int x = 0; x < w; ++x) to[x][0] = bit_of(ctx, from, x);
                continue;
            }
            if (ctx->unpack_swap) {
                memcpy(copy, from, (size_t)w * size);
                swap_units(type, copy, (size_t)w * size);
                from = copy;
            }
            ok = mgl_unpack_row(format, type, from, w, to);
        }
    free(copy);
    if (ok) return v;
    free(v);
    return NULL;
}

/* An image of w by h pixels at the place of one that was wide pixels wide. */
static int pack_image(struct mgl_ctx *ctx, GLenum format, GLenum type, const mgl_pixel *v, GLsizei w, GLsizei h, GLsizei wide, GLvoid *pixels)
{
    size_t size = (size_t)mgl_pixel_size(format, type), row = aligned((size_t)(ctx->pack_row_length > 0 ? ctx->pack_row_length : wide) * size, ctx->pack_alignment);
    size_t skip = (size_t)ctx->pack_skip_rows * row + (size_t)ctx->pack_skip_pixels * size;
    if (w <= 0 || h <= 0 || !size) return 0;
    uint8_t *out = mgl_pack_target(ctx, pixels, skip + (size_t)(h - 1) * row + (size_t)w * size);
    if (!out) return 0;
    out += skip;
    for (int y = 0; y < h; ++y, out += row) {
        if (!mgl_pack_row(format, type, v + (size_t)y * (size_t)w, w, out)) return 0;
        if (ctx->pack_swap) swap_units(type, out, (size_t)w * size);
    }
    return 1;
}

void mgl_swap_rows(struct mgl_ctx *ctx, GLsizei w, GLsizei h, GLenum format, GLenum type, GLvoid *pixels)
{
    size_t size = (size_t)mgl_pixel_size(format, type), row = aligned((size_t)(ctx->pack_row_length > 0 ? ctx->pack_row_length : w) * size, ctx->pack_alignment);
    size_t skip = (size_t)ctx->pack_skip_rows * row + (size_t)ctx->pack_skip_pixels * size;
    uint8_t *out = mgl_pack_target(ctx, pixels, skip + (size_t)(h - 1) * row + (size_t)w * size);
    for (int y = 0; out && y < h; ++y) swap_units(type, out + skip + (size_t)y * row, (size_t)w * size);
}

void mgl_unpack_plainly(struct mgl_ctx *ctx, struct mgl_store_modes *k)
{
    *k = (struct mgl_store_modes){ctx->unpack_buffer, ctx->unpack_alignment, ctx->unpack_row_length, ctx->unpack_image_height, ctx->unpack_skip_rows,
                                  ctx->unpack_skip_pixels, ctx->unpack_skip_images, ctx->unpack_swap, ctx->unpack_lsb, ctx->transfer_touched, NULL};
    ctx->unpack_buffer = NULL;
    ctx->unpack_alignment = 1;
    ctx->unpack_row_length = ctx->unpack_image_height = ctx->unpack_skip_rows = ctx->unpack_skip_pixels = ctx->unpack_skip_images = 0;
    ctx->unpack_swap = ctx->unpack_lsb = 0;
}

void mgl_unpack_restore(struct mgl_ctx *ctx, struct mgl_store_modes *k)
{
    ctx->unpack_buffer = k->buffer;
    ctx->unpack_alignment = k->alignment;
    ctx->unpack_row_length = k->row_length;
    ctx->unpack_image_height = k->image_height;
    ctx->unpack_skip_rows = k->skip_rows;
    ctx->unpack_skip_pixels = k->skip_pixels;
    ctx->unpack_skip_images = k->skip_images;
    ctx->unpack_swap = k->swap;
    ctx->unpack_lsb = k->lsb;
    ctx->transfer_touched = k->touched;
    free(k->data);
}

/* Reads the framebuffer without any pixel transfer. */
static mgl_pixel *read_frame(struct mgl_ctx *ctx, GLint x, GLint y, GLsizei w, GLsizei h, GLenum format)
{
    int n = format == GL_RGBA ? 4 : 1, touched = ctx->transfer_touched;
    struct mgl_buffer *buffer = ctx->pack_buffer;
    GLint alignment = ctx->pack_alignment, length = ctx->pack_row_length, rows = ctx->pack_skip_rows, skip = ctx->pack_skip_pixels;
    GLboolean swap = ctx->pack_swap;
    size_t count = (size_t)w * (size_t)h;
    uint8_t *raw = calloc(count, 4 * (size_t)n);
    mgl_pixel *v = malloc(sizeof(*v) * count);
    ctx->pack_buffer = NULL;
    ctx->pack_alignment = 1;
    ctx->pack_row_length = ctx->pack_skip_rows = ctx->pack_skip_pixels = 0;
    ctx->pack_swap = 0;
    ctx->transfer_touched = 0;
    int stencil = format == GL_STENCIL_INDEX;
    mgl_glReadPixels(x, y, w, h, format, stencil ? GL_UNSIGNED_BYTE : GL_FLOAT, raw);
    ctx->pack_buffer = buffer;
    ctx->pack_alignment = alignment;
    ctx->pack_row_length = length;
    ctx->pack_skip_rows = rows;
    ctx->pack_skip_pixels = skip;
    ctx->pack_swap = swap;
    ctx->transfer_touched = touched;
    mgl_unpack_row(stencil ? GL_RED_INTEGER_EXT : format, stencil ? GL_UNSIGNED_BYTE : GL_FLOAT, raw, (int)count, v);
    free(raw);
    return v;
}

/* the steps */

static int all_are(const GLfloat *v, GLfloat wanted) { return v[0] == wanted && v[1] == wanted && v[2] == wanted && v[3] == wanted; }

static void scale_and_bias(mgl_pixel *v, size_t n, const GLfloat *scale, const GLfloat *bias)
{
    if (all_are(scale, 1) && all_are(bias, 0)) return;
    for (size_t k = 0; k < n; ++k)
        for (int c = 0; c < 4; ++c) v[k][c] = v[k][c] * scale[c] + bias[c];
}

/* The channels that a table or filter of this format has, each at the place of the colors it applies to. */
static unsigned channels(GLenum base, mgl_pixel *v, size_t n)
{
    if (base == GL_LUMINANCE || base == GL_LUMINANCE_ALPHA || base == GL_INTENSITY)
        for (size_t k = 0; k < n; ++k) {
            v[k][1] = v[k][2] = v[k][0];
            if (base == GL_INTENSITY) v[k][3] = v[k][0];
        }
    switch (base) {
    case GL_ALPHA: return 8;
    case GL_LUMINANCE: case GL_RGB: return 7;
    default: return 15;
    }
}

static unsigned channels_of(GLenum base) { return channels(base, NULL, 0); }

static void look_up(const struct table *t, mgl_pixel *v, size_t n)
{
    unsigned has = channels_of(t->base);
    for (size_t k = 0; k < n; ++k)
        for (int c = 0; c < 4; ++c)
            if (has & 1u << c) v[k][c] = t->v[lround(unit(v[k][c]) * (t->width - 1))][c];
}

static void convolve(const struct filter *f, mgl_pixel **image, int *w, int *h)
{
    int reduce = f->border == GL_REDUCE, cx = f->w / 2, cy = f->h / 2;
    int nw = reduce ? *w - f->w + 1 : *w, nh = reduce ? *h - f->h + 1 : *h;
    unsigned has = channels_of(mgl_base_format(f->internal));
    mgl_pixel *in = *image, *out = NULL;
    if (nw <= 0 || nh <= 0) nw = nh = 0;
    else out = malloc(sizeof(*out) * (size_t)nw * (size_t)nh);
    for (int y = 0; y < nh; ++y)
        for (int x = 0; x < nw; ++x) {
            double *to = out[y * nw + x], sum[4] = {0};
            memcpy(to, in[(reduce ? y + cy : y) * *w + (reduce ? x + cx : x)], sizeof(*out));
            for (int m = 0; m < f->h; ++m)
                for (int n = 0; n < f->w; ++n) {
                    int sx = reduce ? x + n : x - cx + n, sy = reduce ? y + m : y - cy + m;
                    int outside = sx < 0 || sy < 0 || sx >= *w || sy >= *h;
                    sx = sx < 0 ? 0 : sx >= *w ? *w - 1 : sx;
                    sy = sy < 0 ? 0 : sy >= *h ? *h - 1 : sy;
                    for (int c = 0; c < 4; ++c) {
                        double weight = f->column ? f->v[n][c] * f->column[m][c] : f->v[m * f->w + n][c];
                        sum[c] += weight * (outside && f->border == GL_CONSTANT_BORDER ? f->color[c] : in[sy * *w + sx][c]);
                    }
                }
            for (int c = 0; c < 4; ++c)
                if (has & 1u << c) to[c] = sum[c];
        }
    free(in);
    *image = out;
    *w = nw;
    *h = nh;
}

static const float *color_matrix(struct mgl_ctx *ctx) { return ctx->ffp->color_matrix[ctx->ffp->color_depth]; }

static int plain_matrix(const float *m)
{
    for (int k = 0; k < 16; ++k)
        if (m[k] != (k % 5 == 0)) return 0;
    return 1;
}

static struct filter *active_filter(struct mgl_ctx *ctx, int dims)
{
    struct mgl_pixel_mode *p = &ctx->ffp->s.pixel;
    struct mgl_imaging *m = imaging(ctx);
    int which = dims == 1 ? 0 : p->enabled[MGL_SEPARABLE] ? 2 : 1;
    if (dims < 1 || dims > 2 || !p->enabled[MGL_CONVOLUTION_1D + which]) return NULL;
    return m->filter[which].w && m->filter[which].h ? &m->filter[which] : NULL;
}

static int needed(struct mgl_ctx *ctx)
{
    struct mgl_fixed_state *s = &ctx->ffp->s;
    for (int k = 0; k < MGL_PIXEL_CAPS; ++k)
        if (s->pixel.enabled[k]) return 1;
    return s->pixel.map_color || !all_are(s->color_scale, 1) || !all_are(s->color_bias, 0) || !all_are(s->pixel.matrix_scale, 1) ||
           !all_are(s->pixel.matrix_bias, 0) || !plain_matrix(color_matrix(ctx));
}

/* Returns 0 when a histogram or minmax takes the pixels away. */
static int transfer(struct mgl_ctx *ctx, mgl_pixel **image, int *w, int *h, int d, int dims, int indices)
{
    struct mgl_fixed_state *s = &ctx->ffp->s;
    struct mgl_pixel_mode *p = &s->pixel;
    struct mgl_imaging *m = imaging(ctx);
    size_t n = (size_t)*w * (size_t)*h * (size_t)d;
    mgl_pixel *v = *image;
    if (indices) {
        for (size_t k = 0; k < n; ++k) {
            double index = floor(p->index_shift >= 0 ? v[k][0] * (1u << p->index_shift) : v[k][0] / (1u << -p->index_shift)) + p->index_offset;
            for (int c = 0; c < 4; ++c) v[k][c] = m->map[2 + c].v[(long)index & (m->map[2 + c].size - 1)];
        }
    } else {
        scale_and_bias(v, n, s->color_scale, s->color_bias);
        if (p->map_color)
            for (size_t k = 0; k < n; ++k)
                for (int c = 0; c < 4; ++c) v[k][c] = m->map[6 + c].v[lround(unit(v[k][c]) * (m->map[6 + c].size - 1))];
    }
    if (p->enabled[MGL_COLOR_TABLE] && m->table[0].width) look_up(&m->table[0], v, n);
    struct filter *f = active_filter(ctx, dims);
    if (f) {
        convolve(f, image, w, h);
        v = *image;
        n = (size_t)*w * (size_t)*h;
        scale_and_bias(v, n, p->conv_scale, p->conv_bias);
    }
    if (p->enabled[MGL_COLOR_TABLE + 1] && m->table[1].width) look_up(&m->table[1], v, n);
    const float *x = color_matrix(ctx);
    if (!plain_matrix(x))
        for (size_t k = 0; k < n; ++k) {
            double c[4];
            memcpy(c, v[k], sizeof(c));
            for (int r = 0; r < 4; ++r) v[k][r] = x[r] * c[0] + x[4 + r] * c[1] + x[8 + r] * c[2] + x[12 + r] * c[3];
        }
    scale_and_bias(v, n, p->matrix_scale, p->matrix_bias);
    if (p->enabled[MGL_COLOR_TABLE + 2] && m->table[2].width) look_up(&m->table[2], v, n);
    if (p->enabled[MGL_HISTOGRAM] && m->histogram[0].width) {
        for (size_t k = 0; k < n; ++k)
            for (int c = 0; c < 4; ++c) ++m->histogram[0].v[lround(unit(v[k][c]) * (m->histogram[0].width - 1))][c];
        if (m->histogram[0].sink) return 0;
    }
    if (p->enabled[MGL_MINMAX]) {
        for (size_t k = 0; k < n; ++k)
            for (int c = 0; c < 4; ++c) {
                m->low[c] = fmin(m->low[c], unit(v[k][c]));
                m->high[c] = fmax(m->high[c], unit(v[k][c]));
            }
        if (m->minmax_sink) return 0;
    }
    return 1;
}

static int depth_needed(const struct mgl_pixel_mode *p) { return p->depth_scale != 1 || p->depth_bias != 0; }

static void transfer_depth(const struct mgl_pixel_mode *p, mgl_pixel *v, size_t n)
{
    for (size_t k = 0; k < n; ++k) v[k][0] = unit(v[k][0] * p->depth_scale + p->depth_bias);
}

static void transfer_stencil(struct mgl_ctx *ctx, mgl_pixel *v, size_t n)
{
    struct mgl_pixel_mode *p = &ctx->ffp->s.pixel;
    struct mgl_imaging *m = imaging(ctx);
    for (size_t k = 0; k < n; ++k) {
        double index = floor(p->index_shift >= 0 ? v[k][0] * (1u << p->index_shift) : v[k][0] / (1u << -p->index_shift)) + p->index_offset;
        if (p->map_stencil) index = m->map[1].v[(long)index & (m->map[1].size - 1)];
        v[k][0] = (double)((long)index & 0xff);
    }
}

/* where images pass */

static int dims_of(GLenum target)
{
    switch (target) {
    case GL_TEXTURE_1D: case GL_PROXY_TEXTURE_1D: return 1;
    case GL_TEXTURE_3D: case GL_TEXTURE_2D_ARRAY_EXT: case GL_TEXTURE_1D_ARRAY_EXT: return 0;
    default: return 2;
    }
}

/* The image to take instead: 1, or -1 when nothing of it is left. */
int mgl_transfer_upload(struct mgl_ctx *ctx, GLenum target, GLsizei *w, GLsizei *h, GLsizei d, GLenum *format, GLenum *type, const GLvoid **pixels,
                        struct mgl_store_modes *kept)
{
    int depth = *format == GL_DEPTH_COMPONENT, indices = *format == GL_COLOR_INDEX;
    if (!ctx->ffp || (!*pixels && !ctx->unpack_buffer) || *format == GL_DEPTH_STENCIL_EXT || mgl_format_integer(*format)) return 0;
    if (!indices && !(depth ? depth_needed(&ctx->ffp->s.pixel) : needed(ctx))) return 0;
    mgl_pixel *v = unpack_image(ctx, *w, *h, d, *format, *type, *pixels);
    if (!v) return 0;
    int left = 1, n = depth ? 1 : 4;
    if (depth) transfer_depth(&ctx->ffp->s.pixel, v, (size_t)*w * (size_t)*h * (size_t)d);
    else left = transfer(ctx, &v, w, h, d, dims_of(target), indices);
    mgl_unpack_plainly(ctx, kept);
    ctx->transfer_touched = 0;
    size_t count = (size_t)*w * (size_t)*h * (size_t)d;
    float *data = kept->data = malloc(count * (size_t)n * sizeof(float) + 1);
    for (size_t k = 0; k < count; ++k)
        for (int c = 0; c < n; ++c) data[k * (size_t)n + (size_t)c] = left ? (float)v[k][c] : 0;
    free(v);
    if (!depth) *format = GL_RGBA;
    *type = GL_FLOAT;
    *pixels = data;
    return left ? 1 : -1;
}

/* The unit's texture takes a part of the framebuffer by way of pixel transfer. Returns 0 when there is nothing to transfer. */
void mgl_copy_by_hand(struct mgl_ctx *ctx, GLenum target, GLint level, GLint xoff, GLint yoff, GLint zoff, GLint x, GLint y, GLsizei w, GLsizei h,
                      GLenum format)
{
    struct mgl_buffer *buffer = ctx->pack_buffer;
    GLint alignment = ctx->pack_alignment, length = ctx->pack_row_length, rows = ctx->pack_skip_rows, skip = ctx->pack_skip_pixels;
    GLboolean swap = ctx->pack_swap;
    int touched = ctx->transfer_touched;
    struct mgl_store_modes kept;
    GLenum type = format == GL_RGBA_INTEGER_EXT ? GL_INT : GL_FLOAT;
    mgl_unpack_plainly(ctx, &kept);
    void *data = kept.data = calloc((size_t)w * (size_t)h, 16);
    ctx->pack_buffer = NULL;
    ctx->pack_alignment = 1;
    ctx->pack_row_length = ctx->pack_skip_rows = ctx->pack_skip_pixels = 0;
    ctx->pack_swap = 0;
    ctx->transfer_touched = 0;
    mgl_glReadPixels(x, y, w, h, format, type, data);
    ctx->pack_buffer = buffer;
    ctx->pack_alignment = alignment;
    ctx->pack_row_length = length;
    ctx->pack_skip_rows = rows;
    ctx->pack_skip_pixels = skip;
    ctx->pack_swap = swap;
    if (target == GL_TEXTURE_3D || target == GL_TEXTURE_2D_ARRAY_EXT) mgl_glTexSubImage3D(target, level, xoff, yoff, zoff, w, h, 1, format, type, data);
    else mgl_glTexSubImage2D(target, level, xoff, yoff, w, h, format, type, data);
    ctx->transfer_touched = touched;
    mgl_unpack_restore(ctx, &kept);
}

int mgl_transfer_copy(struct mgl_ctx *ctx, GLenum target, GLint level, GLenum internal, int whole, GLint xoff, GLint yoff, GLint zoff, GLint x, GLint y,
                      GLsizei w, GLsizei h)
{
    if (!ctx->ffp || w <= 0 || h <= 0) return 0;
    struct mgl_texture *t = whole ? NULL : mgl_texture_object(ctx, target);
    int depth = mgl_base_format(t ? t->internal : internal) == GL_DEPTH_COMPONENT, n = depth ? 1 : 4;
    if (!(depth ? depth_needed(&ctx->ffp->s.pixel) : needed(ctx))) return 0;
    GLenum format = depth ? GL_DEPTH_COMPONENT : GL_RGBA;
    mgl_pixel *v = read_frame(ctx, x, y, w, h, format);
    struct mgl_store_modes kept;
    mgl_unpack_plainly(ctx, &kept);
    size_t count = (size_t)w * (size_t)h;
    float *data = kept.data = malloc(count * (size_t)n * sizeof(float));
    for (size_t k = 0; k < count; ++k)
        for (int c = 0; c < n; ++c) data[k * (size_t)n + (size_t)c] = (float)v[k][c];
    free(v);
    if (whole) mgl_glTexImage2D(target, level, (GLint)internal, w, h, 0, format, GL_FLOAT, data);
    else if (target == GL_TEXTURE_3D || target == GL_TEXTURE_2D_ARRAY_EXT)
        mgl_glTexSubImage3D(target, level, xoff, yoff, zoff, w, h, 1, format, GL_FLOAT, data);
    else mgl_glTexSubImage2D(target, level, xoff, yoff, w, h, format, GL_FLOAT, data);
    mgl_unpack_restore(ctx, &kept);
    return 1;
}

int mgl_transfer_read(struct mgl_ctx *ctx, GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, GLvoid *pixels)
{
    if (w <= 0 || h <= 0) return 0;
    int depth = format == GL_DEPTH_COMPONENT, stencil = format == GL_STENCIL_INDEX;
    struct mgl_pixel_mode *p = ctx->ffp ? &ctx->ffp->s.pixel : NULL;
    int wanted = p && !mgl_format_integer(format) && format != GL_DEPTH_STENCIL_EXT &&
                 (depth ? depth_needed(p) : stencil ? p->map_stencil || p->index_shift || p->index_offset : needed(ctx));
    if (!wanted) {
        if (!ctx->pack_swap) return 0;
        ctx->pack_swap = 0;
        mgl_glReadPixels(x, y, w, h, format, type, pixels);
        ctx->pack_swap = 1;
        mgl_swap_rows(ctx, w, h, format, type, pixels);
        return 1;
    }
    GLsizei wide = w;
    mgl_pixel *v = read_frame(ctx, x, y, w, h, depth || stencil ? format : GL_RGBA);
    int left = 1;
    if (depth) transfer_depth(p, v, (size_t)w * (size_t)h);
    else if (stencil) transfer_stencil(ctx, v, (size_t)w * (size_t)h);
    else {
        left = transfer(ctx, &v, &w, &h, 1, 2, 0);
        if (format == GL_LUMINANCE || format == GL_LUMINANCE_ALPHA)
            for (size_t k = 0; k < (size_t)w * (size_t)h; ++k) v[k][0] = type == GL_FLOAT || type == GL_HALF_FLOAT_ARB ? v[k][0] + v[k][1] + v[k][2] : unit(v[k][0]) + unit(v[k][1]) + unit(v[k][2]);
    }
    if (left && w > 0 && h > 0 && !pack_image(ctx, format, type, v, w, h, wide, pixels)) mgl_error(ctx, GL_INVALID_ENUM);
    free(v);
    return 1;
}

int mgl_transfer_sinks(struct mgl_ctx *ctx)
{
    struct mgl_pixel_mode *p = &ctx->ffp->s.pixel;
    if (!ctx->transfer_touched) return 0;
    struct mgl_imaging *m = imaging(ctx);
    return (p->enabled[MGL_HISTOGRAM] && m->histogram[0].width && m->histogram[0].sink) || (p->enabled[MGL_MINMAX] && m->minmax_sink);
}

/* Depths or stencil values for drawing. */
float *mgl_transfer_values(struct mgl_ctx *ctx, GLsizei w, GLsizei h, GLenum format, GLenum type, const GLvoid *pixels, const GLint *from)
{
    size_t n = (size_t)w * (size_t)h;
    mgl_pixel *v = from ? read_frame(ctx, from[0], from[1], w, h, format) : unpack_image(ctx, w, h, 1, format, type, pixels);
    if (!v) return NULL;
    if (format == GL_DEPTH_COMPONENT) transfer_depth(&ctx->ffp->s.pixel, v, n);
    else transfer_stencil(ctx, v, n);
    float *out = malloc(n * sizeof(*out) + 1);
    for (size_t k = 0; k < n; ++k) out[k] = (float)v[k][0];
    free(v);
    return out;
}

/* An image as a list keeps it: rows without gaps, in the byte order of this Mac. */
void *mgl_keep_image(struct mgl_ctx *ctx, GLsizei w, GLsizei h, GLenum format, GLenum *type, const GLvoid *pixels)
{
    int bits = *type == GL_BITMAP;
    const uint8_t *in = mgl_unpack_source(ctx, pixels);
    size_t size = bits ? 1 : (size_t)mgl_pixel_size(format, *type), length = (size_t)(ctx->unpack_row_length > 0 ? ctx->unpack_row_length : w);
    size_t row = aligned(bits ? (length + 7) / 8 : length * size, ctx->unpack_alignment), line = (size_t)w * size;
    uint8_t *all = malloc(line * (size_t)h + 1);
    if (!in) memset(all, 0, line * (size_t)h);
    for (int y = 0; in && y < h; ++y) {
        const uint8_t *from = in + ((size_t)y + (size_t)ctx->unpack_skip_rows) * row;
        uint8_t *to = all + (size_t)y * line;
        for (int x = 0; bits && x < w; ++x) to[x] = (uint8_t)bit_of(ctx, from, x);
        if (bits) continue;
        memcpy(to, from + (size_t)ctx->unpack_skip_pixels * size, line);
        if (ctx->unpack_swap) swap_units(*type, to, line);
    }
    if (bits) *type = GL_UNSIGNED_BYTE;
    return all;
}

/* state */

void mgl_glPixelTransferf(GLenum pname, GLfloat v)
{
    OUTSIDE;
    MGL_LISTED(ctx, mgl_glPixelTransferf(pname, v));
    struct mgl_fixed_state *s = &ctx->ffp->s;
    struct mgl_pixel_mode *p = &s->pixel;
    ctx->transfer_touched = 1;
    if (pname >= GL_POST_CONVOLUTION_RED_SCALE && pname <= GL_POST_CONVOLUTION_ALPHA_SCALE) {
        p->conv_scale[pname - GL_POST_CONVOLUTION_RED_SCALE] = v;
    } else if (pname >= GL_POST_CONVOLUTION_RED_BIAS && pname <= GL_POST_CONVOLUTION_ALPHA_BIAS) {
        p->conv_bias[pname - GL_POST_CONVOLUTION_RED_BIAS] = v;
    } else if (pname >= GL_POST_COLOR_MATRIX_RED_SCALE && pname <= GL_POST_COLOR_MATRIX_ALPHA_SCALE) {
        p->matrix_scale[pname - GL_POST_COLOR_MATRIX_RED_SCALE] = v;
    } else if (pname >= GL_POST_COLOR_MATRIX_RED_BIAS && pname <= GL_POST_COLOR_MATRIX_ALPHA_BIAS) {
        p->matrix_bias[pname - GL_POST_COLOR_MATRIX_RED_BIAS] = v;
    } else {
        switch (pname) {
        case GL_RED_SCALE: s->color_scale[0] = v; break;
        case GL_GREEN_SCALE: s->color_scale[1] = v; break;
        case GL_BLUE_SCALE: s->color_scale[2] = v; break;
        case GL_ALPHA_SCALE: s->color_scale[3] = v; break;
        case GL_RED_BIAS: s->color_bias[0] = v; break;
        case GL_GREEN_BIAS: s->color_bias[1] = v; break;
        case GL_BLUE_BIAS: s->color_bias[2] = v; break;
        case GL_ALPHA_BIAS: s->color_bias[3] = v; break;
        case GL_MAP_COLOR: p->map_color = v != 0; break;
        case GL_MAP_STENCIL: p->map_stencil = v != 0; break;
        case GL_INDEX_SHIFT: p->index_shift = v < -31 ? -31 : v > 31 ? 31 : (int)v; break;
        case GL_INDEX_OFFSET: p->index_offset = (int)v; break;
        case GL_DEPTH_SCALE: p->depth_scale = v; break;
        case GL_DEPTH_BIAS: p->depth_bias = v; break;
        default: mgl_error(ctx, GL_INVALID_ENUM); break;
        }
    }
}

void mgl_glPixelTransferi(GLenum pname, GLint v) { mgl_glPixelTransferf(pname, (GLfloat)v); }

int mgl_imaging_get(struct mgl_ctx *ctx, GLenum pname, double *out)
{
    struct mgl_pixel_mode *p = &ctx->ffp->s.pixel;
    if (pname >= GL_PIXEL_MAP_I_TO_I_SIZE && pname <= GL_PIXEL_MAP_A_TO_A_SIZE) *out = imaging(ctx)->map[pname - GL_PIXEL_MAP_I_TO_I_SIZE].size;
    else if (pname >= GL_POST_CONVOLUTION_RED_SCALE && pname <= GL_POST_CONVOLUTION_ALPHA_SCALE) *out = p->conv_scale[pname - GL_POST_CONVOLUTION_RED_SCALE];
    else if (pname >= GL_POST_CONVOLUTION_RED_BIAS && pname <= GL_POST_CONVOLUTION_ALPHA_BIAS) *out = p->conv_bias[pname - GL_POST_CONVOLUTION_RED_BIAS];
    else if (pname >= GL_POST_COLOR_MATRIX_RED_SCALE && pname <= GL_POST_COLOR_MATRIX_ALPHA_SCALE) *out = p->matrix_scale[pname - GL_POST_COLOR_MATRIX_RED_SCALE];
    else if (pname >= GL_POST_COLOR_MATRIX_RED_BIAS && pname <= GL_POST_COLOR_MATRIX_ALPHA_BIAS) *out = p->matrix_bias[pname - GL_POST_COLOR_MATRIX_RED_BIAS];
    else {
        switch (pname) {
        case GL_MAP_COLOR: *out = p->map_color; break;
        case GL_MAP_STENCIL: *out = p->map_stencil; break;
        case GL_INDEX_SHIFT: *out = p->index_shift; break;
        case GL_INDEX_OFFSET: *out = p->index_offset; break;
        case GL_DEPTH_SCALE: *out = p->depth_scale; break;
        case GL_DEPTH_BIAS: *out = p->depth_bias; break;
        default: return 0;
        }
    }
    return 1;
}

void mgl_pixel_mode_defaults(struct mgl_pixel_mode *p)
{
    memset(p, 0, sizeof(*p));
    p->depth_scale = 1;
    for (int c = 0; c < 4; ++c) p->conv_scale[c] = p->matrix_scale[c] = 1;
}

int *mgl_pixel_cap(struct mgl_ctx *ctx, GLenum cap)
{
    static const GLenum caps[MGL_PIXEL_CAPS] = {GL_COLOR_TABLE, GL_POST_CONVOLUTION_COLOR_TABLE, GL_POST_COLOR_MATRIX_COLOR_TABLE, GL_CONVOLUTION_1D,
                                                GL_CONVOLUTION_2D, GL_SEPARABLE_2D, GL_HISTOGRAM, GL_MINMAX};
    for (int k = 0; k < MGL_PIXEL_CAPS; ++k)
        if (caps[k] == cap) return &ctx->ffp->s.pixel.enabled[k];
    return NULL;
}

/* pixel maps */

static void set_map(struct mgl_ctx *ctx, GLenum map, GLsizei n, const GLvoid *values, GLenum type)
{
    if (ctx->ffp->imm.active) FAIL(GL_INVALID_OPERATION);
    if (map < GL_PIXEL_MAP_I_TO_I || map > GL_PIXEL_MAP_A_TO_A) FAIL(GL_INVALID_ENUM);
    int k = (int)(map - GL_PIXEL_MAP_I_TO_I);
    if (n < 1 || n > MAX_MAP || (k < 6 && (n & (n - 1)))) FAIL(GL_INVALID_VALUE);
    const uint8_t *in = mgl_unpack_source(ctx, values);
    if (!in) return;
    struct {
        GLfloat v[MAX_MAP];
    } all;
    for (int i = 0; i < n; ++i) {
        double v;
        if (type == GL_FLOAT) {
            float f;
            memcpy(&f, in + 4 * i, 4);
            v = k < 2 ? (double)(long)f : unit((double)f);
        } else if (type == GL_UNSIGNED_INT) {
            GLuint u;
            memcpy(&u, in + 4 * i, 4);
            v = k < 2 ? u : u / 4294967295.0;
        } else {
            GLushort u;
            memcpy(&u, in + 2 * i, 2);
            v = k < 2 ? u : u / 65535.0;
        }
        all.v[i] = (GLfloat)v;
    }
    void (^store)(void) = ^{
        struct mgl_imaging *m = imaging(mgl_current);
        m->map[k].size = n;
        memcpy(m->map[k].v, all.v, (size_t)n * sizeof(GLfloat));
    };
    if (mgl_list_compiling(ctx) && mgl_list_call(ctx, store)) return;
    store();
}

void mgl_glPixelMapfv(GLenum map, GLsizei n, const GLfloat *v) { CTX; set_map(ctx, map, n, v, GL_FLOAT); }
void mgl_glPixelMapuiv(GLenum map, GLsizei n, const GLuint *v) { CTX; set_map(ctx, map, n, v, GL_UNSIGNED_INT); }
void mgl_glPixelMapusv(GLenum map, GLsizei n, const GLushort *v) { CTX; set_map(ctx, map, n, v, GL_UNSIGNED_SHORT); }

static void get_map(struct mgl_ctx *ctx, GLenum map, GLvoid *values, GLenum type)
{
    if (ctx->ffp->imm.active) FAIL(GL_INVALID_OPERATION);
    if (map < GL_PIXEL_MAP_I_TO_I || map > GL_PIXEL_MAP_A_TO_A) FAIL(GL_INVALID_ENUM);
    int k = (int)(map - GL_PIXEL_MAP_I_TO_I), n = imaging(ctx)->map[k].size;
    const GLfloat *from = imaging(ctx)->map[k].v;
    uint8_t *out = mgl_pack_target(ctx, values, (size_t)n * (type == GL_UNSIGNED_SHORT ? 2 : 4));
    if (!out) return;
    for (int i = 0; i < n; ++i) {
        if (type == GL_FLOAT) memcpy(out + 4 * i, &from[i], 4);
        else if (type == GL_UNSIGNED_INT) {
            GLuint u = k < 2 ? (GLuint)(long)from[i] : (GLuint)(from[i] * 4294967295.0);
            memcpy(out + 4 * i, &u, 4);
        } else {
            GLushort u = k < 2 ? (GLushort)(long)from[i] : (GLushort)(from[i] * 65535.0 + 0.5);
            memcpy(out + 2 * i, &u, 2);
        }
    }
}

void mgl_glGetPixelMapfv(GLenum map, GLfloat *values) { CTX; get_map(ctx, map, values, GL_FLOAT); }
void mgl_glGetPixelMapuiv(GLenum map, GLuint *values) { CTX; get_map(ctx, map, values, GL_UNSIGNED_INT); }
void mgl_glGetPixelMapusv(GLenum map, GLushort *values) { CTX; get_map(ctx, map, values, GL_UNSIGNED_SHORT); }

/* color tables */

static int valid_internal(GLenum f)
{
    return (f >= GL_ALPHA && f <= GL_LUMINANCE_ALPHA) || (f >= GL_ALPHA4 && f <= GL_RGBA16) || f == GL_R3_G3_B2;
}

static struct table *table_at(struct mgl_ctx *ctx, GLenum target, int proxies)
{
    unsigned k = target - GL_COLOR_TABLE;
    if (k >= 3 && target >= GL_PROXY_COLOR_TABLE && target <= GL_PROXY_POST_COLOR_MATRIX_COLOR_TABLE && proxies) k = 3;
    if (k < 3 || (k == 3 && proxies)) return &imaging(ctx)->table[k];
    mgl_error(ctx, GL_INVALID_ENUM);
    return NULL;
}

static void fill_table(struct table *t, GLenum internal, GLsizei start, GLsizei width, int whole, const mgl_pixel *v)
{
    if (whole) {
        free(t->v);
        t->width = width;
        t->base = width ? mgl_base_format(internal) : 0;
        t->v = calloc((size_t)width + 1, sizeof(*t->v));
    }
    for (int k = 0; v && k < width; ++k)
        for (int c = 0; c < 4; ++c) t->v[start + k][c] = unit(v[k][c] * t->scale[c] + t->bias[c]);
    if (v) channels(t->base, t->v + start, (size_t)width);
}

static void set_table(struct mgl_ctx *ctx, GLenum target, GLenum internal, GLsizei start, GLsizei width, int whole, mgl_pixel *v)
{
    int k = (int)(target - GL_COLOR_TABLE);
    NSData *kept = v ? [NSData dataWithBytesNoCopy:v length:sizeof(*v) * (size_t)width freeWhenDone:YES] : nil;
    void (^store)(void) = ^{ fill_table(&imaging(mgl_current)->table[k], internal, start, width, whole, kept.bytes); };
    if (mgl_list_compiling(ctx) && mgl_list_call(ctx, store)) return;
    store();
}

static int table_size(struct mgl_ctx *ctx, GLenum target, GLenum internal, GLsizei width)
{
    GLenum error = !valid_internal(internal) ? GL_INVALID_ENUM : width < 0 || (width & (width - 1)) ? GL_INVALID_VALUE : 0;
    if (!error && width > MAX_TABLE && target < GL_PROXY_COLOR_TABLE) error = GL_TABLE_TOO_LARGE;
    if (error) mgl_error(ctx, error);
    return !error;
}

void mgl_glColorTable(GLenum target, GLenum internal, GLsizei width, GLenum format, GLenum type, const GLvoid *data)
{
    OUTSIDE;
    struct table *t = table_at(ctx, target, 1);
    if (!t || !table_size(ctx, target, internal, width)) return;
    if (target >= GL_PROXY_COLOR_TABLE) {
        t->width = width > MAX_TABLE ? 0 : width;
        t->base = t->width ? mgl_base_format(internal) : 0;
        return;
    }
    @autoreleasepool {
        mgl_pixel *v = data || ctx->unpack_buffer ? unpack_image(ctx, width, 1, 1, format, type, data) : NULL;
        if (!v && width && (data || ctx->unpack_buffer)) FAIL(GL_INVALID_ENUM);
        set_table(ctx, target, internal, 0, width, 1, v);
    }
}

void mgl_glColorSubTable(GLenum target, GLsizei start, GLsizei count, GLenum format, GLenum type, const GLvoid *data)
{
    OUTSIDE;
    struct table *t = table_at(ctx, target, 0);
    if (!t) return;
    if (start < 0 || count < 0 || start + count > t->width) FAIL(GL_INVALID_VALUE);
    @autoreleasepool {
        mgl_pixel *v = unpack_image(ctx, count, 1, 1, format, type, data);
        if (v) set_table(ctx, target, 0, start, count, 0, v);
        else if (count) mgl_error(ctx, GL_INVALID_ENUM);
    }
}

void mgl_glCopyColorTable(GLenum target, GLenum internal, GLint x, GLint y, GLsizei width)
{
    OUTSIDE;
    MGL_LISTED(ctx, mgl_glCopyColorTable(target, internal, x, y, width));
    struct table *t = table_at(ctx, target, 0);
    if (!t || !table_size(ctx, target, internal, width)) return;
    mgl_pixel *v = width ? read_frame(ctx, x, y, width, 1, GL_RGBA) : NULL;
    fill_table(t, internal, 0, width, 1, v);
    free(v);
}

void mgl_glCopyColorSubTable(GLenum target, GLsizei start, GLint x, GLint y, GLsizei width)
{
    OUTSIDE;
    MGL_LISTED(ctx, mgl_glCopyColorSubTable(target, start, x, y, width));
    struct table *t = table_at(ctx, target, 0);
    if (!t) return;
    if (start < 0 || width < 0 || start + width > t->width) FAIL(GL_INVALID_VALUE);
    if (!width) return;
    mgl_pixel *v = read_frame(ctx, x, y, width, 1, GL_RGBA);
    fill_table(t, 0, start, width, 0, v);
    free(v);
}

/* Tables, filters and the rest come back as textures do, except that luminance is red alone. */
static void give(struct mgl_ctx *ctx, GLenum base, const mgl_pixel *from, int w, int h, GLenum format, GLenum type, GLvoid *out)
{
    unsigned has = channels_of(base);
    mgl_pixel *v = malloc(sizeof(*v) * (size_t)w * (size_t)h + 1);
    for (int k = 0; k < w * h; ++k) {
        for (int c = 0; c < 3; ++c) v[k][c] = has & 1u << c ? from[k][c] : 0;
        v[k][3] = has & 8 && base != GL_INTENSITY ? from[k][3] : 1;
    }
    pack_image(ctx, format, type, v, w, h, w, out);
    free(v);
}

void mgl_glGetColorTable(GLenum target, GLenum format, GLenum type, GLvoid *out)
{
    OUTSIDE;
    struct table *t = table_at(ctx, target, 0);
    if (t && t->width) give(ctx, t->base, t->v, t->width, 1, format, type, out);
}

void mgl_glColorTableParameterfv(GLenum target, GLenum pname, const GLfloat *v)
{
    OUTSIDE;
    GLfloat a = v[0], b = 0, c = 0, d = 0;
    if (pname == GL_COLOR_TABLE_SCALE || pname == GL_COLOR_TABLE_BIAS) b = v[1], c = v[2], d = v[3];
    MGL_LISTED(ctx, ({ const GLfloat all[4] = {a, b, c, d}; mgl_glColorTableParameterfv(target, pname, all); }));
    struct table *t = table_at(ctx, target, 0);
    if (!t) return;
    if (pname != GL_COLOR_TABLE_SCALE && pname != GL_COLOR_TABLE_BIAS) FAIL(GL_INVALID_ENUM);
    memcpy(pname == GL_COLOR_TABLE_SCALE ? t->scale : t->bias, v, sizeof(t->scale));
}

void mgl_glColorTableParameteriv(GLenum target, GLenum pname, const GLint *v)
{
    int many = pname == GL_COLOR_TABLE_SCALE || pname == GL_COLOR_TABLE_BIAS;
    GLfloat f[4] = {(GLfloat)v[0]};
    for (int k = 1; many && k < 4; ++k) f[k] = (GLfloat)v[k];
    mgl_glColorTableParameterfv(target, pname, f);
}

void mgl_glGetColorTableParameterfv(GLenum target, GLenum pname, GLfloat *out)
{
    OUTSIDE;
    struct table *t = table_at(ctx, target, 1);
    if (!t) return;
    switch (pname) {
    case GL_COLOR_TABLE_SCALE: memcpy(out, t->scale, sizeof(t->scale)); break;
    case GL_COLOR_TABLE_BIAS: memcpy(out, t->bias, sizeof(t->bias)); break;
    case GL_COLOR_TABLE_FORMAT: *out = (GLfloat)t->base; break;
    case GL_COLOR_TABLE_WIDTH: *out = (GLfloat)t->width; break;
    case GL_COLOR_TABLE_RED_SIZE: case GL_COLOR_TABLE_GREEN_SIZE: case GL_COLOR_TABLE_BLUE_SIZE: case GL_COLOR_TABLE_ALPHA_SIZE:
    case GL_COLOR_TABLE_LUMINANCE_SIZE: case GL_COLOR_TABLE_INTENSITY_SIZE:
        *out = t->width ? 8 : 0;
        break;
    default: mgl_error(ctx, GL_INVALID_ENUM); break;
    }
}

void mgl_glGetColorTableParameteriv(GLenum target, GLenum pname, GLint *out)
{
    GLfloat v[4] = {(GLfloat)out[0]};
    int n = pname == GL_COLOR_TABLE_SCALE || pname == GL_COLOR_TABLE_BIAS ? 4 : 1;
    mgl_glGetColorTableParameterfv(target, pname, v);
    for (int k = 0; k < n; ++k) out[k] = (GLint)v[k];
}

/* convolution */

static struct filter *filter_at(struct mgl_ctx *ctx, GLenum target)
{
    if (target >= GL_CONVOLUTION_1D && target <= GL_SEPARABLE_2D) return &imaging(ctx)->filter[target - GL_CONVOLUTION_1D];
    mgl_error(ctx, GL_INVALID_ENUM);
    return NULL;
}

static void prepare_weights(const struct filter *f, GLenum internal, mgl_pixel *v, int n)
{
    scale_and_bias(v, (size_t)n, f->scale, f->bias);
    channels(mgl_base_format(internal), v, (size_t)n);
}

static void store_filter(struct mgl_ctx *ctx, int which, GLenum internal, int w, int h, NSData *weights, NSData *column)
{
    struct filter *f = &imaging(ctx)->filter[which];
    free(f->v);
    free(f->column);
    f->internal = internal;
    f->w = w;
    f->h = h;
    f->v = malloc(weights.length + 1);
    memcpy(f->v, weights.bytes, weights.length);
    prepare_weights(f, internal, f->v, (int)(weights.length / sizeof(mgl_pixel)));
    f->column = NULL;
    if (!column) return;
    f->column = malloc(column.length + 1);
    memcpy(f->column, column.bytes, column.length);
    prepare_weights(f, internal, f->column, (int)(column.length / sizeof(mgl_pixel)));
}

static void set_filter(struct mgl_ctx *ctx, GLenum target, GLenum wanted, GLenum internal, GLsizei w, GLsizei h, GLenum format, GLenum type,
                       const GLvoid *data, const GLvoid *second)
{
    if (ctx->ffp->imm.active) FAIL(GL_INVALID_OPERATION);
    if (target != wanted || !valid_internal(internal)) FAIL(GL_INVALID_ENUM);
    if (w < 0 || h < 0 || w > MAX_FILTER || h > MAX_FILTER) FAIL(GL_INVALID_VALUE);
    int separable = target == GL_SEPARABLE_2D, which = (int)(target - GL_CONVOLUTION_1D);
    @autoreleasepool {
        mgl_pixel *v = unpack_image(ctx, w, separable ? 1 : h, 1, format, type, data);
        mgl_pixel *column = separable ? unpack_image(ctx, h, 1, 1, format, type, second) : NULL;
        if (w && h && (!v || (separable && !column))) {
            free(v);
            free(column);
            FAIL(GL_INVALID_ENUM);
        }
        NSData *a = v ? [NSData dataWithBytesNoCopy:v length:sizeof(*v) * (size_t)(separable ? w : w * h) freeWhenDone:YES] : [NSData data];
        NSData *b = column ? [NSData dataWithBytesNoCopy:column length:sizeof(*v) * (size_t)h freeWhenDone:YES] : nil;
        void (^store)(void) = ^{ store_filter(mgl_current, which, internal, w, h, a, b); };
        if (mgl_list_compiling(ctx) && mgl_list_call(ctx, store)) return;
        store();
    }
}

void mgl_glConvolutionFilter1D(GLenum target, GLenum internal, GLsizei w, GLenum format, GLenum type, const GLvoid *image)
{
    CTX;
    set_filter(ctx, target, GL_CONVOLUTION_1D, internal, w, 1, format, type, image, NULL);
}

void mgl_glConvolutionFilter2D(GLenum target, GLenum internal, GLsizei w, GLsizei h, GLenum format, GLenum type, const GLvoid *image)
{
    CTX;
    set_filter(ctx, target, GL_CONVOLUTION_2D, internal, w, h, format, type, image, NULL);
}

void mgl_glSeparableFilter2D(GLenum target, GLenum internal, GLsizei w, GLsizei h, GLenum format, GLenum type, const GLvoid *row, const GLvoid *column)
{
    CTX;
    set_filter(ctx, target, GL_SEPARABLE_2D, internal, w, h, format, type, row, column);
}

static void copy_filter(struct mgl_ctx *ctx, GLenum target, GLenum wanted, GLenum internal, GLint x, GLint y, GLsizei w, GLsizei h)
{
    if (ctx->ffp->imm.active) FAIL(GL_INVALID_OPERATION);
    if (target != wanted || !valid_internal(internal)) FAIL(GL_INVALID_ENUM);
    if (w < 0 || h < 0 || w > MAX_FILTER || h > MAX_FILTER) FAIL(GL_INVALID_VALUE);
    @autoreleasepool {
        mgl_pixel *v = w && h ? read_frame(ctx, x, y, w, h, GL_RGBA) : NULL;
        store_filter(ctx, (int)(target - GL_CONVOLUTION_1D), internal, w, h,
                     v ? [NSData dataWithBytesNoCopy:v length:sizeof(*v) * (size_t)w * (size_t)h freeWhenDone:YES] : [NSData data], nil);
    }
}

void mgl_glCopyConvolutionFilter1D(GLenum target, GLenum internal, GLint x, GLint y, GLsizei w)
{
    CTX;
    MGL_LISTED(ctx, mgl_glCopyConvolutionFilter1D(target, internal, x, y, w));
    copy_filter(ctx, target, GL_CONVOLUTION_1D, internal, x, y, w, 1);
}

void mgl_glCopyConvolutionFilter2D(GLenum target, GLenum internal, GLint x, GLint y, GLsizei w, GLsizei h)
{
    CTX;
    MGL_LISTED(ctx, mgl_glCopyConvolutionFilter2D(target, internal, x, y, w, h));
    copy_filter(ctx, target, GL_CONVOLUTION_2D, internal, x, y, w, h);
}

static int filter_vector(GLenum pname) { return pname == GL_CONVOLUTION_BORDER_COLOR || pname == GL_CONVOLUTION_FILTER_SCALE || pname == GL_CONVOLUTION_FILTER_BIAS; }

void mgl_glConvolutionParameterfv(GLenum target, GLenum pname, const GLfloat *v)
{
    OUTSIDE;
    GLfloat a = v[0], b = 0, c = 0, d = 0;
    if (filter_vector(pname)) b = v[1], c = v[2], d = v[3];
    MGL_LISTED(ctx, ({ const GLfloat all[4] = {a, b, c, d}; mgl_glConvolutionParameterfv(target, pname, all); }));
    struct filter *f = filter_at(ctx, target);
    if (!f) return;
    switch (pname) {
    case GL_CONVOLUTION_BORDER_MODE:
        if (a != GL_REDUCE && a != GL_CONSTANT_BORDER && a != GL_REPLICATE_BORDER) FAIL(GL_INVALID_ENUM);
        f->border = (GLenum)a;
        break;
    case GL_CONVOLUTION_BORDER_COLOR: memcpy(f->color, v, sizeof(f->color)); break;
    case GL_CONVOLUTION_FILTER_SCALE: memcpy(f->scale, v, sizeof(f->scale)); break;
    case GL_CONVOLUTION_FILTER_BIAS: memcpy(f->bias, v, sizeof(f->bias)); break;
    default: mgl_error(ctx, GL_INVALID_ENUM); break;
    }
}

void mgl_glConvolutionParameteriv(GLenum target, GLenum pname, const GLint *v)
{
    GLfloat f[4] = {(GLfloat)v[0]};
    for (int k = 0; filter_vector(pname) && k < 4; ++k)
        f[k] = pname == GL_CONVOLUTION_BORDER_COLOR ? (GLfloat)((2.0 * v[k] + 1) / 4294967295.0) : (GLfloat)v[k];
    mgl_glConvolutionParameterfv(target, pname, f);
}

void mgl_glConvolutionParameterf(GLenum target, GLenum pname, GLfloat v)
{
    CTX;
    if (pname != GL_CONVOLUTION_BORDER_MODE) FAIL(GL_INVALID_ENUM);
    mgl_glConvolutionParameterfv(target, pname, &v);
}

void mgl_glConvolutionParameteri(GLenum target, GLenum pname, GLint v) { mgl_glConvolutionParameterf(target, pname, (GLfloat)v); }

void mgl_glGetConvolutionParameterfv(GLenum target, GLenum pname, GLfloat *out)
{
    OUTSIDE;
    struct filter *f = filter_at(ctx, target);
    if (!f) return;
    int one = target == GL_CONVOLUTION_1D;
    switch (pname) {
    case GL_CONVOLUTION_BORDER_MODE: *out = (GLfloat)f->border; return;
    case GL_CONVOLUTION_BORDER_COLOR: memcpy(out, f->color, sizeof(f->color)); return;
    case GL_CONVOLUTION_FILTER_SCALE: memcpy(out, f->scale, sizeof(f->scale)); return;
    case GL_CONVOLUTION_FILTER_BIAS: memcpy(out, f->bias, sizeof(f->bias)); return;
    case GL_CONVOLUTION_FORMAT: *out = (GLfloat)f->internal; return;
    case GL_CONVOLUTION_WIDTH: *out = (GLfloat)f->w; return;
    case GL_MAX_CONVOLUTION_WIDTH: *out = MAX_FILTER; return;
    case GL_CONVOLUTION_HEIGHT: if (!one) { *out = (GLfloat)f->h; return; } break;
    case GL_MAX_CONVOLUTION_HEIGHT: if (!one) { *out = MAX_FILTER; return; } break;
    default: break;
    }
    mgl_error(ctx, GL_INVALID_ENUM);
}

void mgl_glGetConvolutionParameteriv(GLenum target, GLenum pname, GLint *out)
{
    GLfloat v[4] = {(GLfloat)out[0]};
    CTX;
    GLenum before = ctx->error;
    mgl_glGetConvolutionParameterfv(target, pname, v);
    if (ctx->error != before) return;
    if (pname == GL_CONVOLUTION_BORDER_COLOR)
        for (int k = 0; k < 4; ++k) out[k] = (GLint)((v[k] * 4294967295.0 - 1) / 2);
    else
        for (int k = 0; k < (filter_vector(pname) ? 4 : 1); ++k) out[k] = (GLint)v[k];
}

void mgl_glGetConvolutionFilter(GLenum target, GLenum format, GLenum type, GLvoid *image)
{
    OUTSIDE;
    if (target != GL_CONVOLUTION_1D && target != GL_CONVOLUTION_2D) FAIL(GL_INVALID_ENUM);
    struct filter *f = filter_at(ctx, target);
    if (f->w && f->h) give(ctx, mgl_base_format(f->internal), f->v, f->w, f->h, format, type, image);
}

void mgl_glGetSeparableFilter(GLenum target, GLenum format, GLenum type, GLvoid *row, GLvoid *column, GLvoid *span)
{
    OUTSIDE;
    if (target != GL_SEPARABLE_2D) FAIL(GL_INVALID_ENUM);
    struct filter *f = filter_at(ctx, target);
    if (!f->w || !f->h) return;
    give(ctx, mgl_base_format(f->internal), f->v, f->w, 1, format, type, row);
    give(ctx, mgl_base_format(f->internal), f->column, f->h, 1, format, type, column);
}

/* histogram and minmax */

void mgl_glHistogram(GLenum target, GLsizei width, GLenum internal, GLboolean sink)
{
    OUTSIDE;
    int proxy = target == GL_PROXY_HISTOGRAM;
    if (!proxy) MGL_LISTED(ctx, mgl_glHistogram(target, width, internal, sink));
    if ((target != GL_HISTOGRAM && !proxy) || !valid_internal(internal) || mgl_base_format(internal) == GL_INTENSITY) FAIL(GL_INVALID_ENUM);
    if (width < 0 || (width & (width - 1))) FAIL(GL_INVALID_VALUE);
    if (width > MAX_HISTOGRAM && !proxy) FAIL(GL_TABLE_TOO_LARGE);
    struct mgl_imaging *m = imaging(ctx);
    m->histogram[proxy].internal = internal;
    m->histogram[proxy].width = width > MAX_HISTOGRAM ? 0 : width;
    if (proxy) return;
    m->histogram[0].sink = sink != 0;
    free(m->histogram[0].v);
    m->histogram[0].v = calloc((size_t)width + 1, sizeof(*m->histogram[0].v));
}

void mgl_glResetHistogram(GLenum target)
{
    OUTSIDE;
    MGL_LISTED(ctx, mgl_glResetHistogram(target));
    if (target != GL_HISTOGRAM) FAIL(GL_INVALID_ENUM);
    struct mgl_imaging *m = imaging(ctx);
    if (m->histogram[0].v) memset(m->histogram[0].v, 0, sizeof(*m->histogram[0].v) * (size_t)m->histogram[0].width);
}

static GLenum counted(GLenum format)
{
    switch (format) {
    case GL_RED: return GL_RED_INTEGER_EXT;
    case GL_GREEN: return GL_GREEN_INTEGER_EXT;
    case GL_BLUE: return GL_BLUE_INTEGER_EXT;
    case GL_ALPHA: return GL_ALPHA_INTEGER_EXT;
    case GL_RGB: return GL_RGB_INTEGER_EXT;
    case GL_RGBA: return GL_RGBA_INTEGER_EXT;
    case GL_BGR: return GL_BGR_INTEGER_EXT;
    case GL_BGRA: return GL_BGRA_INTEGER_EXT;
    case GL_LUMINANCE: return GL_LUMINANCE_INTEGER_EXT;
    case GL_LUMINANCE_ALPHA: return GL_LUMINANCE_ALPHA_INTEGER_EXT;
    default: return 0;
    }
}

void mgl_glGetHistogram(GLenum target, GLboolean reset, GLenum format, GLenum type, GLvoid *values)
{
    OUTSIDE;
    if (target != GL_HISTOGRAM || !counted(format)) FAIL(GL_INVALID_ENUM);
    struct mgl_imaging *m = imaging(ctx);
    int w = m->histogram[0].width;
    if (!w) return;
    mgl_pixel *v = malloc(sizeof(*v) * (size_t)w);
    for (int k = 0; k < w; ++k)
        for (int c = 0; c < 4; ++c) v[k][c] = m->histogram[0].v[k][c];
    pack_image(ctx, counted(format), type, v, w, 1, w, values);
    free(v);
    if (reset) mgl_glResetHistogram(target);
}

void mgl_glGetHistogramParameteriv(GLenum target, GLenum pname, GLint *out)
{
    OUTSIDE;
    int proxy = target == GL_PROXY_HISTOGRAM;
    if (target != GL_HISTOGRAM && !proxy) FAIL(GL_INVALID_ENUM);
    struct mgl_imaging *m = imaging(ctx);
    switch (pname) {
    case GL_HISTOGRAM_FORMAT: *out = (GLint)m->histogram[proxy].internal; return;
    case GL_HISTOGRAM_WIDTH: *out = m->histogram[proxy].width; return;
    case GL_HISTOGRAM_RED_SIZE: case GL_HISTOGRAM_GREEN_SIZE: case GL_HISTOGRAM_BLUE_SIZE: case GL_HISTOGRAM_ALPHA_SIZE:
    case GL_HISTOGRAM_LUMINANCE_SIZE:
        *out = m->histogram[proxy].width ? 32 : 0;
        return;
    case GL_HISTOGRAM_SINK: if (!proxy) { *out = m->histogram[0].sink; return; } break;
    default: break;
    }
    mgl_error(ctx, GL_INVALID_ENUM);
}

void mgl_glGetHistogramParameterfv(GLenum target, GLenum pname, GLfloat *out)
{
    GLint v = (GLint)*out;
    mgl_glGetHistogramParameteriv(target, pname, &v);
    *out = (GLfloat)v;
}

static void reset_minmax(struct mgl_imaging *m, unsigned which)
{
    for (int c = 0; c < 4; ++c)
        if (which & 1u << c) m->low[c] = 1, m->high[c] = 0;
}

void mgl_glMinmax(GLenum target, GLenum internal, GLboolean sink)
{
    OUTSIDE;
    MGL_LISTED(ctx, mgl_glMinmax(target, internal, sink));
    if (target != GL_MINMAX || !valid_internal(internal) || mgl_base_format(internal) == GL_INTENSITY) FAIL(GL_INVALID_ENUM);
    struct mgl_imaging *m = imaging(ctx);
    m->minmax = internal;
    m->minmax_sink = sink != 0;
    reset_minmax(m, 15);
}

void mgl_glResetMinmax(GLenum target)
{
    OUTSIDE;
    MGL_LISTED(ctx, mgl_glResetMinmax(target));
    if (target != GL_MINMAX) FAIL(GL_INVALID_ENUM);
    reset_minmax(imaging(ctx), 15);
}

void mgl_glGetMinmax(GLenum target, GLboolean reset, GLenum format, GLenum type, GLvoid *values)
{
    OUTSIDE;
    if (target != GL_MINMAX || !counted(format)) FAIL(GL_INVALID_ENUM);
    struct mgl_imaging *m = imaging(ctx);
    mgl_pixel v[2];
    memcpy(v[0], m->low, sizeof(v[0]));
    memcpy(v[1], m->high, sizeof(v[1]));
    pack_image(ctx, format, type, v, 2, 1, 2, values);
    if (reset) reset_minmax(m, format == GL_RGB || format == GL_BGR ? 7 : 15);
}

void mgl_glGetMinmaxParameteriv(GLenum target, GLenum pname, GLint *out)
{
    OUTSIDE;
    if (target != GL_MINMAX || (pname != GL_MINMAX_FORMAT && pname != GL_MINMAX_SINK)) FAIL(GL_INVALID_ENUM);
    *out = pname == GL_MINMAX_FORMAT ? (GLint)imaging(ctx)->minmax : imaging(ctx)->minmax_sink;
}

void mgl_glGetMinmaxParameterfv(GLenum target, GLenum pname, GLfloat *out)
{
    GLint v = (GLint)*out;
    mgl_glGetMinmaxParameteriv(target, pname, &v);
    *out = (GLfloat)v;
}
