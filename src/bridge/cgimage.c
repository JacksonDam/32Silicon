#include <ApplicationServices/ApplicationServices.h>
#include <ImageIO/ImageIO.h>

#include "window_surface.h"
#include "bridge.h"
#include "cf.h"
#include "glcontext.h"
#include "handles.h"
#include "image_data.h"
#include "../log.h"

#include <dlfcn.h>
#include <fcntl.h>
#include <float.h>
#include <limits.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static CFTypeRef obj(struct gcall *c, unsigned i)
{
    return s32_cf_from_guest(A(c, i));
}

static uint32_t created(CFTypeRef object)
{
    return object ? s32_cf_to_guest(object) : 0;
}

static void release_handle(uint32_t handle)
{
    CFTypeRef object = s32_cf_from_guest(handle);
    if (!object) return;
    if (CFGetRetainCount(object) == 1 && handle_is(handle)) handle_drop(handle);
    CFRelease(object);
}

static CGRect rect_arg(struct gcall *c, unsigned i)
{
    CGRect r = CGRectMake(AF(c, i), AF(c, i + 1), AF(c, i + 2), AF(c, i + 3));
    int infinite = r.origin.x <= -FLT_MAX / 2 && r.origin.y <= -FLT_MAX / 2 && r.size.width >= FLT_MAX && r.size.height >= FLT_MAX;
    return infinite ? CGRectInfinite : r;
}

static CGPoint point_arg(struct gcall *c, unsigned i)
{
    return CGPointMake(AF(c, i), AF(c, i + 1));
}

static CGAffineTransform transform_arg(struct gcall *c, unsigned i)
{
    return CGAffineTransformMake(AF(c, i), AF(c, i + 1), AF(c, i + 2), AF(c, i + 3), AF(c, i + 4), AF(c, i + 5));
}

static void write_floats(uint32_t address, const double *values, int count)
{
    for (int k = 0; k < count; ++k) {
        float f = (float)values[k];
        memcpy(g2h(address + 4 * (uint32_t)k), &f, 4);
    }
}

static void return_rect(struct gcall *c, CGRect r)
{
    double v[4] = {r.origin.x, r.origin.y, r.size.width, r.size.height};
    if (CGRectIsInfinite(r)) v[0] = v[1] = -FLT_MAX / 2, v[2] = v[3] = FLT_MAX;
    if (A(c, 0)) write_floats(A(c, 0), v, 4);
    c->pop = 4;
    R32(c, A(c, 0));
}

static void return_transform(struct gcall *c, CGAffineTransform t)
{
    double v[6] = {t.a, t.b, t.c, t.d, t.tx, t.ty};
    if (A(c, 0)) write_floats(A(c, 0), v, 6);
    c->pop = 4;
    R32(c, A(c, 0));
}

static void return_pair(struct gcall *c, double x, double y)
{
    float fx = (float)x, fy = (float)y;
    uint32_t lo, hi;
    memcpy(&lo, &fx, 4);
    memcpy(&hi, &fy, 4);
    R64(c, (uint64_t)hi << 32 | lo);
}

static void return_float(struct gcall *c, double value)
{
    RD(c, (float)value);
}

struct drawn_part {
    CGMutablePathRef path;
    CGPoint start;
    int moved;
};

static void add_drawn(void *info, const CGPathElement *e)
{
    struct drawn_part *d = info;
    if (e->type == kCGPathElementMoveToPoint) {
        d->start = e->points[0];
        d->moved = 1;
        return;
    }
    if (d->moved) CGPathMoveToPoint(d->path, NULL, d->start.x, d->start.y);
    d->moved = 0;
    if (e->type == kCGPathElementAddLineToPoint) CGPathAddLineToPoint(d->path, NULL, e->points[0].x, e->points[0].y);
    else if (e->type == kCGPathElementAddQuadCurveToPoint)
        CGPathAddQuadCurveToPoint(d->path, NULL, e->points[0].x, e->points[0].y, e->points[1].x, e->points[1].y);
    else if (e->type == kCGPathElementAddCurveToPoint)
        CGPathAddCurveToPoint(d->path, NULL, e->points[0].x, e->points[0].y, e->points[1].x, e->points[1].y, e->points[2].x, e->points[2].y);
}

static void last_type(void *info, const CGPathElement *e) { *(CGPathElementType *)info = e->type; }

static CGRect path_box(CGPathRef path, int tight)
{
    if (!path || CGPathIsEmpty(path)) return CGRectNull;
    CGPathElementType last = kCGPathElementCloseSubpath;
    CGPathApply(path, &last, last_type);
    struct drawn_part d = {last == kCGPathElementMoveToPoint ? CGPathCreateMutable() : NULL, {0, 0}, 0};
    if (d.path) CGPathApply(path, &d, add_drawn);
    CGRect box = tight ? CGPathGetPathBoundingBox(d.path ? d.path : path) : CGPathGetBoundingBox(d.path ? d.path : path);
    CGPathRelease(d.path);
    return box;
}

BRIDGE(b_CGPathGetBoundingBox) { return_rect(c, path_box((CGPathRef)obj(c, 1), 0)); }
BRIDGE(b_CGPathGetPathBoundingBox) { return_rect(c, path_box((CGPathRef)obj(c, 1), 1)); }

BRIDGE(b_CGContextGetClipBoundingBox)
{
    CGContextRef g = (CGContextRef)obj(c, 1);
    return_rect(c, g ? s32_window_surface_clip(g, CGContextGetClipBoundingBox(g)) : CGRectNull);
}

BRIDGE(b_CGContextGetPathBoundingBox)
{
    CGContextRef context = (CGContextRef)obj(c, 1);
    CGPathRef path = context ? CGContextCopyPath(context) : NULL;
    CGPathElementType last = kCGPathElementCloseSubpath;
    if (path) CGPathApply(path, &last, last_type);
    return_rect(c, last == kCGPathElementMoveToPoint ? path_box(path, 0) : context ? CGContextGetPathBoundingBox(context) : CGRectNull);
    CGPathRelease(path);
}

BRIDGE(b_CGColorSpaceCreateDeviceRGB) { R32(c, created(CGColorSpaceCreateDeviceRGB())); }
BRIDGE(b_CGColorSpaceCreateDeviceGray) { R32(c, created(CGColorSpaceCreateDeviceGray())); }
BRIDGE(b_CGColorSpaceCreateDeviceCMYK) { R32(c, created(CGColorSpaceCreateDeviceCMYK())); }
BRIDGE(b_CGColorSpaceCreateWithName) { R32(c, created(CGColorSpaceCreateWithName((CFStringRef)obj(c, 0)))); }
BRIDGE(b_CGColorSpaceGetNumberOfComponents) { R32(c, (uint32_t)CGColorSpaceGetNumberOfComponents((CGColorSpaceRef)obj(c, 0))); }
BRIDGE(b_CGColorSpaceGetModel) { R32(c, (uint32_t)CGColorSpaceGetModel((CGColorSpaceRef)obj(c, 0))); }

BRIDGE(b_CGColorGetNumberOfComponents)
{
    CGColorRef color = (CGColorRef)obj(c, 0);
    R32(c, color ? (uint32_t)CGColorGetNumberOfComponents(color) : 0);
}

BRIDGE(b_CGColorGetComponents)
{
    CGColorRef color = (CGColorRef)obj(c, 0);
    const CGFloat *values = color ? CGColorGetComponents(color) : NULL;
    if (!values) {
        R32(c, 0);
        return;
    }
    size_t n = CGColorGetNumberOfComponents(color);
    float *v = malloc((n ? n : 1) * sizeof(float));
    for (size_t k = 0; k < n; ++k) v[k] = (float)values[k];
    R32(c, cf_guest_copy(color, CF_COPY_COMPONENTS, v, (uint32_t)(n * sizeof(float))));
    free(v);
}

BRIDGE(b_retain)
{
    CFTypeRef object = obj(c, 0);
    if (object) CFRetain(object);
    R32(c, A(c, 0));
}

BRIDGE(b_release) { release_handle(A(c, 0)); }

struct provider_data {
    CGDataProviderRef provider;
    void *copy;
    uint32_t info;
    uint32_t data;
    uint32_t size;
    uint32_t release;
};

static pthread_mutex_t providers_lock = PTHREAD_MUTEX_INITIALIZER;
static CFMutableDictionaryRef providers; /* the program's, with what they were made with */

static int provider_known(CGDataProviderRef provider, struct provider_data *out)
{
    pthread_mutex_lock(&providers_lock);
    const struct provider_data *p = provider && providers ? CFDictionaryGetValue(providers, provider) : NULL;
    if (p) *out = *p;
    pthread_mutex_unlock(&providers_lock);
    return p != NULL;
}

