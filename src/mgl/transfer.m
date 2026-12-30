#include "transfer.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Pixels between a program's memory and Metal's formats, by way of four doubles a pixel. */

struct layout {
    int n;
    signed char at[4];
    char luminance, integer, plain;
};

static int layout_of(GLenum format, struct layout *l)
{
    static const struct {
        GLenum format;
        struct layout layout;
    } all[] = {
        {GL_RGBA, {4, {0, 1, 2, 3}, 0, 0, 0}}, {GL_BGRA, {4, {2, 1, 0, 3}, 0, 0, 0}},
        {0x8000 /* GL_ABGR_EXT */, {4, {3, 2, 1, 0}, 0, 0, 0}}, {GL_RGB, {3, {0, 1, 2}, 0, 0, 0}},
        {GL_BGR, {3, {2, 1, 0}, 0, 0, 0}}, {GL_RED, {1, {0}, 0, 0, 0}}, {GL_GREEN, {1, {1}, 0, 0, 0}},
        {GL_BLUE, {1, {2}, 0, 0, 0}}, {GL_ALPHA, {1, {3}, 0, 0, 0}}, {GL_RG, {2, {0, 1}, 0, 0, 0}},
        {0x1909 /* GL_LUMINANCE */, {1, {0}, 1, 0, 0}}, {0x190A /* GL_LUMINANCE_ALPHA */, {2, {0, 3}, 1, 0, 0}},
        {0x8049 /* GL_INTENSITY */, {1, {0}, 1, 0, 0}},
        {GL_DEPTH_COMPONENT, {1, {0}, 0, 0, 0}}, {GL_STENCIL_INDEX, {1, {0}, 0, 0, 1}}, {0x1900 /* GL_COLOR_INDEX */, {1, {0}, 0, 0, 1}},
        {GL_RED_INTEGER, {1, {0}, 0, 1, 0}}, {GL_GREEN_INTEGER, {1, {1}, 0, 1, 0}}, {GL_BLUE_INTEGER, {1, {2}, 0, 1, 0}},
        {0x8D97 /* GL_ALPHA_INTEGER_EXT */, {1, {3}, 0, 1, 0}}, {GL_RGB_INTEGER, {3, {0, 1, 2}, 0, 1, 0}},
        {GL_RGBA_INTEGER, {4, {0, 1, 2, 3}, 0, 1, 0}}, {GL_BGR_INTEGER, {3, {2, 1, 0}, 0, 1, 0}},
        {GL_BGRA_INTEGER, {4, {2, 1, 0, 3}, 0, 1, 0}}, {0x8D9C, {1, {0}, 1, 1, 0}}, {0x8D9D, {2, {0, 3}, 1, 1, 0}},
        {GL_RG_INTEGER, {2, {0, 1}, 0, 1, 0}},
    };
    for (size_t k = 0; k < sizeof(all) / sizeof(all[0]); ++k)
        if (all[k].format == format) {
            *l = all[k].layout;
            return 1;
        }
    return 0;
}

int mgl_format_integer(GLenum format)
{
    struct layout l;
    return layout_of(format, &l) && l.integer;
}

struct packed {
    int bytes, n;
    unsigned char bits[4], shift[4];
};

static int packing_of(GLenum type, struct packed *p)
{
    static const struct {
        GLenum type;
        struct packed packed;
    } all[] = {
        {GL_UNSIGNED_BYTE_3_3_2, {1, 3, {3, 3, 2}, {5, 2, 0}}},
        {GL_UNSIGNED_BYTE_2_3_3_REV, {1, 3, {3, 3, 2}, {0, 3, 6}}},
        {GL_UNSIGNED_SHORT_5_6_5, {2, 3, {5, 6, 5}, {11, 5, 0}}},
        {GL_UNSIGNED_SHORT_5_6_5_REV, {2, 3, {5, 6, 5}, {0, 5, 11}}},
        {GL_UNSIGNED_SHORT_4_4_4_4, {2, 4, {4, 4, 4, 4}, {12, 8, 4, 0}}},
        {GL_UNSIGNED_SHORT_4_4_4_4_REV, {2, 4, {4, 4, 4, 4}, {0, 4, 8, 12}}},
        {GL_UNSIGNED_SHORT_5_5_5_1, {2, 4, {5, 5, 5, 1}, {11, 6, 1, 0}}},
        {GL_UNSIGNED_SHORT_1_5_5_5_REV, {2, 4, {5, 5, 5, 1}, {0, 5, 10, 15}}},
        {GL_UNSIGNED_INT_8_8_8_8, {4, 4, {8, 8, 8, 8}, {24, 16, 8, 0}}},
        {GL_UNSIGNED_INT_8_8_8_8_REV, {4, 4, {8, 8, 8, 8}, {0, 8, 16, 24}}},
        {GL_UNSIGNED_INT_10_10_10_2, {4, 4, {10, 10, 10, 2}, {22, 12, 2, 0}}},
        {GL_UNSIGNED_INT_2_10_10_10_REV, {4, 4, {10, 10, 10, 2}, {0, 10, 20, 30}}},
    };
    for (size_t k = 0; k < sizeof(all) / sizeof(all[0]); ++k)
        if (all[k].type == type) {
            *p = all[k].packed;
            return 1;
        }
    return 0;
}

