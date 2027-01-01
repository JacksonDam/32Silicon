#include <sys/param.h>
#include <math.h>
#include <CoreGraphics/CoreGraphics.h>

#include "fonts.h"
#include "cgdisplay.h"
#include "qd_internal.h"
#include "screen_memory.h"
#include "window.h"

#include <limits.h>
#include <pthread.h>
#include <stdlib.h>

enum {
    PORT_VERSION = 0xC001,
    pixPurge = 1 << 0,
    noNewDevice = 1 << 1,
    pixelsLocked = 1 << 7,
    kNativeEndianPixMap = 1 << 8,
    mapPix = 1 << 16,
    newDepth = 1 << 17,
    alignPix = 1 << 18,
    newRowBytes = 1 << 19,
    reallocPix = 1 << 20,
    clipPix = 1 << 28,
    stretchPix = 1 << 29,
    gdDevType = 0,
    ext32Device = 8,
    ramInit = 10,
    mainScreen = 11,
    allInit = 12,
    screenDevice = 13,
    noDriver = 14,
    screenActive = 15,
    kQTUseSourceGammaLevel = 0,
};

uint8_t *s32_window_port_pixels(uint32_t port, int32_t *row_bytes, int *width, int *height);
int s32_window_port_opaque(uint32_t port);
void s32_window_port_flush(uint32_t port);
void s32_window_port_display(uint32_t port);
int s32_window_port_bounds(uint32_t port, int16_t r[4]);
int s32_window_port_origin(uint32_t port, int *left, int *top);

enum { KIND_GWORLD, KIND_SCREEN, KIND_VIEW, KIND_WINDOW, KIND_CREATED };

struct qd_port {
    uint32_t ref;
    uint32_t rec;
    uint32_t pixmap;
    uint32_t pixels;
    int owns_pixels;
    uint32_t old_pixels; /* a program may still write to it until it asks for the port again */
    uint32_t device, device_pixmap;
    int owns_device;
    uint32_t ctab;
    uint32_t format;
    int32_t row_bytes;
    uint32_t state;
    int kind;
    uint32_t own_pat[3];
    int16_t pattern_origin[2];
    uint32_t dirty;
    uint32_t bits_pixmap, bits_ctab;
    int display;
    uint32_t xfer_proc, xfer_flags, xfer_refcon;
    uint32_t text_flags;
    uint32_t open_context;
};

struct pixmap_info {
    uint32_t pixmap;
    int32_t gamma;
    int32_t requested_gamma;
    int32_t row_bytes;
    struct pixmap_info *next;
};

struct link {
    uint32_t key;
    struct qd_port *port;
    struct link *next;
};

enum { BUCKETS = 256 };

static pthread_mutex_t lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
static struct link *by_ref[BUCKETS], *by_rec[BUCKETS], *by_pixmap[BUCKETS];
static struct pixmap_info *pixmaps;
static uint32_t global_port;
static _Thread_local uint32_t thread_port;
static _Thread_local int thread_port_set;
static _Thread_local uint32_t thread_device;
static uint32_t screen_port;

static unsigned bucket(uint32_t key) { return (key >> 3 ^ key >> 11) & (BUCKETS - 1); }

static void link_add(struct link **table, uint32_t key, struct qd_port *p)
{
    if (!key) return;
    struct link *l = calloc(1, sizeof(*l));
    l->key = key;
    l->port = p;
    l->next = table[bucket(key)];
    table[bucket(key)] = l;
}

static void link_remove(struct link **table, uint32_t key, struct qd_port *p)
{
    if (!key) return;
    for (struct link **l = &table[bucket(key)]; *l; l = &(*l)->next) {
        if ((*l)->key == key && (*l)->port == p) {
            struct link *gone = *l;
            *l = gone->next;
            free(gone);
            return;
        }
    }
}

static struct qd_port *link_find(struct link **table, uint32_t key)
{
    if (!key) return NULL;
    pthread_mutex_lock(&lock);
    struct link *l = table[bucket(key)];
    while (l && l->key != key) l = l->next;
    struct qd_port *p = l ? l->port : NULL;
    pthread_mutex_unlock(&lock);
    return p;
}

static struct qd_port *port_of(uint32_t ref)
{
    struct qd_port *p = link_find(by_ref, ref);
    return p ? p : link_find(by_rec, ref);
}

static struct qd_port *gworld_of(uint32_t ref)
{
    struct qd_port *p = port_of(ref);
    return p && p->kind != KIND_WINDOW && p->kind != KIND_CREATED ? p : NULL;
}

static struct qd_port *port_of_pixmap(uint32_t pixmap) { return link_find(by_pixmap, pixmap); }

static void port_register(struct qd_port *p)
{
    pthread_mutex_lock(&lock);
    link_add(by_ref, p->ref, p);
    if (p->rec != p->ref) link_add(by_rec, p->rec, p);
    link_add(by_pixmap, p->pixmap, p);
    pthread_mutex_unlock(&lock);
}

static void port_set_pixmap(struct qd_port *p, uint32_t pixmap)
{
    pthread_mutex_lock(&lock);
    link_remove(by_pixmap, p->pixmap, p);
    p->pixmap = pixmap;
    link_add(by_pixmap, pixmap, p);
    pthread_mutex_unlock(&lock);
}

static void port_unregister(struct qd_port *p)
{
    pthread_mutex_lock(&lock);
    link_remove(by_ref, p->ref, p);
    if (p->rec != p->ref) link_remove(by_rec, p->rec, p);
    link_remove(by_pixmap, p->pixmap, p);
    for (struct pixmap_info **i = &pixmaps; *i;) {
        if ((*i)->pixmap == p->pixmap) {
            struct pixmap_info *old = *i;
            *i = old->next;
            free(old);
        } else {
            i = &(*i)->next;
        }
    }
    pthread_mutex_unlock(&lock);
}

uint32_t qd_rec(uint32_t port)
{
    struct qd_port *p = port_of(port);
    return p ? p->rec : 0;
}

uint32_t qd_port_of(uint32_t rec)
{
    struct qd_port *p = port_of(rec);
    return p ? p->ref : rec;
}

int qd_window_port(uint32_t port)
{
    struct qd_port *p = port_of(port);
    return p && p->kind == KIND_WINDOW;
}

static struct pixmap_info *pixmap_info(uint32_t pixmap, int create)
{
    pthread_mutex_lock(&lock);
    struct pixmap_info *p = pixmaps;
    while (p && p->pixmap != pixmap) p = p->next;
    if (!p && create) {
        p = calloc(1, sizeof(*p));
        p->pixmap = pixmap;
        p->next = pixmaps;
        pixmaps = p;
    }
    pthread_mutex_unlock(&lock);
    return p;
}

int qd_format_bits(uint32_t format)
{
    switch (format) {
    case k32ARGBPixelFormat:
    case k32BGRAPixelFormat:
    case k32RGBAPixelFormat:
    case k32ABGRPixelFormat:
        return 32;
    case k24BGRPixelFormat:
    case k24RGBPixelFormat:
        return 24;
    case k16BE555PixelFormat:
    case QD_K16_LE555:
    case k2vuyPixelFormat:
    case kYUVSPixelFormat:
        return 16;
    case k8IndexedPixelFormat:
    case k8IndexedGrayPixelFormat:
        return 8;
    case QD_K4_INDEXED:
    case QD_K4_GRAY:
        return 4;
    case QD_K2_INDEXED:
    case QD_K2_GRAY:
        return 2;
    case QD_K1_MONO:
    case QD_K1_GRAY:
        return 1;
    }
    return 0;
}

int qd_px_bits(const struct qt_pixels *p) { return qd_format_bits(p->format); }

int qd_px_direct(const struct qt_pixels *p) { return qd_format_bits(p->format) >= 16; }

int qd_ctab_size(uint32_t ctab)
{
    uint32_t t = ctab ? gr32(ctab) : 0;
    return t ? (int16_t)gr16(t + 6) + 1 : 0;
}

void qd_ctab_rgb(uint32_t ctab, uint32_t index, uint16_t rgb[3])
{
    uint32_t t = ctab ? gr32(ctab) : 0;
    if (!t) {
        uint16_t v = index ? 0 : 0xffff;
        rgb[0] = rgb[1] = rgb[2] = v;
        return;
    }
    int size = (int16_t)gr16(t + 6) + 1;
    uint32_t e = 0;
    if (gr16(t + 4) & 0x8000) {
        if ((int)index < size) e = t + 8 + 8 * index;
    } else {
        for (int k = 0; k < size && !e; ++k) {
            if ((gr16(t + 8 + 8 * (uint32_t)k) & 0xff) == (index & 0xff) && (int)index < 256) e = t + 8 + 8 * (uint32_t)k;
        }
        if (!e && (int)index < size) e = t + 8 + 8 * index;
    }
    if (!e) {
        rgb[0] = rgb[1] = rgb[2] = 0;
        return;
    }
    rgb[0] = gr16(e + 2);
    rgb[1] = gr16(e + 4);
    rgb[2] = gr16(e + 6);
}

uint32_t qd_table_match(uint32_t ctab, const uint16_t rgb[3], int res)
{
    uint32_t t = gr32(ctab);
    int size = (int16_t)gr16(t + 6) + 1, device = (gr16(t + 4) & 0x8000) != 0, shift = 16 - res;
    int luminance = (rgb[0] * 77 + rgb[1] * 150 + rgb[2] * 29) >> 8;
    int best = 0, best_distance = INT_MAX;
    for (int k = 0; k < size; ++k) {
        uint32_t e = t + 8 + 8 * (uint32_t)k;
        if (device && (gr16(e) & 0x4000)) continue;
        int distance;
        if (size <= 4) {
            distance = abs(((gr16(e + 2) * 77 + gr16(e + 4) * 150 + gr16(e + 6) * 29) >> 8) - luminance);
        } else {
            distance = abs((gr16(e + 2) >> shift) - (rgb[0] >> shift)) + abs((gr16(e + 4) >> shift) - (rgb[1] >> shift)) +
                       abs((gr16(e + 6) >> shift) - (rgb[2] >> shift));
        }
        if (distance < best_distance) {
            best_distance = distance;
            best = k;
            if (!distance) break;
        }
    }
    return (uint32_t)best;
}

struct match_cache {
    uint32_t ctab, seed;
    uint16_t rgb[3];
    uint32_t index;
    int valid;
};

static _Thread_local struct match_cache match_cache[1024];

static uint32_t table_place(uint32_t ctab, const uint16_t color[3])
{
    uint32_t t = ctab ? gr32(ctab) : 0;
    if (!t) return ((uint32_t)color[0] * 77 + (uint32_t)color[1] * 151 + (uint32_t)color[2] * 28) >> 8 < 0x8000;
    int size = (int16_t)gr16(t + 6) + 1;
    uint16_t mask = size <= 4 ? 0xffff : 0xf000;
    uint16_t rgb[3] = {color[0] & mask, color[1] & mask, color[2] & mask};
    uint32_t seed = gr32(t);
    unsigned slot = (unsigned)((rgb[0] >> 4 ^ rgb[1] >> 7 ^ rgb[2] >> 10 ^ (rgb[0] & 0xfff) ^ ctab >> 4) & 1023);
    struct match_cache *m = &match_cache[slot];
    if (!m->valid || m->ctab != ctab || m->seed != seed || memcmp(m->rgb, rgb, 6)) {
        m->valid = 1;
        m->ctab = ctab;
        m->seed = seed;
        memcpy(m->rgb, rgb, 6);
        m->index = qd_table_match(ctab, rgb, 4);
    }
    return m->index;
}

uint32_t qd_ctab_index(uint32_t ctab, const uint16_t rgb[3])
{
    uint32_t place = table_place(ctab, rgb), t = ctab ? gr32(ctab) : 0;
    return !t || (gr16(t + 4) & 0x8000) ? place : gr16(t + 8 + 8 * place) & 0xff;
}

static void place_rgb(uint32_t ctab, uint32_t place, uint16_t rgb[3])
{
    uint32_t t = ctab ? gr32(ctab) : 0;
    int last = t ? (int16_t)gr16(t + 6) : -1;
    if (last < 0) {
        qd_ctab_rgb(ctab, place, rgb);
        return;
    }
    if ((int)place > last) place = (uint32_t)last;
    for (int k = 0; k < 3; ++k) rgb[k] = gr16(t + 10 + 8 * place + 2 * (uint32_t)k);
}

static uint8_t clamp8(int v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }

static void yuv_to_rgb(int y, int cb, int cr, uint8_t *rgb)
{
    int c = y - 16, d = cb - 128, e = cr - 128;
    rgb[0] = clamp8((298 * c + 409 * e + 128) >> 8);
    rgb[1] = clamp8((298 * c - 100 * d - 208 * e + 128) >> 8);
    rgb[2] = clamp8((298 * c + 516 * d + 128) >> 8);
}