static void provider_released(void *info, const void *data, size_t size)
{
    (void)data;
    (void)size;
    struct provider_data *p = info;
    pthread_mutex_lock(&providers_lock);
    CFDictionaryRemoveValue(providers, p->provider);
    pthread_mutex_unlock(&providers_lock);
    if (p->release) {
        uint32_t args[3] = {p->info, p->data, p->size};
        cpu_call(p->release, args, 3);
    }
    free(p->copy);
    free(p);
}

/* The size a program gives may be more than there is, which matters only to who reads that far. */
static void *copy_of_memory(uint32_t data, size_t size)
{
    size_t readable = s32_readable(data, size);
    uint8_t *copy = malloc(size ? size : 1);
    if (!copy) return NULL;
    memcpy(copy, g2h(data), readable);
    memset(copy + readable, 0, size - readable);
    return copy;
}

BRIDGE(b_CGDataProviderCreateWithData)
{
    uint32_t data = A(c, 1), size = A(c, 2);
    struct provider_data *p = data && size ? calloc(1, sizeof(*p)) : NULL;
    if (p) p->copy = copy_of_memory(data, size);
    if (p && p->copy) p->provider = CGDataProviderCreateWithData(p, p->copy, size, provider_released);
    if (!p || !p->provider) {
        if (p) free(p->copy);
        free(p);
        R32(c, 0);
        return;
    }
    p->info = A(c, 0);
    p->data = data;
    p->size = size;
    p->release = A(c, 3);
    pthread_mutex_lock(&providers_lock);
    if (!providers) providers = CFDictionaryCreateMutable(NULL, 0, NULL, NULL);
    CFDictionarySetValue(providers, p->provider, p);
    pthread_mutex_unlock(&providers_lock);
    R32(c, created(p->provider));
}

static void whole_released(void *info, const void *data, size_t size)
{
    (void)size;
    free((void *)data);
    CGDataProviderRelease(info);
}

struct image_memory {
    CGDataProviderRef provider; /* to make the image with, retained */
    uint32_t data;              /* where the program has the rows, or 0 */
    const void *copy;
    size_t span;
};

/* A program may give a size that is too small for its image. Old systems read on past it; current macOS makes no image. */
static struct image_memory memory_of_image(CGDataProviderRef given, size_t width, size_t height, size_t pixel, size_t row)
{
    struct provider_data p;
    struct image_memory m = {CGDataProviderRetain(given), 0, NULL, 0};
    uint64_t whole = (uint64_t)row * height, least = whole - row + (width * pixel + 7) / 8;
    if (!width || !height || least > whole || whole > 1u << 30 || !provider_known(given, &p)) return m;
    m = (struct image_memory){m.provider, p.data, p.copy, (size_t)least};
    if (p.size >= least) return m;
    void *copy = copy_of_memory(p.data, (size_t)least);
    CGDataProviderRef provider = copy ? CGDataProviderCreateWithData((void *)given, copy, (size_t)least, whole_released) : NULL;
    if (provider) return (struct image_memory){provider, p.data, copy, (size_t)least};
    free(copy);
    m.data = 0;
    return m;
}

/* What another provider has too little of stays empty. */
static int filled_up(struct image_memory *m, CGDataProviderRef given, size_t width, size_t height, size_t pixel, size_t row)
{
    uint64_t least = (uint64_t)row * (height - 1) + (width * pixel + 7) / 8;
    if (!given || m->provider != given || m->data || !width || !height || least > 1u << 30) return 0;
    CFDataRef data = CGDataProviderCopyData(given);
    int little = data && (uint64_t)CFDataGetLength(data) < least;
    CFMutableDataRef filled = little ? CFDataCreateMutableCopy(NULL, 0, data) : NULL;
    if (data) CFRelease(data);
    if (!filled) return 0;
    CFDataSetLength(filled, (CFIndex)least);
    CGDataProviderRelease(m->provider);
    m->provider = CGDataProviderCreateWithCFData(filled);
    CFRelease(filled);
    return 1;
}

static void give_image(struct gcall *c, CGImageRef image, struct image_memory *m, CGDataProviderRef given)
{
    if (image && m->data) s32_image_reads(image, given, m->data, m->copy, m->span);
    CGDataProviderRelease(m->provider);
    R32(c, created(image));
}

BRIDGE(b_CGDataProviderCreateWithCFData) { R32(c, created(CGDataProviderCreateWithCFData((CFDataRef)obj(c, 0)))); }
BRIDGE(b_CGDataProviderCreateWithURL) { R32(c, created(CGDataProviderCreateWithURL((CFURLRef)obj(c, 0)))); }
BRIDGE(b_CGDataProviderCreateWithFilename) { R32(c, created(CGDataProviderCreateWithFilename(AS(c, 0)))); }
BRIDGE(b_CGDataProviderCopyData)
{
    CGDataProviderRef provider = (CGDataProviderRef)obj(c, 0);
    struct provider_data p;
    CFDataRef data = NULL;
    if (provider_known(provider, &p) && s32_readable(p.data, p.size) == p.size) data = CFDataCreate(NULL, g2h(p.data), (CFIndex)p.size);
    else if (provider) data = CGDataProviderCopyData(provider);
    R32(c, created(data || !provider ? data : CFDataCreate(NULL, NULL, 0)));
}

static int has_alpha(CGBitmapInfo info)
{
    CGImageAlphaInfo alpha = (CGImageAlphaInfo)(info & kCGBitmapAlphaInfoMask);
    return alpha != kCGImageAlphaNone && alpha != kCGImageAlphaNoneSkipFirst && alpha != kCGImageAlphaNoneSkipLast;
}

static const CGFloat *decode_arg(uint32_t address, int pairs, CGFloat *out)
{
    if (!address || pairs <= 0 || pairs > 8) return NULL;
    for (int k = 0; k < 2 * pairs; ++k) {
        float f;
        memcpy(&f, g2h(address + 4 * (uint32_t)k), 4);
        out[k] = f;
    }
    return out;
}

/* Current macOS refuses a 32-bit pixel that names no spare byte. 10.7.5 ignores the last one, in either byte order. */
static CGBitmapInfo with_spare_byte(CGBitmapInfo info, uint32_t bpc, uint32_t bpp, CGColorSpaceRef space)
{
    if ((info & kCGBitmapAlphaInfoMask) != kCGImageAlphaNone || (info & kCGBitmapFloatComponents) || bpc != 8 || bpp != 32) return info;
    if (!space || CGColorSpaceGetNumberOfComponents(space) != 3) return info;
    return info | (CGBitmapInfo)kCGImageAlphaNoneSkipLast;
}

BRIDGE(b_CGImageCreate)
{
    CGColorSpaceRef space = (CGColorSpaceRef)obj(c, 5);
    CGBitmapInfo info = with_spare_byte((CGBitmapInfo)A(c, 6), A(c, 2), A(c, 3), space);
    CGFloat decode[16];
    int pairs = (space ? (int)CGColorSpaceGetNumberOfComponents(space) : 1) + has_alpha(info);
    CGDataProviderRef given = (CGDataProviderRef)obj(c, 7);
    struct image_memory m = memory_of_image(given, A(c, 0), A(c, 1), A(c, 3), A(c, 4));
    const CGFloat *range = decode_arg(A(c, 8), pairs, decode);
    CGImageRef image;
    do
        image = CGImageCreate(A(c, 0), A(c, 1), A(c, 2), A(c, 3), A(c, 4), space, info, m.provider, range,
                              (bool)(A(c, 9) & 0xff), (CGColorRenderingIntent)A(c, 10));
    while (!image && filled_up(&m, given, A(c, 0), A(c, 1), A(c, 3), A(c, 4)));
    give_image(c, image, &m, given);
}

BRIDGE(b_CGImageMaskCreate)
{
    CGFloat decode[2];
    CGDataProviderRef given = (CGDataProviderRef)obj(c, 5);
    struct image_memory m = memory_of_image(given, A(c, 0), A(c, 1), A(c, 3), A(c, 4));
    CGImageRef image = CGImageMaskCreate(A(c, 0), A(c, 1), A(c, 2), A(c, 3), A(c, 4), m.provider,
                                         decode_arg(A(c, 6), 1, decode), (bool)(A(c, 7) & 0xff));
    give_image(c, image, &m, given);
}

BRIDGE(b_CGImageCreateWithPNGDataProvider)
{
    CGFloat decode[16];
    R32(c, created(CGImageCreateWithPNGDataProvider((CGDataProviderRef)obj(c, 0), decode_arg(A(c, 1), 4, decode),
                                                    (bool)(A(c, 2) & 0xff), (CGColorRenderingIntent)A(c, 3))));
}