static double load_component(const uint8_t *p, GLenum type, int k, int whole)
{
    switch (type) {
    case GL_UNSIGNED_BYTE: return whole ? p[k] : p[k] / 255.0;
    case GL_BYTE: return whole ? (int8_t)p[k] : (2.0 * (int8_t)p[k] + 1) / 255.0;
    case GL_UNSIGNED_SHORT: { uint16_t v; memcpy(&v, p + 2 * k, 2); return whole ? v : v / 65535.0; }
    case GL_SHORT: { int16_t v; memcpy(&v, p + 2 * k, 2); return whole ? v : (2.0 * v + 1) / 65535.0; }
    case GL_UNSIGNED_INT: { uint32_t v; memcpy(&v, p + 4 * k, 4); return whole ? v : v / 4294967295.0; }
    case GL_INT: { int32_t v; memcpy(&v, p + 4 * k, 4); return whole ? v : (2.0 * v + 1) / 4294967295.0; }
    case GL_HALF_FLOAT: { __fp16 v; memcpy(&v, p + 2 * k, 2); return (double)v; }
    case GL_FLOAT: { float v; memcpy(&v, p + 4 * k, 4); return v; }
    default: return 0;
    }
}

static double limited(double v, double low, double high) { return v >= low ? v <= high ? v : high : low; }

static void store_component(uint8_t *p, GLenum type, int k, int whole, double v)
{
    switch (type) {
    case GL_UNSIGNED_BYTE: p[k] = (uint8_t)(whole ? limited(v, 0, 255) : limited(v, 0, 1) * 255 + 0.5); break;
    case GL_BYTE: ((int8_t *)p)[k] = (int8_t)(whole ? limited(v, -128, 127) : lround((limited(v, -1, 1) * 255 - 1) / 2)); break;
    case GL_UNSIGNED_SHORT: { uint16_t x = (uint16_t)(whole ? limited(v, 0, 65535) : limited(v, 0, 1) * 65535 + 0.5); memcpy(p + 2 * k, &x, 2); break; }
    case GL_SHORT: { int16_t x = (int16_t)(whole ? limited(v, -32768, 32767) : lround((limited(v, -1, 1) * 65535 - 1) / 2)); memcpy(p + 2 * k, &x, 2); break; }
    case GL_UNSIGNED_INT: { uint32_t x = (uint32_t)(whole ? limited(v, 0, 4294967295.0) : limited(v, 0, 1) * 4294967295.0); memcpy(p + 4 * k, &x, 4); break; }
    case GL_INT: { int32_t x = (int32_t)(whole ? limited(v, -2147483648.0, 2147483647) : limited((limited(v, -1, 1) * 4294967295.0 - 1) / 2, -2147483648.0, 2147483647)); memcpy(p + 4 * k, &x, 4); break; }
    case GL_HALF_FLOAT: { __fp16 x = (__fp16)v; memcpy(p + 2 * k, &x, 2); break; }
    case GL_FLOAT: { float x = (float)v; memcpy(p + 4 * k, &x, 4); break; }
    default: break;
    }
}

static double small_float(uint32_t v, int mantissa)
{
    uint32_t e = v >> mantissa & 31, m = v & ((1u << mantissa) - 1);
    if (!e) return ldexp(m, -14 - mantissa);
    if (e == 31) return m ? NAN : INFINITY;
    return ldexp((double)(m | 1u << mantissa), (int)e - 15 - mantissa);
}

static uint32_t to_small_float(double v, int mantissa)
{
    if (!(v > 0)) return 0;
    int e;
    double m = frexp(v, &e);
    e += 14;
    if (e >= 31) return 30u << mantissa | ((1u << mantissa) - 1);
    if (e < 1) return (uint32_t)ldexp(v, 14 + mantissa);
    return (uint32_t)e << mantissa | ((uint32_t)ldexp(m, mantissa + 1) & ((1u << mantissa) - 1));
}

static void load_shared_exponent(uint32_t v, double *c)
{
    for (int k = 0; k < 3; ++k) c[k] = ldexp((double)(v >> 9 * k & 511), (int)(v >> 27) - 24);
}

static uint32_t to_shared_exponent(const double *c)
{
    double v[3], top = 0;
    for (int k = 0; k < 3; ++k) {
        v[k] = limited(c[k], 0, 65408);
        if (v[k] > top) top = v[k];
    }
    int e = top > 0 ? (int)floor(log2(top)) : -16;
    e = (e < -16 ? -16 : e) + 16;
    if (floor(ldexp(top, 24 - e) + 0.5) >= 512) ++e;
    uint32_t out = (uint32_t)e << 27;
    for (int k = 0; k < 3; ++k) out |= (uint32_t)(ldexp(v[k], 24 - e) + 0.5) << 9 * k;
    return out;
}

int mgl_unpack_row(GLenum format, GLenum type, const uint8_t *in, int w, mgl_pixel *out)
{
    struct layout l;
    struct packed p;
    if (!layout_of(format, &l)) return 0;
    int packed = packing_of(type, &p), size = mgl_pixel_size(format, type), whole = l.integer || l.plain;
    int floats = type == GL_UNSIGNED_INT_10F_11F_11F_REV, shared = type == GL_UNSIGNED_INT_5_9_9_9_REV;
    if (packed && p.n != l.n) return 0;
    if ((floats || shared) && l.n != 3) return 0;
    for (int x = 0; x < w; ++x, in += size) {
        double c[4] = {0, 0, 0, 1};
        if (packed) {
            uint32_t v = 0;
            memcpy(&v, in, (size_t)p.bytes);
            for (int k = 0; k < p.n; ++k) {
                uint32_t most = (1u << p.bits[k]) - 1, f = v >> p.shift[k] & most;
                c[k] = whole ? f : (double)f / most;
            }
        } else if (floats || shared) {
            uint32_t v;
            memcpy(&v, in, 4);
            if (shared) load_shared_exponent(v, c);
            else {
                c[0] = small_float(v & 0x7ff, 6);
                c[1] = small_float(v >> 11 & 0x7ff, 6);
                c[2] = small_float(v >> 22, 5);
            }
        } else {
            for (int k = 0; k < l.n; ++k) c[k] = load_component(in, type, k, whole);
        }
        double *o = out[x];
        o[0] = o[1] = o[2] = 0;
        o[3] = 1;
        if (l.luminance) {
            o[0] = o[1] = o[2] = c[0];
            if (l.n == 2) o[3] = c[1];
        } else {
            for (int k = 0; k < l.n; ++k) o[l.at[k]] = c[k];
        }
    }
    return 1;
}