static void rgb_to_yuv(const uint8_t *rgb, int *y, int *cb, int *cr)
{
    int r = rgb[0], g = rgb[1], b = rgb[2];
    *y = clamp8(((66 * r + 129 * g + 25 * b + 128) >> 8) + 16);
    *cb = clamp8(((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128);
    *cr = clamp8(((112 * r - 94 * g - 18 * b + 128) >> 8) + 128);
}

uint32_t qd_px_get(const struct qt_pixels *p, int x, int y)
{
    const uint8_t *row = p->base + (size_t)y * (size_t)p->row_bytes;
    const uint8_t *s;
    switch (p->format) {
    case k32ARGBPixelFormat:
        s = row + 4 * x;
        return (uint32_t)s[0] << 24 | (uint32_t)s[1] << 16 | (uint32_t)s[2] << 8 | s[3];
    case k32BGRAPixelFormat:
        s = row + 4 * x;
        return (uint32_t)s[3] << 24 | (uint32_t)s[2] << 16 | (uint32_t)s[1] << 8 | s[0];
    case k32RGBAPixelFormat:
        s = row + 4 * x;
        return (uint32_t)s[3] << 24 | (uint32_t)s[0] << 16 | (uint32_t)s[1] << 8 | s[2];
    case k32ABGRPixelFormat:
        s = row + 4 * x;
        return (uint32_t)s[0] << 24 | (uint32_t)s[3] << 16 | (uint32_t)s[2] << 8 | s[1];
    case k24BGRPixelFormat:
        s = row + 3 * x;
        return 0xff000000u | (uint32_t)s[2] << 16 | (uint32_t)s[1] << 8 | s[0];
    case k24RGBPixelFormat:
        s = row + 3 * x;
        return 0xff000000u | (uint32_t)s[0] << 16 | (uint32_t)s[1] << 8 | s[2];
    case k16BE555PixelFormat:
        return qt_be16(row + 2 * x) & 0x7fff;
    case QD_K16_LE555:
        return (uint32_t)(row[2 * x] | row[2 * x + 1] << 8) & 0x7fff;
    case k2vuyPixelFormat:
    case kYUVSPixelFormat: {
        uint8_t rgb[3];
        s = row + 4 * (x / 2);
        if (p->format == k2vuyPixelFormat) yuv_to_rgb(s[1 + 2 * (x & 1)], s[0], s[2], rgb);
        else yuv_to_rgb(s[2 * (x & 1)], s[1], s[3], rgb);
        return 0xff000000u | (uint32_t)rgb[0] << 16 | (uint32_t)rgb[1] << 8 | rgb[2];
    }
    case k8IndexedPixelFormat:
    case k8IndexedGrayPixelFormat:
        return row[x];
    case QD_K4_INDEXED:
    case QD_K4_GRAY:
        return (uint32_t)(row[x / 2] >> (4 - 4 * (x & 1))) & 15;
    case QD_K2_INDEXED:
    case QD_K2_GRAY:
        return (uint32_t)(row[x / 4] >> (6 - 2 * (x & 3))) & 3;
    case QD_K1_MONO:
    case QD_K1_GRAY:
        return (uint32_t)(row[x / 8] >> (7 - (x & 7))) & 1;
    }
    return 0;
}

void qd_px_put(const struct qt_pixels *p, int x, int y, uint32_t raw)
{
    uint8_t *row = p->base + (size_t)y * (size_t)p->row_bytes;
    uint8_t *d;
    switch (p->format) {
    case k32ARGBPixelFormat:
        d = row + 4 * x;
        d[0] = (uint8_t)(raw >> 24);
        d[1] = (uint8_t)(raw >> 16);
        d[2] = (uint8_t)(raw >> 8);
        d[3] = (uint8_t)raw;
        return;
    case k32BGRAPixelFormat:
        d = row + 4 * x;
        d[0] = (uint8_t)raw;
        d[1] = (uint8_t)(raw >> 8);
        d[2] = (uint8_t)(raw >> 16);
        d[3] = (uint8_t)(raw >> 24);
        return;
    case k32RGBAPixelFormat:
        d = row + 4 * x;
        d[0] = (uint8_t)(raw >> 16);
        d[1] = (uint8_t)(raw >> 8);
        d[2] = (uint8_t)raw;
        d[3] = (uint8_t)(raw >> 24);
        return;
    case k32ABGRPixelFormat:
        d = row + 4 * x;
        d[0] = (uint8_t)(raw >> 24);
        d[1] = (uint8_t)raw;
        d[2] = (uint8_t)(raw >> 8);
        d[3] = (uint8_t)(raw >> 16);
        return;
    case k24BGRPixelFormat:
        d = row + 3 * x;
        d[0] = (uint8_t)raw;
        d[1] = (uint8_t)(raw >> 8);
        d[2] = (uint8_t)(raw >> 16);
        return;
    case k24RGBPixelFormat:
        d = row + 3 * x;
        d[0] = (uint8_t)(raw >> 16);
        d[1] = (uint8_t)(raw >> 8);
        d[2] = (uint8_t)raw;
        return;
    case k16BE555PixelFormat:
        qt_put16(row + 2 * x, (uint16_t)(raw & 0x7fff));
        return;
    case QD_K16_LE555:
        row[2 * x] = (uint8_t)raw;
        row[2 * x + 1] = (uint8_t)((raw >> 8) & 0x7f);
        return;
    case k2vuyPixelFormat:
    case kYUVSPixelFormat: {
        uint8_t rgb[3] = {(uint8_t)(raw >> 16), (uint8_t)(raw >> 8), (uint8_t)raw};
        int yy, cb, cr;
        rgb_to_yuv(rgb, &yy, &cb, &cr);
        d = row + 4 * (x / 2);
        if (p->format == k2vuyPixelFormat) {
            d[1 + 2 * (x & 1)] = (uint8_t)yy;
            d[0] = (uint8_t)cb;
            d[2] = (uint8_t)cr;
        } else {
            d[2 * (x & 1)] = (uint8_t)yy;
            d[1] = (uint8_t)cb;
            d[3] = (uint8_t)cr;
        }
        return;
    }
    case k8IndexedPixelFormat:
    case k8IndexedGrayPixelFormat:
        row[x] = (uint8_t)raw;
        return;
    case QD_K4_INDEXED:
    case QD_K4_GRAY: {
        int shift = 4 - 4 * (x & 1);
        row[x / 2] = (uint8_t)((row[x / 2] & ~(15 << shift)) | (raw & 15) << shift);
        return;
    }
    case QD_K2_INDEXED:
    case QD_K2_GRAY: {
        int shift = 6 - 2 * (x & 3);
        row[x / 4] = (uint8_t)((row[x / 4] & ~(3 << shift)) | (raw & 3) << shift);
        return;
    }
    case QD_K1_MONO:
    case QD_K1_GRAY: {
        uint8_t bit = (uint8_t)(0x80 >> (x & 7));
        if (raw & 1) row[x / 8] |= bit;
        else row[x / 8] &= (uint8_t)~bit;
        return;
    }
    }
}

static uint16_t expand5(uint32_t c) { return (uint16_t)(c << 11 | c << 6 | c << 1 | c >> 4); }

void qd_px_rgb(const struct qt_pixels *p, uint32_t raw, uint16_t rgb[3])
{
    int bits = qd_format_bits(p->format);
    if (bits == 16 && p->format != k2vuyPixelFormat && p->format != kYUVSPixelFormat) {
        rgb[0] = expand5((raw >> 10) & 31);
        rgb[1] = expand5((raw >> 5) & 31);
        rgb[2] = expand5(raw & 31);
    } else if (bits >= 16) {
        rgb[0] = (uint16_t)(((raw >> 16) & 0xff) * 257);
        rgb[1] = (uint16_t)(((raw >> 8) & 0xff) * 257);
        rgb[2] = (uint16_t)((raw & 0xff) * 257);
    } else {
        (p->by_place ? place_rgb : qd_ctab_rgb)(p->ctab, raw, rgb);
    }
}

uint32_t qd_px_from_rgb(const struct qt_pixels *p, const uint16_t rgb[3])
{
    int bits = qd_format_bits(p->format);
    if (bits == 16 && p->format != k2vuyPixelFormat && p->format != kYUVSPixelFormat)
        return (uint32_t)(rgb[0] >> 11) << 10 | (uint32_t)(rgb[1] >> 11) << 5 | (uint32_t)(rgb[2] >> 11);
    if (bits >= 16) return 0xff000000u | (uint32_t)(rgb[0] >> 8) << 16 | (uint32_t)(rgb[1] >> 8) << 8 | (uint32_t)(rgb[2] >> 8);
    uint32_t index = (p->by_place ? table_place : qd_ctab_index)(p->ctab, rgb);
    return bits < 8 ? index & ((1u << bits) - 1) : index;
}

static uint32_t standard_ctab(int gray)
{
    uint32_t h = s32_handle_new(8 + 256 * 8, 1);
    uint8_t *t = qt_handle_data(h);
    uint32_t base = gr32(h);
    gw32(base, gray ? 40 : 8);
    gw16(base + 4, 0);
    gw16(base + 6, 255);
    static const uint8_t ramp[10] = {0xee, 0xdd, 0xbb, 0xaa, 0x88, 0x77, 0x55, 0x44, 0x22, 0x11};
    for (int i = 0; i < 256; ++i) {
        uint8_t r, g, b;
        if (gray) {
            r = g = b = (uint8_t)(255 - i);
        } else if (i < 215) {
            r = (uint8_t)((5 - i / 36) * 0x33);
            g = (uint8_t)((5 - (i / 6) % 6) * 0x33);
            b = (uint8_t)((5 - i % 6) * 0x33);
        } else if (i < 255) {
            int ramp_index = (i - 215) % 10, which = (i - 215) / 10;
            uint8_t v = ramp[ramp_index];
            r = which == 0 || which == 3 ? v : 0;
            g = which == 1 || which == 3 ? v : 0;
            b = which == 2 || which == 3 ? v : 0;
        } else {
            r = g = b = 0;
        }
        uint8_t *e = t + 8 + 8 * i;
        uint16_t value = (uint16_t)i, rr = (uint16_t)(r * 257), gg = (uint16_t)(g * 257), bb = (uint16_t)(b * 257);
        memcpy(e, &value, 2);
        memcpy(e + 2, &rr, 2);
        memcpy(e + 4, &gg, 2);
        memcpy(e + 6, &bb, 2);
    }
    return h;
}

static uint32_t main_device(void)
{
    static uint32_t device;
    if (!device) {
        uint32_t get = bridge_lookup("_GetMainDevice");
        if (get) device = (uint32_t)cpu_call(get, NULL, 0);
    }
    return device;
}

static void fill_pixmap(uint32_t pm, uint32_t base, int32_t row_bytes, const int16_t bounds[4], uint32_t format,
                        uint32_t ctab)
{
    int bits = qd_format_bits(format);
    int direct = bits >= 16;
    gw32(pm, base);
    gw16(pm + 4, (uint16_t)(0x8000 | (row_bytes > 0x3fff ? 0x3fff : row_bytes)));
    qd_write_rect(pm + 6, bounds);
    gw16(pm + 14, 2);
    gw16(pm + 16, 0);
    gw32(pm + 18, 0);
    gw32(pm + 22, 72 << 16);
    gw32(pm + 26, 72 << 16);
    gw16(pm + 30, (uint16_t)(direct ? 16 : 0));
    gw16(pm + 32, (uint16_t)bits);
    gw16(pm + 34, (uint16_t)(bits == 32 ? 4 : direct ? 3 : 1));
    gw16(pm + 36, (uint16_t)(bits == 16 && (format == k16BE555PixelFormat || format == QD_K16_LE555) ? 5
                             : direct                                                              ? 8
                                                                                                   : bits));
    gw32(pm + 38, format);
    gw32(pm + 42, ctab);
    gw32(pm + 46, 0);
}

static uint32_t bit_pixpat(const uint8_t pattern[8])
{
    uint32_t h = s32_handle_new(PIXPAT_SIZE, 1);
    if (!h) return 0;
    uint32_t p = gr32(h);
    gw16(p, 0);
    gw16(p + 14, 0xffff);
    memcpy(g2h(p + 20), pattern, 8);
    return h;
}

uint32_t qd_new_record(uint32_t pixmap, const int16_t rect[4])
{
    uint32_t p = gcalloc(1, PORT_RECORD_SIZE);
    if (!p) return 0;
    gw32(p + P_PIXMAP, pixmap);
    gw16(p + P_VERSION, PORT_VERSION);
    uint32_t vars = s32_handle_new(GRAFVARS_SIZE, 1);
    if (vars) {
        uint16_t hilite[3];
        qd_hilite_rgb(hilite);
        for (int k = 0; k < 3; ++k) gw16(gr32(vars) + 6 + 2 * (uint32_t)k, hilite[k]);
    }
    gw32(p + P_GRAFVARS, vars);
    gw16(p + P_HFRAC, 0x8000);
    qd_write_rect(p + P_RECT, rect);
    uint32_t vis = qt_new_region(), clip = qt_new_region();
    qt_region_set_rect(vis, rect);
    const int16_t wide[4] = {-32767, -32767, 32767, 32767};
    qt_region_set_rect(clip, wide);
    gw32(p + P_VIS, vis);
    gw32(p + P_CLIP, clip);
    static const uint8_t black[8] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff}, white[8] = {0};
    gw32(p + P_BKPAT, bit_pixpat(white));
    gw32(p + P_PNPAT, bit_pixpat(black));
    gw32(p + P_FILLPAT, bit_pixpat(black));
    for (int k = 0; k < 3; ++k) gw16(p + P_BK + 2 * (uint32_t)k, 0xffff);
    gw16(p + P_PNSIZE, 1);
    gw16(p + P_PNSIZE + 2, 1);
    gw16(p + P_PNMODE, QD_PAT_COPY);
    gw16(p + P_TXMODE, QD_SRC_OR);
    gw32(p + P_BKCOLOR, 0x00ffffff);
    return p;
}

static void adopt_patterns(struct qd_port *q)
{
    q->own_pat[0] = gr32(q->rec + P_PNPAT);
    q->own_pat[1] = gr32(q->rec + P_BKPAT);
    q->own_pat[2] = gr32(q->rec + P_FILLPAT);
}

void qd_dispose_record(uint32_t rec)
{
    if (!rec) return;
    qt_dispose_region(gr32(rec + P_VIS));
    qt_dispose_region(gr32(rec + P_CLIP));
    s32_handle_dispose(gr32(rec + P_GRAFVARS));
    gfree(rec);
}

uint32_t qd_port_own_pixpat(uint32_t rec, int which)
{
    struct qd_port *q = port_of(rec);
    return q ? q->own_pat[which] : 0;
}

void qd_port_pattern_origin(uint32_t rec, int16_t out[2])
{
    struct qd_port *q = port_of(rec);
    out[0] = q ? q->pattern_origin[0] : 0;
    out[1] = q ? q->pattern_origin[1] : 0;
}

void qd_port_set_pattern_origin(uint32_t rec, const int16_t in[2])
{
    struct qd_port *q = port_of(rec);
    if (!q) return;
    q->pattern_origin[0] = in[0];
    q->pattern_origin[1] = in[1];
}

static void forget_current(uint32_t ref, uint32_t replacement)
{
    if (global_port == ref) global_port = replacement;
    if (thread_port == ref) thread_port = replacement;
}

static void destroy_port(struct qd_port *g)
{
    port_unregister(g);
    if (g->dirty) qt_dispose_region(g->dirty);
    forget_current(g->ref, 0);
    if (thread_device == g->device && g->owns_device) thread_device = 0;
    for (int k = 0; k < 3; ++k) qd_dispose_pixpat(g->own_pat[k]);
    s32_handle_dispose(g->bits_pixmap);
    s32_handle_dispose(g->bits_ctab);
    qd_dispose_record(g->rec);
    if (g->owns_pixels) gfree(g->pixels);
    if (g->old_pixels) gfree(g->old_pixels);
    s32_handle_dispose(g->ctab);
    s32_handle_dispose(g->pixmap);
    if (g->owns_device) s32_handle_dispose(g->device);
    s32_handle_dispose(g->device_pixmap);
    free(g);
}

static uint32_t pixmap_format(uint32_t pm);

static uint32_t direct_table(int bits)
{
    uint32_t h = s32_handle_new(16, 1);
    if (h) gw32(gr32(h), bits == 16 ? 15 : 24);
    return h;
}

static uint32_t table_for(uint32_t format, uint32_t ctab)
{
    int bits = qd_format_bits(format);
    if (bits >= 16) return direct_table(bits);
    if (ctab && gr32(ctab)) return qd_copy_handle(ctab);
    int gray = format == k8IndexedGrayPixelFormat || format == QD_K2_GRAY || format == QD_K4_GRAY;
    return qd_standard_table(gray ? 32 + bits : bits);
}

static int32_t padded_row_bytes(int width, int bits)
{
    int32_t rb = ((width * bits + 7) / 8 + 31) & ~31;
    return rb ? rb : 32;
}

static int32_t row_bytes_for(int width, uint32_t format, uint32_t flags)
{
    int bits = qd_format_bits(format);
    if (format > 40 && !(flags & kNativeEndianPixMap)) return padded_row_bytes(width, bits);
    return ((width * bits + 31) / 32 * 4 + 16) & ~15;
}

static uint32_t device_format(uint32_t gd, uint32_t *ctab)
{
    *ctab = 0;
    if (!gd || !gr32(gd)) return 0;
    uint32_t pm = gr32(gr32(gd) + 22);
    if (!pm || !gr32(pm)) return 0;
    *ctab = gr32(gr32(pm) + 42);
    return pixmap_format(gr32(pm));
}

static void fill_device(struct qd_port *g, const int16_t bounds[4])
{
    int bits = qd_format_bits(g->format);
    if (!g->device_pixmap) g->device_pixmap = s32_handle_new(PIXMAP_RECORD_SIZE, 1);
    if (g->device_pixmap) memcpy(g2h(gr32(g->device_pixmap)), g2h(gr32(g->pixmap)), PIXMAP_RECORD_SIZE);
    uint32_t d = gr32(g->device);
    gw16(d + 4, (uint16_t)(bits > 8 ? 2 : 0));
    gw16(d + 20, (uint16_t)(1 << noDriver | (bits > 1) << gdDevType));
    gw32(d + 22, g->device_pixmap);
    qd_write_rect(d + 34, bounds);
    gw32(d + 42, 0xffffffff);
}

static int32_t create_gworld(uint32_t out, uint32_t format, uint32_t bounds_address, uint32_t ctab, uint32_t base,
                             int32_t row_bytes, uint32_t device, uint32_t flags)
{
    if (!out) return paramErr;
    uint32_t device_ctab = 0;
    if ((flags & noNewDevice) && device) {
        uint32_t f = device_format(device, &device_ctab);
        if (f) format = f;
        if (!ctab) ctab = device_ctab;
    }
    int bits = qd_format_bits(format);
    if (!bits) return unknownFormatErr;
    int16_t bounds[4] = {0, 0, 0, 0};
    if (bounds_address) qd_read_rect(bounds_address, bounds);
    int width = bounds[3] - bounds[1], height = bounds[2] - bounds[0];
    if (width < 0 || height < 0) return paramErr;
    struct qd_port *g = calloc(1, sizeof(*g));
    g->kind = KIND_GWORLD;
    g->format = format;
    if (base) {
        g->pixels = base;
        g->row_bytes = row_bytes;
    } else {
        int32_t rb = row_bytes_for(width, format, flags);
        g->row_bytes = rb;
        g->pixels = gmemalign(16, (size_t)rb * (size_t)(height ? height : 1));
        if (!g->pixels) {
            free(g);
            return memFullErr;
        }
        memset(g2h(g->pixels), 0, (size_t)rb * (size_t)(height ? height : 1));
        g->owns_pixels = 1;
    }
    g->ctab = table_for(format, ctab);
    g->pixmap = s32_handle_new(PIXMAP_RECORD_SIZE, 1);
    fill_pixmap(gr32(g->pixmap), g->pixels, g->row_bytes, bounds, format, g->ctab);
    if ((flags & noNewDevice) && device) {
        g->device = device;
    } else {
        g->device = s32_handle_new(GDEVICE_RECORD_SIZE, 1);
        g->owns_device = 1;
        fill_device(g, bounds);
    }
    g->rec = g->ref = qd_new_record(g->pixmap, bounds);
    adopt_patterns(g);
    port_register(g);
    qd_refresh_fg_bk(g->rec);
    gw32(out, g->ref);
    return noErr;
}

static uint32_t screen(void)
{
    pthread_mutex_lock(&lock);
    if (!screen_port) {
        uint32_t out = gcalloc(1, 4);
        uint32_t device = main_device();
        if (create_gworld(out, k32ARGBPixelFormat, 0, 0, 0, 0, 0, 0) == noErr) {
            screen_port = gr32(out);
            struct qd_port *g = port_of(screen_port);
            g->kind = KIND_SCREEN;
            if (device && gr32(device)) memcpy(g2h(screen_port + P_RECT), g2h(gr32(device) + 34), 8);
            if (device) g->device = device;
            g->owns_device = 0;
        }
        gfree(out);
    }
    pthread_mutex_unlock(&lock);
    return screen_port;
}

uint32_t qt_raw_port(void) { return thread_port_set ? thread_port : global_port; }

uint32_t qt_current_port(void)
{
    uint32_t p = qt_raw_port();
    return p ? p : screen();
}

uint32_t qd_current_rec(void) { return qd_rec(qt_current_port()); }

void qt_set_current_port(uint32_t port)
{
    thread_port = port;
    thread_port_set = 1;
    global_port = port;
}

uint32_t qd_window_record_new(uint32_t ref, int width, int height)
{
    struct qd_port *q = calloc(1, sizeof(*q));
    q->kind = KIND_WINDOW;
    q->ref = ref;
    q->format = k32BGRAPixelFormat;
    int16_t r[4] = {0, 0, (int16_t)height, (int16_t)width};
    q->rec = qd_new_record(0, r);
    adopt_patterns(q);
    port_register(q);
    return q->rec;
}

void qd_window_record_size(uint32_t ref, int width, int height)
{
    struct qd_port *q = port_of(ref);
    if (!q || q->kind != KIND_WINDOW) return;
    int16_t r[4];
    qd_read_rect(q->rec + P_RECT, r);
    if (r[3] - r[1] == width && r[2] - r[0] == height) return;
    int16_t old[4];
    memcpy(old, r, sizeof(old));
    r[2] = (int16_t)(r[0] + height);
    r[3] = (int16_t)(r[1] + width);
    qd_write_rect(q->rec + P_RECT, r);
    uint32_t vis = gr32(q->rec + P_VIS);
    int16_t vb[4];
    qt_region_bounds(vis, vb);
    if (!memcmp(vb, old, sizeof(vb))) qt_region_set_rect(vis, r);
}

void qt_forget_port(uint32_t port)
{
    forget_current(port, 0);
    struct qd_port *q = port_of(port);
    if (q && q->kind == KIND_WINDOW) destroy_port(q);
}

static uint32_t current_device(void)
{
    if (thread_device) return thread_device;
    return main_device();
}

/* Programs write to the record, so it counts. Only a row too long for its 14 bits is known from elsewhere. */
static int32_t recorded_row_bytes(uint32_t pm, const struct pixmap_info *info, const struct qd_port *g)
{
    int32_t recorded = gr16(pm + 4) & 0x3fff;
    if (recorded && recorded != 0x3fff) return recorded;
    if (info && info->row_bytes) return info->row_bytes;
    return g && g->row_bytes ? g->row_bytes : recorded;
}

static int32_t row_bytes_of(uint32_t pmh)
{
    return pmh && gr32(pmh) ? recorded_row_bytes(gr32(pmh), pixmap_info(pmh, 0), port_of_pixmap(pmh)) : 0;
}

static uint32_t pixmap_format(uint32_t pm)
{
    uint32_t format = gr32(pm + 38);
    if (format && qd_format_bits(format)) return format;
    switch (gr16(pm + 32)) {
    case 32: return k32ARGBPixelFormat;
    case 24: return k24RGBPixelFormat;
    case 16: return k16BE555PixelFormat;
    case 8: return k8IndexedPixelFormat;
    case 4: return QD_K4_INDEXED;
    case 2: return QD_K2_INDEXED;
    case 1: return QD_K1_MONO;
    }
    return format;
}

static int pixmap_pixels(uint32_t pmh, struct qt_pixels *out)
{
    if (!pmh || !gr32(pmh)) return 0;
    uint32_t pm = gr32(pmh);
    out->base_guest = gr32(pm);
    out->base = out->base_guest ? g2h(out->base_guest) : NULL;
    qd_read_rect(pm + 6, out->bounds);
    out->format = pixmap_format(pm);
    out->ctab = gr32(pm + 42);
    out->row_bytes = row_bytes_of(pmh);
    out->by_place = port_of_pixmap(pmh) != NULL;
    return out->base != NULL;
}

int qt_port_pixels(uint32_t port, struct qt_pixels *out)
{
    memset(out, 0, sizeof(*out));
    struct qd_port *g = port_of(port);
    if (!g) return 0;
    uint32_t pm = gr32(g->rec + P_PIXMAP);
    if (g->kind != KIND_WINDOW || (pm && pm != g->pixmap)) return pixmap_pixels(pm, out);
    int width, height;
    int32_t row_bytes;
    if (!s32_window_port_pixels(g->ref, &row_bytes, &width, &height) || !g->pixmap) return 0;
    out->opaque = s32_window_port_opaque(g->ref);
    return pixmap_pixels(g->pixmap, out);
}

static void window_current(struct qd_port *q)
{
    int width, height;
    int32_t row_bytes;
    if (q && q->kind == KIND_WINDOW) s32_window_port_pixels(q->ref, &row_bytes, &width, &height);
}

void qd_window_pixels(uint32_t ref, uint32_t pixels, int32_t row_bytes, int width, int height)
{
    struct qd_port *q = port_of(ref);
    if (!q || q->kind != KIND_WINDOW) return;
    qd_window_record_size(ref, width, height);
    if (!q->pixmap) {
        uint32_t pm = s32_handle_new(PIXMAP_RECORD_SIZE, 1);
        if (!pm) return;
        q->ctab = direct_table(32);
        port_set_pixmap(q, pm);
        if (!gr32(q->rec + P_PIXMAP)) gw32(q->rec + P_PIXMAP, pm);
    }
    int16_t r[4];
    qd_read_rect(q->rec + P_RECT, r);
    r[2] = (int16_t)(r[0] + height);
    r[3] = (int16_t)(r[1] + width);
    q->pixels = pixels;
    q->row_bytes = row_bytes;
    fill_pixmap(gr32(q->pixmap), pixels, row_bytes, r, k32BGRAPixelFormat, q->ctab);
}

static struct qd_port *port_of_bitmap(uint32_t bitmap)
{
    if (!bitmap) return NULL;
    if (handle_is(bitmap)) return port_of(bitmap);
    struct qd_port *q = port_of(bitmap - 2);
    if (q) return q;
    uint16_t rb = gr16(bitmap + 4);
    if ((rb & 0xc000) == 0xc000) return port_of_pixmap(gr32(bitmap));
    return NULL;
}

int qt_bitmap_pixels(uint32_t bitmap, struct qt_pixels *out)
{
    memset(out, 0, sizeof(*out));
    if (!bitmap) return 0;
    if (handle_is(bitmap)) return qt_port_pixels(bitmap, out);
    struct qd_port *q = port_of(bitmap - 2);
    if (q) return qt_port_pixels(q->ref, out);
    uint16_t rb = gr16(bitmap + 4);
    if ((rb & 0xc000) == 0xc000) return pixmap_pixels(gr32(bitmap), out);
    if (rb & 0x8000) {
        uint32_t handle = 0;
        pthread_mutex_lock(&lock);
        for (int b = 0; b < BUCKETS && !handle; ++b) {
            for (struct link *l = by_pixmap[b]; l && !handle; l = l->next) {
                if (gr32(l->key) == bitmap) handle = l->key;
            }
        }
        pthread_mutex_unlock(&lock);
        if (handle) return pixmap_pixels(handle, out);
        out->base_guest = gr32(bitmap);
        out->base = out->base_guest ? g2h(out->base_guest) : NULL;
        out->row_bytes = rb & 0x3fff;
        qd_read_rect(bitmap + 6, out->bounds);
        out->format = pixmap_format(bitmap);
        out->ctab = gr32(bitmap + 42);
        return out->base != NULL;
    }
    out->base_guest = gr32(bitmap);
    out->base = out->base_guest ? g2h(out->base_guest) : NULL;
    out->row_bytes = rb;
    qd_read_rect(bitmap + 6, out->bounds);
    out->format = QD_K1_MONO;
    return out->base != NULL;
}

void qd_port_clip(uint32_t port, struct qrgn *out)
{
    qrgn_clear(out);
    uint32_t rec = qd_rec(port);
    struct qt_pixels px;
    if (!rec || !qt_port_pixels(port, &px)) return;
    qrgn_rect16(out, px.bounds);
    struct qrgn s;
    qrgn_init(&s);
    qd_rgn_read(gr32(rec + P_VIS), &s);
    qrgn_op(out, &s, RGN_SECT, out);
    qd_rgn_read(gr32(rec + P_CLIP), &s);
    qrgn_op(out, &s, RGN_SECT, out);
    qrgn_free(&s);
}

static void read_rgb(uint32_t address, uint16_t out[3])
{
    for (int k = 0; k < 3; ++k) out[k] = gr16(address + 2 * (uint32_t)k);
}

static void write_rgb(uint32_t address, const uint16_t in[3])
{
    for (int k = 0; k < 3; ++k) gw16(address + 2 * (uint32_t)k, in[k]);
}

void qd_port_fg_rgb(uint32_t rec, uint16_t out[3])
{
    if (rec) read_rgb(rec + P_FG, out);
    else out[0] = out[1] = out[2] = 0;
}

void qd_port_bk_rgb(uint32_t rec, uint16_t out[3])
{
    if (rec) read_rgb(rec + P_BK, out);
    else out[0] = out[1] = out[2] = 0xffff;
}

static uint32_t drawn_pixel(const struct qt_pixels *px, const uint16_t rgb[3])
{
    if (qd_px_bits(px) == 1) return rgb[0] != 0xffff || rgb[1] != 0xffff || rgb[2] != 0xffff;
    return qd_px_from_rgb(px, rgb);
}

static uint32_t pixel_value(uint32_t rec, const uint16_t rgb[3])
{
    struct qt_pixels px;
    memset(&px, 0, sizeof(px));
    uint32_t port = qd_port_of(rec);
    struct qd_port *q = port_of(port);
    if (q && q->kind == KIND_WINDOW) px.format = k32BGRAPixelFormat;
    else if (!pixmap_pixels(gr32(rec + P_PIXMAP), &px) && !px.format) px.format = k32ARGBPixelFormat;
    uint32_t v = drawn_pixel(&px, rgb);
    return qd_px_direct(&px) && qd_px_bits(&px) >= 24 ? v & 0x00ffffff : v;
}

void qd_port_set_rgb(uint32_t rec, int background, const uint16_t in[3])
{
    if (!rec) return;
    write_rgb(rec + (background ? P_BK : P_FG), in);
    gw32(rec + (background ? P_BKCOLOR : P_FGCOLOR), pixel_value(rec, in));
}

void qd_refresh_fg_bk(uint32_t rec)
{
    uint16_t rgb[3];
    read_rgb(rec + P_FG, rgb);
    gw32(rec + P_FGCOLOR, pixel_value(rec, rgb));
    read_rgb(rec + P_BK, rgb);
    gw32(rec + P_BKCOLOR, pixel_value(rec, rgb));
}

void qd_port_op_rgb(uint32_t rec, int hilite, uint16_t out[3])
{
    uint32_t vars = rec ? gr32(rec + P_GRAFVARS) : 0;
    if (vars && gr32(vars)) {
        read_rgb(gr32(vars) + (hilite ? 6 : 0), out);
        return;
    }
    if (hilite) qd_hilite_rgb(out);
    else out[0] = out[1] = out[2] = 0;
}

void qd_port_set_op_rgb(uint32_t rec, int hilite, const uint16_t in[3])
{
    uint32_t vars = rec ? gr32(rec + P_GRAFVARS) : 0;
    if (vars && gr32(vars)) write_rgb(gr32(vars) + (hilite ? 6 : 0), in);
}

void qd_global_offset(uint32_t port, int *dh, int *dv)
{
    *dh = *dv = 0;
    struct qd_port *q = port_of(port);
    if (!q) {
        s32_window_port_origin(port, dh, dv);
        return;
    }
    int16_t r[4];
    if (q->kind == KIND_WINDOW) {
        int left = 0, top = 0;
        s32_window_port_origin(q->ref, &left, &top);
        qd_read_rect(q->rec + P_RECT, r);
        *dh = left - r[1];
        *dv = top - r[0];
        return;
    }
    if (q->kind == KIND_VIEW) {
        qt_view_port_origin(port, dh, dv);
        qd_read_rect(q->rec + P_RECT, r);
        *dh -= r[1];
        *dv -= r[0];
        return;
    }
    uint32_t pm = gr32(q->rec + P_PIXMAP);
    if (!pm || !gr32(pm)) return;
    qd_read_rect(gr32(pm) + 6, r);
    *dh = -r[1];
    *dv = -r[0];
}

static int same_rgb(const uint16_t a[3], uint16_t r, uint16_t g, uint16_t b) { return a[0] == r && a[1] == g && a[2] == b; }

static int dst_cbits(const struct qt_pixels *p)
{
    int bits = qd_format_bits(p->format);
    if (bits < 16) return 16;
    if (bits == 16 && p->format != k2vuyPixelFormat && p->format != kYUVSPixelFormat) return 5;
    return 8;
}

static void dst_components(const struct qt_pixels *p, int cbits, uint32_t raw, uint32_t c[3])
{
    if (cbits == 8) {
        c[0] = (raw >> 16) & 0xff;
        c[1] = (raw >> 8) & 0xff;
        c[2] = raw & 0xff;
    } else if (cbits == 5) {
        c[0] = (raw >> 10) & 31;
        c[1] = (raw >> 5) & 31;
        c[2] = raw & 31;
    } else {
        uint16_t rgb[3];
        (p->by_place ? place_rgb : qd_ctab_rgb)(p->ctab, raw, rgb);
        for (int k = 0; k < 3; ++k) c[k] = rgb[k];
    }
}

static uint32_t from_components(const struct qt_pixels *p, int cbits, const uint32_t c[3])
{
    if (cbits == 8) return 0xff000000u | (c[0] & 0xff) << 16 | (c[1] & 0xff) << 8 | (c[2] & 0xff);
    if (cbits == 5) return (c[0] & 31) << 10 | (c[1] & 31) << 5 | (c[2] & 31);
    uint16_t rgb[3] = {(uint16_t)c[0], (uint16_t)c[1], (uint16_t)c[2]};
    return qd_px_from_rgb(p, rgb);
}

struct xfer {
    const struct qt_pixels *dst;
    int mode;
    int cbits;
    int plain;
    int src_bits;
    uint16_t fg[3], bg[3], op[3], hi[3];
    uint32_t op_c[3];
    uint32_t bg_raw, hi_raw;
    uint32_t mask;
};

static void xfer_init(struct xfer *x, const struct qt_pixels *dst, int mode, uint32_t rec, int colorize, int src_bits)
{
    memset(x, 0, sizeof(*x));
    x->dst = dst;
    x->mode = mode;
    x->cbits = dst_cbits(dst);
    x->mask = x->cbits == 16 ? (1u << qd_format_bits(dst->format)) - 1 : x->cbits == 8 ? 0xff : 31;
    if (rec) {
        qd_port_fg_rgb(rec, x->fg);
        qd_port_bk_rgb(rec, x->bg);
        qd_port_op_rgb(rec, 0, x->op);
        qd_port_op_rgb(rec, 1, x->hi);
    } else {
        x->bg[0] = x->bg[1] = x->bg[2] = 0xffff;
        qd_hilite_rgb(x->hi);
    }
    x->src_bits = src_bits;
    x->plain = !colorize || (same_rgb(x->fg, 0, 0, 0) && same_rgb(x->bg, 0xffff, 0xffff, 0xffff));
    for (int k = 0; k < 3; ++k) x->op_c[k] = x->cbits == 16 ? x->op[k] : (uint32_t)x->op[k] >> (16 - x->cbits);
    x->bg_raw = qd_px_from_rgb(dst, x->bg) & 0x00ffffff;
    x->hi_raw = qd_px_from_rgb(dst, x->hi) & 0x00ffffff;
}

static uint32_t weight(uint32_t v) { return (v + 128) >> 8; }

static uint32_t mix(uint32_t a, uint32_t wa, uint32_t b)
{
    uint32_t w = weight(wa);
    return (a * w + b * (256 - w) + 128) >> 8;
}

static uint32_t invert_raw(const struct xfer *x, uint32_t d)
{
    if (x->cbits == 16) return ~d & x->mask;
    if (x->cbits == 8) return 0xff000000u | (~d & 0x00ffffff);
    return ~d & 0x7fff;
}

static uint32_t hilite_raw(const struct xfer *x, uint32_t d)
{
    uint32_t key = x->cbits == 8 ? d & 0x00ffffff : d;
    if (key == x->bg_raw) return x->cbits == 8 ? 0xff000000u | x->hi_raw : x->hi_raw;
    if (key == x->hi_raw) return x->cbits == 8 ? 0xff000000u | x->bg_raw : x->bg_raw;
    return d;
}

static uint32_t arithmetic(const struct xfer *x, int mode, const uint16_t s16[3], uint32_t d)
{
    uint32_t s[3], dc[3], out[3];
    for (int k = 0; k < 3; ++k) s[k] = x->cbits == 16 ? s16[k] : (uint32_t)s16[k] >> (16 - x->cbits);
    dst_components(x->dst, x->cbits, d, dc);
    uint32_t top = x->cbits == 16 ? 65535 : (1u << x->cbits) - 1;
    for (int k = 0; k < 3; ++k) {
        int64_t v;
        switch (mode) {
        case QD_BLEND: v = x->src_bits ? mix(s[k], x->op[k], dc[k]) : (s[k] * weight(x->op[k]) + dc[k] * (256 - weight(x->op[k]))) >> 8; break;
        case QD_ADD_PIN: v = s[k] + dc[k] > x->op_c[k] ? x->op_c[k] : s[k] + dc[k]; break;
        case QD_ADD_OVER: v = (s[k] + dc[k]) & top; break;
        case QD_SUB_PIN: v = (int64_t)dc[k] - s[k] < (int64_t)x->op_c[k] ? x->op_c[k] : dc[k] - s[k]; break;
        case QD_ADD_MAX: v = s[k] > dc[k] ? s[k] : dc[k]; break;
        case QD_SUB_OVER: v = ((int64_t)dc[k] - s[k]) & top; break;
        default: v = s[k] < dc[k] ? s[k] : dc[k]; break;
        }
        out[k] = (uint32_t)v;
    }
    return from_components(x->dst, x->cbits, out);
}

static uint32_t masked(uint32_t d, uint32_t color, uint32_t mask) { return (d & ~mask) | (color & mask); }

static uint32_t indexed_mode(const struct xfer *x, int mode, uint32_t s, uint32_t d)
{
    uint32_t fg = qd_px_from_rgb(x->dst, x->fg), bg = qd_px_from_rgb(x->dst, x->bg);
    switch (mode) {
    case QD_SRC_OR: d = masked(d, fg, s); break;
    case QD_SRC_XOR: d ^= s; break;
    case QD_SRC_BIC: d = masked(d, bg, s); break;
    case QD_NOT_SRC_COPY: d = ~s; break;
    case QD_NOT_SRC_OR: d = masked(d, fg, ~s); break;
    case QD_NOT_SRC_XOR: d ^= ~s; break;
    default: d = masked(d, bg, ~s); break;
    }
    return d & x->mask;
}

static uint32_t direct_mode(int mode, uint32_t s, uint32_t d)
{
    switch (mode) {
    case QD_SRC_OR: return d & s;
    case QD_SRC_XOR: return d ^ ~s;
    case QD_SRC_BIC: return d | ~s;
    case QD_NOT_SRC_COPY: return ~s;
    case QD_NOT_SRC_OR: return d & ~s;
    case QD_NOT_SRC_XOR: return d ^ s;
    default: return d | s;
    }
}

static uint32_t source_mode(const struct xfer *x, int mode, const uint16_t s[3], uint32_t d)
{
    uint32_t sraw = qd_px_from_rgb(x->dst, s);
    if (mode == QD_SRC_COPY && x->plain) return sraw;
    if (x->cbits == 16 && x->plain && mode == QD_NOT_SRC_COPY) {
        uint16_t inverse[3] = {(uint16_t)~s[0], (uint16_t)~s[1], (uint16_t)~s[2]};
        return qd_px_from_rgb(x->dst, inverse);
    }
    if (x->cbits == 16 && (x->plain || (mode & 3))) return indexed_mode(x, mode, sraw, d);
    if (x->plain || (mode & 3) == QD_SRC_XOR) {
        uint32_t v = direct_mode(mode, sraw, d);
        return x->cbits == 8 ? 0xff000000u | (v & 0x00ffffff) : v & 0x7fff;
    }
    uint16_t dr[3], out[3];
    qd_px_rgb(x->dst, d, dr);
    for (int k = 0; k < 3; ++k) {
        uint32_t sk = s[k], ns = 65535 - sk;
        uint32_t v;
        switch (mode) {
        case QD_SRC_COPY: v = (x->fg[k] * ns + x->bg[k] * sk + 32767) / 65535; break;
        case QD_SRC_OR: v = (dr[k] * sk + x->fg[k] * ns + 32767) / 65535; break;
        case QD_SRC_BIC: v = (dr[k] * sk + x->bg[k] * ns + 32767) / 65535; break;
        case QD_NOT_SRC_COPY: v = (x->bg[k] * ns + x->fg[k] * sk + 32767) / 65535; break;
        case QD_NOT_SRC_OR: v = (dr[k] * ns + x->fg[k] * sk + 32767) / 65535; break;
        default: v = (dr[k] * ns + x->bg[k] * sk + 32767) / 65535; break;
        }
        out[k] = (uint16_t)v;
    }
    return qd_px_from_rgb(x->dst, out);
}

_Thread_local int qd_opaque_blits;

static uint32_t result_alpha(const struct xfer *x, uint32_t sa, uint32_t d)
{
    uint32_t da = d & 0xff000000u;
    if (qd_opaque_blits || x->dst->opaque || x->src_bits <= 8 || (x->mode == QD_SRC_COPY && x->src_bits == 16 && x->plain)) return 0xff000000u;
    if (x->src_bits == 16) sa = 0;
    if (x->mode < 16) {
        if (!x->plain && (x->mode & 3) != QD_SRC_XOR) return 0;
        switch (x->mode & 3) {
        case QD_SRC_COPY: return sa;
        case QD_SRC_OR: return da & sa;
        case QD_SRC_XOR: return da ^ sa;
        default: return da | sa;
        }
    }
    if (x->mode == QD_TRANSPARENT) return sa;
    return x->mode == QD_BLEND || x->mode == QD_SUB_OVER || x->mode == QD_HILITE ? da : 0;
}

static int src_black(const uint16_t s[3]) { return s[0] < 0x8000 && s[1] < 0x8000 && s[2] < 0x8000; }

static uint32_t transfer(const struct xfer *x, const uint16_t s[3], int bg_match, uint32_t d)
{
    int mode = x->mode;
    if (mode < 16) {
        mode &= 7;
        if ((mode == QD_SRC_XOR) && !(qd_hilite_mode() & 0x80)) return src_black(s) ? hilite_raw(x, d) : d;
        return source_mode(x, mode, s, d);
    }
    int one_bit = qd_format_bits(x->dst->format) == 1;
    if (mode == QD_HILITE) return one_bit ? source_mode(x, QD_SRC_XOR, s, d) : src_black(s) ? hilite_raw(x, d) : d;
    if (mode >= QD_BLEND && mode <= QD_AD_MIN && one_bit) {
        static const int boolean[8] = {QD_SRC_COPY, QD_SRC_BIC, QD_SRC_XOR, QD_SRC_OR,
                                       QD_SRC_OR,   QD_SRC_BIC, QD_SRC_XOR, QD_SRC_OR};
        return source_mode(x, boolean[mode - QD_BLEND], s, d);
    }
    if (mode == QD_TRANSPARENT) return bg_match ? d : qd_px_from_rgb(x->dst, s);
    if (mode >= QD_BLEND && mode <= QD_AD_MIN) return arithmetic(x, mode, s, d);
    return source_mode(x, QD_SRC_COPY, s, d);
}

struct xrun {
    uint32_t proc, refcon, record, buffers;
    int cap, left, v;
    const struct qt_pixels *dst;
    uint32_t *res, *src;
    uint8_t *valid;
};

static int xrun_begin(struct xrun *x, uint32_t port, const struct qt_pixels *dst)
{
    memset(x, 0, sizeof(*x));
    struct qd_port *q = port ? port_of(port) : NULL;
    if (!q || !q->xfer_proc) return 0;
    x->proc = q->xfer_proc;
    x->refcon = q->xfer_refcon;
    x->dst = dst;
    x->record = gcalloc(1, 40);
    return x->record != 0;
}

static void xrun_row(struct xrun *x, int v, int left, int count)
{
    if (count > x->cap) {
        x->cap = count;
        x->res = realloc(x->res, sizeof(uint32_t) * (size_t)count);
        x->src = realloc(x->src, sizeof(uint32_t) * (size_t)count);
        x->valid = realloc(x->valid, (size_t)count);
        if (x->buffers) gfree(x->buffers);
        x->buffers = gcalloc(3, 4 * (size_t)count);
    }
    memset(x->valid, 0, (size_t)count);
    x->left = left;
    x->v = v;
}

static uint32_t raw_argb(const struct qt_pixels *p, uint32_t raw)
{
    uint16_t rgb[3];
    qd_px_rgb(p, raw, rgb);
    return 0xff000000u | (uint32_t)(rgb[0] >> 8) << 16 | (uint32_t)(rgb[1] >> 8) << 8 | (uint32_t)(rgb[2] >> 8);
}

static void put_argb(uint32_t address, uint32_t argb)
{
    gw8(address, (uint8_t)(argb >> 24));
    gw8(address + 1, (uint8_t)(argb >> 16));
    gw8(address + 2, (uint8_t)(argb >> 8));
    gw8(address + 3, (uint8_t)argb);
}

static void xrun_flush(struct xrun *x, int count)
{
    const struct qt_pixels *dst = x->dst;
    int dy = x->v - dst->bounds[0];
    for (int i = 0; i < count;) {
        if (!x->valid[i]) {
            ++i;
            continue;
        }
        int j = i;
        while (j < count && x->valid[j]) ++j;
        int n = j - i;
        uint32_t src = x->buffers, des = x->buffers + 4 * (uint32_t)x->cap, res = des + 4 * (uint32_t)x->cap;
        for (int k = 0; k < n; ++k) {
            int dx = x->left + i + k - dst->bounds[1];
            put_argb(src + 4 * (uint32_t)k, x->src[i + k]);
            put_argb(des + 4 * (uint32_t)k, raw_argb(dst, qd_px_get(dst, dx, dy)));
            put_argb(res + 4 * (uint32_t)k, raw_argb(dst, x->res[i + k]));
        }
        uint32_t r = x->record;
        gw32(r, 0);
        gw32(r + 4, src);
        gw32(r + 8, des);
        gw32(r + 12, res);
        gw32(r + 16, x->refcon);
        gw32(r + 20, 32);
        gw32(r + 24, (uint32_t)n);
        gw16(r + 28, (uint16_t)x->v);
        gw16(r + 30, (uint16_t)(x->left + i));
        qd_write_rect(r + 32, dst->bounds);
        uint32_t args[1] = {r};
        cpu_call(x->proc, args, 1);
        for (int k = 0; k < n; ++k) {
            uint32_t a = res + 4 * (uint32_t)k;
            uint16_t rgb[3] = {(uint16_t)(gr8(a + 1) * 257), (uint16_t)(gr8(a + 2) * 257), (uint16_t)(gr8(a + 3) * 257)};
            qd_px_put(dst, x->left + i + k - dst->bounds[1], dy, qd_px_from_rgb(dst, rgb));
        }
        i = j;
    }
}

static void xrun_end(struct xrun *x)
{
    if (x->record) gfree(x->record);
    if (x->buffers) gfree(x->buffers);
    free(x->res);
    free(x->src);
    free(x->valid);
}

static void axis_range(int d, int d0, int dsize, int s0, int ssize, int average, int *lo, int *hi)
{
    if (ssize == dsize) {
        *lo = s0 + (d - d0);
        *hi = *lo + 1;
        return;
    }
    if (ssize < dsize || !average) {
        *lo = s0 + (int)((((int64_t)(d - d0) * 2 + 1) * ssize - 1) / (2 * (int64_t)dsize));
        *hi = *lo + 1;
        return;
    }
    int64_t a = (int64_t)(d - d0) * ssize, b = (int64_t)(d + 1 - d0) * ssize;
    *lo = s0 + (int)(a / dsize);
    *hi = s0 + (int)((b + dsize - 1) / dsize);
    if (*hi <= *lo) *hi = *lo + 1;
}

static uint16_t toward(int from, int to, int amount)
{
    from >>= 8;
    to >>= 8;
    return (uint16_t)((amount == 255 ? to : from + ((to - from) * amount >> 8)) * 257);
}

static int same_table(uint32_t a, uint32_t b)
{
    return a == b || !a || !b || !gr32(a) || !gr32(b) || gr32(gr32(a)) == gr32(gr32(b));
}

static int same_32(uint32_t a, uint32_t b) { return qd_format_bits(a) == 32 && qd_format_bits(b) == 32; }

static uint8_t *overlap_copy(const struct qd_blit *b, struct qt_pixels *moved)
{
    const struct qt_pixels *src = b->src, *dst = b->dst;
    if (src->base != dst->base) {
        const uint8_t *src_end = src->base + (ptrdiff_t)src->row_bytes * (src->bounds[2] - src->bounds[0]);
        const uint8_t *dst_end = dst->base + (ptrdiff_t)dst->row_bytes * (dst->bounds[2] - dst->bounds[0]);
        if (src->base >= dst_end || dst->base >= src_end) return NULL;
    } else {
        int16_t from[4], to[4];
        for (int k = 0; k < 4; ++k) {
            from[k] = (int16_t)(b->sr[k] - src->bounds[k & 1]);
            to[k] = (int16_t)(b->dr[k] - dst->bounds[k & 1]);
        }
        if (!memcmp(from, to, sizeof(from)) || from[0] >= to[2] || to[0] >= from[2] || from[1] >= to[3] || to[1] >= from[3])
            return NULL;
    }
    int top = b->sr[0] > src->bounds[0] ? b->sr[0] : src->bounds[0];
    int bottom = b->sr[2] < src->bounds[2] ? b->sr[2] : src->bounds[2];
    if (bottom <= top) return NULL;
    size_t size = (size_t)(bottom - top) * (size_t)src->row_bytes;
    uint8_t *copy = malloc(size);
    if (!copy) return NULL;
    memcpy(copy, src->base + (size_t)(top - src->bounds[0]) * (size_t)src->row_bytes, size);
    *moved = *src;
    moved->base = copy;
    moved->bounds[0] = (int16_t)top;
    moved->bounds[2] = (int16_t)bottom;
    return copy;
}

static int row_format(uint32_t format)
{
    return qd_format_bits(format) && format != k2vuyPixelFormat && format != kYUVSPixelFormat;
}

static void row_load(const struct qt_pixels *p, int x, int y, int n, uint32_t *out)
{
    const uint8_t *row = p->base + (size_t)y * (size_t)p->row_bytes, *s;
    switch (p->format) {
    case k32ARGBPixelFormat:
        for (s = row + 4 * x; n > 0; --n, s += 4) {
            uint32_t v;
            memcpy(&v, s, 4);
            *out++ = __builtin_bswap32(v);
        }
        return;
    case k32BGRAPixelFormat: memcpy(out, row + 4 * x, (size_t)n * 4); return;
    case k24BGRPixelFormat:
        for (s = row + 3 * x; n > 0; --n, s += 3) *out++ = 0xff000000u | (uint32_t)s[2] << 16 | (uint32_t)s[1] << 8 | s[0];
        return;
    case k24RGBPixelFormat:
        for (s = row + 3 * x; n > 0; --n, s += 3) *out++ = 0xff000000u | (uint32_t)s[0] << 16 | (uint32_t)s[1] << 8 | s[2];
        return;
    case k16BE555PixelFormat:
        for (s = row + 2 * x; n > 0; --n, s += 2) *out++ = (uint32_t)(s[0] << 8 | s[1]) & 0x7fff;
        return;
    case QD_K16_LE555:
        for (s = row + 2 * x; n > 0; --n, s += 2) *out++ = (uint32_t)(s[0] | s[1] << 8) & 0x7fff;
        return;
    case k8IndexedPixelFormat:
    case k8IndexedGrayPixelFormat:
        for (s = row + x; n > 0; --n) *out++ = *s++;
        return;
    case QD_K4_INDEXED:
    case QD_K4_GRAY:
        for (int i = x; i < x + n; ++i) *out++ = (uint32_t)(row[i / 2] >> (4 - 4 * (i & 1))) & 15;
        return;
    case QD_K1_MONO:
    case QD_K1_GRAY:
        for (int i = x; i < x + n; ++i) *out++ = (uint32_t)(row[i / 8] >> (7 - (i & 7))) & 1;
        return;
    default:
        for (int i = 0; i < n; ++i) out[i] = qd_px_get(p, x + i, y);
    }
}

static void row_store(const struct qt_pixels *p, int x, int y, int n, const uint32_t *in)
{
    uint8_t *row = p->base + (size_t)y * (size_t)p->row_bytes, *d;
    switch (p->format) {
    case k32ARGBPixelFormat:
        for (d = row + 4 * x; n > 0; --n, d += 4) {
            uint32_t v = __builtin_bswap32(*in++);
            memcpy(d, &v, 4);
        }
        return;
    case k32BGRAPixelFormat: memcpy(row + 4 * x, in, (size_t)n * 4); return;
    case k16BE555PixelFormat:
        for (d = row + 2 * x; n > 0; --n, d += 2, ++in) {
            d[0] = (uint8_t)((*in >> 8) & 0x7f);
            d[1] = (uint8_t)*in;
        }
        return;
    case QD_K16_LE555:
        for (d = row + 2 * x; n > 0; --n, d += 2, ++in) {
            d[0] = (uint8_t)*in;
            d[1] = (uint8_t)((*in >> 8) & 0x7f);
        }
        return;
    case k8IndexedPixelFormat:
    case k8IndexedGrayPixelFormat:
        for (d = row + x; n > 0; --n) *d++ = (uint8_t)*in++;
        return;
    default:
        for (int i = 0; i < n; ++i) qd_px_put(p, x + i, y, in[i]);
    }
}

/* Source pixels as pixels of the destination, opaque where it has 8 bits a component. */
static void row_convert(const struct qt_pixels *src, const struct qt_pixels *dst, const uint32_t *lut, const uint32_t *s, int n,
                        uint32_t *out)
{
    int from = qd_format_bits(src->format), to = qd_format_bits(dst->format);
    if (lut) {
        for (int i = 0; i < n; ++i) out[i] = lut[s[i]];
    } else if (from == 16 && to >= 24) {
        for (int i = 0; i < n; ++i) {
            uint32_t v = s[i], r = v >> 10 & 31, g = v >> 5 & 31, b = v & 31;
            out[i] = 0xff000000u | (r << 3 | r >> 2) << 16 | (g << 3 | g >> 2) << 8 | (b << 3 | b >> 2);
        }
    } else if (from >= 24 && to >= 24) {
        for (int i = 0; i < n; ++i) out[i] = s[i] | 0xff000000u;
    } else if (from >= 24 && to == 16) {
        for (int i = 0; i < n; ++i) out[i] = (s[i] >> 9 & 0x7c00) | (s[i] >> 6 & 0x3e0) | (s[i] >> 3 & 31);
    } else if (from == 16 && to == 16) {
        memcpy(out, s, (size_t)n * 4);
    } else {
        for (int i = 0; i < n; ++i) {
            if (i && s[i] == s[i - 1]) {
                out[i] = out[i - 1];
                continue;
            }
            uint16_t rgb[3];
            qd_px_rgb(src, s[i], rgb);
            out[i] = qd_px_from_rgb(dst, rgb);
        }
    }
}

struct rows {
    const struct qd_blit *b;
    const struct qt_pixels *src;
    const struct xfer *x;
    const uint32_t *lut;
    int raw, soft, mix;
    uint32_t opaque, back;
    uint8_t same[256];
    uint32_t cover[256];
    uint32_t *line, *from, *to, *under, *mask;
    int *sx, *mx;
};

static int rows_begin(struct rows *w, const struct qd_blit *b, const struct qt_pixels *src, const struct xfer *x, const uint32_t *lut,
                      int raw, uint32_t opaque, const uint16_t back[3])
{
    const struct qt_pixels *dst = b->dst;
    int sw = b->sr[3] - b->sr[1], sh = b->sr[2] - b->sr[0], dw = b->dr[3] - b->dr[1], dh = b->dr[2] - b->dr[0];
    int mix = x->mode < 16 ? (x->mode & 7) != QD_SRC_COPY : x->mode >= QD_BLEND && x->mode <= QD_AD_MIN && x->mode != QD_TRANSPARENT;
    if (mix && (x->cbits == 16 || qd_format_bits(src->format) == 1)) return 0;
    if (x->mode < 16 && (!x->plain || ((x->mode & 7) == QD_SRC_XOR && !(qd_hilite_mode() & 0x80)))) return 0;
    if (x->mode >= 16 && !mix && x->mode != QD_TRANSPARENT) return 0;
    if (!row_format(src->format) || !row_format(dst->format) || (b->mask && (b->mask->base == dst->base || !row_format(b->mask->format)))) return 0;
    if (qd_px_direct(dst) && (sw > dw || sh > dh)) return 0;
    if (b->mask && b->mr[3] < b->mr[1]) return 0;
    if (x->mode == QD_TRANSPARENT && qd_format_bits(dst->format) == 1) return 0;
    memset(w, 0, sizeof(*w));
    w->b = b;
    w->src = src;
    w->x = x;
    w->lut = lut;
    w->raw = raw;
    w->opaque = opaque;
    w->mix = mix;
    int src_bits = qd_format_bits(src->format);
    if (x->mode == QD_TRANSPARENT) {
        w->back = src_bits > 8 ? qd_px_from_rgb(src, back) & 0x00ffffff : 0;
        for (uint32_t k = 0; src_bits <= 8 && k < 1u << src_bits; ++k) {
            uint16_t rgb[3];
            qd_px_rgb(src, k, rgb);
            w->same[k] = (uint8_t)same_rgb(rgb, back[0], back[1], back[2]);
        }
    }
    if (b->mask) {
        int bits = qd_format_bits(b->mask->format);
        w->soft = b->deep && bits != 1;
        for (uint32_t k = 0; bits <= 8 && k < 1u << bits; ++k) {
            uint16_t rgb[3];
            qd_px_rgb(b->mask, k, rgb);
            w->cover[k] = (uint32_t)(rgb[0] >> 8) << 16 | (uint32_t)(rgb[1] >> 8) << 8 | (uint32_t)(rgb[2] >> 8);
        }
    }
    int width = dst->bounds[3] - dst->bounds[1], spans = src->bounds[3] - src->bounds[1];
    if (b->mask && b->mask->bounds[3] - b->mask->bounds[1] > spans) spans = b->mask->bounds[3] - b->mask->bounds[1];
    size_t n = (size_t)(width > 0 ? width : 0), m = (size_t)(spans > 0 ? spans : 0);
    w->line = malloc(sizeof(uint32_t) * (4 * n + m + 1));
    w->from = w->line + m;
    w->to = w->from + n;
    w->under = w->to + n;
    w->mask = w->under + n;
    w->sx = malloc(sizeof(int) * (2 * n + 1));
    w->mx = w->sx + n;
    return 1;
}

static void rows_end(struct rows *w)
{
    free(w->line);
    free(w->sx);
}

static void row_pick(const struct rows *w, const struct qt_pixels *p, const int *at, int n, int y, uint32_t *out)
{
    int first = at[0], span = at[n - 1] - first + 1;
    if (span == n) {
        row_load(p, first - p->bounds[1], y - p->bounds[0], n, out);
        return;
    }
    row_load(p, first - p->bounds[1], y - p->bounds[0], span, w->line);
    for (int i = 0; i < n; ++i) out[i] = w->line[at[i] - first];
}

static uint32_t soften(const struct qt_pixels *dst, int cbits, uint32_t result, uint32_t d, uint32_t m)
{
    if (cbits == 8) {
        uint32_t out = d & 0xff000000u;
        for (int shift = 0; shift < 24; shift += 8) {
            int from = d >> shift & 255, to = result >> shift & 255, amount = 255 - (int)(m >> shift & 255);
            out |= (uint32_t)((amount == 255 ? to : from + ((to - from) * amount >> 8)) & 255) << shift;
        }
        return out;
    }
    uint16_t r16[3], d16[3];
    qd_px_rgb(dst, result, r16);
    qd_px_rgb(dst, d, d16);
    for (int c = 0; c < 3; ++c) r16[c] = toward(d16[c], r16[c], 255 - (int)(m >> (16 - 8 * c) & 255));
    return qd_px_from_rgb(dst, r16);
}

static uint32_t mix_pixel(const struct xfer *x, int bits, uint32_t s, uint32_t d)
{
    int mode = x->mode;
    uint32_t top = (1u << bits) - 1, out = 0;
    for (int k = 0; k < 3; ++k) {
        int shift = bits * (2 - k);
        uint32_t a = s >> shift & top, b = d >> shift & top, v;
        switch (mode) {
        case QD_BLEND: v = mix(a, x->op[k], b); break;
        case QD_ADD_PIN: v = a + b > x->op_c[k] ? x->op_c[k] : a + b; break;
        case QD_ADD_OVER: v = (a + b) & top; break;
        case QD_SUB_PIN: v = (int64_t)b - a < (int64_t)x->op_c[k] ? x->op_c[k] : b - a; break;
        case QD_ADD_MAX: v = a > b ? a : b; break;
        case QD_SUB_OVER: v = (b - a) & top; break;
        default: v = a < b ? a : b; break;
        }
        out |= (v & top) << shift;
    }
    return out;
}

static void rows_mix(const struct rows *w, int n)
{
    const struct xfer *x = w->x;
    uint32_t *to = w->to;
    const uint32_t *d = w->under;
    int mode = x->mode, bits = x->cbits;
    if (mode < 16) {
        switch (mode & 7) {
        case QD_SRC_OR: for (int i = 0; i < n; ++i) to[i] = d[i] & to[i]; break;
        case QD_SRC_XOR: for (int i = 0; i < n; ++i) to[i] = d[i] ^ ~to[i]; break;
        case QD_SRC_BIC: for (int i = 0; i < n; ++i) to[i] = d[i] | ~to[i]; break;
        case QD_NOT_SRC_COPY: for (int i = 0; i < n; ++i) to[i] = ~to[i]; break;
        case QD_NOT_SRC_OR: for (int i = 0; i < n; ++i) to[i] = d[i] & ~to[i]; break;
        case QD_NOT_SRC_XOR: for (int i = 0; i < n; ++i) to[i] = d[i] ^ to[i]; break;
        default: for (int i = 0; i < n; ++i) to[i] = d[i] | to[i]; break;
        }
    } else {
        for (int i = 0; i < n; ++i) to[i] = mix_pixel(x, bits, to[i], d[i]);
    }
    if (bits != 8) {
        for (int i = 0; i < n; ++i) to[i] &= 0x7fff;
        return;
    }
    for (int i = 0; i < n; ++i) to[i] = result_alpha(x, w->from[i] & 0xff000000u, d[i]) | (to[i] & 0x00ffffff);
}

static void rows_draw(struct rows *w, int top, int bottom, int left, int right)
{
    const struct qd_blit *b = w->b;
    const struct qt_pixels *src = w->src, *dst = b->dst, *mask = b->mask;
    int sw = b->sr[3] - b->sr[1], sh = b->sr[2] - b->sr[0], dw = b->dr[3] - b->dr[1], dh = b->dr[2] - b->dr[0];
    int n = 0, first = left, end;
    for (int x = left; x < right; ++x) {
        int at, mat = 0;
        axis_range(x, b->dr[1], dw, b->sr[1], sw, 0, &at, &end);
        if (mask) axis_range(x, b->dr[1], dw, b->mr[1], b->mr[3] - b->mr[1], 0, &mat, &end);
        int in = at >= src->bounds[1] && at < src->bounds[3] && (!mask || (mat >= mask->bounds[1] && mat < mask->bounds[3]));
        if (!in) {
            if (n) break;
            continue;
        }
        if (!n) first = x;
        w->sx[n] = at;
        w->mx[n++] = mat;
    }
    if (!n) return;
    int cbits = w->x->cbits, transparent = w->x->mode == QD_TRANSPARENT, src_bits = qd_format_bits(src->format);
    int mask_bits = mask ? qd_format_bits(mask->format) : 0, held = INT32_MIN;
    uint32_t fixed = cbits != 8                                           ? 0
                     : w->opaque || qd_opaque_blits || dst->opaque        ? 0xff000000u
                     : src_bits <= 8                                      ? 0xff000000u
                     : src_bits == 16 && w->x->mode == QD_SRC_COPY        ? 0xff000000u
                                                                          : 0;
    for (int y = top; y < bottom; ++y) {
        int sy, my = 0;
        axis_range(y, b->dr[0], dh, b->sr[0], sh, 0, &sy, &end);
        if (sy < src->bounds[0] || sy >= src->bounds[2]) continue;
        if (mask) {
            axis_range(y, b->dr[0], dh, b->mr[0], b->mr[2] - b->mr[0], 0, &my, &end);
            if (my < mask->bounds[0] || my >= mask->bounds[2]) continue;
        }
        if (sy != held) {
            row_pick(w, src, w->sx, n, sy, w->from);
            if (w->raw) {
                for (int i = 0; i < n; ++i) w->to[i] = w->from[i] | w->opaque;
            } else {
                row_convert(src, dst, w->lut, w->from, n, w->to);
                if (cbits == 8 && !fixed && src_bits != 16)
                    for (int i = 0; i < n; ++i) w->to[i] = (w->to[i] & 0x00ffffff) | (w->from[i] & 0xff000000u);
                else if (cbits == 8 && !fixed)
                    for (int i = 0; i < n; ++i) w->to[i] &= 0x00ffffff;
            }
            held = w->mix || (mask && w->soft) ? INT32_MIN : sy;
        }
        int dx = first - dst->bounds[1], dy = y - dst->bounds[0];
        if (w->mix || w->soft) row_load(dst, dx, dy, n, w->under);
        if (w->mix) rows_mix(w, n);
        if (!mask && !transparent) {
            row_store(dst, dx, dy, n, w->to);
            continue;
        }
        if (mask) {
            row_pick(w, mask, w->mx, n, my, w->mask);
            if (mask_bits <= 8) {
                for (int i = 0; i < n; ++i) w->mask[i] = w->cover[w->mask[i]];
            } else if (mask_bits == 16) {
                for (int i = 0; i < n; ++i) {
                    uint32_t v = w->mask[i], r = v >> 10 & 31, g = v >> 5 & 31, c = v & 31;
                    w->mask[i] = (r << 3 | r >> 2) << 16 | (g << 3 | g >> 2) << 8 | (c << 3 | c >> 2);
                }
            } else {
                for (int i = 0; i < n; ++i) w->mask[i] &= 0x00ffffff;
            }
        }
        for (int i = 0; i < n;) {
            int start = i;
            for (; i < n; ++i) {
                if (transparent && (src_bits <= 8 ? w->same[w->from[i]] : (w->from[i] & 0x00ffffff) == w->back)) break;
                if (!mask) continue;
                uint32_t m = w->mask[i];
                if (!w->soft) {
                    if (m) break;
                } else if (m == 0x00ffffff) {
                    break;
                } else if (m) {
                    w->to[i] = soften(dst, cbits, w->to[i], w->under[i], m);
                } else if (cbits == 8) {
                    w->to[i] = (w->under[i] & 0xff000000u) | (w->to[i] & 0x00ffffff);
                }
            }
            if (i > start) row_store(dst, dx + start, dy, i - start, w->to + start);
            ++i;
        }
    }
}

void qd_run_blit(const struct qd_blit *b)
{
    const struct qt_pixels *src = b->src, *dst = b->dst;
    struct qt_pixels moved;
    int dw = b->dr[3] - b->dr[1], dh = b->dr[2] - b->dr[0];
    int sw = b->sr[3] - b->sr[1], sh = b->sr[2] - b->sr[0];
    if (dw <= 0 || dh <= 0 || sw <= 0 || sh <= 0 || !src->base || !dst->base) return;
    int mode = b->mode & (QD_DITHER - 1);
    struct qrgn area;
    qrgn_init(&area);
    qrgn_rect16(&area, b->dr);
    qrgn_sect_rect(&area, dst->bounds);
    if (b->clip) qrgn_op(&area, b->clip, RGN_SECT, &area);
    if (qrgn_empty(&area)) {
        qrgn_free(&area);
        return;
    }
    uint8_t *copy = overlap_copy(b, &moved);
    if (copy) src = &moved;
    struct xfer x;
    int src_bits = qd_format_bits(src->format);
    xfer_init(&x, dst, mode, b->port ? qd_rec(b->port) : 0, b->colorize, src_bits);
    struct xrun xr;
    int custom = b->xfer_port ? xrun_begin(&xr, b->xfer_port, dst) : 0;
    int plain_copy = mode == QD_SRC_COPY && x.plain && !b->mask && !custom;
    int average = qd_px_direct(dst);
    uint32_t opaque = (qd_opaque_blits || dst->opaque) && src_bits == 32 ? 0xff000000u : 0;
    int same = plain_copy && src->format == dst->format && (src_bits > 8 || same_table(src->ctab, dst->ctab));
    int fast = same && sw == dw && sh == dh && src_bits >= 8 && src->format != k2vuyPixelFormat && src->format != kYUVSPixelFormat;
    int raw = plain_copy && (same || same_32(src->format, dst->format));
    uint32_t lut[256];
    int use_lut = plain_copy && !raw && src_bits <= 8;
    if (use_lut) {
        for (uint32_t k = 0; k < 1u << src_bits; ++k) {
            uint16_t rgb[3];
            qd_px_rgb(src, k, rgb);
            lut[k] = qd_px_from_rgb(dst, rgb);
        }
    }
    uint16_t bg_src[3] = {0, 0, 0};
    if (mode == QD_TRANSPARENT) {
        struct qt_pixels probe = *src;
        if (src_bits < 16 && !probe.ctab) probe.ctab = 0;
        if (src_bits == 1) memcpy(bg_src, x.bg, sizeof(bg_src));
        else qd_px_rgb(&probe, qd_px_from_rgb(&probe, x.bg), bg_src);
    }
    int *xlo = NULL, *xhi = NULL, cap = 0;
    struct rows rows;
    int by_rows = !fast && !custom && rows_begin(&rows, b, src, &x, use_lut ? lut : NULL, raw, opaque, bg_src);
    for (int at = 0; at < area.len; at += 3 + 2 * area.data[at + 2]) {
        int top = area.data[at], bottom = area.data[at + 1], n = area.data[at + 2];
        for (int k = 0; k < n; ++k) {
            int left = area.data[at + 3 + 2 * k], right = area.data[at + 4 + 2 * k];
            int width = right - left;
            if (fast) {
                int bytes = src_bits / 8;
                for (int y = top; y < bottom; ++y) {
                    int sy = b->sr[0] + (y - b->dr[0]);
                    if (sy < src->bounds[0] || sy >= src->bounds[2]) continue;
                    int sx = b->sr[1] + (left - b->dr[1]), start = left, end = right;
                    if (sx < src->bounds[1]) {
                        start += src->bounds[1] - sx;
                        sx = src->bounds[1];
                    }
                    if (sx + (end - start) > src->bounds[3]) end = start + (src->bounds[3] - sx);
                    if (end <= start) continue;
                    uint8_t *to = dst->base + (size_t)(y - dst->bounds[0]) * (size_t)dst->row_bytes +
                                  (size_t)(start - dst->bounds[1]) * (size_t)bytes;
                    memmove(to,
                            src->base + (size_t)(sy - src->bounds[0]) * (size_t)src->row_bytes +
                                (size_t)(sx - src->bounds[1]) * (size_t)bytes,
                            (size_t)(end - start) * (size_t)bytes);
                    if (opaque) {
                        uint32_t bits = dst->format == k32ARGBPixelFormat || dst->format == k32ABGRPixelFormat ? 0xffu : 0xff000000u;
                        for (int i = 0; i < end - start; ++i) {
                            uint32_t v;
                            memcpy(&v, to + 4 * i, 4);
                            v |= bits;
                            memcpy(to + 4 * i, &v, 4);
                        }
                    }
                }
                continue;
            }
            if (by_rows) {
                rows_draw(&rows, top, bottom, left, right);
                continue;
            }
            if (width > cap) {
                cap = width;
                xlo = realloc(xlo, sizeof(int) * (size_t)cap);
                xhi = realloc(xhi, sizeof(int) * (size_t)cap);
            }
            for (int i = 0; i < width; ++i)
                axis_range(left + i, b->dr[1], dw, b->sr[1], sw, average, &xlo[i], &xhi[i]);
            for (int y = top; y < bottom; ++y) {
                int ylo, yhi;
                if (custom) xrun_row(&xr, y, left, width);
                axis_range(y, b->dr[0], dh, b->sr[0], sh, average, &ylo, &yhi);
                if (ylo < src->bounds[0]) ylo = src->bounds[0];
                if (yhi > src->bounds[2]) yhi = src->bounds[2];
                if (yhi <= ylo) continue;
                int my = 0;
                if (b->mask) {
                    int mh = b->mr[2] - b->mr[0];
                    int mlo, mhi;
                    axis_range(y, b->dr[0], dh, b->mr[0], mh, 0, &mlo, &mhi);
                    my = mlo;
                    if (my < b->mask->bounds[0] || my >= b->mask->bounds[2]) continue;
                }
                for (int i = 0; i < width; ++i) {
                    int xl = xlo[i] < src->bounds[1] ? src->bounds[1] : xlo[i];
                    int xh = xhi[i] > src->bounds[3] ? src->bounds[3] : xhi[i];
                    if (xh <= xl) continue;
                    int dx = left + i - dst->bounds[1], dy = y - dst->bounds[0];
                    uint32_t sraw = qd_px_get(src, xl - src->bounds[1], ylo - src->bounds[0]);
                    uint16_t s[3];
                    int single = xh - xl == 1 && yhi - ylo == 1;
                    if ((raw || use_lut) && single) {
                        qd_px_put(dst, dx, dy, use_lut ? lut[sraw] : sraw | opaque);
                        continue;
                    }
                    if (single) {
                        qd_px_rgb(src, sraw, s);
                    } else {
                        uint64_t sum[3] = {0, 0, 0}, count = 0, alpha = 0;
                        for (int yy = ylo; yy < yhi; ++yy) {
                            for (int xx = xl; xx < xh; ++xx) {
                                uint16_t one[3];
                                uint32_t from = qd_px_get(src, xx - src->bounds[1], yy - src->bounds[0]);
                                qd_px_rgb(src, from, one);
                                alpha += from >> 24;
                                for (int c = 0; c < 3; ++c) sum[c] += one[c];
                                ++count;
                            }
                        }
                        for (int c = 0; c < 3; ++c) s[c] = (uint16_t)((sum[c] + count / 2) / count);
                        sraw = (uint32_t)((alpha + count / 2) / count) << 24;
                    }
                    uint32_t d = qd_px_get(dst, dx, dy);
                    int bg_match = mode == QD_TRANSPARENT && same_rgb(s, bg_src[0], bg_src[1], bg_src[2]);
                    uint32_t result = transfer(&x, s, bg_match, d);
                    if (mode == QD_SRC_OR && src_bits == 1 && !src_black(s)) result = d;
                    else if (x.cbits == 8 && !bg_match) result = result_alpha(&x, sraw & 0xff000000u, d) | (result & 0x00ffffff);
                    if (b->mask) {
                        int mw = b->mr[3] - b->mr[1];
                        int mlo, mhi;
                        axis_range(left + i, b->dr[1], dw, b->mr[1], mw, 0, &mlo, &mhi);
                        if (mlo < b->mask->bounds[1] || mlo >= b->mask->bounds[3]) continue;
                        uint16_t m[3], r16[3], d16[3];
                        qd_px_rgb(b->mask, qd_px_get(b->mask, mlo - b->mask->bounds[1], my - b->mask->bounds[0]), m);
                        if (!b->deep || qd_format_bits(b->mask->format) == 1) {
                            if (m[0] | m[1] | m[2]) continue;
                        } else if (m[0] == 0xffff && m[1] == 0xffff && m[2] == 0xffff) {
                            continue;
                        } else {
                            if (m[0] | m[1] | m[2]) {
                                qd_px_rgb(dst, result, r16);
                                qd_px_rgb(dst, d, d16);
                                for (int c = 0; c < 3; ++c) r16[c] = toward(d16[c], r16[c], 255 - (m[c] >> 8));
                                result = qd_px_from_rgb(dst, r16);
                            }
                            if (x.cbits == 8) result = (d & 0xff000000u) | (result & 0x00ffffff);
                        }
                    }
                    if (custom) {
                        xr.res[i] = result;
                        xr.src[i] = 0xff000000u | (uint32_t)(s[0] >> 8) << 16 | (uint32_t)(s[1] >> 8) << 8 | (s[2] >> 8);
                        xr.valid[i] = 1;
                        continue;
                    }
                    qd_px_put(dst, dx, dy, result);
                }
                if (custom) xrun_flush(&xr, width);
            }
        }
    }
    free(xlo);
    free(xhi);
    if (by_rows) rows_end(&rows);
    if (custom) xrun_end(&xr);
    qrgn_free(&area);
    free(copy);
}

struct pattern {
    int type;
    uint8_t bits[8];
    struct qt_pixels px;
    int width, height;
    uint32_t raw[4];
    int16_t origin[2];
};

static int power_of_two(int v) { return v > 0 && !(v & (v - 1)); }

static int pattern_type(uint32_t pixpat)
{
    uint32_t pp = pixpat ? gr32(pixpat) : 0;
    return pp ? (int16_t)gr16(pp) : 0;
}

static void pattern_load(struct pattern *p, uint32_t pixpat, uint32_t rec, const struct qt_pixels *dst)
{
    memset(p, 0xff, sizeof(p->bits));
    p->type = 0;
    qd_port_pattern_origin(rec, p->origin);
    uint32_t pp = pixpat ? gr32(pixpat) : 0;
    if (!pp) return;
    memcpy(p->bits, g2h(pp + 20), 8);
    int type = pattern_type(pixpat);
    uint32_t map = gr32(pp + 2), data = gr32(pp + 6);
    uint32_t pm = map ? gr32(map) : 0;
    if (type == 1 && pm && data && gr32(data)) {
        memset(&p->px, 0, sizeof(p->px));
        p->px.base_guest = gr32(data);
        p->px.base = g2h(p->px.base_guest);
        qd_read_rect(pm + 6, p->px.bounds);
        p->px.format = pixmap_format(pm);
        p->px.ctab = gr32(pm + 42);
        p->px.row_bytes = gr16(pm + 4) & 0x3fff;
        p->width = p->px.bounds[3] - p->px.bounds[1];
        p->height = p->px.bounds[2] - p->px.bounds[0];
        int bits = qd_format_bits(p->px.format);
        if (power_of_two(p->width) && power_of_two(p->height) && bits &&
            (uint32_t)p->px.row_bytes * (uint32_t)p->height <= s32_handle_size(data) &&
            (p->width * bits + 7) / 8 <= p->px.row_bytes)
            p->type = 1;
        return;
    }
    if (type == 2 && pm) {
        uint16_t rgb[3];
        qd_ctab_rgb(gr32(pm + 42), 0, rgb);
        uint32_t t = gr32(pm + 42) ? gr32(gr32(pm + 42)) : 0;
        if (t) {
            uint32_t e = t + 8;
            rgb[0] = gr16(e + 2);
            rgb[1] = gr16(e + 4);
            rgb[2] = gr16(e + 6);
        }
        p->type = 2;
        if (qd_px_direct(dst)) {
            for (int k = 0; k < 4; ++k) p->raw[k] = qd_px_from_rgb(dst, rgb);
            return;
        }
        int64_t total[3] = {0, 0, 0};
        static const int order[4] = {0, 3, 1, 2};
        for (int k = 0; k < 4; ++k) {
            uint16_t want[3], got[3];
            for (int c = 0; c < 3; ++c) {
                int64_t v = (int64_t)rgb[c] * (k + 1) - total[c];
                want[c] = (uint16_t)(v < 0 ? 0 : v > 65535 ? 65535 : v);
            }
            uint32_t raw = qd_px_from_rgb(dst, want);
            qd_px_rgb(dst, raw, got);
            for (int c = 0; c < 3; ++c) total[c] += got[c];
            p->raw[order[k]] = raw;
        }
    }
}

static int pattern_bit(const struct pattern *p, int h, int v)
{
    int row = (v + p->origin[1]) & 7, column = (h + p->origin[0]) & 7;
    return (p->bits[row] >> (7 - column)) & 1;
}

static uint32_t pattern_pixel(const struct pattern *p, const struct qt_pixels *dst, int h, int v)
{
    if (p->type == 2) return p->raw[((v + p->origin[1]) & 1) * 2 + ((h + p->origin[0]) & 1)];
    int x = (h + p->origin[0]) & (p->width - 1), y = (v + p->origin[1]) & (p->height - 1);
    uint16_t rgb[3];
    qd_px_rgb(&p->px, qd_px_get(&p->px, x, y), rgb);
    return qd_px_from_rgb(dst, rgb);
}

void qd_paint_region(uint32_t port, const struct qrgn *shape, uint32_t pixpat, int mode, int invert)
{
    uint32_t rec = qd_rec(port);
    struct qt_pixels dst;
    if (!rec || qrgn_empty(shape) || !qt_port_pixels(port, &dst) || !dst.base) {
        qd_hilite_done();
        return;
    }
    struct qrgn area;
    qrgn_init(&area);
    qd_port_clip(port, &area);
    qrgn_op(&area, shape, RGN_SECT, &area);
    if (qrgn_empty(&area)) {
        qrgn_free(&area);
        qd_hilite_done();
        return;
    }
    struct xfer x;
    xfer_init(&x, &dst, mode, rec, !pattern_type(pixpat), 0);
    int hilite = !(qd_hilite_mode() & 0x80);
    struct pattern pat;
    memset(&pat, 0, sizeof(pat));
    if (!invert) pattern_load(&pat, pixpat, rec, &dst);
    uint32_t fg_raw = drawn_pixel(&dst, x.fg), bg_raw = drawn_pixel(&dst, x.bg);
    struct xrun xr;
    int custom = xrun_begin(&xr, port, &dst);
    int copy = !invert && !custom && (mode == QD_SRC_COPY || mode == QD_PAT_COPY) && row_format(dst.format);
    uint32_t opaque = x.cbits == 8 ? 0xff000000u : 0;
    uint32_t *line = copy ? malloc(sizeof(uint32_t) * (size_t)(area.box[3] - area.box[1] + 1)) : NULL;
    for (int at = 0; at < area.len; at += 3 + 2 * area.data[at + 2]) {
        for (int k = 0; k < area.data[at + 2]; ++k) {
            int left = area.data[at + 3 + 2 * k], right = area.data[at + 4 + 2 * k];
            if (line) {
                int n = right - left, period = pat.type == 1 ? pat.width : 8, rows = pat.type == 1 ? pat.height : 8;
                for (int v = area.data[at], held = -1; v < area.data[at + 1]; ++v) {
                    int row = (v + pat.origin[1]) & (rows - 1);
                    if (row != held) {
                        for (int i = 0; i < n && i < period; ++i)
                            line[i] = opaque | (pat.type ? pattern_pixel(&pat, &dst, left + i, v)
                                                         : pattern_bit(&pat, left + i, v) ? fg_raw : bg_raw);
                        for (int i = period; i < n; ++i) line[i] = line[i - period];
                        held = row;
                    }
                    row_store(&dst, left - dst.bounds[1], v - dst.bounds[0], n, line);
                }
                continue;
            }
            for (int v = area.data[at]; v < area.data[at + 1]; ++v) {
                int dy = v - dst.bounds[0];
                if (custom) xrun_row(&xr, v, left, right - left);
                for (int h = left; h < right; ++h) {
                    int dx = h - dst.bounds[1];
                    uint32_t d = qd_px_get(&dst, dx, dy), out = d;
                    if (invert) {
                        out = hilite ? hilite_raw(&x, d) : invert_raw(&x, d);
                    } else if (pat.type) {
                        uint16_t rgb[3];
                        uint32_t raw = pattern_pixel(&pat, &dst, h, v);
                        qd_px_rgb(&dst, raw, rgb);
                        out = mode == QD_SRC_COPY || mode == QD_PAT_COPY ? raw : transfer(&x, rgb, same_rgb(rgb, x.bg[0], x.bg[1], x.bg[2]), d);
                    } else {
                        int bit = pattern_bit(&pat, h, v);
                        switch (mode < QD_PAT_COPY ? mode + QD_PAT_COPY : mode) {
                        case QD_PAT_COPY: out = bit ? fg_raw : bg_raw; break;
                        case QD_PAT_OR: out = bit ? fg_raw : d; break;
                        case QD_PAT_XOR: out = bit ? (hilite ? hilite_raw(&x, d) : invert_raw(&x, d)) : d; break;
                        case QD_PAT_BIC: out = bit ? bg_raw : d; break;
                        case QD_NOT_PAT_COPY: out = bit ? bg_raw : fg_raw; break;
                        case QD_NOT_PAT_OR: out = bit ? d : fg_raw; break;
                        case QD_NOT_PAT_XOR: out = bit ? d : (hilite ? hilite_raw(&x, d) : invert_raw(&x, d)); break;
                        case QD_NOT_PAT_BIC: out = bit ? d : bg_raw; break;
                        case QD_HILITE: out = bit ? hilite_raw(&x, d) : d; break;
                        default:
                            if (mode >= QD_BLEND && mode <= QD_AD_MIN) out = transfer(&x, bit ? x.fg : x.bg, !bit, d);
                            break;
                        }
                    }
                    if (x.cbits == 8) out |= 0xff000000u;
                    if (custom) {
                        xr.res[h - left] = out;
                        xr.src[h - left] = raw_argb(&dst, out);
                        xr.valid[h - left] = 1;
                    } else if (out != d) {
                        qd_px_put(&dst, dx, dy, out);
                    }
                }
                if (custom) xrun_flush(&xr, right - left);
            }
        }
    }
    free(line);
    if (custom) xrun_end(&xr);
    qt_port_drawn(port, area.box);
    qrgn_free(&area);
    qd_hilite_done();
}

static uint32_t dirty_region(uint32_t port, int create)
{
    struct qd_port *q = port_of(port);
    if (!q || (q->kind != KIND_VIEW && q->kind != KIND_WINDOW)) return 0;
    if (!q->dirty && create) q->dirty = qt_new_region();
    return q->dirty;
}

static void dirty_add(uint32_t port, const struct qrgn *add)
{
    uint32_t rgn = dirty_region(port, 1);
    if (!rgn) return;
    struct qrgn a;
    qrgn_init(&a);
    qd_rgn_read(rgn, &a);
    qrgn_op(&a, add, RGN_UNION, &a);
    qd_rgn_write(rgn, &a);
    qrgn_free(&a);
}

static void mark_drawn(uint32_t port, const int16_t r[4])
{
    struct qd_port *g = gworld_of(port);
    if (!g || g->kind != KIND_VIEW) return;
    int16_t b[4];
    qd_read_rect(g->rec + P_RECT, b);
    struct qrgn add;
    qrgn_init(&add);
    qrgn_rect16(&add, r);
    qrgn_sect_rect(&add, b);
    if (!qrgn_empty(&add)) dirty_add(port, &add);
    qrgn_free(&add);
}

void qt_port_drawn(uint32_t port, const int16_t r[4])
{
    struct qd_port *q = port_of(port);
    if (!q) return;
    if (q->kind == KIND_WINDOW) s32_window_port_flush(q->ref);
    else mark_drawn(q->ref, r);
}

void qt_port_display(uint32_t port)
{
    struct qd_port *q = port_of(port);
    if (q && q->kind == KIND_WINDOW) s32_window_port_display(q->ref);
}

static void bitmap_drawn(uint32_t bitmap, const int16_t r[4])
{
    struct qd_port *q = port_of_bitmap(bitmap);
    if (q) qt_port_drawn(q->ref, r);
}

void qd_std_bits(const struct qt_pixels *src, const int16_t sr[4], const int16_t dr[4], int mode, const struct qrgn *mask)
{
    uint32_t port = qt_current_port(), rec = qd_rec(port);
    if (!rec) return;
    qd_pic_bits(rec, src, sr, dr, mode, mask);
    struct qt_pixels dst;
    if (!qt_port_pixels(port, &dst) || !dst.base) return;
    struct qrgn clip;
    qrgn_init(&clip);
    qd_port_clip(port, &clip);
    if (mask) qrgn_op(&clip, mask, RGN_SECT, &clip);
    struct qd_blit b = {src, &dst, NULL, sr, dr, NULL, mode, &clip, 0, 1, port, port};
    qd_run_blit(&b);
    qrgn_free(&clip);
    qt_port_drawn(port, dr);
    qd_hilite_done();
}

static uint32_t guest_pixmap(const struct qt_pixels *src, uint32_t *pixels)
{
    int height = src->bounds[2] - src->bounds[0];
    size_t bytes = (size_t)src->row_bytes * (size_t)(height > 0 ? height : 0);
    *pixels = gmalloc(bytes ? bytes : 1);
    uint32_t pm = gcalloc(1, PIXMAP_RECORD_SIZE);
    if (!*pixels || !pm) return 0;
    if (bytes) memcpy(g2h(*pixels), src->base, bytes);
    fill_pixmap(pm, *pixels, src->row_bytes, src->bounds, src->format, src->ctab);
    return pm;
}

void qd_do_bits(const struct qt_pixels *src, uint32_t src_bits, const int16_t sr[4], const int16_t dr[4], int mode,
                const struct qrgn *mask, uint32_t mask_rgn)
{
    uint32_t proc = qd_port_proc(qd_current_rec(), 32, "_StdBits");
    if (!proc) {
        qd_std_bits(src, sr, dr, mode, mask);
        return;
    }
    uint32_t pixels = 0, made = 0, rgn = mask_rgn, made_rgn = 0;
    if (!src_bits) src_bits = made = guest_pixmap(src, &pixels);
    if (mask && !rgn) {
        rgn = made_rgn = qt_new_region();
        qd_rgn_write(rgn, mask);
    }
    uint32_t rects = gcalloc(2, 8);
    qd_write_rect(rects, sr);
    qd_write_rect(rects + 8, dr);
    uint32_t args[5] = {src_bits, rects, rects + 8, (uint32_t)(uint16_t)mode, rgn};
    if (src_bits) cpu_call(proc, args, 5);
    gfree(rects);
    if (made) gfree(made);
    if (pixels) gfree(pixels);
    if (made_rgn) qt_dispose_region(made_rgn);
}

static void copy_bits(uint32_t src_bits, uint32_t dst_bits, uint32_t sr_address, uint32_t dr_address, int mode,
                      uint32_t mask_rgn)
{
    struct qt_pixels src, dst;
    if (!sr_address || !dr_address || !qt_bitmap_pixels(src_bits, &src)) return;
    s32_gl_memory_read(src.base_guest);
    uint32_t current = qt_current_port();
    struct qd_port *target = port_of_bitmap(dst_bits);
    int to_current = target && target->ref == current;
    if (!qt_bitmap_pixels(dst_bits, &dst) && !(to_current && qd_pic_recording(target->rec))) return;
    int16_t sr[4], dr[4];
    qd_read_rect(sr_address, sr);
    qd_read_rect(dr_address, dr);
    struct qrgn mask;
    qrgn_init(&mask);
    if (mask_rgn) qd_rgn_read(mask_rgn, &mask);
    if (to_current) {
        qd_do_bits(&src, src_bits, sr, dr, mode, mask_rgn ? &mask : NULL, mask_rgn);
    } else {
        struct qd_blit b = {&src, &dst, NULL, sr, dr, NULL, mode, mask_rgn ? &mask : NULL, 0, 1, current, 0};
        qd_run_blit(&b);
        bitmap_drawn(dst_bits, dr);
        qd_hilite_done();
    }
    qrgn_free(&mask);
}

BRIDGE(b_CopyBits) { copy_bits(A(c, 0), A(c, 1), A(c, 2), A(c, 3), (int16_t)A(c, 4), A(c, 5)); }

static int mask_clip(uint32_t dst_bits, uint32_t mask_rgn, struct qrgn *out)
{
    struct qd_port *target = port_of_bitmap(dst_bits);
    int current = target && target->ref == qt_current_port();
    qrgn_init(out);
    if (current) qd_port_clip(target->ref, out);
    if (mask_rgn) {
        struct qrgn mask;
        qrgn_init(&mask);
        qd_rgn_read(mask_rgn, &mask);
        if (current) qrgn_op(out, &mask, RGN_SECT, out);
        else qrgn_copy(out, &mask);
        qrgn_free(&mask);
    }
    return current || mask_rgn;
}

BRIDGE(b_CopyMask)
{
    struct qt_pixels src, mask, dst;
    if (!A(c, 3) || !A(c, 4) || !A(c, 5) || !qt_bitmap_pixels(A(c, 0), &src) || !qt_bitmap_pixels(A(c, 1), &mask) ||
        !qt_bitmap_pixels(A(c, 2), &dst))
        return;
    s32_gl_memory_read(src.base_guest);
    s32_gl_memory_read(mask.base_guest);
    int16_t sr[4], mr[4], dr[4];
    qd_read_rect(A(c, 3), sr);
    qd_read_rect(A(c, 4), mr);
    qd_read_rect(A(c, 5), dr);
    struct qrgn clip;
    int clipped = mask_clip(A(c, 2), 0, &clip);
    struct qd_blit b = {&src, &dst, &mask, sr, dr, mr, QD_SRC_COPY, clipped ? &clip : NULL, 1, 1, qt_current_port(), 0};
    qd_run_blit(&b);
    qrgn_free(&clip);
    bitmap_drawn(A(c, 2), dr);
}

BRIDGE(b_CopyDeepMask)
{
    struct qt_pixels src, mask, dst;
    if (!A(c, 3) || !A(c, 4) || !A(c, 5) || !qt_bitmap_pixels(A(c, 0), &src) || !qt_bitmap_pixels(A(c, 2), &dst))
        return;
    int16_t sr[4], mr[4], dr[4];
    qd_read_rect(A(c, 3), sr);
    qd_read_rect(A(c, 4), mr);
    qd_read_rect(A(c, 5), dr);
    int have_mask = qt_bitmap_pixels(A(c, 1), &mask);
    s32_gl_memory_read(src.base_guest);
    if (have_mask) s32_gl_memory_read(mask.base_guest);
    struct qrgn clip;
    int clipped = mask_clip(A(c, 2), A(c, 7), &clip);
    struct qd_blit b = {&src, &dst, have_mask ? &mask : NULL, sr, dr, mr, (int16_t)A(c, 6), clipped ? &clip : NULL,
                        1,    1,    qt_current_port(), 0};
    qd_run_blit(&b);
    qrgn_free(&clip);
    bitmap_drawn(A(c, 2), dr);
}

void qt_port_rgb(uint32_t port, int background, uint16_t out[3])
{
    uint32_t rec = qd_rec(port);
    if (background) qd_port_bk_rgb(rec, out);
    else qd_port_fg_rgb(rec, out);
}

BRIDGE(b_RGBForeColor)
{
    uint16_t v[3];
    if (!A(c, 0)) return;
    read_rgb(A(c, 0), v);
    qd_port_set_rgb(qd_current_rec(), 0, v);
}

BRIDGE(b_RGBBackColor)
{
    uint16_t v[3];
    if (!A(c, 0)) return;
    read_rgb(A(c, 0), v);
    qd_port_set_rgb(qd_current_rec(), 1, v);
}

BRIDGE(b_GetForeColor)
{
    uint16_t v[3];
    qd_port_fg_rgb(qd_current_rec(), v);
    if (A(c, 0)) write_rgb(A(c, 0), v);
}

BRIDGE(b_GetBackColor)
{
    uint16_t v[3];
    qd_port_bk_rgb(qd_current_rec(), v);
    if (A(c, 0)) write_rgb(A(c, 0), v);
}

BRIDGE(b_GetPortForeColor)
{
    uint16_t v[3];
    qd_port_fg_rgb(qd_rec(A(c, 0)), v);
    if (A(c, 1)) write_rgb(A(c, 1), v);
    R32(c, A(c, 1));
}

BRIDGE(b_GetPortBackColor)
{
    uint16_t v[3];
    qd_port_bk_rgb(qd_rec(A(c, 0)), v);
    if (A(c, 1)) write_rgb(A(c, 1), v);
    R32(c, A(c, 1));
}

static uint32_t depth_format(int depth, uint32_t flags)
{
    int native = (flags & kNativeEndianPixMap) != 0;
    switch (depth) {
    case 0: return k32BGRAPixelFormat;
    case 24:
    case 32: return native ? k32BGRAPixelFormat : k32ARGBPixelFormat;
    case 16: return native ? QD_K16_LE555 : k16BE555PixelFormat;
    case 8: return k8IndexedPixelFormat;
    case 33: return QD_K1_GRAY;
    case 34: return QD_K2_GRAY;
    case 36: return QD_K4_GRAY;
    case 40: return k8IndexedGrayPixelFormat;
    case 4: return QD_K4_INDEXED;
    case 2: return QD_K2_INDEXED;
    case 1: return QD_K1_MONO;
    }
    return 0;
}

static int empty_bounds(uint32_t address)
{
    int16_t r[4];
    if (address) qd_read_rect(address, r);
    return !address || qd_rect_empty(r);
}

BRIDGE(b_NewGWorld)
{
    int depth = (int16_t)A(c, 1);
    uint32_t flags = A(c, 5) | (depth ? 0 : kNativeEndianPixMap), format = depth_format(depth, flags), table = 0;
    if (!A(c, 3) && depth > 32) table = qd_standard_table(depth - 32);
    uint32_t bounds = A(c, 2), local = 0;
    if (!depth && !empty_bounds(bounds)) { /* a place on the screen, only the size is kept */
        int16_t r[4];
        qd_read_rect(bounds, r);
        bounds = local = gmalloc(8);
        qd_write_rect(local, (const int16_t[4]){0, 0, (int16_t)(r[2] - r[0]), (int16_t)(r[3] - r[1])});
    }
    int32_t err = !format                ? cDepthErr
                  : empty_bounds(bounds) ? paramErr
                                         : create_gworld(A(c, 0), format, bounds, table ? table : A(c, 3), 0, 0, A(c, 4), flags);
    if (local) gfree(local);
    s32_handle_dispose(table);
    if (err && A(c, 0)) gw32(A(c, 0), 0);
    qd_set_error(err == paramErr ? noErr : err);
    R32(c, (uint32_t)err);
}

static uint32_t qt_world_format(uint32_t format, uint32_t *table)
{
    *table = 0;
    switch (format) {
    case QD_K2_GRAY:
    case QD_K4_GRAY:
    case k8IndexedGrayPixelFormat:
        *table = qd_standard_table((int)format);
        return format - 32;
    case k32ARGBPixelFormat:
    case k32BGRAPixelFormat:
    case k32RGBAPixelFormat:
    case k32ABGRPixelFormat:
    case k24BGRPixelFormat:
    case k24RGBPixelFormat:
    case k16BE555PixelFormat:
    case QD_K16_LE555:
    case k2vuyPixelFormat:
    case kYUVSPixelFormat:
    case k8IndexedPixelFormat:
    case QD_K4_INDEXED:
    case QD_K2_INDEXED:
    case QD_K1_MONO:
    case QD_K1_GRAY:
        return format;
    }
    return 0;
}

static void qt_new_gworld(struct gcall *c, uint32_t format, uint32_t base, int32_t row_bytes)
{
    uint32_t table;
    uint32_t real = qt_world_format(format, &table);
    int32_t err = !real                   ? cDepthErr
                  : empty_bounds(A(c, 2)) ? paramErr
                                          : create_gworld(A(c, 0), real, A(c, 2), A(c, 3) ? A(c, 3) : table, base, row_bytes, 0, A(c, 1) ? 0 : kNativeEndianPixMap);
    s32_handle_dispose(table);
    if (err && A(c, 0)) gw32(A(c, 0), 0);
    if (!err && base) gw16(gr32(port_of(gr32(A(c, 0)))->pixmap) + 14, 0);
    R32(c, (uint32_t)err);
}

BRIDGE(b_QTNewGWorld)
{
    uint32_t format = A(c, 1) == k24RGBPixelFormat ? k32ARGBPixelFormat : A(c, 1);
    qt_new_gworld(c, format ? format : k32BGRAPixelFormat, 0, 0);
}

BRIDGE(b_QTNewGWorldFromPtr) { qt_new_gworld(c, A(c, 1), A(c, 6), (int32_t)A(c, 7)); }

BRIDGE(b_DisposeGWorld)
{
    struct qd_port *g = gworld_of(A(c, 0));
    if (g && g->kind != KIND_SCREEN) destroy_port(g);
}

static void copy_image(const struct qt_pixels *from, const struct qt_pixels *to, const int16_t sr[4], const int16_t dr[4])
{
    struct qd_blit b = {from, to, NULL, sr, dr, NULL, QD_SRC_COPY, NULL, 0, 0, 0, 0};
    qd_run_blit(&b);
}

static void scale_clip(uint32_t rgn, const int16_t from[4], const int16_t to[4])
{
    struct qrgn s;
    qrgn_init(&s);
    qd_rgn_read(rgn, &s);
    if (s.box[0] > -32767 && s.box[1] > -32767 && s.box[2] < 32767 && s.box[3] < 32767) {
        qrgn_map(&s, from, to);
        qd_rgn_write(rgn, &s);
    }
    qrgn_free(&s);
}

BRIDGE(b_UpdateGWorld)
{
    uint32_t out = A(c, 0), ctab = A(c, 3), flags = A(c, 5);
    struct qd_port *g = out ? gworld_of(gr32(out)) : NULL;
    if (!g || !A(c, 2) || g->kind != KIND_GWORLD) {
        qd_set_error(paramErr);
        R32(c, 1u << 31);
        return;
    }
    int16_t depth = (int16_t)A(c, 1);
    uint32_t format = depth_format(depth, flags);
    if (!depth) flags |= kNativeEndianPixMap;
    if ((flags & noNewDevice) && A(c, 4)) {
        uint32_t device_ctab;
        uint32_t f = device_format(A(c, 4), &device_ctab);
        if (f) format = f;
        if (!ctab) ctab = device_ctab;
    }
    if (!format) {
        qd_set_error(cDepthErr);
        R32(c, 1u << 31);
        return;
    }
    int16_t bounds[4], old[4];
    qd_read_rect(A(c, 2), bounds);
    qd_read_rect(gr32(g->pixmap) + 6, old);
    int width = bounds[3] - bounds[1], height = bounds[2] - bounds[0];
    if (width <= 0 || height <= 0) {
        qd_set_error(noErr);
        R32(c, (uint32_t)paramErr);
        return;
    }
    int bits = qd_format_bits(format);
    int same_size = old[2] - old[0] == height && old[3] - old[1] == width;
    uint32_t old_table = gr32(gr32(g->pixmap) + 42);
    int new_table = bits <= 8 && ctab && gr32(ctab) && (!old_table || !gr32(old_table) || gr32(gr32(ctab)) != gr32(gr32(old_table)));
    if (same_size && format == g->format && !new_table) {
        int moved = memcmp(old, bounds, sizeof(old)) != 0;
        if (moved) {
            int dh = bounds[1] - old[1], dv = bounds[0] - old[0];
            qd_write_rect(gr32(g->pixmap) + 6, bounds);
            int16_t r[4];
            qd_read_rect(g->rec + P_RECT, r);
            r[0] = qd_clamp16(r[0] + dv);
            r[2] = qd_clamp16(r[2] + dv);
            r[1] = qd_clamp16(r[1] + dh);
            r[3] = qd_clamp16(r[3] + dh);
            qd_write_rect(g->rec + P_RECT, r);
            if (g->owns_device) fill_device(g, bounds);
            qt_region_set_rect(gr32(g->rec + P_VIS), bounds);
        }
        qd_set_error(noErr);
        R32(c, (moved ? alignPix : 0) | (bits == 32 ? mapPix | reallocPix : 0));
        return;
    }
    struct qt_pixels before;
    pixmap_pixels(g->pixmap, &before);
    int32_t rb = row_bytes_for(width, format, flags);
    size_t bytes = (size_t)rb * (size_t)(height ? height : 1);
    uint32_t pixels = gmemalign(16, bytes);
    uint32_t table = table_for(format, new_table ? ctab : (bits <= 8 && qd_format_bits(g->format) <= 8 ? old_table : 0));
    if (!pixels || !table) {
        if (pixels) gfree(pixels);
        s32_handle_dispose(table);
        qd_set_error(memFullErr);
        R32(c, 1u << 31);
        return;
    }
    memset(g2h(pixels), 0, bytes);
    struct qt_pixels after = {g2h(pixels), pixels, rb, {bounds[0], bounds[1], bounds[2], bounds[3]}, format, table, 1, 0};
    uint32_t result = same_size && format == g->format ? 0 : reallocPix;
    if (rb != g->row_bytes) result |= newRowBytes;
    if (format != g->format) result |= newDepth;
    if (new_table || bits == 32 || format != g->format) result |= mapPix;
    if (old[0] != bounds[0] || old[1] != bounds[1]) result |= alignPix;
    if (!same_size) result |= flags & clipPix ? clipPix : stretchPix;
    if (flags & stretchPix) {
        copy_image(&before, &after, old, bounds);
    } else if (flags & clipPix) {
        int16_t dr[4] = {bounds[0], bounds[1], (int16_t)(bounds[0] + (old[2] - old[0])), (int16_t)(bounds[1] + (old[3] - old[1]))};
        copy_image(&before, &after, old, dr);
    }
    if (g->owns_pixels) gfree(g->pixels);
    s32_handle_dispose(g->ctab);
    g->pixels = pixels;
    g->owns_pixels = 1;
    g->row_bytes = rb;
    g->ctab = table;
    g->format = format;
    struct pixmap_info *info = pixmap_info(g->pixmap, 0);
    if (info) info->row_bytes = 0;
    fill_pixmap(gr32(g->pixmap), pixels, rb, bounds, format, table);
    if ((flags & noNewDevice) && A(c, 4)) {
        if (g->owns_device) s32_handle_dispose(g->device);
        s32_handle_dispose(g->device_pixmap);
        g->device_pixmap = 0;
        g->device = A(c, 4);
        g->owns_device = 0;
    } else if (g->owns_device) {
        fill_device(g, bounds);
    }
    qd_write_rect(g->rec + P_RECT, bounds);
    qt_region_set_rect(gr32(g->rec + P_VIS), bounds);
    if (!same_size) scale_clip(gr32(g->rec + P_CLIP), old, bounds);
    qd_refresh_fg_bk(g->rec);
    qd_set_error(noErr);
    R32(c, result);
}

BRIDGE(b_NewGWorldFromPtr)
{
    uint32_t format = A(c, 1);
    int32_t err = !qd_format_bits(format) ? cDepthErr
                  : empty_bounds(A(c, 2)) ? paramErr
                                          : create_gworld(A(c, 0), format, A(c, 2), A(c, 3), A(c, 6), (int32_t)A(c, 7), A(c, 4), A(c, 5));
    if (err && A(c, 0)) gw32(A(c, 0), 0);
    if (!err) gw16(gr32(port_of(gr32(A(c, 0)))->pixmap) + 14, 4);
    R32(c, (uint32_t)err);
}

BRIDGE(b_GetGWorld)
{
    uint32_t port = qt_current_port();
    if (A(c, 0)) gw32(A(c, 0), port);
    if (A(c, 1)) gw32(A(c, 1), current_device());
}

BRIDGE(b_SetGWorld)
{
    qt_set_current_port(A(c, 0));
    struct qd_port *g = gworld_of(A(c, 0));
    thread_device = g && g->kind != KIND_SCREEN ? g->device : A(c, 1);
}

BRIDGE(b_GetPortPixMap)
{
    struct qd_port *q = port_of(A(c, 0));
    window_current(q);
    R32(c, q ? gr32(q->rec + P_PIXMAP) : 0);
}

BRIDGE(b_GetGWorldDevice)
{
    struct qd_port *g = gworld_of(A(c, 0));
    R32(c, g ? g->device : main_device());
}

BRIDGE(b_LockPixels)
{
    struct qd_port *g = port_of_pixmap(A(c, 0));
    if (g && g->owns_pixels) g->state |= pixelsLocked;
    R32(c, 1);
}

BRIDGE(b_UnlockPixels)
{
    struct qd_port *g = port_of_pixmap(A(c, 0));
    if (g) g->state &= ~(uint32_t)pixelsLocked;
}

BRIDGE(b_GetPixelsState)
{
    struct qd_port *g = port_of_pixmap(A(c, 0));
    R32(c, g ? g->state : 0);
}

BRIDGE(b_SetPixelsState)
{
    struct qd_port *g = port_of_pixmap(A(c, 0));
    if (g) g->state = A(c, 1) & pixelsLocked;
}

BRIDGE(b_PixMap32Bit) { R32(c, 0); }

BRIDGE(b_GetPixBaseAddr) { R32(c, A(c, 0) && gr32(A(c, 0)) ? gr32(gr32(A(c, 0))) : 0); }

BRIDGE(b_GetPixRowBytes) { R32(c, (uint32_t)row_bytes_of(A(c, 0))); }
BRIDGE(b_QTGetPixMapHandleRowBytes) { R32(c, (uint32_t)row_bytes_of(A(c, 0))); }

BRIDGE(b_QTSetPixMapHandleRowBytes)
{
    if (!A(c, 0) || !gr32(A(c, 0))) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    int32_t rb = (int32_t)A(c, 1);
    pixmap_info(A(c, 0), 1)->row_bytes = rb;
    uint32_t pm = gr32(A(c, 0));
    gw16(pm + 4, (uint16_t)((gr16(pm + 4) & 0xc000) | (rb > 0x3fff ? 0x3fff : rb)));
    R32(c, noErr);
}

BRIDGE(b_GetPixDepth) { R32(c, A(c, 0) && gr32(A(c, 0)) ? (uint32_t)(int32_t)(int16_t)gr16(gr32(A(c, 0)) + 32) : 0); }

BRIDGE(b_GetPixBounds)
{
    if (A(c, 0) && gr32(A(c, 0)) && A(c, 1)) memcpy(AP(c, 1), g2h(gr32(A(c, 0)) + 6), 8);
    R32(c, A(c, 1));
}

/* without a port, that of the current one: TextMate takes its height for a menu item's context */
BRIDGE(b_GetPortBounds)
{
    int16_t r[4] = {0, 0, 0, 0};
    struct qd_port *q = port_of(A(c, 0) ? A(c, 0) : qt_current_port());
    if (!q || q->kind == KIND_WINDOW) s32_window_port_bounds(q ? q->ref : A(c, 0), r);
    if (q) qd_read_rect(q->rec + P_RECT, r);
    if (A(c, 1)) qd_write_rect(A(c, 1), r);
    R32(c, A(c, 1));
}

BRIDGE(b_SetPortBounds)
{
    uint32_t rec = qd_rec(A(c, 0));
    if (rec && A(c, 1)) memcpy(g2h(rec + P_RECT), AP(c, 1), 8);
}

BRIDGE(b_IsValidPort) { R32(c, port_of(A(c, 0)) != NULL); }

BRIDGE(b_IsPortOffscreen)
{
    struct qd_port *g = gworld_of(A(c, 0));
    R32(c, g && g->kind == KIND_GWORLD);
}

BRIDGE(b_GetPortBitMapForCopyBits)
{
    struct qd_port *q = port_of(A(c, 0));
    window_current(q);
    R32(c, q ? q->rec + 2 : A(c, 0));
}

BRIDGE(b_GetGDevice) { R32(c, current_device()); }
BRIDGE(b_SetGDevice) { thread_device = A(c, 0); }
BRIDGE(b_GetNextDevice) { R32(c, 0); }

BRIDGE(b_TestDeviceAttribute)
{
    uint32_t gd = A(c, 0);
    int attribute = (int16_t)A(c, 1);
    if (!gd || !gr32(gd)) {
        R32(c, 0);
        return;
    }
    if (gd == main_device()) {
        R32(c, attribute == gdDevType || attribute == ramInit || attribute == mainScreen || attribute == allInit ||
                   attribute == screenDevice || attribute == screenActive || attribute == ext32Device);
        return;
    }
    R32(c, (gr16(gr32(gd) + 20) >> (attribute & 15)) & 1);
}

static struct pixmap_info *gamma_info(uint32_t pmh) { return pmh ? pixmap_info(pmh, 1) : NULL; }

BRIDGE(b_QTGetPixMapHandleGammaLevel)
{
    struct pixmap_info *p = gamma_info(A(c, 0));
    R32(c, (uint32_t)(p ? p->gamma : kQTUseSourceGammaLevel));
}

BRIDGE(b_QTSetPixMapHandleGammaLevel)
{
    struct pixmap_info *p = gamma_info(A(c, 0));
    if (p) p->gamma = (int32_t)A(c, 1);
    R32(c, (uint32_t)(p ? noErr : paramErr));
}

BRIDGE(b_QTGetPixMapHandleRequestedGammaLevel)
{
    struct pixmap_info *p = gamma_info(A(c, 0));
    R32(c, (uint32_t)(p ? p->requested_gamma : kQTUseSourceGammaLevel));
}

BRIDGE(b_QTSetPixMapHandleRequestedGammaLevel)
{
    struct pixmap_info *p = gamma_info(A(c, 0));
    if (p) p->requested_gamma = (int32_t)A(c, 1);
    R32(c, (uint32_t)(p ? noErr : paramErr));
}

BRIDGE(b_QTGetPixelSize)
{
    uint32_t format = A(c, 0);
    int bits = qd_format_bits(format);
    if (format == QT_FOURCC('L', '5', '6', '5') || format == QT_FOURCC('B', '5', '6', '5') || format == QT_FOURCC('5', '5', '5', '1')) bits = 16;
    if (format == QT_FOURCC('y', '4', '2', '0')) bits = 8;
    R32(c, (uint32_t)bits);
}

BRIDGE(b_QTGetPixMapPtrRowBytes)
{
    R32(c, A(c, 0) ? (uint32_t)recorded_row_bytes(A(c, 0), pixmap_info(A(c, 0), 0), NULL) : 0);
}

BRIDGE(b_QTSetPixMapPtrRowBytes)
{
    if (!A(c, 0)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    int32_t rb = (int32_t)A(c, 1);
    pixmap_info(A(c, 0), 1)->row_bytes = rb;
    gw16(A(c, 0) + 4, (uint16_t)((gr16(A(c, 0) + 4) & 0xc000) | (rb > 0x3fff ? 0x3fff : rb)));
    R32(c, noErr);
}

BRIDGE(b_QTGetPixMapPtrGammaLevel)
{
    struct pixmap_info *p = A(c, 0) ? pixmap_info(A(c, 0), 0) : NULL;
    R32(c, (uint32_t)(p ? p->gamma : kQTUseSourceGammaLevel));
}

BRIDGE(b_QTSetPixMapPtrGammaLevel)
{
    struct pixmap_info *p = A(c, 0) ? pixmap_info(A(c, 0), 1) : NULL;
    if (p) p->gamma = (int32_t)A(c, 1);
    R32(c, (uint32_t)(p ? noErr : paramErr));
}

BRIDGE(b_QTGetPixMapPtrRequestedGammaLevel)
{
    struct pixmap_info *p = A(c, 0) ? pixmap_info(A(c, 0), 0) : NULL;
    R32(c, (uint32_t)(p ? p->requested_gamma : kQTUseSourceGammaLevel));
}

BRIDGE(b_QTSetPixMapPtrRequestedGammaLevel)
{
    struct pixmap_info *p = A(c, 0) ? pixmap_info(A(c, 0), 1) : NULL;
    if (p) p->requested_gamma = (int32_t)A(c, 1);
    R32(c, (uint32_t)(p ? noErr : paramErr));
}

static uint32_t port_region(uint32_t port, int clip)
{
    uint32_t rec = qd_rec(port);
    return rec ? gr32(rec + (clip ? P_CLIP : P_VIS)) : 0;
}

BRIDGE(b_GetClip) { qt_region_copy(port_region(qt_current_port(), 1), A(c, 0)); }
BRIDGE(b_SetClip) { qt_region_copy(A(c, 0), port_region(qt_current_port(), 1)); }

BRIDGE(b_GetPortVisibleRegion)
{
    qt_region_copy(port_region(A(c, 0), 0), A(c, 1));
    R32(c, A(c, 1));
}

BRIDGE(b_SetPortVisibleRegion) { qt_region_copy(A(c, 1), port_region(A(c, 0), 0)); }

BRIDGE(b_GetPortClipRegion)
{
    qt_region_copy(port_region(A(c, 0), 1), A(c, 1));
    R32(c, A(c, 1));
}

BRIDGE(b_SetPortClipRegion) { qt_region_copy(A(c, 1), port_region(A(c, 0), 1)); }

enum { TEXT_FONT, TEXT_FACE, TEXT_MODE, TEXT_SIZE };

static const uint32_t text_offsets[] = {P_TXFONT, P_TXFACE, P_TXMODE, P_TXSIZE};

static int16_t port_text(uint32_t port, int field)
{
    uint32_t rec = qd_rec(port);
    if (!rec) return field == TEXT_MODE ? QD_SRC_OR : 0;
    return field == TEXT_FACE ? gr8(rec + P_TXFACE) : (int16_t)gr16(rec + text_offsets[field]);
}

static void set_text(uint32_t rec, int field, int16_t value)
{
    if (!rec) return;
    if (field == TEXT_FACE) {
        gw8(rec + P_TXFACE, (uint8_t)value);
        gw8(rec + P_TXFACE + 1, 0);
    } else {
        gw16(rec + text_offsets[field], (uint16_t)value);
    }
}

BRIDGE(b_GetPortTextFont) { R32(c, (uint32_t)(int32_t)port_text(A(c, 0), TEXT_FONT)); }
BRIDGE(b_GetPortTextMode) { R32(c, (uint32_t)(int32_t)port_text(A(c, 0), TEXT_MODE)); }
BRIDGE(b_GetPortTextSize) { R32(c, (uint32_t)(int32_t)port_text(A(c, 0), TEXT_SIZE)); }
BRIDGE(b_GetPortTextFace) { R32(c, (uint32_t)(uint8_t)port_text(A(c, 0), TEXT_FACE)); }
BRIDGE(b_TextFont) { set_text(qd_current_rec(), TEXT_FONT, (int16_t)A(c, 0)); }
BRIDGE(b_TextFace) { set_text(qd_current_rec(), TEXT_FACE, (int16_t)A(c, 0)); }
BRIDGE(b_TextMode) { set_text(qd_current_rec(), TEXT_MODE, (int16_t)A(c, 0)); }
BRIDGE(b_TextSize)
{
    uint32_t rec = qd_current_rec();
    if (rec && port_text(qt_current_port(), TEXT_SIZE) != (int16_t)A(c, 0)) gw16(rec + P_CHEXTRA, 0);
    set_text(rec, TEXT_SIZE, (int16_t)A(c, 0));
}
BRIDGE(b_SetPortTextFont) { set_text(qd_rec(A(c, 0)), TEXT_FONT, (int16_t)A(c, 1)); }
BRIDGE(b_SetPortTextFace) { set_text(qd_rec(A(c, 0)), TEXT_FACE, (int16_t)A(c, 1)); }
BRIDGE(b_SetPortTextMode) { set_text(qd_rec(A(c, 0)), TEXT_MODE, (int16_t)A(c, 1)); }
BRIDGE(b_SetPortTextSize) { set_text(qd_rec(A(c, 0)), TEXT_SIZE, (int16_t)A(c, 1)); }

void qt_port_text_style(uint32_t port, struct qt_text_style *out)
{
    out->font = port_text(port, TEXT_FONT);
    out->face = (int16_t)(uint8_t)port_text(port, TEXT_FACE);
    out->mode = port_text(port, TEXT_MODE);
    out->size = port_text(port, TEXT_SIZE);
    out->space_extra = out->char_extra = 0;
    uint32_t rec = qd_rec(port);
    if (!rec) return;
    out->space_extra = (int32_t)gr32(rec + P_SPEXTRA);
    int size = out->size > 0 ? out->size : s32_font_default_size();
    out->char_extra = (int32_t)(int16_t)gr16(rec + P_CHEXTRA) * 16 * size;
}

static int16_t scaled_extra(int32_t value, int size)
{
    double v = floor(value / 16.0 / size);
    return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
}

void qt_set_port_extra(uint32_t port, int character, int32_t value)
{
    uint32_t rec = qd_rec(port);
    if (!rec) return;
    int size = port_text(port, TEXT_SIZE);
    if (character) gw16(rec + P_CHEXTRA, (uint16_t)scaled_extra(value, size > 0 ? size : s32_font_default_size()));
    else gw32(rec + P_SPEXTRA, (uint32_t)value);
}

void qt_port_pen(uint32_t port, struct qt_pen *out)
{
    uint32_t rec = qd_rec(port);
    if (!rec) {
        *out = (struct qt_pen){0, 0, 1, 1, QD_PAT_COPY, 0};
        return;
    }
    out->v = (int16_t)gr16(rec + P_PNLOC);
    out->h = (int16_t)gr16(rec + P_PNLOC + 2);
    out->height = (int16_t)gr16(rec + P_PNSIZE);
    out->width = (int16_t)gr16(rec + P_PNSIZE + 2);
    out->mode = (int16_t)gr16(rec + P_PNMODE);
    out->visible = (int16_t)gr16(rec + P_PNVIS);
}

void qt_set_port_pen(uint32_t port, const struct qt_pen *pen)
{
    uint32_t rec = qd_rec(port);
    if (!rec) return;
    gw16(rec + P_PNLOC, (uint16_t)pen->v);
    gw16(rec + P_PNLOC + 2, (uint16_t)pen->h);
    gw16(rec + P_PNSIZE, (uint16_t)pen->height);
    gw16(rec + P_PNSIZE + 2, (uint16_t)pen->width);
    gw16(rec + P_PNMODE, (uint16_t)pen->mode);
    gw16(rec + P_PNVIS, (uint16_t)pen->visible);
}

BRIDGE(b_GetPortPenLocation)
{
    struct qt_pen pen;
    qt_port_pen(A(c, 0), &pen);
    if (A(c, 1)) {
        gw16(A(c, 1), (uint16_t)pen.v);
        gw16(A(c, 1) + 2, (uint16_t)pen.h);
    }
    R32(c, A(c, 1));
}

int qt_port_has_pixels(uint32_t port)
{
    struct qt_pixels p;
    return qt_port_pixels(port, &p);
}

void qt_port_fill(uint32_t port, const int16_t r[4], const uint16_t color[3])
{
    struct qt_pixels dst;
    if (!qt_port_pixels(port, &dst)) return;
    struct qrgn clip;
    qrgn_init(&clip);
    qd_port_clip(port, &clip);
    qrgn_sect_rect(&clip, r);
    uint32_t raw = qd_px_from_rgb(&dst, color);
    for (int at = 0; at < clip.len; at += 3 + 2 * clip.data[at + 2]) {
        for (int k = 0; k < clip.data[at + 2]; ++k) {
            for (int y = clip.data[at]; y < clip.data[at + 1]; ++y) {
                for (int x = clip.data[at + 3 + 2 * k]; x < clip.data[at + 4 + 2 * k]; ++x)
                    qd_px_put(&dst, x - dst.bounds[1], y - dst.bounds[0], raw);
            }
        }
    }
    qrgn_free(&clip);
    qt_port_drawn(port, r);
}

int qt_port_composite(uint32_t port, const uint8_t *src, int width, int height, int32_t stride, int left, int top,
                      int how)
{
    struct qt_pixels dst;
    if (!qt_port_pixels(port, &dst)) return 0;
    struct qrgn clip;
    qrgn_init(&clip);
    qd_port_clip(port, &clip);
    int16_t area[4] = {qd_clamp16(top), qd_clamp16(left), qd_clamp16(top + height), qd_clamp16(left + width)};
    qrgn_sect_rect(&clip, area);
    int16_t drawn[4] = {32767, 32767, -32768, -32768};
    for (int at = 0; at < clip.len; at += 3 + 2 * clip.data[at + 2]) {
        for (int k = 0; k < clip.data[at + 2]; ++k) {
            for (int v = clip.data[at]; v < clip.data[at + 1]; ++v) {
                const uint8_t *row = src + (size_t)(v - top) * (size_t)stride;
                for (int h = clip.data[at + 3 + 2 * k]; h < clip.data[at + 4 + 2 * k]; ++h) {
                    const uint8_t *s = row + 4 * (h - left);
                    int a = s[3];
                    if (!a) continue;
                    uint32_t raw = qd_px_get(&dst, h - dst.bounds[1], v - dst.bounds[0]);
                    uint16_t d16[3];
                    qd_px_rgb(&dst, raw, d16);
                    uint8_t d[3] = {(uint8_t)(d16[0] >> 8), (uint8_t)(d16[1] >> 8), (uint8_t)(d16[2] >> 8)};
                    for (int c = 0; c < 3; ++c) {
                        if (how == QT_COMPOSITE_XOR) d[c] = (uint8_t)((d[c] * (255 - a) + (255 - d[c]) * a + 127) / 255);
                        else d[c] = clamp8(s[c] + (d[c] * (255 - a) + 127) / 255);
                    }
                    uint16_t out[3] = {(uint16_t)(d[0] * 257), (uint16_t)(d[1] * 257), (uint16_t)(d[2] * 257)};
                    qd_px_put(&dst, h - dst.bounds[1], v - dst.bounds[0], qd_px_from_rgb(&dst, out));
                    if (v < drawn[0]) drawn[0] = (int16_t)v;
                    if (h < drawn[1]) drawn[1] = (int16_t)h;
                    if (v + 1 > drawn[2]) drawn[2] = (int16_t)(v + 1);
                    if (h + 1 > drawn[3]) drawn[3] = (int16_t)(h + 1);
                }
            }
        }
    }
    qrgn_free(&clip);
    if (!qd_rect_empty(drawn)) qt_port_drawn(port, drawn);
    return 1;
}

void qt_copy_pixels(const struct qt_pixels *src, const int16_t sr[4], const struct qt_pixels *dst, const int16_t dr[4],
                    int mode, uint32_t mask)
{
    struct qrgn clip;
    qrgn_init(&clip);
    if (mask) qd_rgn_read(mask, &clip);
    int m = mode & ~QD_DITHER;
    if (m != QD_TRANSPARENT) m = QD_SRC_COPY;
    struct qd_blit b = {src, dst, NULL, sr, dr, NULL, m, mask ? &clip : NULL, 0, 0, m == QD_TRANSPARENT ? qt_current_port() : 0, 0};
    qd_run_blit(&b);
    qrgn_free(&clip);
}

int qt_pixmap_pixels(uint32_t pixmap, struct qt_pixels *out)
{
    memset(out, 0, sizeof(*out));
    return pixmap_pixels(pixmap, out);
}

uint32_t qt_standard_ctab(int gray)
{
    static uint32_t tables[2];
    pthread_mutex_lock(&lock);
    if (!tables[gray != 0]) tables[gray != 0] = standard_ctab(gray != 0);
    uint32_t t = tables[gray != 0];
    pthread_mutex_unlock(&lock);
    return t;
}

uint32_t qt_port_pixmap(uint32_t port)
{
    struct qd_port *g = gworld_of(port);
    return g ? g->pixmap : 0;
}

uint32_t *qd_port_open_context(uint32_t port)
{
    struct qd_port *q = port_of(port);
    return q ? &q->open_context : NULL;
}

uint32_t qd_port_pixmap(uint32_t port)
{
    uint32_t rec = qd_rec(port);
    return rec ? gr32(rec + P_PIXMAP) : 0;
}

void qt_port_save(struct qt_port_state *s)
{
    s->thread_port = thread_port;
    s->global_port = global_port;
    s->device = thread_device;
    s->set = thread_port_set;
}

void qt_port_restore(const struct qt_port_state *s)
{
    thread_port = s->thread_port;
    global_port = s->global_port;
    thread_device = s->device;
    thread_port_set = s->set;
}

uint32_t qt_gworld_new(uint32_t format, const int16_t r[4], uint32_t ctab)
{
    uint32_t slot = gcalloc(1, 12);
    qd_write_rect(slot + 4, r);
    uint32_t port = 0;
    if (create_gworld(slot, format ? format : k32ARGBPixelFormat, slot + 4, ctab, 0, 0, 0, 0) == noErr)
        port = gr32(slot);
    gfree(slot);
    return port;
}

void qt_gworld_dispose(uint32_t port)
{
    struct qd_port *g = gworld_of(port);
    if (g && g->kind != KIND_SCREEN) destroy_port(g);
}

static void view_port_rect(uint32_t port, const int16_t rect[4], const int16_t memory[4])
{
    int16_t seen[4] = {MAX(rect[0], memory[0]), MAX(rect[1], memory[1]), MIN(rect[2], memory[2]), MIN(rect[3], memory[3])};
    qd_write_rect(gr32(gworld_of(port)->device) + 34, rect);
    qd_write_rect(port + P_RECT, rect);
    qt_region_set_rect(gr32(port + P_VIS), seen);
}

/* As on 10.7: a view's port reaches over its whole window, title bar included, in the order Intel windows had. */
uint32_t qt_view_port_new(const int16_t rect[4], const int16_t memory[4])
{
    uint32_t slot = gcalloc(1, 12);
    qd_write_rect(slot + 4, memory);
    uint32_t port = 0;
    if (create_gworld(slot, k32BGRAPixelFormat, slot + 4, 0, 0, 0, 0, 0) == noErr) {
        port = gr32(slot);
        port_of(port)->kind = KIND_VIEW;
        view_port_rect(port, rect, memory);
    }
    gfree(slot);
    return port;
}

void qt_view_port_resize(uint32_t port, const int16_t rect[4], const int16_t memory[4])
{
    struct qd_port *g = gworld_of(port);
    if (!g || g->kind != KIND_VIEW) return;
    int16_t old[4], old_memory[4];
    int width = memory[3] - memory[1], height = memory[2] - memory[0];
    qd_read_rect(port + P_RECT, old);
    qd_read_rect(gr32(g->pixmap) + 6, old_memory);
    if (!memcmp(old, rect, sizeof(old)) && !memcmp(old_memory, memory, sizeof(old))) return;
    int32_t rb = (int32_t)((width * 4 + 31) & ~31);
    if (rb <= 0) rb = 32;
    size_t bytes = (size_t)rb * (size_t)(height > 0 ? height : 1);
    uint32_t pixels = gmemalign(16, bytes);
    if (!pixels) return;
    memset(g2h(pixels), 0, bytes);
    if (g->old_pixels) gfree(g->old_pixels);
    g->old_pixels = g->owns_pixels ? g->pixels : 0;
    g->pixels = pixels;
    g->owns_pixels = 1;
    g->row_bytes = rb;
    struct pixmap_info *info = pixmap_info(g->pixmap, 0);
    if (info) info->row_bytes = 0;
    fill_pixmap(gr32(g->pixmap), pixels, rb, memory, g->format, g->ctab);
    view_port_rect(port, rect, memory);
    uint32_t dirty = dirty_region(port, 0);
    if (dirty) qt_region_set_rect(dirty, (const int16_t[4]){0, 0, 0, 0});
}

void qt_view_port_dispose(uint32_t port)
{
    struct qd_port *g = gworld_of(port);
    if (g && g->kind == KIND_VIEW) destroy_port(g);
}

int qt_is_view_port(uint32_t port)
{
    struct qd_port *g = gworld_of(port);
    return g && g->kind == KIND_VIEW;
}

int qt_port_flush(uint32_t port, uint32_t rgn)
{
    struct qd_port *display = port_of(port);
    if (display && display->display) {
        struct qt_pixels px;
        if (s32_display_captured() && pixmap_pixels(display->pixmap, &px))
            s32_display_port_present(px.base, px.bounds[3] - px.bounds[1], px.bounds[2] - px.bounds[0], px.row_bytes, 32);
        return 1;
    }
    uint32_t dirty = dirty_region(port, 0);
    int16_t box[4] = {0, 0, 0, 0};
    qt_region_bounds(rgn ? rgn : dirty, box);
    if (dirty) {
        if (rgn) {
            struct qrgn d, r;
            qrgn_init(&d);
            qrgn_init(&r);
            qd_rgn_read(dirty, &d);
            qd_rgn_read(rgn, &r);
            qrgn_op(&d, &r, RGN_DIFF, &d);
            qd_rgn_write(dirty, &d);
            qrgn_free(&d);
            qrgn_free(&r);
        } else {
            qt_region_set_rect(dirty, (const int16_t[4]){0, 0, 0, 0});
        }
    }
    if (!qt_is_view_port(port)) return 0;
    if (qd_rect_empty(box)) {
        if (rgn) return 1;
        qd_read_rect(port + P_RECT, box);
    }
    qt_view_flush(port, box);
    return 1;
}

BRIDGE(b_QDIsPortBuffered)
{
    struct qd_port *q = port_of(A(c, 0));
    R32(c, q && (q->kind == KIND_VIEW || q->kind == KIND_WINDOW));
}

BRIDGE(b_QDIsPortBufferDirty)
{
    int16_t b[4] = {0, 0, 0, 0};
    qt_region_bounds(dirty_region(A(c, 0), 0), b);
    R32(c, !qd_rect_empty(b));
}

BRIDGE(b_QDGetDirtyRegion)
{
    if (!A(c, 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint32_t dirty = dirty_region(A(c, 0), 0);
    if (dirty) qt_region_copy(dirty, A(c, 1));
    else qt_region_set_rect(A(c, 1), (const int16_t[4]){0, 0, 0, 0});
    R32(c, noErr);
}

BRIDGE(b_QDSetDirtyRegion)
{
    if (!A(c, 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint32_t dirty = dirty_region(A(c, 0), 1);
    if (dirty) qt_region_copy(A(c, 1), dirty);
    R32(c, (uint32_t)(dirty ? noErr : paramErr));
}

BRIDGE(b_QDAddRectToDirtyRegion)
{
    if (!A(c, 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    int16_t r[4];
    qd_read_rect(A(c, 1), r);
    struct qrgn add;
    qrgn_init(&add);
    qrgn_rect16(&add, r);
    dirty_add(A(c, 0), &add);
    qrgn_free(&add);
    R32(c, noErr);
}

BRIDGE(b_QDAddRegionToDirtyRegion)
{
    if (!A(c, 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    struct qrgn add;
    qrgn_init(&add);
    qd_rgn_read(A(c, 1), &add);
    dirty_add(A(c, 0), &add);
    qrgn_free(&add);
    R32(c, noErr);
}

static uint32_t gray_ctab(int depth)
{
    int n = 1 << depth;
    uint32_t h = s32_handle_new(8 + 8 * (uint32_t)n, 1);
    if (!h) return 0;
    uint32_t t = gr32(h);
    gw32(t, (uint32_t)(32 + depth));
    gw16(t + 6, (uint16_t)(n - 1));
    for (int k = 0; k < n; ++k) {
        uint16_t v = (uint16_t)(65535 - (uint32_t)k * 65535 / (uint32_t)(n - 1));
        uint32_t e = t + 8 + 8 * (uint32_t)k;
        gw16(e, (uint16_t)k);
        gw16(e + 2, v);
        gw16(e + 4, v);
        gw16(e + 6, v);
    }
    return h;
}

BRIDGE(b_SetPortBits)
{
    uint32_t bm = A(c, 0);
    struct qd_port *q = port_of(qt_current_port());
    if (!q || !bm) return;
    uint16_t rb = gr16(bm + 4);
    if ((rb & 0xc000) == 0xc000) {
        gw32(q->rec + P_PIXMAP, gr32(bm));
        return;
    }
    if (!q->bits_pixmap) {
        q->bits_pixmap = s32_handle_new(PIXMAP_RECORD_SIZE, 1);
        q->bits_ctab = gray_ctab(1);
        if (!q->bits_pixmap) return;
    }
    uint32_t pm = gr32(q->bits_pixmap);
    if (rb & 0x8000) {
        memcpy(g2h(pm), g2h(bm), PIXMAP_RECORD_SIZE);
    } else {
        int16_t bounds[4];
        qd_read_rect(bm + 6, bounds);
        fill_pixmap(pm, gr32(bm), rb & 0x3fff, bounds, QD_K1_MONO, q->bits_ctab);
    }
    gw32(q->rec + P_PIXMAP, q->bits_pixmap);
}

BRIDGE(b_CreateNewPort)
{
    struct qd_port *q = calloc(1, sizeof(*q));
    q->kind = KIND_CREATED;
    q->format = k32BGRAPixelFormat;
    int16_t r[4] = {0, 0, 0, 0};
    uint32_t device = main_device();
    if (device && gr32(device)) qd_read_rect(gr32(device) + 34, r);
    q->pixmap = s32_handle_new(PIXMAP_RECORD_SIZE, 1);
    if (q->pixmap) fill_pixmap(gr32(q->pixmap), 0, (r[3] - r[1]) * 4, r, k32BGRAPixelFormat, 0);
    q->rec = q->ref = qd_new_record(q->pixmap, r);
    if (q->rec) gw16(q->rec + P_VERSION, 0xc000);
    if (!q->rec) {
        s32_handle_dispose(q->pixmap);
        free(q);
        R32(c, 0);
        return;
    }
    adopt_patterns(q);
    port_register(q);
    R32(c, q->ref);
}

BRIDGE(b_DisposePort)
{
    struct qd_port *q = port_of(A(c, 0));
    if (q && q->kind == KIND_CREATED) destroy_port(q);
}

BRIDGE(b_LockPortBits)
{
    struct qd_port *q = port_of(A(c, 0));
    window_current(q);
    R32(c, q ? noErr : (uint32_t)paramErr);
}
BRIDGE(b_UnlockPortBits) { R32(c, port_of(A(c, 0)) ? noErr : (uint32_t)paramErr); }

BRIDGE(b_AllowPurgePixels) { (void)c; }
BRIDGE(b_NoPurgePixels) { (void)c; }

struct screen_buffer {
    uint32_t pixmap, pixels;
    struct screen_buffer *next;
};

static struct screen_buffer *screen_buffers;

static void screen_buffer(struct gcall *c)
{
    uint32_t rect = A(c, 0), gd_out = A(c, 2), pm_out = A(c, 3);
    if (!rect || !pm_out) {
        qd_set_error(paramErr);
        R32(c, (uint32_t)paramErr);
        return;
    }
    int16_t bounds[4];
    qd_read_rect(rect, bounds);
    int width = bounds[3] - bounds[1], height = bounds[2] - bounds[0];
    if (width < 0 || height < 0) {
        qd_set_error(paramErr);
        R32(c, (uint32_t)paramErr);
        return;
    }
    int32_t rb = row_bytes_for(width, k32ARGBPixelFormat, 0);
    uint32_t pixels = gmemalign(16, (size_t)rb * (size_t)(height ? height : 1));
    uint32_t pm = s32_handle_new(PIXMAP_RECORD_SIZE, 1);
    if (!pixels || !pm) {
        if (pixels) gfree(pixels);
        s32_handle_dispose(pm);
        qd_set_error(memFullErr);
        R32(c, (uint32_t)memFullErr);
        return;
    }
    memset(g2h(pixels), 0, (size_t)rb * (size_t)(height ? height : 1));
    fill_pixmap(gr32(pm), pixels, rb, bounds, k32BGRAPixelFormat, 0);
    pixmap_info(pm, 1)->row_bytes = rb;
    struct screen_buffer *sb = calloc(1, sizeof(*sb));
    sb->pixmap = pm;
    sb->pixels = pixels;
    pthread_mutex_lock(&lock);
    sb->next = screen_buffers;
    screen_buffers = sb;
    pthread_mutex_unlock(&lock);
    gw32(pm_out, pm);
    if (gd_out) gw32(gd_out, main_device());
    qd_set_error(noErr);
    R32(c, noErr);
}

BRIDGE(b_NewScreenBuffer) { screen_buffer(c); }

BRIDGE(b_DisposeScreenBuffer)
{
    struct screen_buffer *found = NULL;
    pthread_mutex_lock(&lock);
    for (struct screen_buffer **b = &screen_buffers; *b; b = &(*b)->next) {
        if ((*b)->pixmap == A(c, 0)) {
            found = *b;
            *b = found->next;
            break;
        }
    }
    for (struct pixmap_info **i = &pixmaps; found && *i; i = &(*i)->next) {
        if ((*i)->pixmap == found->pixmap) {
            struct pixmap_info *old = *i;
            *i = old->next;
            free(old);
            break;
        }
    }
    pthread_mutex_unlock(&lock);
    if (!found) return;
    gfree(found->pixels);
    s32_handle_dispose(found->pixmap);
    free(found);
}

uint32_t qd_new_pixmap(void)
{
    uint32_t pm = s32_handle_new(PIXMAP_RECORD_SIZE, 1);
    if (!pm) return 0;
    uint32_t gd = current_device(), from = gd && gr32(gd) ? gr32(gr32(gd) + 22) : 0;
    if (from && gr32(from)) memcpy(g2h(gr32(pm)), g2h(gr32(from)), PIXMAP_RECORD_SIZE);
    uint32_t p = gr32(pm);
    gw32(p, 0);
    if (!(gr16(p + 4) & 0x8000)) gw16(p + 4, 0x8000);
    gw16(p + 14, 0);
    gw32(p + 22, 72 << 16);
    gw32(p + 26, 72 << 16);
    uint32_t table = qd_standard_table(1);
    gw32(gr32(pm) + 42, table);
    return pm;
}

BRIDGE(b_NewPixMap) { R32(c, qd_new_pixmap()); }

void qd_copy_pixmap(uint32_t src, uint32_t dst)
{
    if (!src || !dst || !gr32(src) || !gr32(dst) || src == dst) return;
    uint32_t old = gr32(gr32(dst) + 42), table = gr32(gr32(src) + 42);
    memcpy(g2h(gr32(dst)), g2h(gr32(src)), PIXMAP_RECORD_SIZE);
    if (old && old != table) s32_handle_dispose(old);
    gw32(gr32(dst) + 42, table ? qd_copy_handle(table) : 0);
}

BRIDGE(b_CopyPixMap) { qd_copy_pixmap(A(c, 0), A(c, 1)); }

void qd_dispose_pixmap(uint32_t pm)
{
    if (!pm) return;
    if (gr32(pm)) s32_handle_dispose(gr32(gr32(pm) + 42));
    s32_handle_dispose(pm);
}

BRIDGE(b_DisposePixMap) { qd_dispose_pixmap(A(c, 0)); }

BRIDGE(b_NewPixPat)
{
    uint32_t pp = s32_handle_new(PIXPAT_SIZE, 1);
    if (!pp) {
        R32(c, 0);
        return;
    }
    uint32_t p = gr32(pp);
    gw16(p, 1);
    gw32(p + 2, qd_new_pixmap());
    gw32(p + 6, s32_handle_new(8, 1));
    gw32(p + 10, s32_handle_new(0, 1));
    gw16(p + 14, 0xffff);
    gw32(p + 16, s32_handle_new(0, 1));
    static const uint8_t gray[8] = {0xaa, 0x55, 0xaa, 0x55, 0xaa, 0x55, 0xaa, 0x55};
    memcpy(g2h(p + 20), gray, 8);
    R32(c, pp);
}

static void copy_handle_into(uint32_t from, uint32_t to)
{
    if (!from || !to || from == to) return;
    uint32_t size = s32_handle_size(from);
    if (!s32_handle_resize(to, size) && size && gr32(from)) memmove(g2h(gr32(to)), g2h(gr32(from)), size);
}

void qd_copy_pixpat(uint32_t src, uint32_t dst)
{
    if (!src || !dst || !gr32(src) || !gr32(dst) || src == dst) return;
    uint32_t s = gr32(src), d = gr32(dst);
    gw16(d, gr16(s));
    uint32_t smap = gr32(s + 2), dmap = gr32(d + 2);
    if (smap && gr32(smap)) {
        if (!dmap) {
            dmap = qd_new_pixmap();
            d = gr32(dst);
            gw32(d + 2, dmap);
        }
        qd_copy_pixmap(smap, dmap);
    }
    static const uint32_t parts[3] = {6, 10, 16};
    for (int k = 0; k < 3; ++k) {
        uint32_t from = gr32(s + parts[k]), to = gr32(d + parts[k]);
        if (!from) continue;
        if (!to) {
            to = s32_handle_new(0, 1);
            d = gr32(dst);
            s = gr32(src);
            gw32(d + parts[k], to);
        }
        copy_handle_into(from, to);
    }
    d = gr32(dst);
    s = gr32(src);
    gw16(d + 14, gr16(s + 14));
    memcpy(g2h(d + 20), g2h(s + 20), 8);
}

BRIDGE(b_CopyPixPat) { qd_copy_pixpat(A(c, 0), A(c, 1)); }

void qd_dispose_pixpat(uint32_t pp)
{
    if (!pp) return;
    if (gr32(pp)) {
        uint32_t p = gr32(pp);
        qd_dispose_pixmap(gr32(p + 2));
        s32_handle_dispose(gr32(p + 6));
        s32_handle_dispose(gr32(p + 10));
        s32_handle_dispose(gr32(p + 16));
    }
    s32_handle_dispose(pp);
}

static void ports_let_go(uint32_t pp)
{
    static const uint32_t fields[3] = {P_PNPAT, P_BKPAT, P_FILLPAT};
    pthread_mutex_lock(&lock);
    for (int b = 0; pp && b < BUCKETS; ++b)
        for (struct link *l = by_ref[b]; l; l = l->next)
            for (int k = 0; k < 3; ++k)
                if (gr32(l->port->rec + fields[k]) == pp) qd_port_copy_pixpat(l->port->rec, k, pp);
    pthread_mutex_unlock(&lock);
}

BRIDGE(b_DisposePixPat)
{
    ports_let_go(A(c, 0));
    qd_dispose_pixpat(A(c, 0));
}

BRIDGE(b_PixPatChanged)
{
    if (A(c, 0) && gr32(A(c, 0))) gw16(gr32(A(c, 0)) + 14, 0xffff);
}

uint32_t carbon_get_resource(uint32_t type, int16_t id);

BRIDGE(b_GetPixPat)
{
    uint32_t res = carbon_get_resource('ppat', (int16_t)A(c, 0));
    uint32_t size = s32_handle_size(res);
    if (!res || !gr32(res) || size < PIXPAT_SIZE) {
        R32(c, 0);
        return;
    }
    const uint8_t *r = g2h(gr32(res));
    uint32_t map_at = qt_be32(r + 2), data_at = qt_be32(r + 6);
    uint32_t pp = s32_handle_new(PIXPAT_SIZE, 1);
    if (!pp) {
        R32(c, 0);
        return;
    }
    uint32_t p = gr32(pp);
    gw16(p, qt_be16(r));
    gw16(p + 14, 0xffff);
    memcpy(g2h(p + 20), r + 20, 8);
    gw32(p + 10, s32_handle_new(0, 1));
    gw32(p + 16, s32_handle_new(0, 1));
    if (qt_be16(r) == 1 && map_at + PIXMAP_RECORD_SIZE <= size) {
        const uint8_t *m = r + map_at;
        uint32_t pm = s32_handle_new(PIXMAP_RECORD_SIZE, 1), d = gr32(pm);
        gw16(d + 4, qt_be16(m + 4));
        for (int k = 0; k < 4; ++k) gw16(d + 6 + 2 * (uint32_t)k, qt_be16(m + 6 + 2 * k));
        gw16(d + 14, qt_be16(m + 14));
        gw16(d + 16, qt_be16(m + 16));
        gw32(d + 18, qt_be32(m + 18));
        gw32(d + 22, qt_be32(m + 22));
        gw32(d + 26, qt_be32(m + 26));
        for (int k = 0; k < 4; ++k) gw16(d + 30 + 2 * (uint32_t)k, qt_be16(m + 30 + 2 * k));
        gw32(d + 38, 0);
        uint32_t table_at = qt_be32(m + 42);
        if (table_at + 8 <= size) {
            const uint8_t *t = r + table_at;
            int n = (int16_t)qt_be16(t + 6) + 1;
            if (n >= 0 && table_at + 8 + 8 * (uint32_t)n <= size) {
                uint32_t table = s32_handle_new(8 + 8 * (uint32_t)n, 1), tt = gr32(table);
                gw32(tt, qt_be32(t));
                gw16(tt + 4, qt_be16(t + 4));
                gw16(tt + 6, qt_be16(t + 6));
                for (int k = 0; k < 4 * n; ++k) gw16(tt + 8 + 2 * (uint32_t)k, qt_be16(t + 8 + 2 * k));
                gw32(d + 42, table);
            }
        }
        int16_t bounds[4];
        qd_read_rect(d + 6, bounds);
        uint32_t bytes = (uint32_t)(gr16(d + 4) & 0x3fff) * (uint32_t)(bounds[2] > bounds[0] ? bounds[2] - bounds[0] : 0);
        uint32_t data = s32_handle_new(data_at + bytes <= size ? bytes : 0, 1);
        if (data && data_at + bytes <= size && bytes) memcpy(g2h(gr32(data)), r + data_at, bytes);
        p = gr32(pp);
        gw32(p + 2, pm);
        gw32(p + 6, data);
    } else {
        p = gr32(pp);
        gw32(p + 2, qd_new_pixmap());
        gw32(p + 6, s32_handle_new(0, 1));
    }
    R32(c, pp);
}

BRIDGE(b_MakeRGBPat)
{
    uint32_t pp = A(c, 0);
    if (!pp || !gr32(pp) || !A(c, 1)) return;
    uint32_t p = gr32(pp);
    gw16(p, 2);
    uint32_t map = gr32(p + 2);
    if (!map || !gr32(map)) {
        map = qd_new_pixmap();
        p = gr32(pp);
        gw32(p + 2, map);
    }
    uint32_t m = gr32(map), table = gr32(m + 42);
    gw16(m + 4, 0x8000 | 2);
    const int16_t r[4] = {0, 0, 8, 8};
    qd_write_rect(m + 6, r);
    gw16(m + 30, 0);
    gw16(m + 32, 2);
    gw16(m + 34, 1);
    gw16(m + 36, 2);
    gw32(m + 38, QD_K2_INDEXED);
    if (!table || s32_handle_resize(table, 16)) {
        table = s32_handle_new(16, 1);
        m = gr32(map);
        gw32(m + 42, table);
    }
    uint32_t t = gr32(table);
    gw32(t, qd_new_seed());
    gw16(t + 4, 0);
    gw16(t + 6, 0);
    gw16(t + 8, 0);
    memcpy(g2h(t + 10), g2h(A(c, 1)), 6);
    p = gr32(pp);
    uint32_t data = gr32(p + 6);
    if (!data) {
        data = s32_handle_new(16, 1);
        p = gr32(pp);
        gw32(p + 6, data);
    } else if (!s32_handle_resize(data, 16)) {
        memset(g2h(gr32(data)), 0, 16);
    }
    p = gr32(pp);
    gw16(p + 14, 0xffff);
}

int s32_port_is_display(uint32_t port)
{
    struct qd_port *q = port_of(port);
    return q && q->display;
}

BRIDGE(b_CreateNewPortForCGDisplayID)
{
    if (A(c, 0) != (uint32_t)CGMainDisplayID()) {
        R32(c, 0);
        return;
    }
    uint32_t width = 0, height = 0;
    s32_display_mode(&width, &height, NULL);
    int16_t r[4] = {0, 0, (int16_t)height, (int16_t)width};
    struct qd_port *q = calloc(1, sizeof(*q));
    q->kind = KIND_CREATED;
    q->display = 1;
    q->format = k32BGRAPixelFormat;
    q->row_bytes = padded_row_bytes((int)width, 32);
    size_t bytes = (size_t)q->row_bytes * (size_t)(height ? height : 1);
    q->pixels = gmemalign(16, bytes);
    q->pixmap = s32_handle_new(PIXMAP_RECORD_SIZE, 1);
    q->ctab = direct_table(32);
    if (!q->pixels || !q->pixmap) {
        if (q->pixels) gfree(q->pixels);
        s32_handle_dispose(q->pixmap);
        s32_handle_dispose(q->ctab);
        free(q);
        R32(c, 0);
        return;
    }
    memset(g2h(q->pixels), 0, bytes);
    q->owns_pixels = 1;
    fill_pixmap(gr32(q->pixmap), q->pixels, q->row_bytes, r, k32BGRAPixelFormat, q->ctab);
    q->rec = q->ref = qd_new_record(q->pixmap, r);
    adopt_patterns(q);
    port_register(q);
    R32(c, q->ref);
}

BRIDGE(b_GetPortCustomXFerProc)
{
    struct qd_port *q = port_of(A(c, 0));
    if (!q) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (A(c, 1)) gw32(A(c, 1), q->xfer_proc);
    if (A(c, 2)) gw32(A(c, 2), q->xfer_flags);
    if (A(c, 3)) gw32(A(c, 3), q->xfer_refcon);
    R32(c, noErr);
}

BRIDGE(b_SetPortCustomXFerProc)
{
    struct qd_port *q = port_of(A(c, 0));
    if (!q) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    q->xfer_proc = A(c, 1);
    q->xfer_flags = A(c, 2);
    q->xfer_refcon = A(c, 3);
    R32(c, noErr);
}

static uint32_t text_flags;

BRIDGE(b_QDSwapTextFlags)
{
    uint32_t old = text_flags;
    if (A(c, 0) != 0xFFFFFFFFu) text_flags = A(c, 0);
    R32(c, old);
}

BRIDGE(b_QDSwapPortTextFlags)
{
    struct qd_port *q = port_of(A(c, 0) ? A(c, 0) : qt_current_port());
    if (!q) {
        R32(c, 0);
        return;
    }
    uint32_t old = q->text_flags;
    if (A(c, 1) != 0xFFFFFFFFu) q->text_flags = A(c, 1);
    R32(c, old);
}

static const struct bridge_def defs[] = {
    BFN("_QDIsPortBuffered", b_QDIsPortBuffered),
    BFN("_QDIsPortBufferDirty", b_QDIsPortBufferDirty),
    BFN("_QDGetDirtyRegion", b_QDGetDirtyRegion),
    BFN("_QDSetDirtyRegion", b_QDSetDirtyRegion),
    BFN("_QDAddRectToDirtyRegion", b_QDAddRectToDirtyRegion),
    BFN("_QDAddRegionToDirtyRegion", b_QDAddRegionToDirtyRegion),
    BFN("_CopyBits", b_CopyBits),
    BFN("_CopyMask", b_CopyMask),
    BFN("_CopyDeepMask", b_CopyDeepMask),
    BFN("_RGBForeColor", b_RGBForeColor),
    BFN("_RGBBackColor", b_RGBBackColor),
    BFN("_GetForeColor", b_GetForeColor),
    BFN("_GetBackColor", b_GetBackColor),
    BFN("_GetPortForeColor", b_GetPortForeColor),
    BFN("_GetPortBackColor", b_GetPortBackColor),
    BFN("_NewGWorld", b_NewGWorld),
    BFN("_QTNewGWorld", b_QTNewGWorld),
    BFN("_QTNewGWorldFromPtr", b_QTNewGWorldFromPtr),
    BFN("_NewGWorldFromPtr", b_NewGWorldFromPtr),
    BFN("_UpdateGWorld", b_UpdateGWorld),
    BFN("_DisposeGWorld", b_DisposeGWorld),
    BFN("_GetGWorld", b_GetGWorld),
    BFN("_SetGWorld", b_SetGWorld),
    BFN("_GetGWorldPixMap", b_GetPortPixMap),
    BFN("_GetPortPixMap", b_GetPortPixMap),
    BFN("_GetGWorldDevice", b_GetGWorldDevice),
    BFN("_LockPixels", b_LockPixels),
    BFN("_UnlockPixels", b_UnlockPixels),
    BFN("_GetPixelsState", b_GetPixelsState),
    BFN("_SetPixelsState", b_SetPixelsState),
    BFN("_PixMap32Bit", b_PixMap32Bit),
    BFN("_GetPixBaseAddr", b_GetPixBaseAddr),
    BFN("_GetPixRowBytes", b_GetPixRowBytes),
    BFN("_QTGetPixMapHandleRowBytes", b_QTGetPixMapHandleRowBytes),
    BFN("_QTSetPixMapHandleRowBytes", b_QTSetPixMapHandleRowBytes),
    BFN("_GetPixDepth", b_GetPixDepth),
    BFN("_GetPixBounds", b_GetPixBounds),
    BFN("_GetPortBounds", b_GetPortBounds),
    BFN("_SetPortBounds", b_SetPortBounds),
    BFN("_IsValidPort", b_IsValidPort),
    BFN("_IsPortOffscreen", b_IsPortOffscreen),
    BFN("_GetPortBitMapForCopyBits", b_GetPortBitMapForCopyBits),
    BFN("_GetGDevice", b_GetGDevice),
    BFN("_SetGDevice", b_SetGDevice),
    BFN("_GetNextDevice", b_GetNextDevice),
    BFN("_TestDeviceAttribute", b_TestDeviceAttribute),
    BFN("_QTGetPixMapHandleGammaLevel", b_QTGetPixMapHandleGammaLevel),
    BFN("_QTGetPixMapPtrRowBytes", b_QTGetPixMapPtrRowBytes),
    BFN("_QTSetPixMapPtrRowBytes", b_QTSetPixMapPtrRowBytes),
    BFN("_QTGetPixMapPtrGammaLevel", b_QTGetPixMapPtrGammaLevel),
    BFN("_QTSetPixMapPtrGammaLevel", b_QTSetPixMapPtrGammaLevel),
    BFN("_QTGetPixMapPtrRequestedGammaLevel", b_QTGetPixMapPtrRequestedGammaLevel),
    BFN("_QTSetPixMapPtrRequestedGammaLevel", b_QTSetPixMapPtrRequestedGammaLevel),
    BFN("_QTSetPixMapHandleGammaLevel", b_QTSetPixMapHandleGammaLevel),
    BFN("_QTGetPixMapHandleRequestedGammaLevel", b_QTGetPixMapHandleRequestedGammaLevel),
    BFN("_QTSetPixMapHandleRequestedGammaLevel", b_QTSetPixMapHandleRequestedGammaLevel),
    BFN("_QTGetPixelSize", b_QTGetPixelSize),
    BFN("_GetClip", b_GetClip),
    BFN("_SetClip", b_SetClip),
    BFN("_GetPortVisibleRegion", b_GetPortVisibleRegion),
    BFN("_SetPortVisibleRegion", b_SetPortVisibleRegion),
    BFN("_GetPortClipRegion", b_GetPortClipRegion),
    BFN("_SetPortClipRegion", b_SetPortClipRegion),
    BFN("_GetPortPenLocation", b_GetPortPenLocation),
    BFN("_GetPortTextFont", b_GetPortTextFont),
    BFN("_GetPortTextFace", b_GetPortTextFace),
    BFN("_GetPortTextMode", b_GetPortTextMode),
    BFN("_GetPortTextSize", b_GetPortTextSize),
    BFN("_TextFont", b_TextFont),
    BFN("_TextFace", b_TextFace),
    BFN("_TextMode", b_TextMode),
    BFN("_TextSize", b_TextSize),
    BFN("_SetPortTextFont", b_SetPortTextFont),
    BFN("_SetPortTextFace", b_SetPortTextFace),
    BFN("_SetPortTextMode", b_SetPortTextMode),
    BFN("_SetPortTextSize", b_SetPortTextSize),
    BFN("_SetPortBits", b_SetPortBits),
    BFN("_CreateNewPort", b_CreateNewPort),
    BFN("_DisposePort", b_DisposePort),
    BFN("_LockPortBits", b_LockPortBits),
    BFN("_UnlockPortBits", b_UnlockPortBits),
    BFN("_AllowPurgePixels", b_AllowPurgePixels),
    BFN("_NoPurgePixels", b_NoPurgePixels),
    BFN("_NewScreenBuffer", b_NewScreenBuffer),
    BFN("_NewTempScreenBuffer", b_NewScreenBuffer),
    BFN("_DisposeScreenBuffer", b_DisposeScreenBuffer),
    BFN("_NewPixMap", b_NewPixMap),
    BFN("_CopyPixMap", b_CopyPixMap),
    BFN("_DisposePixMap", b_DisposePixMap),
    BFN("_NewPixPat", b_NewPixPat),
    BFN("_CopyPixPat", b_CopyPixPat),
    BFN("_DisposePixPat", b_DisposePixPat),
    BFN("_PixPatChanged", b_PixPatChanged),
    BFN("_GetPixPat", b_GetPixPat),
    BFN("_MakeRGBPat", b_MakeRGBPat),
    BFN("_CreateNewPortForCGDisplayID", b_CreateNewPortForCGDisplayID),
    BFN("_GetPortCustomXFerProc", b_GetPortCustomXFerProc),
    BFN("_SetPortCustomXFerProc", b_SetPortCustomXFerProc),
    BFN("_QDSwapTextFlags", b_QDSwapTextFlags),
    BFN("_SwapQDTextFlags", b_QDSwapTextFlags),
    BFN("_QDSwapPortTextFlags", b_QDSwapPortTextFlags),
};

void qt_quickdraw_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
    qd_rgn_register();
    qd_color_register();
    qd_draw_register();
    qd_picture_register();
    qd_context_register();
    qd_cursor_register();
    qd_misc_register();
}