BRIDGE(b_CGImageCreateWithJPEGDataProvider)
{
    CGFloat decode[16];
    R32(c, created(CGImageCreateWithJPEGDataProvider((CGDataProviderRef)obj(c, 0), decode_arg(A(c, 1), 3, decode),
                                                     (bool)(A(c, 2) & 0xff), (CGColorRenderingIntent)A(c, 3))));
}

static CGImageRef image_now(struct gcall *c, unsigned i) { return s32_image_now((CGImageRef)obj(c, i), 0, SIZE_MAX); }

BRIDGE(b_CGImageCreateWithImageInRect) { R32(c, created(s32_image_part((CGImageRef)obj(c, 0), rect_arg(c, 1)))); }
BRIDGE(b_CGImageCreateCopy) { R32(c, created(s32_image_copy((CGImageRef)obj(c, 0)))); }
BRIDGE(b_CGImageCreateWithMask)
{
    CGImageRef image = image_now(c, 0), mask = image_now(c, 1);
    R32(c, created(CGImageCreateWithMask(image, mask)));
    CGImageRelease(mask);
    CGImageRelease(image);
}
BRIDGE(b_CGImageCreateCopyWithColorSpace)
{
    CGImageRef image = image_now(c, 0);
    R32(c, created(CGImageCreateCopyWithColorSpace(image, (CGColorSpaceRef)obj(c, 1))));
    CGImageRelease(image);
}

int s32_image_packs(CGImageRef image);
int s32_image_pads(CGImageRef image);
CGBitmapInfo s32_image_info(CGImageRef image);
void s32_image_source_grows(CGImageSourceRef source, int started);
int s32_image_source_status(CGImageSourceRef source);
CGDataProviderRef s32_image_packed_provider(CGImageRef image);

BRIDGE(b_CGImageGetWidth) { R32(c, (uint32_t)CGImageGetWidth((CGImageRef)obj(c, 0))); }
BRIDGE(b_CGImageGetHeight) { R32(c, (uint32_t)CGImageGetHeight((CGImageRef)obj(c, 0))); }
BRIDGE(b_CGImageGetBitsPerComponent) { R32(c, (uint32_t)CGImageGetBitsPerComponent((CGImageRef)obj(c, 0))); }
BRIDGE(b_CGImageGetBitsPerPixel)
{
    CGImageRef image = (CGImageRef)obj(c, 0);
    R32(c, (uint32_t)(s32_image_packs(image) ? 24 : CGImageGetBitsPerPixel(image)));
}
BRIDGE(b_CGImageGetBytesPerRow)
{
    CGImageRef image = (CGImageRef)obj(c, 0);
    R32(c, (uint32_t)(s32_image_packs(image) ? 3 * CGImageGetWidth(image) : CGImageGetBytesPerRow(image)));
}
BRIDGE(b_CGImageGetAlphaInfo)
{
    CGImageRef image = (CGImageRef)obj(c, 0);
    R32(c, (uint32_t)(s32_image_packs(image) ? kCGImageAlphaNone : CGImageGetAlphaInfo(image)));
}
BRIDGE(b_CGImageGetBitmapInfo)
{
    CGImageRef image = (CGImageRef)obj(c, 0);
    R32(c, (uint32_t)(s32_image_packs(image) ? 0 : s32_image_info(image)));
}
BRIDGE(b_CGImageGetShouldInterpolate) { R32(c, CGImageGetShouldInterpolate((CGImageRef)obj(c, 0))); }
BRIDGE(b_CGImageGetRenderingIntent) { R32(c, (uint32_t)CGImageGetRenderingIntent((CGImageRef)obj(c, 0))); }
BRIDGE(b_CGImageIsMask) { R32(c, CGImageIsMask((CGImageRef)obj(c, 0))); }
BRIDGE(b_CGImageGetColorSpace) { R32(c, created(CGImageGetColorSpace((CGImageRef)obj(c, 0)))); }
BRIDGE(b_CGImageGetDataProvider)
{
    CGImageRef image = (CGImageRef)obj(c, 0);
    CGDataProviderRef packed = s32_image_packs(image) || s32_image_pads(image) ? s32_image_packed_provider(image) : NULL;
    if (!packed) packed = s32_image_given_provider(image);
    R32(c, created(packed ? packed : CGImageGetDataProvider(image)));
}

struct owned_buffer {
    CGContextRef context;
    uint32_t buffer;
    struct owned_buffer *next;
};

static struct owned_buffer *owned_buffers;
static pthread_mutex_t owned_lock = PTHREAD_MUTEX_INITIALIZER;

BRIDGE(b_CGBitmapContextCreate)
{
    uint32_t data = A(c, 0), width = A(c, 1), height = A(c, 2), bpc = A(c, 3), rowbytes = A(c, 4);
    CGColorSpaceRef space = (CGColorSpaceRef)obj(c, 5);
    CGBitmapInfo info = (CGBitmapInfo)A(c, 6);
    uint32_t owned = 0;
    if (!data && width && height) {
        if (!rowbytes) {
            uint32_t components = (space ? (uint32_t)CGColorSpaceGetNumberOfComponents(space) : 0) +
                                  ((info & kCGBitmapAlphaInfoMask) != kCGImageAlphaNone);
            uint32_t bits = bpc * components;
            if ((info & kCGBitmapAlphaInfoMask) == kCGImageAlphaNoneSkipFirst ||
                (info & kCGBitmapAlphaInfoMask) == kCGImageAlphaNoneSkipLast)
                bits = bpc * (components ? components : 1);
            rowbytes = ((width * bits + 7) / 8 + 15) & ~15u;
        }
        owned = data = gcalloc(height, rowbytes);
    }
    CGContextRef context = CGBitmapContextCreate(gp(data), width, height, bpc, rowbytes, space, info);
    if (!context) {
        if (owned) gfree(owned);
        R32(c, 0);
        return;
    }
    if (owned) {
        struct owned_buffer *b = malloc(sizeof(*b));
        b->context = context;
        b->buffer = owned;
        pthread_mutex_lock(&owned_lock);
        b->next = owned_buffers;
        owned_buffers = b;
        pthread_mutex_unlock(&owned_lock);
    }
    R32(c, created(context));
}

void qd_context_flushed(CGContextRef context);

BRIDGE(b_CGContextRelease)
{
    CGContextRef context = (CGContextRef)obj(c, 0);
    if (!context) return;
    uint32_t buffer = 0;
    if (CFGetRetainCount(context) == 1) {
        qd_context_flushed(context);
        pthread_mutex_lock(&owned_lock);
        for (struct owned_buffer **link = &owned_buffers; *link; link = &(*link)->next) {
            if ((*link)->context == context) {
                struct owned_buffer *b = *link;
                *link = b->next;
                buffer = b->buffer;
                free(b);
                break;
            }
        }
        pthread_mutex_unlock(&owned_lock);
    }
    release_handle(A(c, 0));
    if (buffer) gfree(buffer);
}

BRIDGE(b_CGBitmapContextGetData)
{
    void *data = CGBitmapContextGetData((CGContextRef)obj(c, 0));
    R32(c, data && h_in_guest(data) ? h2g(data) : 0);
}

BRIDGE(b_CGBitmapContextGetWidth) { R32(c, (uint32_t)CGBitmapContextGetWidth((CGContextRef)obj(c, 0))); }
BRIDGE(b_CGBitmapContextGetHeight) { R32(c, (uint32_t)CGBitmapContextGetHeight((CGContextRef)obj(c, 0))); }
BRIDGE(b_CGBitmapContextGetBytesPerRow) { R32(c, (uint32_t)CGBitmapContextGetBytesPerRow((CGContextRef)obj(c, 0))); }
BRIDGE(b_CGBitmapContextGetBitsPerComponent) { R32(c, (uint32_t)CGBitmapContextGetBitsPerComponent((CGContextRef)obj(c, 0))); }
BRIDGE(b_CGBitmapContextGetBitsPerPixel) { R32(c, (uint32_t)CGBitmapContextGetBitsPerPixel((CGContextRef)obj(c, 0))); }
BRIDGE(b_CGBitmapContextGetBitmapInfo) { R32(c, (uint32_t)CGBitmapContextGetBitmapInfo((CGContextRef)obj(c, 0))); }
BRIDGE(b_CGBitmapContextGetAlphaInfo) { R32(c, (uint32_t)CGBitmapContextGetAlphaInfo((CGContextRef)obj(c, 0))); }
BRIDGE(b_CGBitmapContextGetColorSpace) { R32(c, created(CGBitmapContextGetColorSpace((CGContextRef)obj(c, 0)))); }
BRIDGE(b_CGBitmapContextCreateImage) { R32(c, created(CGBitmapContextCreateImage((CGContextRef)obj(c, 0)))); }

#define CONTEXT_OR_RETURN(name)                         \
    CGContextRef name = (CGContextRef)obj(c, 0);        \
    if (!name) return