int mgl_pack_row(GLenum format, GLenum type, const mgl_pixel *in, int w, uint8_t *out)
{
    struct layout l;
    struct packed p;
    if (!layout_of(format, &l)) return 0;
    int packed = packing_of(type, &p), size = mgl_pixel_size(format, type), whole = l.integer || l.plain;
    int floats = type == GL_UNSIGNED_INT_10F_11F_11F_REV, shared = type == GL_UNSIGNED_INT_5_9_9_9_REV;
    if (packed && p.n != l.n) return 0;
    if ((floats || shared) && l.n != 3) return 0;
    for (int x = 0; x < w; ++x, out += size) {
        double c[4];
        for (int k = 0; k < l.n; ++k) c[k] = in[x][l.at[k]];
        if (packed) {
            uint32_t v = 0;
            for (int k = 0; k < p.n; ++k) {
                uint32_t most = (1u << p.bits[k]) - 1;
                v |= (uint32_t)(whole ? limited(c[k], 0, most) : limited(c[k], 0, 1) * most + 0.5) << p.shift[k];
            }
            memcpy(out, &v, (size_t)p.bytes);
        } else if (floats || shared) {
            uint32_t v = shared ? to_shared_exponent(c) : to_small_float(c[0], 6) | to_small_float(c[1], 6) << 11 | to_small_float(c[2], 5) << 22;
            memcpy(out, &v, 4);
        } else {
            for (int k = 0; k < l.n; ++k) store_component(out, type, k, whole, c[k]);
        }
    }
    return 1;
}

/* Metal's formats */

struct texel {
    int n;
    GLenum type;
    char integer, swapped, signed_norm;
};

static int texel_of(MTLPixelFormat f, struct texel *t)
{
    *t = (struct texel){4, GL_UNSIGNED_BYTE, 0, 0, 0};
    switch (f) {
    case MTLPixelFormatRGBA8Unorm: case MTLPixelFormatRGBA8Unorm_sRGB: return 1;
    case MTLPixelFormatBGRA8Unorm: case MTLPixelFormatBGRA8Unorm_sRGB: t->swapped = 1; return 1;
    case MTLPixelFormatR8Unorm: case MTLPixelFormatR8Unorm_sRGB: case MTLPixelFormatA8Unorm: t->n = 1; return 1;
    case MTLPixelFormatRG8Unorm: t->n = 2; return 1;
    case MTLPixelFormatR16Unorm: *t = (struct texel){1, GL_UNSIGNED_SHORT, 0, 0, 0}; return 1;
    case MTLPixelFormatRG16Unorm: *t = (struct texel){2, GL_UNSIGNED_SHORT, 0, 0, 0}; return 1;
    case MTLPixelFormatRGBA16Unorm: *t = (struct texel){4, GL_UNSIGNED_SHORT, 0, 0, 0}; return 1;
    case MTLPixelFormatR8Snorm: *t = (struct texel){1, GL_BYTE, 0, 0, 1}; return 1;
    case MTLPixelFormatRG8Snorm: *t = (struct texel){2, GL_BYTE, 0, 0, 1}; return 1;
    case MTLPixelFormatRGBA8Snorm: *t = (struct texel){4, GL_BYTE, 0, 0, 1}; return 1;
    case MTLPixelFormatR16Float: *t = (struct texel){1, GL_HALF_FLOAT, 0, 0, 0}; return 1;
    case MTLPixelFormatRG16Float: *t = (struct texel){2, GL_HALF_FLOAT, 0, 0, 0}; return 1;
    case MTLPixelFormatRGBA16Float: *t = (struct texel){4, GL_HALF_FLOAT, 0, 0, 0}; return 1;
    case MTLPixelFormatR32Float: case MTLPixelFormatDepth32Float: *t = (struct texel){1, GL_FLOAT, 0, 0, 0}; return 1;
    case MTLPixelFormatRG32Float: *t = (struct texel){2, GL_FLOAT, 0, 0, 0}; return 1;
    case MTLPixelFormatRGBA32Float: *t = (struct texel){4, GL_FLOAT, 0, 0, 0}; return 1;
    case MTLPixelFormatDepth16Unorm: *t = (struct texel){1, GL_UNSIGNED_SHORT, 0, 0, 0}; return 1;
    case MTLPixelFormatR8Uint: *t = (struct texel){1, GL_UNSIGNED_BYTE, 1, 0, 0}; return 1;
    case MTLPixelFormatRG8Uint: *t = (struct texel){2, GL_UNSIGNED_BYTE, 1, 0, 0}; return 1;
    case MTLPixelFormatRGBA8Uint: *t = (struct texel){4, GL_UNSIGNED_BYTE, 1, 0, 0}; return 1;
    case MTLPixelFormatR8Sint: *t = (struct texel){1, GL_BYTE, 1, 0, 0}; return 1;
    case MTLPixelFormatRG8Sint: *t = (struct texel){2, GL_BYTE, 1, 0, 0}; return 1;
    case MTLPixelFormatRGBA8Sint: *t = (struct texel){4, GL_BYTE, 1, 0, 0}; return 1;
    case MTLPixelFormatR16Uint: *t = (struct texel){1, GL_UNSIGNED_SHORT, 1, 0, 0}; return 1;
    case MTLPixelFormatRG16Uint: *t = (struct texel){2, GL_UNSIGNED_SHORT, 1, 0, 0}; return 1;
    case MTLPixelFormatRGBA16Uint: *t = (struct texel){4, GL_UNSIGNED_SHORT, 1, 0, 0}; return 1;
    case MTLPixelFormatR16Sint: *t = (struct texel){1, GL_SHORT, 1, 0, 0}; return 1;
    case MTLPixelFormatRG16Sint: *t = (struct texel){2, GL_SHORT, 1, 0, 0}; return 1;
    case MTLPixelFormatRGBA16Sint: *t = (struct texel){4, GL_SHORT, 1, 0, 0}; return 1;
    case MTLPixelFormatR32Uint: *t = (struct texel){1, GL_UNSIGNED_INT, 1, 0, 0}; return 1;
    case MTLPixelFormatRG32Uint: *t = (struct texel){2, GL_UNSIGNED_INT, 1, 0, 0}; return 1;
    case MTLPixelFormatRGBA32Uint: *t = (struct texel){4, GL_UNSIGNED_INT, 1, 0, 0}; return 1;
    case MTLPixelFormatR32Sint: *t = (struct texel){1, GL_INT, 1, 0, 0}; return 1;
    case MTLPixelFormatRG32Sint: *t = (struct texel){2, GL_INT, 1, 0, 0}; return 1;
    case MTLPixelFormatRGBA32Sint: *t = (struct texel){4, GL_INT, 1, 0, 0}; return 1;
    case MTLPixelFormatRGB10A2Unorm: *t = (struct texel){4, GL_UNSIGNED_INT_2_10_10_10_REV, 0, 0, 0}; return 1;
    case MTLPixelFormatRGB10A2Uint: *t = (struct texel){4, GL_UNSIGNED_INT_2_10_10_10_REV, 1, 0, 0}; return 1;
    case MTLPixelFormatRG11B10Float: *t = (struct texel){3, GL_UNSIGNED_INT_10F_11F_11F_REV, 0, 0, 0}; return 1;
    case MTLPixelFormatRGB9E5Float: *t = (struct texel){3, GL_UNSIGNED_INT_5_9_9_9_REV, 0, 0, 0}; return 1;
    default: return 0;
    }
}

