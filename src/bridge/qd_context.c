#include <CoreGraphics/CoreGraphics.h>

#include "handles.h"
#include "qd_internal.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

CGContextRef s32_window_port_context(uint32_t port);
CGContextRef qd_begin_page_context(uint32_t port);
int qd_sync_page_context(CGContextRef context, uint32_t port);

struct window_context {
    CGContextRef context, keeper;
    uint32_t port;
    struct window_context *next;
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct window_context *window_contexts;

static void window_context_gone(void *info, void *data)
{
    (void)data;
    struct window_context *w = info;
    pthread_mutex_lock(&lock);
    for (struct window_context **link = &window_contexts; *link; link = &(*link)->next) {
        if (*link == w) {
            *link = w->next;
            break;
        }
    }
    pthread_mutex_unlock(&lock);
    CGContextRelease(w->keeper);
    free(w);
}

void qd_context_flushed(CGContextRef context)
{
    uint32_t port = 0;
    pthread_mutex_lock(&lock);
    for (struct window_context *w = window_contexts; w && !port; w = w->next) {
        if (w->context == context) port = w->port;
    }
    pthread_mutex_unlock(&lock);
    static const int16_t none[4];
    if (port) qt_port_drawn(port, none);
}

static CGAffineTransform port_origin(uint32_t port)
{
    int16_t r[4] = {0, 0, 0, 0};
    struct qt_pixels p;
    if (qt_port_pixels(port, &p)) memcpy(r, p.bounds, sizeof(r));
    if (qt_is_view_port(port)) {
        qd_read_rect(port + P_RECT, r);
        return CGAffineTransformMakeTranslation(r[1] - p.bounds[1], p.bounds[2] - r[2]);
    }
    uint32_t rec = qd_rec(port);
    if (rec) {
        int16_t whole[4];
        qd_read_rect(rec + P_RECT, whole);
        if (whole[0] < r[0] && whole[2] == r[2]) r[0] = whole[0];
    }
    return CGAffineTransformMakeTranslation(-r[1], r[0]);
}

static CGContextRef create_context(uint32_t port)
{
    struct qt_pixels p;
    if (!port || !qt_port_pixels(port, &p) || !p.base) return NULL;
    CGBitmapInfo info;
    size_t bits = 8;
    int gray = 0;
    switch (p.format) {
    case k32ARGBPixelFormat:
        info = (CGBitmapInfo)kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Big;
        break;
    case k32BGRAPixelFormat:
        info = (CGBitmapInfo)kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little;
        break;
    case k32RGBAPixelFormat:
        info = (CGBitmapInfo)kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big;
        break;
    case k16BE555PixelFormat:
        info = (CGBitmapInfo)kCGImageAlphaNoneSkipFirst | kCGBitmapByteOrder16Big;
        bits = 5;
        break;
    case k8IndexedPixelFormat:
    case k8IndexedGrayPixelFormat:
        info = (CGBitmapInfo)kCGImageAlphaNone;
        gray = 1;
        break;
    default:
        return NULL;
    }
    int width = p.bounds[3] - p.bounds[1], height = p.bounds[2] - p.bounds[0];
    if (width <= 0 || height <= 0) return NULL;
    CGColorSpaceRef space = gray ? CGColorSpaceCreateDeviceGray() : CGColorSpaceCreateDeviceRGB();
    CGContextRef keeper = s32_window_port_context(port), context;
    if (keeper) {
        struct window_context *w = calloc(1, sizeof(*w));
        w->keeper = CGContextRetain(keeper);
        w->port = port;
        context = CGBitmapContextCreateWithData(p.base, (size_t)width, (size_t)height, bits, (size_t)p.row_bytes, space, info,
                                                window_context_gone, w);
        if (context) {
            pthread_mutex_lock(&lock);
            w->context = context;
            w->next = window_contexts;
            window_contexts = w;
            pthread_mutex_unlock(&lock);
        } else {
            CGContextRelease(w->keeper);
            free(w);
        }
    } else {
        context = CGBitmapContextCreate(p.base, (size_t)width, (size_t)height, bits, (size_t)p.row_bytes, space, info);
    }
    CGColorSpaceRelease(space);
    if (context) CGContextConcatCTM(context, port_origin(port));
    return context;
}

BRIDGE(b_CreateCGContextForPort)
{
    CGContextRef context = A(c, 1) ? create_context(A(c, 0)) : NULL;
    if (A(c, 1)) gw32(A(c, 1), context ? s32_cf_to_guest(context) : 0);
    R32(c, (uint32_t)(context ? noErr : paramErr));
}

BRIDGE(b_QDBeginCGContext)
{
    uint32_t *open = qd_port_open_context(A(c, 0));
    CGContextRef context = open && !*open && A(c, 1) ? create_context(A(c, 0)) : NULL;
    if (!context && open && !*open && A(c, 1)) context = qd_begin_page_context(A(c, 0));
    if (context) *open = s32_cf_to_guest(context);
    if (A(c, 1)) gw32(A(c, 1), context ? *open : 0);
    R32(c, (uint32_t)(context ? noErr : paramErr));
}

BRIDGE(b_QDEndCGContext)
{
    uint32_t *open = qd_port_open_context(A(c, 0));
    if (!open || !*open) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint32_t handle = A(c, 1) ? gr32(A(c, 1)) : *open;
    CGContextRef context = handle && handle_is(handle) ? (CGContextRef)s32_cf_from_guest(handle) : NULL;
    *open = 0;
    qd_end_page_context(A(c, 0));
    if (context && CFGetTypeID(context) == CGContextGetTypeID()) {
        CGContextFlush(context);
        if (CFGetRetainCount(context) == 1) handle_drop(handle);
        CGContextRelease(context);
    }
    if (A(c, 1)) gw32(A(c, 1), 0);
    struct qt_pixels p;
    if (qt_port_pixels(A(c, 0), &p)) qt_port_drawn(A(c, 0), p.bounds);
    R32(c, noErr);
}

BRIDGE(b_SyncCGContextOriginWithPort)
{
    CGContextRef context = (CGContextRef)s32_cf_from_guest(A(c, 0));
    if (!context || CFGetTypeID(context) != CGContextGetTypeID() || !qd_rec(A(c, 1))) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (!qd_sync_page_context(context, A(c, 1))) {
        CGContextConcatCTM(context, CGAffineTransformInvert(CGContextGetCTM(context)));
        CGContextConcatCTM(context, port_origin(A(c, 1)));
    }
    R32(c, noErr);
}

uint8_t *qd_pixmap_with_mask(uint32_t image, uint32_t mask, int *width, int *height)
{
    struct qt_pixels p, m;
    if (!image || !gr32(image) || !qt_pixmap_pixels(image, &p) || !p.base) return NULL;
    int w = p.bounds[3] - p.bounds[1], h = p.bounds[2] - p.bounds[0];
    int masked = mask && gr32(mask) && qt_pixmap_pixels(mask, &m) && m.base;
    if (w <= 0 || h <= 0 || w > 1024 || h > 1024) return NULL;
    uint8_t *out = malloc((size_t)w * (size_t)h * 4);
    for (int y = 0; out && y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            uint8_t *to = out + 4 * (y * w + x);
            uint32_t raw = qd_px_get(&p, x, y), alpha = 255;
            uint16_t rgb[3];
            qd_px_rgb(&p, raw, rgb);
            if (masked) {
                uint16_t v[3] = {0xffff, 0xffff, 0xffff};
                if (x < m.bounds[3] - m.bounds[1] && y < m.bounds[2] - m.bounds[0])
                    qd_px_rgb(&m, qd_px_get(&m, x, y), v);
                alpha = 255u - v[1] / 257u;
            } else if (qd_px_bits(&p) == 32) {
                alpha = raw >> 24;
            }
            for (int k = 0; k < 3; ++k) to[k] = (uint8_t)((rgb[k] >> 8) * alpha / 255);
            to[3] = (uint8_t)alpha;
        }
    }
    *width = w;
    *height = h;
    return out;
}

static const struct bridge_def defs[] = {
    BFN("_CreateCGContextForPort", b_CreateCGContextForPort),
    BFN("_QDBeginCGContext", b_QDBeginCGContext),
    BFN("_QDEndCGContext", b_QDEndCGContext),
    BFN("_SyncCGContextOriginWithPort", b_SyncCGContextOriginWithPort),
};

void qd_context_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