BRIDGE(b_CGContextSaveGState) { CONTEXT_OR_RETURN(g); s32_drawing_save(g); }
BRIDGE(b_CGContextRestoreGState) { CONTEXT_OR_RETURN(g); s32_drawing_restore(g); }
BRIDGE(b_CGContextScaleCTM) { CONTEXT_OR_RETURN(g); CGContextScaleCTM(g, AF(c, 1), AF(c, 2)); }
BRIDGE(b_CGContextTranslateCTM) { CONTEXT_OR_RETURN(g); CGContextTranslateCTM(g, AF(c, 1), AF(c, 2)); }
BRIDGE(b_CGContextRotateCTM) { CONTEXT_OR_RETURN(g); CGContextRotateCTM(g, AF(c, 1)); }
BRIDGE(b_CGContextConcatCTM) { CONTEXT_OR_RETURN(g); CGContextConcatCTM(g, transform_arg(c, 1)); }

/* AppKit now keeps the flip of a flipped view in the base transform. 10.7 had it in the current one, where programs look
   for it when they place a pattern. */
static CGAffineTransform view_flip(CGContextRef g)
{
    typedef CGAffineTransform (*base_fn)(CGContextRef);
    static base_fn get;
    if (!get) get = (base_fn)dlsym(RTLD_DEFAULT, "CGContextGetBaseCTM");
    if (!get || CGBitmapContextGetBitsPerPixel(g)) return CGAffineTransformIdentity;
    CGAffineTransform base = get(g);
    return base.d < 0 && base.a > 0 && base.b == 0 && base.c == 0 ? base : CGAffineTransformIdentity;
}

BRIDGE(b_CGContextSetCTM)
{
    CONTEXT_OR_RETURN(g);
    CGAffineTransform current = CGContextGetCTM(g);
    if (current.a * current.d - current.b * current.c != 0) CGContextConcatCTM(g, CGAffineTransformInvert(current));
    CGContextConcatCTM(g, CGAffineTransformConcat(transform_arg(c, 1), view_flip(g)));
}

BRIDGE(b_CGContextSetBaseCTM)
{
    typedef void (*set_fn)(CGContextRef, CGAffineTransform);
    static set_fn set;
    if (!set) set = (set_fn)dlsym(RTLD_DEFAULT, "CGContextSetBaseCTM");
    CONTEXT_OR_RETURN(g);
    if (set) set(g, transform_arg(c, 1));
}

BRIDGE(b_CGContextGetType)
{
    CGContextRef g = (CGContextRef)obj(c, 0);
    R32(c, g && CFGetTypeID(g) == CGContextGetTypeID() && CGBitmapContextGetBitsPerPixel(g) ? 4 : 0);
}

BRIDGE(b_CGContextGetCTM)
{
    CGContextRef g = (CGContextRef)obj(c, 1);
    return_transform(c, g ? CGAffineTransformConcat(CGContextGetCTM(g), CGAffineTransformInvert(view_flip(g))) : CGAffineTransformIdentity);
}

BRIDGE(b_CGContextSetInterpolationQuality) { CONTEXT_OR_RETURN(g); CGContextSetInterpolationQuality(g, (CGInterpolationQuality)A(c, 1)); }
BRIDGE(b_CGContextSetShouldAntialias) { CONTEXT_OR_RETURN(g); CGContextSetShouldAntialias(g, (bool)(A(c, 1) & 0xff)); }
BRIDGE(b_CGContextSetAllowsAntialiasing) { CONTEXT_OR_RETURN(g); CGContextSetAllowsAntialiasing(g, (bool)(A(c, 1) & 0xff)); }
BRIDGE(b_CGContextSetAlpha) { CONTEXT_OR_RETURN(g); CGContextSetAlpha(g, AF(c, 1)); }
BRIDGE(b_CGContextSetBlendMode) { CONTEXT_OR_RETURN(g); CGContextSetBlendMode(g, (CGBlendMode)A(c, 1)); }

static uint32_t blend_mode(CGContextRef g)
{
    static int (*get)(CGContextRef);
    if (!get) get = (int (*)(CGContextRef))dlsym(RTLD_DEFAULT, "CGContextGetBlendMode");
    return g && get ? (uint32_t)get(g) : 0;
}

BRIDGE(b_CGContextGetBlendMode) { R32(c, blend_mode((CGContextRef)obj(c, 0))); }

/* clear, copy, source over, ... plus darker, highlight and plus lighter, then the blend modes from multiply on */
BRIDGE(b_CGContextSetCompositeOperation)
{
    CONTEXT_OR_RETURN(g);
    uint32_t op = A(c, 1);
    CGContextSetBlendMode(g, (CGBlendMode)(op == 2 ? 0 : op < 2 ? op + 16 : op < 13 ? op + 15 : op - 12));
}

BRIDGE(b_CGContextGetCompositeOperation)
{
    uint32_t mode = blend_mode((CGContextRef)obj(c, 0));
    R32(c, !mode ? 2 : mode < 16 ? mode + 12 : mode < 18 ? mode - 16 : mode - 15);
}
BRIDGE(b_CGContextSetLineWidth) { CONTEXT_OR_RETURN(g); CGContextSetLineWidth(g, AF(c, 1)); }
BRIDGE(b_CGContextSetRGBFillColor) { CONTEXT_OR_RETURN(g); CGContextSetRGBFillColor(g, AF(c, 1), AF(c, 2), AF(c, 3), AF(c, 4)); }
BRIDGE(b_CGContextSetRGBStrokeColor) { CONTEXT_OR_RETURN(g); CGContextSetRGBStrokeColor(g, AF(c, 1), AF(c, 2), AF(c, 3), AF(c, 4)); }
BRIDGE(b_CGContextSetGrayFillColor) { CONTEXT_OR_RETURN(g); CGContextSetGrayFillColor(g, AF(c, 1), AF(c, 2)); }
BRIDGE(b_CGContextSetGrayStrokeColor) { CONTEXT_OR_RETURN(g); CGContextSetGrayStrokeColor(g, AF(c, 1), AF(c, 2)); }
BRIDGE(b_CGContextSetFillColor)
{
    CONTEXT_OR_RETURN(g);
    uint32_t address = A(c, 1);
    if (!address) return;
    CGFloat components[5] = {0, 0, 0, 0, 0};
    for (int k = 0; k < 5 && gmem_is_mapped(address + 4 * (uint32_t)k, 4); ++k) {
        float f;
        memcpy(&f, g2h(address + 4 * (uint32_t)k), 4);
        components[k] = f;
    }
    CGContextSetFillColor(g, components);
}

BRIDGE(b_CGContextFillRect) { CONTEXT_OR_RETURN(g); CGContextFillRect(g, rect_arg(c, 1)); }
BRIDGE(b_CGContextStrokeRect) { CONTEXT_OR_RETURN(g); CGContextStrokeRect(g, rect_arg(c, 1)); }
BRIDGE(b_CGContextStrokeRectWithWidth) { CONTEXT_OR_RETURN(g); CGContextStrokeRectWithWidth(g, rect_arg(c, 1), AF(c, 5)); }
BRIDGE(b_CGContextClearRect) { CONTEXT_OR_RETURN(g); CGContextClearRect(g, rect_arg(c, 1)); }
BRIDGE(b_CGContextFillEllipseInRect) { CONTEXT_OR_RETURN(g); CGContextFillEllipseInRect(g, rect_arg(c, 1)); }
BRIDGE(b_CGContextStrokeEllipseInRect) { CONTEXT_OR_RETURN(g); CGContextStrokeEllipseInRect(g, rect_arg(c, 1)); }
BRIDGE(b_CGContextClipToRect) { CONTEXT_OR_RETURN(g); CGContextClipToRect(g, rect_arg(c, 1)); }
BRIDGE(b_CGContextBeginPath) { CONTEXT_OR_RETURN(g); CGContextBeginPath(g); }
BRIDGE(b_CGContextClosePath) { CONTEXT_OR_RETURN(g); CGContextClosePath(g); }
BRIDGE(b_CGContextMoveToPoint) { CONTEXT_OR_RETURN(g); CGContextMoveToPoint(g, AF(c, 1), AF(c, 2)); }
BRIDGE(b_CGContextAddLineToPoint) { CONTEXT_OR_RETURN(g); CGContextAddLineToPoint(g, AF(c, 1), AF(c, 2)); }
BRIDGE(b_CGContextAddRect) { CONTEXT_OR_RETURN(g); CGContextAddRect(g, rect_arg(c, 1)); }
BRIDGE(b_CGContextAddEllipseInRect) { CONTEXT_OR_RETURN(g); CGContextAddEllipseInRect(g, rect_arg(c, 1)); }
BRIDGE(b_CGContextFillPath) { CONTEXT_OR_RETURN(g); CGContextFillPath(g); }
BRIDGE(b_CGContextEOFillPath) { CONTEXT_OR_RETURN(g); CGContextEOFillPath(g); }
BRIDGE(b_CGContextStrokePath) { CONTEXT_OR_RETURN(g); CGContextStrokePath(g); }
BRIDGE(b_CGContextClip) { CONTEXT_OR_RETURN(g); CGContextClip(g); }
BRIDGE(b_CGContextEOClip) { CONTEXT_OR_RETURN(g); CGContextEOClip(g); }
BRIDGE(b_CGContextFlush) { CONTEXT_OR_RETURN(g); CGContextFlush(g); qd_context_flushed(g); s32_window_surface_flushed(g); }
BRIDGE(b_CGContextSynchronize) { CONTEXT_OR_RETURN(g); CGContextSynchronize(g); qd_context_flushed(g); s32_window_surface_flushed(g); }