int mgl_format_signed(MTLPixelFormat format)
{
    struct texel t;
    return texel_of(format, &t) && (t.type == GL_BYTE || t.type == GL_SHORT || t.type == GL_INT);
}

int mgl_metal_integer(MTLPixelFormat format)
{
    struct texel t;
    return texel_of(format, &t) && t.integer;
}

static int block_signed(MTLPixelFormat f);

static GLenum plain_format(const struct texel *t)
{
    static const GLenum color[] = {GL_RED, GL_RG, GL_RGB, GL_RGBA}, integer[] = {GL_RED_INTEGER, GL_RG_INTEGER, GL_RGB_INTEGER, GL_RGBA_INTEGER};
    if (t->swapped) return GL_BGRA;
    return t->integer ? integer[t->n - 1] : color[t->n - 1];
}

GLenum mgl_base_format(GLenum internal)
{
    switch (internal) {
    case 0x1906: case 0x803B: case 0x803C: case 0x803D: case 0x803E: case 0x84E9: case 0x8816: case 0x881C:
    case 0x8D72: case 0x8D78: case 0x8D7E: case 0x8D84: case 0x8D8A: case 0x8D90:
        return GL_ALPHA;
    case 1: case 0x1909: case 0x803F: case 0x8040: case 0x8041: case 0x8042: case 0x84EA: case 0x8C46: case 0x8C47: case 0x8C4A:
    case 0x8818: case 0x881E: case 0x8D74: case 0x8D7A: case 0x8D80: case 0x8D86: case 0x8D8C: case 0x8D92:
        return 0x1909;
    case 2: case 0x190A: case 0x8043: case 0x8044: case 0x8045: case 0x8046: case 0x8047: case 0x8048: case 0x84EB: case 0x8C44: case 0x8C45:
    case 0x8C4B: case 0x8819: case 0x881F: case 0x8837: case 0x8D75: case 0x8D7B: case 0x8D81: case 0x8D87: case 0x8D8D: case 0x8D93:
        return 0x190A;
    case 0x8049: case 0x804A: case 0x804B: case 0x804C: case 0x804D: case 0x84EC: case 0x8817: case 0x881D:
    case 0x8D73: case 0x8D79: case 0x8D7F: case 0x8D85: case 0x8D8B: case 0x8D91:
        return 0x8049;
    case GL_RED: case GL_R8: case GL_R16: case GL_R16F: case GL_R32F: case GL_R8I: case GL_R8UI: case GL_R16I: case GL_R16UI: case GL_R32I:
    case GL_R32UI: case GL_R8_SNORM: case GL_COMPRESSED_RED: case GL_COMPRESSED_RED_RGTC1: case GL_COMPRESSED_SIGNED_RED_RGTC1:
        return GL_RED;
    case GL_RG: case GL_RG8: case GL_RG16: case GL_RG16F: case GL_RG32F: case GL_RG8I: case GL_RG8UI: case GL_RG16I: case GL_RG16UI:
    case GL_RG32I: case GL_RG32UI: case GL_RG8_SNORM: case GL_COMPRESSED_RG: case GL_COMPRESSED_RG_RGTC2: case GL_COMPRESSED_SIGNED_RG_RGTC2:
        return GL_RG;
    case 3: case GL_RGB: case GL_BGR: case GL_R3_G3_B2: case GL_RGB4: case GL_RGB5: case GL_RGB8: case GL_RGB10: case GL_RGB12: case GL_RGB16:
    case 0x8D62: case GL_SRGB: case GL_SRGB8: case GL_COMPRESSED_RGB: case GL_COMPRESSED_SRGB: case GL_COMPRESSED_RGB_S3TC_DXT1_EXT: case 0x8C4C:
    case GL_RGB16F: case GL_RGB32F: case GL_RGB8I: case GL_RGB8UI: case GL_RGB16I: case GL_RGB16UI: case GL_RGB32I: case GL_RGB32UI:
    case GL_RGB8_SNORM: case GL_R11F_G11F_B10F: case GL_RGB9_E5:
        return GL_RGB;
    case GL_DEPTH_COMPONENT: case GL_DEPTH_COMPONENT16: case GL_DEPTH_COMPONENT24: case GL_DEPTH_COMPONENT32: case GL_DEPTH_COMPONENT32F:
        return GL_DEPTH_COMPONENT;
    case GL_DEPTH_STENCIL: case GL_DEPTH24_STENCIL8: case GL_DEPTH32F_STENCIL8: return GL_DEPTH_STENCIL;
    default: return GL_RGBA;
    }
}

int mgl_same_pixels(MTLPixelFormat dst, GLenum format, GLenum type)
{
    struct texel t;
    struct layout l;
    if (!texel_of(dst, &t) || t.type != type || !layout_of(format, &l) || t.n != l.n || t.integer != l.integer) return 0;
    if (t.swapped) return format == GL_BGRA;
    return l.n == 1 ? l.at[0] == 0 || l.at[0] == 3 : l.n == 2 || (l.at[0] == 0 && l.at[2] == 2);
}

GLenum mgl_sized_format(GLenum internal)
{
    switch (internal) {
    case 1: case 0x1909: case 0x84EA: return 0x8040;
    case 2: case 0x190A: case 0x84EB: return 0x8045;
    case 3: case GL_RGB: case GL_BGR: case GL_COMPRESSED_RGB: return GL_RGB8;
    case 4: case GL_RGBA: case GL_BGRA: case GL_COMPRESSED_RGBA: return GL_RGBA8;
    case 0x1906: case 0x84E9: return 0x803C;
    case 0x8049: case 0x84EC: return 0x804B;
    case GL_RED: return GL_R8;
    case GL_RG: return GL_RG8;
    case GL_COMPRESSED_RED: return GL_COMPRESSED_RED_RGTC1;
    case GL_COMPRESSED_RG: return GL_COMPRESSED_RG_RGTC2;
    case GL_SRGB: case GL_COMPRESSED_SRGB: return GL_SRGB8;
    case GL_SRGB_ALPHA: case GL_COMPRESSED_SRGB_ALPHA: return GL_SRGB8_ALPHA8;
    case 0x8C44: case 0x8C4B: return 0x8C45;
    case 0x8C46: case 0x8C4A: return 0x8C47;
    case GL_DEPTH_COMPONENT: return GL_DEPTH_COMPONENT32;
    case GL_DEPTH_STENCIL: return GL_DEPTH24_STENCIL8;
    default: return internal;
    }
}