BRIDGE(b_CGContextDrawImage)
{
    CONTEXT_OR_RETURN(g);
    CGImageRef image = (CGImageRef)obj(c, 5);
    if (image) s32_draw_image(g, rect_arg(c, 1), image);
}

BRIDGE(b_CGContextSetShadow)
{
    CONTEXT_OR_RETURN(g);
    CGContextSetShadow(g, CGSizeMake(AF(c, 1), AF(c, 2)), AF(c, 3));
    s32_context_has_shadow(g);
}

BRIDGE(b_CGContextSetShadowWithColor)
{
    CONTEXT_OR_RETURN(g);
    CGContextSetShadowWithColor(g, CGSizeMake(AF(c, 1), AF(c, 2)), AF(c, 3), (CGColorRef)obj(c, 4));
    s32_context_has_shadow(g);
}

BRIDGE(b_CGContextDrawTiledImage)
{
    CONTEXT_OR_RETURN(g);
    CGImageRef image = image_now(c, 5);
    if (image) CGContextDrawTiledImage(g, rect_arg(c, 1), image);
    CGImageRelease(image);
}

BRIDGE(b_CGContextClipToMask)
{
    CONTEXT_OR_RETURN(g);
    CGImageRef mask = image_now(c, 5);
    if (mask) CGContextClipToMask(g, rect_arg(c, 1), mask);
    CGImageRelease(mask);
}

BRIDGE(b_CGImageDestinationAddImage)
{
    CGImageRef image = image_now(c, 1);
    CGImageDestinationRef destination = (CGImageDestinationRef)obj(c, 0);
    if (destination && image) CGImageDestinationAddImage(destination, image, (CFDictionaryRef)obj(c, 2));
    CGImageRelease(image);
}

struct gif {
    uint32_t width, height, colors, min_code;
    size_t data;
    int interlaced;
    uint32_t palette[256];
};

static size_t gif_blocks(const uint8_t *p, size_t size, size_t at)
{
    while (at < size) {
        size_t n = p[at++];
        if (!n) return at;
        at += n;
    }
    return 0;
}

static void gif_colors(const uint8_t *p, unsigned count, uint32_t *out)
{
    for (unsigned k = 0; k < count; ++k, p += 3) out[k] = p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | 0xffu << 24;
}

static int gif_parse(const uint8_t *p, size_t size, struct gif *g)
{
    if (size < 13 || memcmp(p, "GIF8", 4) || (p[4] != '7' && p[4] != '9') || p[5] != 'a') return 0;
    uint32_t width = p[6] | (uint32_t)p[7] << 8, height = p[8] | (uint32_t)p[9] << 8;
    uint32_t global[256];
    unsigned global_colors = 0;
    size_t at = 13;
    if (p[10] & 0x80) {
        global_colors = 2u << (p[10] & 7);
        if (at + 3 * global_colors > size) return 0;
        gif_colors(p + at, global_colors, global);
        at += 3 * global_colors;
    }
    int images = 0;
    while (at < size && p[at] != 0x3b) {
        uint8_t kind = p[at++];
        if (kind == 0x21) {
            if (at + 3 > size || (p[at] == 0xf9 && (p[at + 1] != 4 || (p[at + 2] & 1)))) return 0;
            at = gif_blocks(p, size, at + 1);
        } else if (kind == 0x2c && !images++ && at + 9 <= size) {
            uint8_t flags = p[at + 8];
            if (p[at] | p[at + 1] | p[at + 2] | p[at + 3] || (p[at + 4] | (uint32_t)p[at + 5] << 8) != width ||
                (p[at + 6] | (uint32_t)p[at + 7] << 8) != height || !width || !height)
                return 0;
            at += 9;
            g->interlaced = (flags & 0x40) != 0;
            if (flags & 0x80) {
                g->colors = 2u << (flags & 7);
                if (at + 3 * g->colors > size) return 0;
                gif_colors(p + at, g->colors, g->palette);
                at += 3 * g->colors;
            } else {
                g->colors = global_colors;
                memcpy(g->palette, global, sizeof(uint32_t) * global_colors);
            }
            if (!g->colors || at >= size || p[at] < 2 || p[at] > 8) return 0;
            g->min_code = p[at++];
            g->data = at;
            g->width = width;
            g->height = height;
            at = gif_blocks(p, size, at);
        } else {
            return 0;
        }
        if (!at) return 0;
    }
    return images == 1;
}

static int gif_decode(const uint8_t *p, size_t size, const struct gif *g, uint32_t *out)
{
    size_t total = (size_t)g->width * g->height;
    uint8_t *index = malloc(total + 4096);
    if (!index) return 0;
    uint32_t start[4096];
    uint16_t length[4096];
    const unsigned clear = 1u << g->min_code, end = clear + 1;
    for (unsigned k = 0; k < clear; ++k) length[k] = 1;
    unsigned width = g->min_code + 1, next = clear + 2, prev = 0xffff, have = 0;
    size_t pos = 0, prev_pos = 0, at = g->data, block = 0;
    uint32_t bits = 0;
    while (pos < total) {
        while (have < width) {
            if (!block) {
                if (at >= size || !p[at] || at + 1 + p[at] > size) goto done;
                block = p[at++];
            }
            bits |= (uint32_t)p[at++] << have;
            have += 8;
            --block;
        }
        unsigned code = bits & ((1u << width) - 1);
        bits >>= width;
        have -= width;
        if (code == clear) {
            width = g->min_code + 1;
            next = clear + 2;
            prev = 0xffff;
            continue;
        }
        if (code == end) break;
        size_t n = 1;
        if (code < clear) {
            index[pos] = (uint8_t)code;
        } else if (prev == 0xffff || code > next) {
            break;
        } else {
            size_t from = code < next ? start[code] : prev_pos;
            n = code < next ? length[code] : (size_t)length[prev] + 1;
            for (size_t k = 0; k < n; ++k) index[pos + k] = index[from + k];
        }
        if (prev != 0xffff && next < 4096) {
            start[next] = (uint32_t)prev_pos;
            length[next] = (uint16_t)(length[prev] + 1);
            if (++next == (1u << width) && width < 12) ++width;
        }
        prev = code;
        prev_pos = pos;
        pos += n;
    }
done:;
    int ok = pos >= total;
    uint32_t h = g->height, first = (h + 7) / 8, second = first + (h + 3) / 8, third = second + (h + 1) / 4;
    for (uint32_t y = 0; ok && y < h; ++y) {
        uint32_t row = !g->interlaced ? y
                       : y < first    ? y * 8
                       : y < second   ? (y - first) * 8 + 4
                       : y < third    ? (y - second) * 4 + 2
                                      : (y - third) * 2 + 1;
        const uint8_t *from = index + (size_t)y * g->width;
        uint32_t *to = out + (size_t)row * g->width;
        for (uint32_t x = 0; x < g->width; ++x) {
            if (from[x] >= g->colors) {
                ok = 0;
                break;
            }
            to[x] = g->palette[from[x]];
        }
    }
    free(index);
    return ok;
}

static uint8_t *read_file(const char *path, size_t *size)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return NULL;
    struct stat st;
    uint8_t *bytes = NULL;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0 && st.st_size < (1 << 26)) {
        bytes = malloc((size_t)st.st_size);
        size_t done = 0;
        while (bytes && done < (size_t)st.st_size) {
            ssize_t n = read(fd, bytes + done, (size_t)st.st_size - done);
            if (n <= 0) break;
            done += (size_t)n;
        }
        if (bytes && done != (size_t)st.st_size) {
            free(bytes);
            bytes = NULL;
        }
        *size = done;
    }
    close(fd);
    return bytes;
}

static void free_pixels(void *info, const void *data, size_t size)
{
    (void)info;
    (void)size;
    free((void *)data);
}