int mgl_channel_bits(GLenum internal, GLenum pname)
{
    static const struct {
        GLenum format;
        unsigned char bits[4];
    } odd[] = {
        {GL_R3_G3_B2, {5, 6, 5, 0}}, {GL_RGB4, {5, 6, 5, 0}}, {GL_RGB5, {5, 6, 5, 0}}, {0x8D62, {5, 6, 5, 0}}, {GL_RGB10, {10, 10, 10, 0}},
        {GL_RGB12, {12, 12, 12, 0}}, {GL_RGBA4, {4, 4, 4, 4}}, {GL_RGB5_A1, {5, 5, 5, 1}}, {GL_RGB10_A2, {10, 10, 10, 2}},
        {GL_RGB10_A2UI, {10, 10, 10, 2}}, {GL_RGBA12, {12, 12, 12, 12}}, {GL_R11F_G11F_B10F, {11, 11, 10, 0}}, {GL_RGB9_E5, {9, 9, 9, 0}},
        {GL_COMPRESSED_RGB_S3TC_DXT1_EXT, {5, 6, 5, 0}}, {GL_COMPRESSED_RGBA_S3TC_DXT1_EXT, {5, 6, 5, 1}},
        {GL_COMPRESSED_RGBA_S3TC_DXT3_EXT, {5, 6, 5, 4}}, {GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, {5, 6, 5, 8}}, {0x8C4C, {5, 6, 5, 0}},
        {0x8C4D, {5, 6, 5, 1}}, {0x8C4E, {5, 6, 5, 4}}, {0x8C4F, {5, 6, 5, 8}},
    };
    GLenum base = mgl_base_format(internal), has[4] = {GL_TEXTURE_RED_SIZE, GL_TEXTURE_GREEN_SIZE, GL_TEXTURE_BLUE_SIZE, GL_TEXTURE_ALPHA_SIZE};
    MTLPixelFormat f = mgl_pixel_format(internal);
    if (f == MTLPixelFormatInvalid) return 0;
    if (mgl_format_is_depth(f)) {
        if (pname == GL_TEXTURE_STENCIL_SIZE) return mgl_format_has_stencil(f) ? 8 : 0;
        if (pname != GL_TEXTURE_DEPTH_SIZE || f == MTLPixelFormatStencil8) return 0;
        return f == MTLPixelFormatDepth16Unorm ? 16 : internal == GL_DEPTH24_STENCIL8 || internal == GL_DEPTH_STENCIL ? 24 : 32;
    }
    for (size_t k = 0; k < sizeof(odd) / sizeof(odd[0]); ++k)
        if (odd[k].format == internal) {
            for (int c = 0; c < 4; ++c)
                if (pname == has[c]) return odd[k].bits[c];
            return 0;
        }
    struct texel t;
    int bits = !texel_of(f, &t) ? 8 : mgl_texel_bytes(f) * 8 / t.n;
    switch (pname) {
    case GL_TEXTURE_RED_SIZE: return base == GL_RED || base == GL_RG || base == GL_RGB || base == GL_RGBA ? bits : 0;
    case GL_TEXTURE_GREEN_SIZE: return base == GL_RG || base == GL_RGB || base == GL_RGBA ? bits : 0;
    case GL_TEXTURE_BLUE_SIZE: return base == GL_RGB || base == GL_RGBA ? bits : 0;
    case GL_TEXTURE_ALPHA_SIZE: return base == GL_ALPHA || base == 0x190A || base == GL_RGBA ? bits : 0;
    case 0x8060: return base == 0x1909 || base == 0x190A ? bits : 0;
    case 0x8061: return base == 0x8049 ? bits : 0;
    default: return 0;
    }
}

int mgl_channel_type(GLenum internal, GLenum pname)
{
    static const GLenum sizes[7] = {GL_TEXTURE_RED_SIZE, GL_TEXTURE_GREEN_SIZE, GL_TEXTURE_BLUE_SIZE, GL_TEXTURE_ALPHA_SIZE, 0x8060, 0x8061, GL_TEXTURE_DEPTH_SIZE};
    struct texel t;
    MTLPixelFormat f = mgl_pixel_format(internal);
    if (!mgl_channel_bits(internal, sizes[pname - GL_TEXTURE_RED_TYPE])) return GL_NONE;
    if (mgl_format_is_depth(f)) return internal == GL_DEPTH_COMPONENT32F || internal == GL_DEPTH32F_STENCIL8 ? GL_FLOAT : GL_UNSIGNED_NORMALIZED;
    if (!texel_of(f, &t)) return block_signed(f) ? GL_SIGNED_NORMALIZED : GL_UNSIGNED_NORMALIZED;
    if (t.integer) return mgl_format_signed(f) ? GL_INT : GL_UNSIGNED_INT;
    if (t.signed_norm) return GL_SIGNED_NORMALIZED;
    return t.type == GL_FLOAT || t.type == GL_HALF_FLOAT || t.type == GL_UNSIGNED_INT_10F_11F_11F_REV || t.type == GL_UNSIGNED_INT_5_9_9_9_REV ? GL_FLOAT : GL_UNSIGNED_NORMALIZED;
}

int mgl_load_row(MTLPixelFormat format, const uint8_t *in, int w, mgl_pixel *out)
{
    struct texel t;
    if (!texel_of(format, &t)) return 0;
    if (!t.signed_norm) return mgl_unpack_row(plain_format(&t), t.type, in, w, out);
    for (int x = 0; x < w; ++x)
        for (int k = 0; k < 4; ++k) {
            int8_t v = k < t.n ? (int8_t)in[x * t.n + k] : 0;
            out[x][k] = k < t.n ? (v < -127 ? -1 : v / 127.0) : k == 3;
        }
    return 1;
}

int mgl_store_row(MTLPixelFormat format, const mgl_pixel *in, int w, uint8_t *out)
{
    struct texel t;
    if (!texel_of(format, &t)) return 0;
    if (!t.signed_norm) return mgl_pack_row(plain_format(&t), t.type, in, w, out);
    for (int x = 0; x < w; ++x)
        for (int k = 0; k < t.n; ++k) out[x * t.n + k] = (uint8_t)(int8_t)lround(limited(in[x][k], -1, 1) * 127);
    return 1;
}

/* Between the RGBA a program sees and the channels a texture of this internal format keeps. */

void mgl_to_channels(GLenum internal, mgl_pixel *row, int w)
{
    GLenum base = mgl_base_format(internal);
    if (base == GL_ALPHA)
        for (int x = 0; x < w; ++x) row[x][0] = row[x][3];
    else if (base == 0x190A)
        for (int x = 0; x < w; ++x) row[x][1] = row[x][3];
    else if (base == GL_RGB)
        for (int x = 0; x < w; ++x) row[x][3] = 1;
}

void mgl_from_channels(GLenum internal, mgl_pixel *row, int w)
{
    GLenum base = mgl_base_format(internal);
    for (int x = 0; x < w; ++x) {
        double *p = row[x];
        switch (base) {
        case GL_ALPHA: p[3] = p[0]; p[0] = p[1] = p[2] = 0; break;
        case 0x190A: p[3] = p[1]; p[1] = p[2] = 0; break;
        case 0x1909: case 0x8049: case GL_RED: p[1] = p[2] = 0; p[3] = 1; break;
        case GL_RG: p[2] = 0; p[3] = 1; break;
        case GL_RGB: p[3] = 1; break;
        default: break;
        }
    }
}

/* the block formats */

static int block_kind(MTLPixelFormat f)
{
    switch (f) {
    case MTLPixelFormatBC1_RGBA: case MTLPixelFormatBC1_RGBA_sRGB: return 1;
    case MTLPixelFormatBC2_RGBA: case MTLPixelFormatBC2_RGBA_sRGB: return 2;
    case MTLPixelFormatBC3_RGBA: case MTLPixelFormatBC3_RGBA_sRGB: return 3;
    case MTLPixelFormatBC4_RUnorm: case MTLPixelFormatBC4_RSnorm: return 4;
    case MTLPixelFormatBC5_RGUnorm: case MTLPixelFormatBC5_RGSnorm: return 5;
    default: return 0;
    }
}

static int block_signed(MTLPixelFormat f) { return f == MTLPixelFormatBC4_RSnorm || f == MTLPixelFormatBC5_RGSnorm; }

static void color_of(uint16_t v, double *c)
{
    c[0] = (v >> 11) / 31.0;
    c[1] = (v >> 5 & 63) / 63.0;
    c[2] = (v & 31) / 31.0;
}

static int palette(uint16_t a, uint16_t b, int opaque, double p[4][3])
{
    int four = opaque || a > b;
    color_of(a, p[0]);
    color_of(b, p[1]);
    for (int k = 0; k < 3; ++k) {
        p[2][k] = four ? (2 * p[0][k] + p[1][k]) / 3 : (p[0][k] + p[1][k]) / 2;
        p[3][k] = four ? (p[0][k] + 2 * p[1][k]) / 3 : 0;
    }
    return four;
}

static void ramp(int a, int b, int is_signed, double p[8])
{
    double most = is_signed ? 127.0 : 255.0, x = a / most, y = b / most;
    if (is_signed) {
        x = x < -1 ? -1 : x;
        y = y < -1 ? -1 : y;
    }
    p[0] = x;
    p[1] = y;
    int steps = a > b ? 7 : 5;
    for (int k = 1; k < steps; ++k) p[k + 1] = ((steps - k) * x + k * y) / steps;
    if (steps == 5) {
        p[6] = is_signed ? -1 : 0;
        p[7] = 1;
    }
}

static void load_ramp(const uint8_t *in, int is_signed, mgl_pixel *out, int channel)
{
    double p[8];
    uint64_t bits = 0;
    ramp(is_signed ? (int8_t)in[0] : in[0], is_signed ? (int8_t)in[1] : in[1], is_signed, p);
    for (int k = 0; k < 6; ++k) bits |= (uint64_t)in[2 + k] << 8 * k;
    for (int k = 0; k < 16; ++k) out[k][channel] = p[bits >> 3 * k & 7];
}

int mgl_load_block(MTLPixelFormat format, const uint8_t *in, mgl_pixel out[16])
{
    int kind = block_kind(format), is_signed = block_signed(format);
    if (!kind) return 0;
    for (int k = 0; k < 16; ++k) {
        out[k][0] = out[k][1] = out[k][2] = 0;
        out[k][3] = 1;
    }
    if (kind >= 4) {
        load_ramp(in, is_signed, out, 0);
        if (kind == 5) load_ramp(in + 8, is_signed, out, 1);
        return 1;
    }
    const uint8_t *color = kind == 1 ? in : in + 8;
    double p[4][3];
    int four = palette((uint16_t)(color[0] | color[1] << 8), (uint16_t)(color[2] | color[3] << 8), kind != 1, p);
    for (int k = 0; k < 16; ++k) {
        int index = color[4 + k / 4] >> 2 * (k % 4) & 3;
        memcpy(out[k], p[index], sizeof(p[index]));
        if (!four && index == 3) out[k][3] = 0;
        if (kind == 2) out[k][3] = (in[k / 2] >> 4 * (k % 2) & 15) / 15.0;
    }
    if (kind == 3) load_ramp(in, 0, out, 3);
    return 1;
}

static void store_ramp(const mgl_pixel in[16], int channel, int is_signed, uint8_t *out)
{
    double least = 1, most = is_signed ? -1 : 0, p[8];
    for (int k = 0; k < 16; ++k) {
        double v = limited(in[k][channel], is_signed ? -1 : 0, 1);
        least = v < least ? v : least;
        most = v > most ? v : most;
    }
    int a = (int)lround(most * (is_signed ? 127 : 255)), b = (int)lround(least * (is_signed ? 127 : 255));
    uint64_t bits = 0;
    ramp(a, b, is_signed, p);
    if (a != b)
        for (int k = 0; k < 16; ++k) {
            int best = 0;
            for (int j = 1; j < 8; ++j)
                if (fabs(p[j] - in[k][channel]) < fabs(p[best] - in[k][channel])) best = j;
            bits |= (uint64_t)best << 3 * k;
        }
    out[0] = (uint8_t)a;
    out[1] = (uint8_t)b;
    for (int k = 0; k < 6; ++k) out[2 + k] = (uint8_t)(bits >> 8 * k);
}

static uint16_t near_color(const double *c)
{
    return (uint16_t)((int)(limited(c[0], 0, 1) * 31 + 0.5) << 11 | (int)(limited(c[1], 0, 1) * 63 + 0.5) << 5 | (int)(limited(c[2], 0, 1) * 31 + 0.5));
}