static CGImageRef gif_image(CFURLRef url, CGImageRef lazy)
{
    size_t width = CGImageGetWidth(lazy), height = CGImageGetHeight(lazy);
    char path[PATH_MAX];
    if (CGImageGetBitsPerComponent(lazy) != 8 || CGImageGetBitsPerPixel(lazy) != 32 ||
        CGImageGetBitmapInfo(lazy) != (CGBitmapInfo)kCGImageAlphaNoneSkipLast || CGImageGetBytesPerRow(lazy) != width * 4 ||
        CGImageGetDecode(lazy) || CGImageIsMask(lazy) || !CGImageGetColorSpace(lazy) || (uint64_t)width * height > (1u << 26) ||
        !CFURLGetFileSystemRepresentation(url, true, (UInt8 *)path, sizeof(path)))
        return NULL;
    size_t size = 0;
    uint8_t *bytes = read_file(path, &size);
    struct gif g;
    uint32_t *pixels = NULL;
    if (bytes && gif_parse(bytes, size, &g) && g.width == width && g.height == height) {
        pixels = malloc(width * height * 4);
        if (pixels && !gif_decode(bytes, size, &g, pixels)) {
            free(pixels);
            pixels = NULL;
        }
    }
    free(bytes);
    if (!pixels) return NULL;
    CGDataProviderRef provider = CGDataProviderCreateWithData(NULL, pixels, width * height * 4, free_pixels);
    if (!provider) {
        free(pixels);
        return NULL;
    }
    CGImageRef image = CGImageCreate(width, height, 8, 32, width * 4, CGImageGetColorSpace(lazy), CGImageGetBitmapInfo(lazy),
                                     provider, NULL, CGImageGetShouldInterpolate(lazy), CGImageGetRenderingIntent(lazy));
    CGDataProviderRelease(provider);
    return image;
}

enum { GIF_SOURCES = 16 };

static struct {
    CGImageSourceRef source;
    CFURLRef url;
} gif_sources[GIF_SOURCES];
static unsigned gif_next;
static pthread_mutex_t gif_lock = PTHREAD_MUTEX_INITIALIZER;

static void gif_remember(CGImageSourceRef source, CFURLRef url)
{
    CFStringRef type = CGImageSourceGetType(source);
    if (!type || !CFEqual(type, CFSTR("com.compuserve.gif"))) return;
    CFRetain(source);
    CFRetain(url);
    pthread_mutex_lock(&gif_lock);
    CGImageSourceRef old_source = gif_sources[gif_next].source;
    CFURLRef old_url = gif_sources[gif_next].url;
    gif_sources[gif_next].source = source;
    gif_sources[gif_next].url = url;
    gif_next = (gif_next + 1) % GIF_SOURCES;
    pthread_mutex_unlock(&gif_lock);
    if (old_source) CFRelease(old_source);
    if (old_url) CFRelease(old_url);
}

static CFURLRef gif_take(CGImageSourceRef source)
{
    CFURLRef url = NULL;
    pthread_mutex_lock(&gif_lock);
    for (unsigned k = 0; k < GIF_SOURCES && !url; ++k) {
        if (gif_sources[k].source != source) continue;
        url = gif_sources[k].url;
        gif_sources[k].source = NULL;
        gif_sources[k].url = NULL;
    }
    pthread_mutex_unlock(&gif_lock);
    if (url) CFRelease(source);
    return url;
}

BRIDGE(b_CGImageSourceCreateWithURL)
{
    CFURLRef url = (CFURLRef)obj(c, 0);
    CFDictionaryRef options = (CFDictionaryRef)obj(c, 1);
    CGImageSourceRef source = CGImageSourceCreateWithURL(url, options);
    if (source && url && !options) gif_remember(source, url);
    R32(c, created(source));
}
BRIDGE(b_CGImageSourceCreateWithData) { R32(c, created(CGImageSourceCreateWithData((CFDataRef)obj(c, 0), (CFDictionaryRef)obj(c, 1)))); }
BRIDGE(b_CGImageSourceCreateWithDataProvider)
{
    R32(c, created(CGImageSourceCreateWithDataProvider((CGDataProviderRef)obj(c, 0), (CFDictionaryRef)obj(c, 1))));
}
BRIDGE(b_CGImageSourceCreateIncremental)
{
    CGImageSourceRef source = CGImageSourceCreateIncremental((CFDictionaryRef)obj(c, 0));
    if (source) s32_image_source_grows(source, 0);
    R32(c, created(source));
}
static void grow(struct gcall *c, CFDataRef data)
{
    CGImageSourceRef source = (CGImageSourceRef)obj(c, 0);
    if (!source || !data) return;
    CGImageSourceUpdateData(source, data, (bool)(A(c, 2) & 0xff));
    s32_image_source_grows(source, 1);
}
BRIDGE(b_CGImageSourceUpdateData) { grow(c, (CFDataRef)obj(c, 1)); }
BRIDGE(b_CGImageSourceUpdateDataProvider)
{
    CGDataProviderRef provider = (CGDataProviderRef)obj(c, 1);
    CFDataRef data = provider ? CGDataProviderCopyData(provider) : NULL;
    grow(c, data);
    if (data) CFRelease(data);
}
BRIDGE(b_CGImageSourceGetCount) { R32(c, (uint32_t)CGImageSourceGetCount((CGImageSourceRef)obj(c, 0))); }
BRIDGE(b_CGImageSourceGetStatus) { R32(c, (uint32_t)s32_image_source_status((CGImageSourceRef)obj(c, 0))); }
BRIDGE(b_CGImageSourceGetType) { R32(c, created(CGImageSourceGetType((CGImageSourceRef)obj(c, 0)))); }
BRIDGE(b_CGImageSourceCreateImageAtIndex)
{
    CGImageSourceRef source = (CGImageSourceRef)obj(c, 0);
    CFDictionaryRef options = (CFDictionaryRef)obj(c, 2);
    CGImageRef image = CGImageSourceCreateImageAtIndex(source, A(c, 1), options);
    CFURLRef url = image && source && !A(c, 1) && !options ? gif_take(source) : NULL;
    if (url) {
        CGImageRef decoded = gif_image(url, image);
        CFRelease(url);
        if (decoded) {
            CGImageRelease(image);
            image = decoded;
        }
    }
    R32(c, created(image));
}
BRIDGE(b_CGImageSourceCopyPropertiesAtIndex)
{
    R32(c, created(CGImageSourceCopyPropertiesAtIndex((CGImageSourceRef)obj(c, 0), A(c, 1), (CFDictionaryRef)obj(c, 2))));
}

BRIDGE(b_CGRectContainsPoint) { R32(c, CGRectContainsPoint(rect_arg(c, 0), point_arg(c, 4))); }
BRIDGE(b_CGRectContainsRect) { R32(c, CGRectContainsRect(rect_arg(c, 0), rect_arg(c, 4))); }
BRIDGE(b_CGRectIntersectsRect) { R32(c, CGRectIntersectsRect(rect_arg(c, 0), rect_arg(c, 4))); }
BRIDGE(b_CGRectEqualToRect) { R32(c, CGRectEqualToRect(rect_arg(c, 0), rect_arg(c, 4))); }
BRIDGE(b_CGRectIsEmpty) { R32(c, CGRectIsEmpty(rect_arg(c, 0))); }
BRIDGE(b_CGRectIsNull) { R32(c, CGRectIsNull(rect_arg(c, 0))); }
BRIDGE(b_CGRectIsInfinite) { R32(c, CGRectIsInfinite(rect_arg(c, 0))); }
BRIDGE(b_CGPointEqualToPoint) { R32(c, CGPointEqualToPoint(point_arg(c, 0), point_arg(c, 2))); }
BRIDGE(b_CGSizeEqualToSize) { R32(c, AF(c, 0) == AF(c, 2) && AF(c, 1) == AF(c, 3)); }
BRIDGE(b_CGRectIntersection) { return_rect(c, CGRectIntersection(rect_arg(c, 1), rect_arg(c, 5))); }
BRIDGE(b_CGRectUnion) { return_rect(c, CGRectUnion(rect_arg(c, 1), rect_arg(c, 5))); }
BRIDGE(b_CGRectInset) { return_rect(c, CGRectInset(rect_arg(c, 1), AF(c, 5), AF(c, 6))); }
BRIDGE(b_CGRectOffset) { return_rect(c, CGRectOffset(rect_arg(c, 1), AF(c, 5), AF(c, 6))); }
BRIDGE(b_CGRectIntegral) { return_rect(c, CGRectIntegral(rect_arg(c, 1))); }
BRIDGE(b_CGRectStandardize) { return_rect(c, CGRectStandardize(rect_arg(c, 1))); }
BRIDGE(b_CGRectGetMinX) { return_float(c, CGRectGetMinX(rect_arg(c, 0))); }
BRIDGE(b_CGRectGetMidX) { return_float(c, CGRectGetMidX(rect_arg(c, 0))); }
BRIDGE(b_CGRectGetMaxX) { return_float(c, CGRectGetMaxX(rect_arg(c, 0))); }
BRIDGE(b_CGRectGetMinY) { return_float(c, CGRectGetMinY(rect_arg(c, 0))); }
BRIDGE(b_CGRectGetMidY) { return_float(c, CGRectGetMidY(rect_arg(c, 0))); }
BRIDGE(b_CGRectGetMaxY) { return_float(c, CGRectGetMaxY(rect_arg(c, 0))); }
BRIDGE(b_CGRectGetWidth) { return_float(c, CGRectGetWidth(rect_arg(c, 0))); }
BRIDGE(b_CGRectGetHeight) { return_float(c, CGRectGetHeight(rect_arg(c, 0))); }