static double match(const mgl_pixel in[16], unsigned clear, uint16_t a, uint16_t b, int opaque, uint32_t *bits)
{
    double p[4][3], total = 0;
    int choices = palette(a, b, opaque, p) ? 4 : 3;
    *bits = 0;
    for (int k = 0; k < 16; ++k) {
        int best = 3;
        if (!(clear >> k & 1)) {
            double least = INFINITY;
            for (int j = 0; j < choices; ++j) {
                double d = 0;
                for (int c = 0; c < 3; ++c) d += (in[k][c] - p[j][c]) * (in[k][c] - p[j][c]);
                if (d < least) {
                    least = d;
                    best = j;
                }
            }
            total += least;
        }
        *bits |= (uint32_t)best << 2 * k;
    }
    return total;
}

/* The two end colors lie along the direction in which the block's colors spread most, then least squares moves them. */
static void store_colors(const mgl_pixel in[16], unsigned clear, int opaque, uint8_t *out)
{
    double mean[3] = {0}, spread[3][3] = {{0}}, axis[3] = {1, 1, 1}, ends[2][3];
    int n = 0;
    for (int k = 0; k < 16; ++k)
        if (!(clear >> k & 1)) {
            for (int c = 0; c < 3; ++c) mean[c] += in[k][c];
            ++n;
        }
    uint16_t a = 0, b = 0;
    uint32_t bits = 0xffffffff;
    if (n) {
        for (int c = 0; c < 3; ++c) mean[c] /= n;
        for (int k = 0; k < 16; ++k)
            for (int i = 0; i < 3 && !(clear >> k & 1); ++i)
                for (int j = 0; j < 3; ++j) spread[i][j] += (in[k][i] - mean[i]) * (in[k][j] - mean[j]);
        for (int turn = 0; turn < 8; ++turn) {
            double next[3] = {0}, size = 0;
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j) next[i] += spread[i][j] * axis[j];
            for (int i = 0; i < 3; ++i) size = fmax(size, fabs(next[i]));
            if (size < 1e-12) break;
            for (int i = 0; i < 3; ++i) axis[i] = next[i] / size;
        }
        double length = axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2], low = 0, high = 0;
        for (int k = 0; k < 16; ++k) {
            if (clear >> k & 1) continue;
            double d = 0;
            for (int c = 0; c < 3; ++c) d += (in[k][c] - mean[c]) * axis[c];
            low = fmin(low, d / length);
            high = fmax(high, d / length);
        }
        for (int c = 0; c < 3; ++c) {
            ends[0][c] = mean[c] + axis[c] * high;
            ends[1][c] = mean[c] + axis[c] * low;
        }
        double least = INFINITY;
        for (int turn = 0; turn < 4; ++turn) {
            uint16_t x = near_color(ends[0]), y = near_color(ends[1]);
            if (clear ? x > y : x < y) {
                uint16_t swap = x;
                x = y;
                y = swap;
            }
            uint32_t chosen;
            double error = match(in, clear, x, y, opaque, &chosen);
            if (error >= least) break;
            least = error;
            a = x;
            b = y;
            bits = chosen;
            static const double four[4] = {1, 0, 2 / 3.0, 1 / 3.0}, three[4] = {1, 0, 0.5, 0};
            const double *share = opaque || x > y ? four : three;
            double aa = 0, ab = 0, bb = 0, at[3] = {0}, bt[3] = {0};
            for (int k = 0; k < 16; ++k) {
                if (clear >> k & 1) continue;
                double s = share[chosen >> 2 * k & 3], r = 1 - s;
                aa += s * s;
                ab += s * r;
                bb += r * r;
                for (int c = 0; c < 3; ++c) {
                    at[c] += s * in[k][c];
                    bt[c] += r * in[k][c];
                }
            }
            double whole = aa * bb - ab * ab;
            if (fabs(whole) < 1e-9) break;
            for (int c = 0; c < 3; ++c) {
                ends[0][c] = (at[c] * bb - bt[c] * ab) / whole;
                ends[1][c] = (bt[c] * aa - at[c] * ab) / whole;
            }
        }
    }
    const uint8_t bytes[8] = {(uint8_t)a, (uint8_t)(a >> 8), (uint8_t)b, (uint8_t)(b >> 8), (uint8_t)bits, (uint8_t)(bits >> 8), (uint8_t)(bits >> 16), (uint8_t)(bits >> 24)};
    memcpy(out, bytes, 8);
}

int mgl_store_block(GLenum internal, MTLPixelFormat format, const mgl_pixel in[16], uint8_t *out)
{
    int kind = block_kind(format), is_signed = block_signed(format);
    if (!kind) return 0;
    if (kind >= 4) {
        store_ramp(in, 0, is_signed, out);
        if (kind == 5) store_ramp(in, 1, is_signed, out + 8);
        return 1;
    }
    unsigned clear = 0;
    if (kind == 1 && mgl_base_format(internal) == GL_RGBA)
        for (int k = 0; k < 16; ++k) clear |= (unsigned)(in[k][3] < 0.5) << k;
    if (kind == 2)
        for (int k = 0; k < 8; ++k)
            out[k] = (uint8_t)((int)(limited(in[2 * k][3], 0, 1) * 15 + 0.5) | (int)(limited(in[2 * k + 1][3], 0, 1) * 15 + 0.5) << 4);
    if (kind == 3) store_ramp(in, 3, 0, out);
    store_colors(in, clear, kind != 1, kind == 1 ? out : out + 8);
    return 1;
}