BRIDGE(b_CGAffineTransformMake) { return_transform(c, transform_arg(c, 1)); }
BRIDGE(b_CGAffineTransformMakeScale) { return_transform(c, CGAffineTransformMakeScale(AF(c, 1), AF(c, 2))); }
BRIDGE(b_CGAffineTransformMakeTranslation) { return_transform(c, CGAffineTransformMakeTranslation(AF(c, 1), AF(c, 2))); }
BRIDGE(b_CGAffineTransformMakeRotation) { return_transform(c, CGAffineTransformMakeRotation(AF(c, 1))); }
BRIDGE(b_CGAffineTransformConcat) { return_transform(c, CGAffineTransformConcat(transform_arg(c, 1), transform_arg(c, 7))); }
BRIDGE(b_CGAffineTransformInvert) { return_transform(c, CGAffineTransformInvert(transform_arg(c, 1))); }
BRIDGE(b_CGAffineTransformScale) { return_transform(c, CGAffineTransformScale(transform_arg(c, 1), AF(c, 7), AF(c, 8))); }
BRIDGE(b_CGAffineTransformTranslate)
{
    return_transform(c, CGAffineTransformTranslate(transform_arg(c, 1), AF(c, 7), AF(c, 8)));
}
BRIDGE(b_CGAffineTransformRotate) { return_transform(c, CGAffineTransformRotate(transform_arg(c, 1), AF(c, 7))); }
BRIDGE(b_CGAffineTransformIsIdentity) { R32(c, CGAffineTransformIsIdentity(transform_arg(c, 0))); }
BRIDGE(b_CGAffineTransformEqualToTransform) { R32(c, CGAffineTransformEqualToTransform(transform_arg(c, 0), transform_arg(c, 6))); }

BRIDGE(b_CGPointApplyAffineTransform)
{
    CGPoint p = CGPointApplyAffineTransform(point_arg(c, 0), transform_arg(c, 2));
    return_pair(c, p.x, p.y);
}

BRIDGE(b_CGSizeApplyAffineTransform)
{
    CGSize s = CGSizeApplyAffineTransform(CGSizeMake(AF(c, 0), AF(c, 1)), transform_arg(c, 2));
    return_pair(c, s.width, s.height);
}

BRIDGE(b_CGRectApplyAffineTransform) { return_rect(c, CGRectApplyAffineTransform(rect_arg(c, 1), transform_arg(c, 5))); }

static void init_rect_zero(uint32_t a) { memset(g2h(a), 0, 16); }
static void init_point_zero(uint32_t a) { memset(g2h(a), 0, 8); }

static void init_rect_null(uint32_t a)
{
    double v[4] = {INFINITY, INFINITY, 0, 0};
    write_floats(a, v, 4);
}

static void init_rect_infinite(uint32_t a)
{
    double v[4] = {-FLT_MAX / 2, -FLT_MAX / 2, FLT_MAX, FLT_MAX};
    write_floats(a, v, 4);
}

static void init_identity(uint32_t a)
{
    double v[6] = {1, 0, 0, 1, 0, 0};
    write_floats(a, v, 6);
}

static const struct bridge_def cgimage_defs[] = {
    BFN("_CGColorSpaceCreateDeviceRGB", b_CGColorSpaceCreateDeviceRGB),
    BFN("_CGColorSpaceCreateDeviceGray", b_CGColorSpaceCreateDeviceGray),
    BFN("_CGColorSpaceCreateDeviceCMYK", b_CGColorSpaceCreateDeviceCMYK),
    BFN("_CGColorSpaceCreateWithName", b_CGColorSpaceCreateWithName),
    BFN("_CGColorSpaceGetNumberOfComponents", b_CGColorSpaceGetNumberOfComponents),
    BFN("_CGColorGetNumberOfComponents", b_CGColorGetNumberOfComponents),
    BFN("_CGColorGetComponents", b_CGColorGetComponents),
    BFN("_CGColorRetain", b_retain),
    BFN("_CGColorRelease", b_release),
    BFN("_CGColorSpaceGetModel", b_CGColorSpaceGetModel),
    BFN("_CGColorSpaceRetain", b_retain),
    BFN("_CGColorSpaceRelease", b_release),
    BFN("_CGDataProviderCreateWithData", b_CGDataProviderCreateWithData),
    BFN("_CGDataProviderCreateWithCFData", b_CGDataProviderCreateWithCFData),
    BFN("_CGDataProviderCreateWithURL", b_CGDataProviderCreateWithURL),
    BFN("_CGDataProviderCreateWithFilename", b_CGDataProviderCreateWithFilename),
    BFN("_CGPathGetBoundingBox", b_CGPathGetBoundingBox),
    BFN("_CGPathGetPathBoundingBox", b_CGPathGetPathBoundingBox),
    BFN("_CGContextGetClipBoundingBox", b_CGContextGetClipBoundingBox),
    BFN("_CGContextGetPathBoundingBox", b_CGContextGetPathBoundingBox),
    BFN("_CGDataProviderCopyData", b_CGDataProviderCopyData),
    BFN("_CGDataProviderRetain", b_retain),
    BFN("_CGDataProviderRelease", b_release),
    BFN("_CGImageCreate", b_CGImageCreate),
    BFN("_CGImageMaskCreate", b_CGImageMaskCreate),
    BFN("_CGImageCreateWithPNGDataProvider", b_CGImageCreateWithPNGDataProvider),
    BFN("_CGImageCreateWithJPEGDataProvider", b_CGImageCreateWithJPEGDataProvider),
    BFN("_CGImageCreateWithImageInRect", b_CGImageCreateWithImageInRect),
    BFN("_CGImageCreateCopy", b_CGImageCreateCopy),
    BFN("_CGImageCreateWithMask", b_CGImageCreateWithMask),
    BFN("_CGImageCreateCopyWithColorSpace", b_CGImageCreateCopyWithColorSpace),
    BFN("_CGImageRetain", b_retain),
    BFN("_CGImageRelease", b_release),
    BFN("_CGImageGetWidth", b_CGImageGetWidth),
    BFN("_CGImageGetHeight", b_CGImageGetHeight),
    BFN("_CGImageGetBitsPerComponent", b_CGImageGetBitsPerComponent),
    BFN("_CGImageGetBitsPerPixel", b_CGImageGetBitsPerPixel),
    BFN("_CGImageGetBytesPerRow", b_CGImageGetBytesPerRow),
    BFN("_CGImageGetAlphaInfo", b_CGImageGetAlphaInfo),
    BFN("_CGImageGetBitmapInfo", b_CGImageGetBitmapInfo),
    BFN("_CGImageGetShouldInterpolate", b_CGImageGetShouldInterpolate),
    BFN("_CGImageGetRenderingIntent", b_CGImageGetRenderingIntent),
    BFN("_CGImageIsMask", b_CGImageIsMask),
    BFN("_CGImageGetColorSpace", b_CGImageGetColorSpace),
    BFN("_CGImageGetDataProvider", b_CGImageGetDataProvider),
    BFN("_CGBitmapContextCreate", b_CGBitmapContextCreate),
    BFN("_CGBitmapContextGetData", b_CGBitmapContextGetData),
    BFN("_CGBitmapContextGetWidth", b_CGBitmapContextGetWidth),
    BFN("_CGBitmapContextGetHeight", b_CGBitmapContextGetHeight),
    BFN("_CGBitmapContextGetBytesPerRow", b_CGBitmapContextGetBytesPerRow),
    BFN("_CGBitmapContextGetBitsPerComponent", b_CGBitmapContextGetBitsPerComponent),
    BFN("_CGBitmapContextGetBitsPerPixel", b_CGBitmapContextGetBitsPerPixel),
    BFN("_CGBitmapContextGetBitmapInfo", b_CGBitmapContextGetBitmapInfo),
    BFN("_CGBitmapContextGetAlphaInfo", b_CGBitmapContextGetAlphaInfo),
    BFN("_CGBitmapContextGetColorSpace", b_CGBitmapContextGetColorSpace),
    BFN("_CGBitmapContextCreateImage", b_CGBitmapContextCreateImage),
    BFN("_CGContextRetain", b_retain),
    BFN("_CGContextRelease", b_CGContextRelease),
    BFN("_CGContextSaveGState", b_CGContextSaveGState),
    BFN("_CGContextRestoreGState", b_CGContextRestoreGState),
    BFN("_CGContextScaleCTM", b_CGContextScaleCTM),
    BFN("_CGContextTranslateCTM", b_CGContextTranslateCTM),
    BFN("_CGContextRotateCTM", b_CGContextRotateCTM),
    BFN("_CGContextConcatCTM", b_CGContextConcatCTM),
    BFN("_CGContextGetCTM", b_CGContextGetCTM),
    BFN("_CGContextSetCTM", b_CGContextSetCTM),
    BFN("_CGContextSetBaseCTM", b_CGContextSetBaseCTM),
    BFN("_CGContextGetType", b_CGContextGetType),
    BFN("_CGContextSetInterpolationQuality", b_CGContextSetInterpolationQuality),
    BFN("_CGContextSetShouldAntialias", b_CGContextSetShouldAntialias),
    BFN("_CGContextSetAllowsAntialiasing", b_CGContextSetAllowsAntialiasing),
    BFN("_CGContextSetAlpha", b_CGContextSetAlpha),
    BFN("_CGContextSetBlendMode", b_CGContextSetBlendMode),
    BFN("_CGContextGetBlendMode", b_CGContextGetBlendMode),
    BFN("_CGContextSetCompositeOperation", b_CGContextSetCompositeOperation),
    BFN("_CGContextGetCompositeOperation", b_CGContextGetCompositeOperation),
    BFN("_CGContextSetLineWidth", b_CGContextSetLineWidth),
    BFN("_CGContextSetRGBFillColor", b_CGContextSetRGBFillColor),
    BFN("_CGContextSetRGBStrokeColor", b_CGContextSetRGBStrokeColor),
    BFN("_CGContextSetGrayFillColor", b_CGContextSetGrayFillColor),
    BFN("_CGContextSetGrayStrokeColor", b_CGContextSetGrayStrokeColor),
    BFN("_CGContextSetFillColor", b_CGContextSetFillColor),
    BFN("_CGContextFillRect", b_CGContextFillRect),
    BFN("_CGContextStrokeRect", b_CGContextStrokeRect),
    BFN("_CGContextStrokeRectWithWidth", b_CGContextStrokeRectWithWidth),
    BFN("_CGContextClearRect", b_CGContextClearRect),
    BFN("_CGContextFillEllipseInRect", b_CGContextFillEllipseInRect),
    BFN("_CGContextStrokeEllipseInRect", b_CGContextStrokeEllipseInRect),
    BFN("_CGContextClipToRect", b_CGContextClipToRect),
    BFN("_CGContextBeginPath", b_CGContextBeginPath),
    BFN("_CGContextClosePath", b_CGContextClosePath),
    BFN("_CGContextMoveToPoint", b_CGContextMoveToPoint),
    BFN("_CGContextAddLineToPoint", b_CGContextAddLineToPoint),
    BFN("_CGContextAddRect", b_CGContextAddRect),
    BFN("_CGContextAddEllipseInRect", b_CGContextAddEllipseInRect),
    BFN("_CGContextFillPath", b_CGContextFillPath),
    BFN("_CGContextEOFillPath", b_CGContextEOFillPath),
    BFN("_CGContextStrokePath", b_CGContextStrokePath),
    BFN("_CGContextClip", b_CGContextClip),
    BFN("_CGContextEOClip", b_CGContextEOClip),
    BFN("_CGContextFlush", b_CGContextFlush),
    BFN("_CGContextSynchronize", b_CGContextSynchronize),
    BFN("_CGContextDrawImage", b_CGContextDrawImage),
    BFN("_CGContextSetShadow", b_CGContextSetShadow),
    BFN("_CGContextSetShadowWithColor", b_CGContextSetShadowWithColor),
    BFN("_CGContextDrawTiledImage", b_CGContextDrawTiledImage),
    BFN("_CGContextClipToMask", b_CGContextClipToMask),
    BFN("_CGImageDestinationAddImage", b_CGImageDestinationAddImage),
    BFN("_CGImageSourceCreateWithURL", b_CGImageSourceCreateWithURL),
    BFN("_CGImageSourceCreateWithData", b_CGImageSourceCreateWithData),
    BFN("_CGImageSourceCreateWithDataProvider", b_CGImageSourceCreateWithDataProvider),
    BFN("_CGImageSourceCreateIncremental", b_CGImageSourceCreateIncremental),
    BFN("_CGImageSourceUpdateData", b_CGImageSourceUpdateData),
    BFN("_CGImageSourceUpdateDataProvider", b_CGImageSourceUpdateDataProvider),
    BFN("_CGImageSourceGetCount", b_CGImageSourceGetCount),
    BFN("_CGImageSourceGetStatus", b_CGImageSourceGetStatus),
    BFN("_CGImageSourceGetType", b_CGImageSourceGetType),
    BFN("_CGImageSourceCreateImageAtIndex", b_CGImageSourceCreateImageAtIndex),
    BFN("_CGImageSourceCopyPropertiesAtIndex", b_CGImageSourceCopyPropertiesAtIndex),
    BFN("_CGRectContainsPoint", b_CGRectContainsPoint),
    BFN("_CGRectContainsRect", b_CGRectContainsRect),
    BFN("_CGRectIntersectsRect", b_CGRectIntersectsRect),
    BFN("_CGRectEqualToRect", b_CGRectEqualToRect),
    BFN("_CGRectIsEmpty", b_CGRectIsEmpty),
    BFN("_CGRectIsNull", b_CGRectIsNull),
    BFN("_CGRectIsInfinite", b_CGRectIsInfinite),
    BFN("_CGPointEqualToPoint", b_CGPointEqualToPoint),
    BFN("_CGSizeEqualToSize", b_CGSizeEqualToSize),
    BFN("_CGRectIntersection", b_CGRectIntersection),
    BFN("_CGRectUnion", b_CGRectUnion),
    BFN("_CGRectInset", b_CGRectInset),
    BFN("_CGRectOffset", b_CGRectOffset),
    BFN("_CGRectIntegral", b_CGRectIntegral),
    BFN("_CGRectStandardize", b_CGRectStandardize),
    BFN("_CGRectGetMinX", b_CGRectGetMinX),
    BFN("_CGRectGetMidX", b_CGRectGetMidX),
    BFN("_CGRectGetMaxX", b_CGRectGetMaxX),
    BFN("_CGRectGetMinY", b_CGRectGetMinY),
    BFN("_CGRectGetMidY", b_CGRectGetMidY),
    BFN("_CGRectGetMaxY", b_CGRectGetMaxY),
    BFN("_CGRectGetWidth", b_CGRectGetWidth),
    BFN("_CGRectGetHeight", b_CGRectGetHeight),
    BFN("_CGAffineTransformMake", b_CGAffineTransformMake),
    BFN("_CGAffineTransformMakeScale", b_CGAffineTransformMakeScale),
    BFN("_CGAffineTransformMakeTranslation", b_CGAffineTransformMakeTranslation),
    BFN("_CGAffineTransformMakeRotation", b_CGAffineTransformMakeRotation),
    BFN("_CGAffineTransformConcat", b_CGAffineTransformConcat),
    BFN("_CGAffineTransformInvert", b_CGAffineTransformInvert),
    BFN("_CGAffineTransformScale", b_CGAffineTransformScale),
    BFN("_CGAffineTransformTranslate", b_CGAffineTransformTranslate),
    BFN("_CGAffineTransformRotate", b_CGAffineTransformRotate),
    BFN("_CGAffineTransformIsIdentity", b_CGAffineTransformIsIdentity),
    BFN("_CGAffineTransformEqualToTransform", b_CGAffineTransformEqualToTransform),
    BFN("_CGPointApplyAffineTransform", b_CGPointApplyAffineTransform),
    BFN("_CGSizeApplyAffineTransform", b_CGSizeApplyAffineTransform),
    BFN("_CGRectApplyAffineTransform", b_CGRectApplyAffineTransform),
    BDATA("_CGRectZero", 16, init_rect_zero),
    BDATA("_CGRectNull", 16, init_rect_null),
    BDATA("_CGRectInfinite", 16, init_rect_infinite),
    BDATA("_CGPointZero", 8, init_point_zero),
    BDATA("_CGSizeZero", 8, init_point_zero),
    BDATA("_CGAffineTransformIdentity", 24, init_identity),
};

void bridge_cgimage_register(void)
{
    bridge_register(cgimage_defs, sizeof(cgimage_defs) / sizeof(cgimage_defs[0]));
}
