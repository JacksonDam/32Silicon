#include <ApplicationServices/ApplicationServices.h>

#include "cf.h"
#include "image_data.h"
#include "cfm.h"
#include "cgdisplay.h"
#include "window.h"
#include "../log.h"

#include <dlfcn.h>
#include <math.h>
#include <pthread.h>
#include <stdlib.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

#define W(v) ((uint32_t)(uintptr_t)(v))
#define P(w) ((void *)(uintptr_t)(uint32_t)(w))

enum { CF_COPY_DECODE = 0x210u, MAX_COMPONENTS = 32 };

static CFTypeRef obj(struct gcall *c, unsigned i)
{
    return s32_cf_from_guest(A(c, i));
}

static uint32_t created(CFTypeRef object)
{
    return object ? s32_cf_to_guest(object) : 0;
}

static void *opaque(uint32_t handle)
{
    return handle && handle_is(handle) ? handle_host(handle) : NULL;
}

static float gf(uint32_t address)
{
    float f;
    memcpy(&f, g2h(address), 4);
    return f;
}

static void pf(uint32_t address, double v)
{
    float f = (float)v;
    memcpy(g2h(address), &f, 4);
}

static CGFloat *floats_in(uint32_t address, size_t n, CGFloat *out)
{
    if (!address) return NULL;
    for (size_t k = 0; k < n; ++k) out[k] = gf(address + 4 * (uint32_t)k);
    return out;
}

static size_t mapped_floats(uint32_t address, size_t max, CGFloat *out)
{
    size_t n = 0;
    while (n < max && gmem_is_mapped(address + 4 * (uint32_t)n, 4)) {
        out[n] = gf(address + 4 * (uint32_t)n);
        ++n;
    }
    for (size_t k = n; k < max; ++k) out[k] = 0;
    return n;
}

static CGRect rect_arg(struct gcall *c, unsigned i)
{
    return CGRectMake(AF(c, i), AF(c, i + 1), AF(c, i + 2), AF(c, i + 3));
}

static CGFloat *floats(uint32_t from, size_t count)
{
    if (!from || !count) return NULL;
    CGFloat *out = malloc(count * sizeof(CGFloat));
    for (size_t k = 0; out && k < count; ++k) {
        float v;
        memcpy(&v, g2h(from + 4 * (uint32_t)k), 4);
        out[k] = v;
    }
    return out;
}

/* The window server's regions, which programs with views of their own hand back to AppKit from _regionForOpaqueDescendants: */
static void new_region(struct gcall *c, uint32_t rects, uint32_t count, uint32_t out)
{
    typedef CGError (*new_region_fn)(const CGRect *, int, CFTypeRef *);
    static new_region_fn create;
    if (!create) create = (new_region_fn)dlsym(RTLD_DEFAULT, "CGSNewRegionWithRectList");
    CGFloat *values = floats(rects, 4 * (size_t)count);
    CFTypeRef region = NULL;
    CGError err = !create || !out || (count && !values) ? kCGErrorIllegalArgument : create((const CGRect *)values, (int)count, &region);
    free(values);
    if (out) gw32(out, region ? s32_cf_to_guest(region) : 0);
    R32(c, (uint32_t)err);
}

BRIDGE(b_CGSNewRegionWithRect) { new_region(c, A(c, 0), 1, A(c, 1)); }
BRIDGE(b_CGSNewRegionWithRectList) { new_region(c, A(c, 0), A(c, 1), A(c, 2)); }

BRIDGE(b_CGColorSpaceCreateDisplayRGB) { R32(c, created(CGDisplayCopyColorSpace(CGMainDisplayID()))); }

BRIDGE(b_CGContextGetFont)
{
    static CGFontRef (*font)(CGContextRef);
    if (!font) font = (CGFontRef(*)(CGContextRef))dlsym(RTLD_DEFAULT, "CGContextGetFont");
    CGContextRef context = (CGContextRef)obj(c, 0);
    R32(c, font && context ? s32_cf_to_guest(font(context)) : 0);
}

/* The window server's functions get this process's connection, whatever the program passes. */
BRIDGE(b_CGSMainConnectionID) { R32(c, 1); }

static void *server_function(const char *name, int *connection)
{
    int (*main_connection)(void) = (int (*)(void))dlsym(RTLD_DEFAULT, "CGSMainConnectionID");
    if (s32_headless() || !main_connection) return NULL;
    *connection = main_connection();
    return dlsym(RTLD_DEFAULT, name);
}

BRIDGE(b_CGSSetWindowAlpha)
{
    int connection;
    int (*set)(int, uint32_t, float) = (int (*)(int, uint32_t, float))server_function("CGSSetWindowAlpha", &connection);
    R32(c, set ? set(connection, A(c, 1), gf(c->sp + 12)) : 0);
}

/* a mesh of points, each with its place in the window and on the screen */
BRIDGE(b_CGSSetWindowWarp)
{
    int connection;
    int (*warp)(int, uint32_t, int, int, const float *) = (int (*)(int, uint32_t, int, int, const float *))server_function("CGSSetWindowWarp", &connection);
    R32(c, warp ? warp(connection, A(c, 1), (int)A(c, 2), (int)A(c, 3), A(c, 4) ? g2h(A(c, 4)) : NULL) : 0);
}

BRIDGE(b_CUIDraw)
{
    typedef void (*draw_fn)(CFTypeRef, CGRect, CGContextRef, CFDictionaryRef, CFDictionaryRef *);
    static draw_fn draw;
    if (!draw) draw = (draw_fn)dlsym(RTLD_DEFAULT, "CUIDraw");
    CFDictionaryRef result = NULL;
    CFTypeRef renderer = obj(c, 0);
    if (draw && renderer && obj(c, 5)) draw(renderer, rect_arg(c, 1), (CGContextRef)obj(c, 5), obj(c, 6), A(c, 7) ? &result : NULL);
    if (A(c, 7)) gw32(A(c, 7), result ? s32_cf_to_guest(result) : 0);
}

BRIDGE(b_CGGradientCreateWithColorComponents)
{
    CGColorSpaceRef space = (CGColorSpaceRef)obj(c, 0);
    size_t count = A(c, 3), each = space ? CGColorSpaceGetNumberOfComponents(space) + 1 : 0;
    CGFloat *colors = floats(A(c, 1), count * each), *places = floats(A(c, 2), count);
    CGGradientRef gradient = colors ? CGGradientCreateWithColorComponents(space, colors, places, count) : NULL;
    free(colors);
    free(places);
    R32(c, gradient ? s32_cf_to_guest(gradient) : 0);
}

BRIDGE(b_CGColorSpaceCreateICCBased)
{
    CGFloat *range = floats(A(c, 1), 2 * (size_t)A(c, 0));
    CGColorSpaceRef space = CGColorSpaceCreateICCBased(A(c, 0), range, (CGDataProviderRef)obj(c, 2), (CGColorSpaceRef)obj(c, 3));
    free(range);
    R32(c, space ? s32_cf_to_guest(space) : 0);
}

BRIDGE(b_CGColorSpaceCreateLab)
{
    CGFloat white[3], black[3], range[4];
    if (!A(c, 0)) {
        R32(c, 0);
        return;
    }
    R32(c, created(CGColorSpaceCreateLab(floats_in(A(c, 0), 3, white), A(c, 1) ? floats_in(A(c, 1), 3, black) : NULL,
                                         A(c, 2) ? floats_in(A(c, 2), 4, range) : NULL)));
}

static const CFStringRef colored_pattern = CFSTR("kCGColorSpaceColoredPattern");

BRIDGE(b_CGColorSpaceCopyPropertyList)
{
    CGColorSpaceRef space = (CGColorSpaceRef)obj(c, 0);
    CFPropertyListRef list = space ? CGColorSpaceCopyName(space) : NULL;
    if (space && !list && CGColorSpaceGetModel(space) != kCGColorSpaceModelIndexed) list = CGColorSpaceCopyPropertyList(space);
    R32(c, created(list));
}

BRIDGE(b_CGColorSpaceCreateWithPropertyList)
{
    CFPropertyListRef list = obj(c, 0);
    CGColorSpaceRef space = NULL;
    if (list && CFEqual(list, colored_pattern)) space = CGColorSpaceCreatePattern(NULL);
    else if (list && CFGetTypeID(list) == CFStringGetTypeID()) space = CGColorSpaceCreateWithName(list);
    else if (list) space = CGColorSpaceCreateWithPropertyList(list);
    R32(c, created(space));
}

BRIDGE(b_CGColorCreate)
{
    CGColorSpaceRef space = (CGColorSpaceRef)obj(c, 0);
    if (!space || !A(c, 1)) {
        R32(c, 0);
        return;
    }
    size_t n = CGColorSpaceGetNumberOfComponents(space) + 1;
    CGFloat v[MAX_COMPONENTS];
    if (n > MAX_COMPONENTS) n = MAX_COMPONENTS;
    R32(c, created(CGColorCreate(space, floats_in(A(c, 1), n, v))));
}

static size_t pattern_components(CGColorSpaceRef space)
{
    CGColorSpaceRef base = space ? CGColorSpaceGetBaseColorSpace(space) : NULL;
    size_t n = (base ? CGColorSpaceGetNumberOfComponents(base) : 0) + 1;
    return n > MAX_COMPONENTS ? MAX_COMPONENTS : n;
}

BRIDGE(b_CGColorCreateWithPattern)
{
    CGColorSpaceRef space = (CGColorSpaceRef)obj(c, 0);
    CGPatternRef pattern = (CGPatternRef)obj(c, 1);
    if (!space || !pattern || !A(c, 2)) {
        R32(c, 0);
        return;
    }
    CGFloat v[MAX_COMPONENTS];
    R32(c, created(CGColorCreateWithPattern(space, pattern, floats_in(A(c, 2), pattern_components(space), v))));
}

BRIDGE(b_CGContextSetStrokeColor)
{
    CGContextRef g = (CGContextRef)obj(c, 0);
    if (!g || !A(c, 1)) return;
    CGFloat v[MAX_COMPONENTS];
    mapped_floats(A(c, 1), MAX_COMPONENTS, v);
    CGContextSetStrokeColor(g, v);
}

static void set_pattern(struct gcall *c, int stroke)
{
    CGContextRef g = (CGContextRef)obj(c, 0);
    CGPatternRef pattern = (CGPatternRef)obj(c, 1);
    if (!g || !pattern || !A(c, 2)) return;
    CGFloat v[MAX_COMPONENTS];
    mapped_floats(A(c, 2), MAX_COMPONENTS, v);
    if (stroke) CGContextSetStrokePattern(g, pattern, v);
    else CGContextSetFillPattern(g, pattern, v);
}

BRIDGE(b_CGContextSetFillPattern) { set_pattern(c, 0); }
BRIDGE(b_CGContextSetStrokePattern) { set_pattern(c, 1); }

BRIDGE(b_CGGradientCreateWithColors)
{
    CFArrayRef colors = cf_array_of_objects((CFArrayRef)obj(c, 1));
    if (!colors) {
        R32(c, 0);
        return;
    }
    CFIndex n = CFArrayGetCount(colors);
    CGFloat *locations = A(c, 2) && n > 0 ? calloc((size_t)n, sizeof(CGFloat)) : NULL;
    if (locations) floats_in(A(c, 2), (size_t)n, locations);
    R32(c, created(CGGradientCreateWithColors((CGColorSpaceRef)obj(c, 0), colors, locations)));
    free(locations);
    CFRelease(colors);
}

BRIDGE(b_CGImageCreateWithMaskingColors)
{
    CGImageRef image = (CGImageRef)obj(c, 0);
    CGColorSpaceRef space = image ? CGImageGetColorSpace(image) : NULL;
    if (!image || !space || !A(c, 1)) {
        R32(c, 0);
        return;
    }
    size_t n = 2 * CGColorSpaceGetNumberOfComponents(space);
    CGFloat v[MAX_COMPONENTS];
    if (n > MAX_COMPONENTS) n = MAX_COMPONENTS;
    CGImageRef now = s32_image_now(image, 0, SIZE_MAX);
    R32(c, created(CGImageCreateWithMaskingColors(now, floats_in(A(c, 1), n, v))));
    CGImageRelease(now);
}

static int has_alpha(CGBitmapInfo info)
{
    CGImageAlphaInfo alpha = (CGImageAlphaInfo)(info & kCGBitmapAlphaInfoMask);
    return alpha != kCGImageAlphaNone && alpha != kCGImageAlphaNoneSkipFirst && alpha != kCGImageAlphaNoneSkipLast;
}

BRIDGE(b_CGImageGetDecode)
{
    CGImageRef image = (CGImageRef)obj(c, 0);
    const CGFloat *decode = image ? CGImageGetDecode(image) : NULL;
    if (!decode) {
        R32(c, 0);
        return;
    }
    CGColorSpaceRef space = CGImageGetColorSpace(image);
    size_t pairs = CGImageIsMask(image) || !space ? 1 : CGColorSpaceGetNumberOfComponents(space) + has_alpha(CGImageGetBitmapInfo(image));
    float out[2 * MAX_COMPONENTS];
    if (pairs > MAX_COMPONENTS) pairs = MAX_COMPONENTS;
    for (size_t k = 0; k < 2 * pairs; ++k) out[k] = (float)decode[k];
    R32(c, cf_guest_copy(image, CF_COPY_DECODE, out, (uint32_t)(8 * pairs)));
}

struct bitmap_release {
    uint32_t callback;
    uint32_t info;
    uint32_t data;
    int owned;
};

static void bitmap_released(void *info, void *data)
{
    struct bitmap_release *r = info;
    if (r->callback && !r->owned) {
        const uint32_t args[] = {r->info, r->data};
        cpu_call(r->callback, args, 2);
    }
    if (r->owned) gfree(r->data);
    free(r);
}

static uint32_t row_bytes(uint32_t width, uint32_t bpc, CGColorSpaceRef space, CGBitmapInfo info)
{
    uint32_t components = (space ? (uint32_t)CGColorSpaceGetNumberOfComponents(space) : 0) +
                          ((info & kCGBitmapAlphaInfoMask) != kCGImageAlphaNone);
    return ((width * bpc * (components ? components : 1) + 7) / 8 + 15) & ~15u;
}

BRIDGE(b_CGBitmapContextCreateWithData)
{
    uint32_t data = A(c, 0), width = A(c, 1), height = A(c, 2), bpc = A(c, 3), rowbytes = A(c, 4);
    CGColorSpaceRef space = (CGColorSpaceRef)obj(c, 5);
    CGBitmapInfo info = (CGBitmapInfo)A(c, 6);
    struct bitmap_release *r = calloc(1, sizeof(*r));
    r->callback = A(c, 7);
    r->info = A(c, 8);
    if (!data && width && height) {
        if (!rowbytes) rowbytes = row_bytes(width, bpc, space, info);
        data = gcalloc(height, rowbytes);
        r->owned = 1;
    }
    r->data = data;
    CGContextRef context = CGBitmapContextCreateWithData(gp(data), width, height, bpc, rowbytes, space, info,
                                                         bitmap_released, r);
    if (!context) {
        if (r->owned) gfree(data);
        free(r);
        R32(c, 0);
        return;
    }
    R32(c, created(context));
}

struct consumer {
    uint32_t info, put, release;
};

static size_t consumer_put(void *info, const void *buffer, size_t count)
{
    struct consumer *k = info;
    if (!k->put || !count) return 0;
    uint32_t g = gmalloc(count);
    memcpy(g2h(g), buffer, count);
    const uint32_t args[] = {k->info, g, (uint32_t)count};
    uint32_t n = (uint32_t)cpu_call(k->put, args, 3);
    gfree(g);
    return n;
}

static void consumer_release(void *info)
{
    struct consumer *k = info;
    if (k->release) {
        const uint32_t args[] = {k->info};
        cpu_call(k->release, args, 1);
    }
    free(k);
}

BRIDGE(b_CGDataConsumerCreate)
{
    if (!A(c, 1)) {
        R32(c, 0);
        return;
    }
    struct consumer *k = calloc(1, sizeof(*k));
    *k = (struct consumer){A(c, 0), gr32(A(c, 1)), gr32(A(c, 1) + 4)};
    CGDataConsumerCallbacks cb = {consumer_put, consumer_release};
    CGDataConsumerRef consumer = CGDataConsumerCreate(k, &cb);
    if (!consumer) free(k);
    R32(c, created(consumer));
}

struct provider {
    uint32_t info;
    uint32_t callbacks[5];
};

static void provider_release(void *info)
{
    struct provider *p = info;
    if (p->callbacks[4]) {
        const uint32_t args[] = {p->info};
        cpu_call(p->callbacks[4], args, 1);
    }
    free(p);
}

static const void *direct_pointer(void *info)
{
    struct provider *p = info;
    const uint32_t args[] = {p->info};
    uint32_t g = (uint32_t)cpu_call(p->callbacks[1], args, 1);
    return gp(g);
}

static void direct_release_pointer(void *info, const void *pointer)
{
    struct provider *p = info;
    const uint32_t args[] = {p->info, h_in_guest(pointer) ? h2g(pointer) : 0};
    cpu_call(p->callbacks[2], args, 2);
}

static size_t direct_bytes(void *info, void *buffer, off_t position, size_t count)
{
    struct provider *p = info;
    if (!count) return 0;
    uint32_t g = gmalloc(count);
    const uint32_t args[] = {p->info, g, (uint32_t)(uint64_t)position, (uint32_t)((uint64_t)position >> 32), (uint32_t)count};
    uint32_t n = (uint32_t)cpu_call(p->callbacks[3], args, 5);
    if (n > count) n = (uint32_t)count;
    memcpy(buffer, g2h(g), n);
    gfree(g);
    return n;
}

BRIDGE(b_CGDataProviderCreateDirect)
{
    uint32_t cb = A(c, 3);
    if (!cb) {
        R32(c, 0);
        return;
    }
    struct provider *p = calloc(1, sizeof(*p));
    p->info = A(c, 0);
    for (int k = 0; k < 5; ++k) p->callbacks[k] = gr32(cb + 4 * (uint32_t)k);
    CGDataProviderDirectCallbacks host = {0, p->callbacks[1] ? direct_pointer : NULL,
                                          p->callbacks[2] ? direct_release_pointer : NULL,
                                          p->callbacks[3] ? direct_bytes : NULL, provider_release};
    CGDataProviderRef provider = CGDataProviderCreateDirect(p, AQ(c, 1), &host);
    if (!provider) free(p);
    R32(c, created(provider));
}

static size_t sequential_bytes(void *info, void *buffer, size_t count)
{
    struct provider *p = info;
    if (!count || !p->callbacks[1]) return 0;
    uint32_t g = gmalloc(count);
    const uint32_t args[] = {p->info, g, (uint32_t)count};
    uint32_t n = (uint32_t)cpu_call(p->callbacks[1], args, 3);
    if (n > count) n = (uint32_t)count;
    memcpy(buffer, g2h(g), n);
    gfree(g);
    return n;
}

static off_t sequential_skip(void *info, off_t count)
{
    struct provider *p = info;
    if (!p->callbacks[2]) return 0;
    const uint32_t args[] = {p->info, (uint32_t)(uint64_t)count, (uint32_t)((uint64_t)count >> 32)};
    return (off_t)cpu_call(p->callbacks[2], args, 3);
}

static void sequential_rewind(void *info)
{
    struct provider *p = info;
    if (!p->callbacks[3]) return;
    const uint32_t args[] = {p->info};
    cpu_call(p->callbacks[3], args, 1);
}

BRIDGE(b_CGDataProviderCreateSequential)
{
    uint32_t cb = A(c, 1);
    if (!cb) {
        R32(c, 0);
        return;
    }
    struct provider *p = calloc(1, sizeof(*p));
    p->info = A(c, 0);
    for (int k = 0; k < 5; ++k) p->callbacks[k] = gr32(cb + 4 * (uint32_t)k);
    CGDataProviderSequentialCallbacks host = {0, sequential_bytes, sequential_skip, sequential_rewind, provider_release};
    CGDataProviderRef provider = CGDataProviderCreateSequential(p, &host);
    if (!provider) free(p);
    R32(c, created(provider));
}

struct function {
    uint32_t info, evaluate, release;
    size_t in, out;
};

static void function_evaluate(void *info, const CGFloat *in, CGFloat *out)
{
    struct function *f = info;
    uint32_t g = gcalloc(f->in + f->out + 1, 4);
    for (size_t k = 0; k < f->in; ++k) pf(g + 4 * (uint32_t)k, in[k]);
    uint32_t o = g + 4 * (uint32_t)f->in;
    for (size_t k = 0; k < f->out; ++k) pf(o + 4 * (uint32_t)k, out[k]);
    const uint32_t args[] = {f->info, g, o};
    cpu_call(f->evaluate, args, 3);
    for (size_t k = 0; k < f->out; ++k) out[k] = gf(o + 4 * (uint32_t)k);
    gfree(g);
}

static void function_release(void *info)
{
    struct function *f = info;
    if (f->release) {
        const uint32_t args[] = {f->info};
        cpu_call(f->release, args, 1);
    }
    free(f);
}

BRIDGE(b_CGFunctionCreate)
{
    size_t din = A(c, 1), dout = A(c, 3);
    uint32_t cb = A(c, 5);
    if (!cb || din > MAX_COMPONENTS || dout > MAX_COMPONENTS) {
        R32(c, 0);
        return;
    }
    struct function *f = calloc(1, sizeof(*f));
    *f = (struct function){A(c, 0), gr32(cb + 4), gr32(cb + 8), din, dout};
    CGFloat domain[2 * MAX_COMPONENTS], range[2 * MAX_COMPONENTS];
    CGFunctionCallbacks host = {0, f->evaluate ? function_evaluate : NULL, function_release};
    CGFunctionRef fn = CGFunctionCreate(f, din, floats_in(A(c, 2), 2 * din, domain), dout, floats_in(A(c, 4), 2 * dout, range),
                                        &host);
    if (!fn) free(f);
    R32(c, created(fn));
}

struct pattern {
    uint32_t info, draw, release;
};

static void pattern_draw(void *info, CGContextRef context)
{
    struct pattern *p = info;
    const uint32_t args[] = {p->info, s32_cf_to_guest(context)};
    cpu_call(p->draw, args, 2);
}

static void pattern_release(void *info)
{
    struct pattern *p = info;
    if (p->release) {
        const uint32_t args[] = {p->info};
        cpu_call(p->release, args, 1);
    }
    free(p);
}

BRIDGE(b_CGPatternCreate)
{
    uint32_t cb = A(c, 15);
    if (!cb) {
        R32(c, 0);
        return;
    }
    struct pattern *p = calloc(1, sizeof(*p));
    *p = (struct pattern){A(c, 0), gr32(cb + 4), gr32(cb + 8)};
    CGAffineTransform m = CGAffineTransformMake(AF(c, 5), AF(c, 6), AF(c, 7), AF(c, 8), AF(c, 9), AF(c, 10));
    CGPatternCallbacks host = {0, p->draw ? pattern_draw : NULL, pattern_release};
    CGPatternRef pattern = CGPatternCreate(p, rect_arg(c, 1), m, AF(c, 11), AF(c, 12), (CGPatternTiling)A(c, 13),
                                           (bool)(A(c, 14) & 0xff), &host);
    if (!pattern) free(p);
    R32(c, created(pattern));
}

struct converter {
    uint32_t info;
    uint32_t callbacks[8];
};

static void ps_call(struct converter *k, int index, const uint32_t *extra, unsigned n)
{
    if (!k->callbacks[index]) return;
    uint32_t args[4] = {k->info};
    for (unsigned i = 0; i < n; ++i) args[1 + i] = extra[i];
    cpu_call(k->callbacks[index], args, 1 + n);
}

static void ps_begin_document(void *info) { ps_call(info, 1, NULL, 0); }
static void ps_end_document(void *info, bool success)
{
    const uint32_t a[] = {success};
    ps_call(info, 2, a, 1);
}
static void ps_begin_page(void *info, size_t page, CFDictionaryRef pageInfo)
{
    const uint32_t a[] = {(uint32_t)page, s32_cf_to_guest(pageInfo)};
    ps_call(info, 3, a, 2);
}
static void ps_end_page(void *info, size_t page, CFDictionaryRef pageInfo)
{
    const uint32_t a[] = {(uint32_t)page, s32_cf_to_guest(pageInfo)};
    ps_call(info, 4, a, 2);
}
static void ps_progress(void *info) { ps_call(info, 5, NULL, 0); }
static void ps_message(void *info, CFStringRef message)
{
    const uint32_t a[] = {s32_cf_to_guest(message)};
    ps_call(info, 6, a, 1);
}
static void ps_release(void *info)
{
    ps_call(info, 7, NULL, 0);
    free(info);
}

BRIDGE(b_CGPSConverterCreate)
{
    uint32_t cb = A(c, 1);
    struct converter *k = calloc(1, sizeof(*k));
    k->info = A(c, 0);
    if (cb)
        for (int i = 0; i < 8; ++i) k->callbacks[i] = gr32(cb + 4 * (uint32_t)i);
    CGPSConverterCallbacks host = {0, ps_begin_document, ps_end_document, ps_begin_page, ps_end_page, ps_progress, ps_message,
                                   ps_release};
    CGPSConverterRef converter = CGPSConverterCreate(k, &host, (CFDictionaryRef)obj(c, 2));
    if (!converter) free(k);
    R32(c, created(converter));
}

struct applier {
    uint32_t info, function;
};

static void path_applier(void *info, const CGPathElement *element)
{
    struct applier *a = info;
    int points = 0;
    switch (element->type) {
    case kCGPathElementMoveToPoint:
    case kCGPathElementAddLineToPoint: points = 1; break;
    case kCGPathElementAddQuadCurveToPoint: points = 2; break;
    case kCGPathElementAddCurveToPoint: points = 3; break;
    default: points = 0; break;
    }
    uint32_t g = gcalloc(1, 8 + 8 * (size_t)points);
    gw32(g, (uint32_t)element->type);
    gw32(g + 4, points ? g + 8 : 0);
    for (int k = 0; k < points; ++k) {
        pf(g + 8 + 8 * (uint32_t)k, element->points[k].x);
        pf(g + 12 + 8 * (uint32_t)k, element->points[k].y);
    }
    const uint32_t args[] = {a->info, g};
    cpu_call(a->function, args, 2);
    gfree(g);
}

BRIDGE(b_CGPathApply)
{
    CGPathRef path = (CGPathRef)obj(c, 0);
    if (!path || !A(c, 2)) return;
    struct applier a = {A(c, 1), A(c, 2)};
    CGPathApply(path, &a, path_applier);
}

BRIDGE(b_CGPathApplyWithBlock)
{
    CGPathRef path = (CGPathRef)obj(c, 0);
    if (!path || !A(c, 1)) return;
    struct applier a = {A(c, 1), gr32(A(c, 1) + 12)};
    CGPathApply(path, &a, path_applier);
}

static void host_psn(uint32_t g, ProcessSerialNumber *out)
{
    out->highLongOfPSN = gr32(g);
    out->lowLongOfPSN = gr32(g + 4);
    if (out->highLongOfPSN == 0 && out->lowLongOfPSN == kCurrentProcess) GetCurrentProcess(out);
}

void s32_headless_post(CGEventRef event);

BRIDGE(b_CGEventPostToPSN)
{
    CGEventRef event = (CGEventRef)obj(c, 1);
    if (!A(c, 0) || !event) return;
    ProcessSerialNumber psn;
    host_psn(A(c, 0), &psn);
    if (s32_headless()) {
        const ProcessSerialNumber here = {0, kCurrentProcess};
        Boolean same = false;
        if (SameProcess(&psn, &here, &same) == noErr && same) s32_headless_post(event);
        return;
    }
    CGEventPostToPSN(&psn, event);
}

struct tap {
    uint32_t callback, info;
};

static CGEventRef tap_callback(CGEventTapProxy proxy, CGEventType type, CGEventRef event, void *info)
{
    struct tap *t = info;
    const uint32_t args[] = {handle_for_opaque(proxy), (uint32_t)type, s32_cf_to_guest(event), t->info};
    return (CGEventRef)s32_cf_from_guest((uint32_t)cpu_call(t->callback, args, 4));
}

BRIDGE(b_CGEventTapCreateForPSN)
{
    if (!A(c, 0) || !A(c, 5) || s32_headless()) {
        R32(c, 0);
        return;
    }
    ProcessSerialNumber psn;
    host_psn(A(c, 0), &psn);
    struct tap *t = calloc(1, sizeof(*t));
    *t = (struct tap){A(c, 5), A(c, 6)};
    CGEventMask mask = (CGEventMask)AQ(c, 3);
    CFMachPortRef port = CGEventTapCreateForPSN(&psn, (CGEventTapPlacement)A(c, 1), (CGEventTapOptions)A(c, 2), mask,
                                                tap_callback, t);
    if (!port) free(t);
    R32(c, created(port));
}

static void quiet_tap(CFMachPortRef port, void *message, CFIndex size, void *info)
{
    (void)port, (void)message, (void)size, (void)info;
}

/* Before macOS 10.14 a program got its tap for everything but the keyboard without asking, and some count on that: VLC ends without
   one for the media keys. Where macOS gives none now, the program gets one that stays quiet. */
BRIDGE(b_CGEventTapCreate)
{
    const CGEventMask mask = (CGEventMask)AQ(c, 3), keyboard = CGEventMaskBit(kCGEventKeyDown) | CGEventMaskBit(kCGEventKeyUp);
    CFMachPortRef port = NULL;
    if (A(c, 5) && !s32_headless()) {
        struct tap *t = calloc(1, sizeof(*t));
        *t = (struct tap){A(c, 5), A(c, 6)};
        port = CGEventTapCreate((CGEventTapLocation)A(c, 0), (CGEventTapPlacement)A(c, 1), (CGEventTapOptions)A(c, 2), mask, tap_callback, t);
        if (!port) free(t);
    }
    if (!port && A(c, 5) && (mask & ~keyboard)) port = CFMachPortCreate(NULL, quiet_tap, NULL, NULL);
    R32(c, created(port));
}

BRIDGE(b_CGGetEventTapList)
{
    uint32_t max = A(c, 0), list = A(c, 1);
    uint32_t count = 0;
    CGEventTapInformation *taps = max && list ? calloc(max, sizeof(*taps)) : NULL;
    CGError e = CGGetEventTapList(taps ? max : 0, taps, &count);
    for (uint32_t k = 0; taps && e == kCGErrorSuccess && k < count && k < max; ++k) {
        uint32_t g = list + 44 * k;
        const CGEventTapInformation *t = &taps[k];
        gw32(g, t->eventTapID);
        gw32(g + 4, t->tapPoint);
        gw32(g + 8, t->options);
        gw64(g + 12, t->eventsOfInterest);
        gw32(g + 20, (uint32_t)t->tappingProcess);
        gw32(g + 24, (uint32_t)t->processBeingTapped);
        gw32(g + 28, t->enabled ? 1 : 0);
        pf(g + 32, t->minUsecLatency);
        pf(g + 36, t->avgUsecLatency);
        pf(g + 40, t->maxUsecLatency);
    }
    free(taps);
    if (A(c, 2)) gw32(A(c, 2), count);
    R32(c, (uint32_t)e);
}

struct pdf_copy {
    const void *host;
    uint32_t guest;
    uint32_t size;
    struct pdf_copy *next;
};

static struct pdf_copy *pdf_copies[256];
static pthread_mutex_t pdf_lock = PTHREAD_MUTEX_INITIALIZER;

static uint32_t pdf_guest_copy(const void *host, const void *bytes, uint32_t size)
{
    if (!host) return 0;
    unsigned slot = (unsigned)(((uintptr_t)host >> 4) & 255);
    pthread_mutex_lock(&pdf_lock);
    struct pdf_copy *k = pdf_copies[slot];
    while (k && k->host != host) k = k->next;
    if (k && (k->size != size || memcmp(g2h(k->guest), bytes, size))) {
        gfree(k->guest);
        k->guest = 0;
    }
    if (!k) {
        k = calloc(1, sizeof(*k));
        k->host = host;
        k->next = pdf_copies[slot];
        pdf_copies[slot] = k;
    }
    if (!k->guest) {
        k->guest = gmalloc(size ? size : 1);
        memcpy(g2h(k->guest), bytes, size);
        k->size = size;
    }
    uint32_t g = k->guest;
    pthread_mutex_unlock(&pdf_lock);
    return g;
}

static uint32_t pdf_name(const char *name)
{
    return name ? pdf_guest_copy(name, name, (uint32_t)strlen(name) + 1) : 0;
}

BRIDGE(b_CGPDFArrayGetName)
{
    CGPDFArrayRef array = opaque(A(c, 0));
    const char *name = NULL;
    bool ok = array && CGPDFArrayGetName(array, A(c, 1), &name);
    if (ok && A(c, 2)) gw32(A(c, 2), pdf_name(name));
    R32(c, ok);
}

BRIDGE(b_CGPDFDictionaryGetName)
{
    CGPDFDictionaryRef dict = opaque(A(c, 0));
    const char *name = NULL;
    bool ok = dict && A(c, 1) && CGPDFDictionaryGetName(dict, AS(c, 1), &name);
    if (ok && A(c, 2)) gw32(A(c, 2), pdf_name(name));
    R32(c, ok);
}

BRIDGE(b_CGPDFScannerPopName)
{
    CGPDFScannerRef scanner = opaque(A(c, 0));
    const char *name = NULL;
    bool ok = scanner && CGPDFScannerPopName(scanner, &name);
    if (ok && A(c, 1)) gw32(A(c, 1), pdf_name(name));
    R32(c, ok);
}

BRIDGE(b_CGPDFStringGetBytePtr)
{
    CGPDFStringRef s = opaque(A(c, 0));
    const unsigned char *bytes = s ? CGPDFStringGetBytePtr(s) : NULL;
    R32(c, bytes ? pdf_guest_copy(s, bytes, (uint32_t)CGPDFStringGetLength(s)) : 0);
}

BRIDGE(b_CGPDFObjectGetValue)
{
    CGPDFObjectRef object = opaque(A(c, 0));
    CGPDFObjectType type = (CGPDFObjectType)A(c, 1);
    uint32_t out = A(c, 2);
    if (!object) {
        R32(c, 0);
        return;
    }
    bool ok = false;
    switch (type) {
    case kCGPDFObjectTypeNull:
        ok = CGPDFObjectGetValue(object, type, NULL);
        break;
    case kCGPDFObjectTypeBoolean: {
        CGPDFBoolean v = 0;
        ok = CGPDFObjectGetValue(object, type, &v);
        if (ok && out) gw8(out, v);
        break;
    }
    case kCGPDFObjectTypeInteger: {
        CGPDFInteger v = 0;
        ok = CGPDFObjectGetValue(object, type, &v);
        if (ok && out) gw32(out, (uint32_t)(int32_t)v);
        break;
    }
    case kCGPDFObjectTypeReal: {
        CGPDFReal v = 0;
        ok = CGPDFObjectGetValue(object, type, &v);
        if (ok && out) pf(out, v);
        break;
    }
    case kCGPDFObjectTypeName: {
        const char *v = NULL;
        ok = CGPDFObjectGetValue(object, type, &v);
        if (ok && out) gw32(out, pdf_name(v));
        break;
    }
    case kCGPDFObjectTypeString:
    case kCGPDFObjectTypeArray:
    case kCGPDFObjectTypeDictionary:
    case kCGPDFObjectTypeStream: {
        void *v = NULL;
        ok = CGPDFObjectGetValue(object, type, &v);
        if (ok && out) gw32(out, handle_for_opaque(v));
        break;
    }
    default:
        ok = false;
    }
    R32(c, ok);
}

struct refresh {
    uint32_t callback, info;
    int move;
    struct refresh *next;
};

static struct refresh *refreshes;
static pthread_mutex_t refresh_lock = PTHREAD_MUTEX_INITIALIZER;

static uint32_t guest_rects(const CGRect *rects, uint32_t count)
{
    uint32_t g = gcalloc(count ? count : 1, 16);
    for (uint32_t k = 0; k < count; ++k) {
        double x0, y0, x1, y1;
        s32_display_to_guest(rects[k].origin.x, rects[k].origin.y, &x0, &y0);
        s32_display_to_guest(rects[k].origin.x + rects[k].size.width, rects[k].origin.y + rects[k].size.height, &x1, &y1);
        pf(g + 16 * k, x0);
        pf(g + 16 * k + 4, y0);
        pf(g + 16 * k + 8, x1 - x0);
        pf(g + 16 * k + 12, y1 - y0);
    }
    return g;
}

static void refresh_callback(uint32_t count, const CGRect *rects, void *info)
{
    struct refresh *r = info;
    uint32_t g = guest_rects(rects, count);
    const uint32_t args[] = {count, g, r->info};
    cpu_call(r->callback, args, 3);
    gfree(g);
}

static void move_callback(CGScreenUpdateMoveDelta delta, size_t count, const CGRect *rects, void *info)
{
    struct refresh *r = info;
    uint32_t g = guest_rects(rects, (uint32_t)count);
    const uint32_t args[] = {(uint32_t)delta.dX, (uint32_t)delta.dY, (uint32_t)count, g, r->info};
    cpu_call(r->callback, args, 5);
    gfree(g);
}

static struct refresh *refresh_find(uint32_t callback, uint32_t info, int move, int unlink)
{
    pthread_mutex_lock(&refresh_lock);
    struct refresh **link = &refreshes;
    while (*link && !((*link)->callback == callback && (*link)->info == info && (*link)->move == move)) link = &(*link)->next;
    struct refresh *r = *link;
    if (r && unlink) *link = r->next;
    pthread_mutex_unlock(&refresh_lock);
    return r;
}

static void register_refresh(struct gcall *c, int move)
{
    if (!A(c, 0)) {
        R32(c, kCGErrorIllegalArgument);
        return;
    }
    if (refresh_find(A(c, 0), A(c, 1), move, 0)) {
        R32(c, kCGErrorSuccess);
        return;
    }
    struct refresh *r = calloc(1, sizeof(*r));
    *r = (struct refresh){A(c, 0), A(c, 1), move, NULL};
    CGError e = kCGErrorSuccess;
    if (!s32_headless())
        e = move ? CGScreenRegisterMoveCallback(move_callback, r) : CGRegisterScreenRefreshCallback(refresh_callback, r);
    if (e != kCGErrorSuccess) {
        free(r);
        R32(c, (uint32_t)e);
        return;
    }
    pthread_mutex_lock(&refresh_lock);
    r->next = refreshes;
    refreshes = r;
    pthread_mutex_unlock(&refresh_lock);
    R32(c, kCGErrorSuccess);
}

static void unregister_refresh(struct gcall *c, int move)
{
    struct refresh *r = refresh_find(A(c, 0), A(c, 1), move, 1);
    if (!r) return;
    if (!s32_headless()) {
        if (move) CGScreenUnregisterMoveCallback(move_callback, r);
        else CGUnregisterScreenRefreshCallback(refresh_callback, r);
    }
    free(r);
}

BRIDGE(b_CGRegisterScreenRefreshCallback)
{
    register_refresh(c, 0);
}

BRIDGE(b_CGUnregisterScreenRefreshCallback) { unregister_refresh(c, 0); }

BRIDGE(b_CGScreenRegisterMoveCallback)
{
    register_refresh(c, 1);
}

BRIDGE(b_CGScreenUnregisterMoveCallback) { unregister_refresh(c, 1); }

BRIDGE(b_CGWaitForScreenRefreshRects)
{
    CGRect *rects = NULL;
    uint32_t count = 0;
    CGError e = kCGErrorSuccess;
    if (!s32_headless()) e = CGWaitForScreenRefreshRects(&rects, &count);
    if (A(c, 0)) gw32(A(c, 0), e == kCGErrorSuccess ? guest_rects(rects, count) : 0);
    if (A(c, 1)) gw32(A(c, 1), count);
    if (rects) CGReleaseScreenRefreshRects(rects);
    R32(c, (uint32_t)e);
}

BRIDGE(b_CGWaitForScreenUpdateRects)
{
    CGRect *rects = NULL;
    size_t count = 0;
    CGScreenUpdateOperation current = (CGScreenUpdateOperation)A(c, 0);
    CGScreenUpdateMoveDelta delta = {0, 0};
    CGError e = kCGErrorSuccess;
    if (!s32_headless()) e = CGWaitForScreenUpdateRects((CGScreenUpdateOperation)A(c, 0), &current, &rects, &count, &delta);
    else current = kCGScreenUpdateOperationRefresh;
    if (A(c, 1)) gw32(A(c, 1), current);
    if (A(c, 2)) gw32(A(c, 2), e == kCGErrorSuccess ? guest_rects(rects, (uint32_t)count) : 0);
    if (A(c, 3)) gw32(A(c, 3), (uint32_t)count);
    if (A(c, 4)) {
        gw32(A(c, 4), (uint32_t)delta.dX);
        gw32(A(c, 4) + 4, (uint32_t)delta.dY);
    }
    if (rects) CGReleaseScreenRefreshRects(rects);
    R32(c, (uint32_t)e);
}

BRIDGE(b_CGReleaseScreenRefreshRects)
{
    if (A(c, 0)) gfree(A(c, 0));
}

struct config {
    uint32_t magic;
    int has_mode, stereo;
    uint32_t width, height, depth;
};

enum { CONFIG_MAGIC = 0x53334443u };

static struct config *config_of(uint32_t handle)
{
    struct config *k = opaque(handle);
    return k && k->magic == CONFIG_MAGIC ? k : NULL;
}

BRIDGE(b_CGBeginDisplayConfiguration)
{
    if (!A(c, 0)) {
        R32(c, kCGErrorIllegalArgument);
        return;
    }
    struct config *k = calloc(1, sizeof(*k));
    k->magic = CONFIG_MAGIC;
    gw32(A(c, 0), handle_for_opaque(k));
    R32(c, kCGErrorSuccess);
}

static void config_free(uint32_t handle, struct config *k)
{
    k->magic = 0;
    handle_drop(handle);
    free(k);
}

BRIDGE(b_CGCancelDisplayConfiguration)
{
    struct config *k = config_of(A(c, 0));
    if (!k) {
        R32(c, kCGErrorIllegalArgument);
        return;
    }
    config_free(A(c, 0), k);
    R32(c, kCGErrorSuccess);
}

static int dictionary_int(CFDictionaryRef dict, CFStringRef key, int32_t *out)
{
    CFNumberRef n = CFDictionaryGetValue(dict, key);
    return n && CFGetTypeID(n) == CFNumberGetTypeID() && CFNumberGetValue(n, kCFNumberSInt32Type, out);
}

static int valid_size(uint32_t width, uint32_t height)
{
    return width >= 160 && height >= 120 && width <= 8192 && height <= 8192;
}

static CGError stage_mode(struct config *k, uint32_t width, uint32_t height, uint32_t depth)
{
    if (!valid_size(width, height)) return kCGErrorIllegalArgument;
    k->has_mode = 1;
    k->width = width;
    k->height = height;
    k->depth = depth == 16 ? 16 : 32;
    return kCGErrorSuccess;
}

BRIDGE(b_CGConfigureDisplayMode)
{
    struct config *k = config_of(A(c, 0));
    CFDictionaryRef dict = (CFDictionaryRef)obj(c, 2);
    int32_t w = 0, h = 0, depth = 32;
    if (!k || !s32_is_display(A(c, 1)) || !dict || CFGetTypeID(dict) != CFDictionaryGetTypeID() ||
        !dictionary_int(dict, CFSTR("Width"), &w) || !dictionary_int(dict, CFSTR("Height"), &h)) {
        R32(c, kCGErrorIllegalArgument);
        return;
    }
    dictionary_int(dict, CFSTR("BitsPerPixel"), &depth);
    R32(c, (uint32_t)stage_mode(k, (uint32_t)w, (uint32_t)h, (uint32_t)depth));
}

/* A CGDisplayMode cannot be made. A size the display has no mode for is listed as the dictionary the older functions give. */
static CFDictionaryRef listed_mode(CFTypeRef mode)
{
    return mode && CFGetTypeID(mode) == CFDictionaryGetTypeID() ? (CFDictionaryRef)mode : NULL;
}

static int is_mode(CFTypeRef mode)
{
    return mode && (listed_mode(mode) || CFGetTypeID(mode) == CGDisplayModeGetTypeID());
}

static uint32_t listed_int(CFTypeRef mode, CFStringRef key)
{
    int32_t v = 0;
    return dictionary_int(listed_mode(mode), key, &v) ? (uint32_t)v : 0;
}

static uint32_t mode_depth(CGDisplayModeRef mode)
{
    if (listed_mode(mode)) return listed_int(mode, CFSTR("BitsPerPixel"));
    CFStringRef encoding = CGDisplayModeCopyPixelEncoding(mode);
    uint32_t depth = 32;
    if (encoding) {
        if (CFStringCompare(encoding, CFSTR(IO16BitDirectPixels), 0) == kCFCompareEqualTo) depth = 16;
        CFRelease(encoding);
    }
    return depth;
}

static void mode_size(CGDisplayModeRef mode, uint32_t size[2]);

static CGError stage_display_mode(struct config *k, CFTypeRef mode)
{
    if (!is_mode(mode)) return kCGErrorFailure;
    CGDisplayModeRef m = (CGDisplayModeRef)mode;
    uint32_t size[2];
    mode_size(m, size);
    return stage_mode(k, size[0], size[1], mode_depth(m));
}

BRIDGE(b_CGConfigureDisplayWithDisplayMode)
{
    struct config *k = config_of(A(c, 0));
    if (!k || !s32_is_display(A(c, 1))) {
        R32(c, kCGErrorIllegalArgument);
        return;
    }
    R32(c, (uint32_t)stage_display_mode(k, obj(c, 2)));
}

BRIDGE(b_CGConfigureDisplayOrigin)
{
    struct config *k = config_of(A(c, 0));
    R32(c, k && s32_is_display(A(c, 1)) ? kCGErrorSuccess : kCGErrorIllegalArgument);
}

BRIDGE(b_CGConfigureDisplayMirrorOfDisplay)
{
    struct config *k = config_of(A(c, 0));
    int known = k && s32_is_display(A(c, 1)) && s32_is_display(A(c, 2));
    R32(c, !known ? kCGErrorIllegalArgument : A(c, 2) == kCGNullDirectDisplay ? kCGErrorSuccess : kCGErrorRangeCheck);
}

BRIDGE(b_CGConfigureDisplayFadeEffect)
{
    R32(c, config_of(A(c, 0)) ? kCGErrorSuccess : kCGErrorIllegalArgument);
}

BRIDGE(b_CGConfigureDisplayStereoOperation)
{
    struct config *k = config_of(A(c, 0));
    if (!k || !s32_is_display(A(c, 1))) {
        R32(c, kCGErrorIllegalArgument);
        return;
    }
    k->stereo = (A(c, 2) & 0xff) != 0;
    R32(c, kCGErrorSuccess);
}

BRIDGE(b_CGCompleteDisplayConfiguration)
{
    struct config *k = config_of(A(c, 0));
    if (!k) {
        R32(c, kCGErrorIllegalArgument);
        return;
    }
    enum { NO_STEREO = 10010 };
    int stereo = k->stereo;
    if (k->has_mode && !stereo) s32_display_switch(k->width, k->height, k->depth);
    config_free(A(c, 0), k);
    R32(c, stereo ? NO_STEREO : kCGErrorSuccess);
}

BRIDGE(b_CGRestorePermanentDisplayConfiguration)
{
    uint32_t w, h;
    s32_display_desktop(&w, &h);
    s32_display_switch(w, h, 32);
}

static int is_desktop_mode(CGDisplayModeRef mode)
{
    CGRect real = CGDisplayBounds(CGMainDisplayID());
    return !listed_mode(mode) && CGDisplayModeGetWidth(mode) == (size_t)real.size.width && CGDisplayModeGetHeight(mode) == (size_t)real.size.height;
}

/* The mode of the screen itself has the size the program's display has, and the modes of its shape have the place beside the camera too. */
static void mode_size(CGDisplayModeRef mode, uint32_t size[2])
{
    if (listed_mode(mode)) {
        size[0] = listed_int(mode, CFSTR("Width"));
        size[1] = listed_int(mode, CFSTR("Height"));
        return;
    }
    size[0] = (uint32_t)CGDisplayModeGetWidth(mode);
    size[1] = (uint32_t)CGDisplayModeGetHeight(mode);
    if ((!s32_headless() || !getenv("S32_HEADLESS_SCREEN")) && !s32_display_strip() && !s32_display_retina()) return;
    uint32_t desktop[2], told[2];
    s32_display_native(&desktop[0], &desktop[1]);
    s32_display_desktop(&told[0], &told[1]);
    CGRect real = CGDisplayBounds(CGMainDisplayID());
    if (is_desktop_mode(mode)) memcpy(size, told, sizeof(told));
    else if (s32_display_strip() && fabs(size[0] * real.size.height - size[1] * real.size.width) <= real.size.width)
        size[1] = (uint32_t)lround(size[1] * desktop[1] / real.size.height);
}

BRIDGE(b_CGDisplayModeGetWidth)
{
    uint32_t size[2] = {0, 0};
    CFTypeRef mode = obj(c, 0);
    if (is_mode(mode)) mode_size((CGDisplayModeRef)mode, size);
    R32(c, size[0]);
}

BRIDGE(b_CGDisplayModeGetHeight)
{
    uint32_t size[2] = {0, 0};
    CFTypeRef mode = obj(c, 0);
    if (is_mode(mode)) mode_size((CGDisplayModeRef)mode, size);
    R32(c, size[1]);
}

BRIDGE(b_CGDisplayModeGetPixelWidth)
{
    CFTypeRef mode = obj(c, 0);
    if (s32_display_retina()) b_CGDisplayModeGetWidth(c);
    else R32(c, listed_mode(mode) ? listed_int(mode, CFSTR("Width")) : is_mode(mode) ? (uint32_t)CGDisplayModeGetPixelWidth((CGDisplayModeRef)mode) : 0);
}

BRIDGE(b_CGDisplayModeGetPixelHeight)
{
    CFTypeRef mode = obj(c, 0);
    if (s32_display_retina()) {
        b_CGDisplayModeGetHeight(c);
        return;
    }
    uint32_t pixels = listed_mode(mode) ? listed_int(mode, CFSTR("Height")) : is_mode(mode) ? (uint32_t)CGDisplayModeGetPixelHeight((CGDisplayModeRef)mode) : 0;
    if (pixels && s32_display_strip() && !listed_mode(mode)) {
        uint32_t size[2];
        mode_size((CGDisplayModeRef)mode, size);
        pixels = (uint32_t)((uint64_t)pixels * size[1] / CGDisplayModeGetHeight((CGDisplayModeRef)mode));
    }
    R32(c, pixels);
}

BRIDGE(b_CGDisplayModeRetain)
{
    CFTypeRef mode = obj(c, 0);
    if (is_mode(mode)) CFRetain(mode);
    R32(c, A(c, 0));
}

BRIDGE(b_CGDisplayModeRelease)
{
    CFTypeRef mode = obj(c, 0);
    if (is_mode(mode)) CFRelease(mode);
}

BRIDGE(b_CGDisplayModeGetRefreshRate)
{
    CFTypeRef mode = obj(c, 0);
    RD(c, listed_mode(mode) ? listed_int(mode, CFSTR("RefreshRate")) : is_mode(mode) ? CGDisplayModeGetRefreshRate((CGDisplayModeRef)mode) : 0);
}

BRIDGE(b_CGDisplayModeCopyPixelEncoding)
{
    CFTypeRef mode = obj(c, 0);
    CFStringRef encoding = NULL;
    if (listed_mode(mode)) encoding = CFRetain(mode_depth((CGDisplayModeRef)mode) == 16 ? CFSTR(IO16BitDirectPixels) : CFSTR(IO32BitDirectPixels));
    else if (is_mode(mode)) encoding = CGDisplayModeCopyPixelEncoding((CGDisplayModeRef)mode);
    R32(c, encoding ? created(encoding) : 0);
}

BRIDGE(b_CGDisplayModeGetIOFlags)
{
    CFTypeRef mode = obj(c, 0);
    R32(c, listed_mode(mode) ? listed_int(mode, CFSTR("IOFlags")) : is_mode(mode) ? CGDisplayModeGetIOFlags((CGDisplayModeRef)mode) : 0);
}

BRIDGE(b_CGDisplayModeGetIODisplayModeID)
{
    CFTypeRef mode = obj(c, 0);
    R32(c, listed_mode(mode) ? 0x53330000u + listed_int(mode, CFSTR("IODisplayModeID"))
           : is_mode(mode)   ? (uint32_t)CGDisplayModeGetIODisplayModeID((CGDisplayModeRef)mode)
                             : 0);
}

BRIDGE(b_CGDisplayModeIsUsableForDesktopGUI)
{
    CFTypeRef mode = obj(c, 0);
    R32(c, is_mode(mode) && (listed_mode(mode) || CGDisplayModeIsUsableForDesktopGUI((CGDisplayModeRef)mode)));
}

static int same_mode(CGDisplayModeRef a, CGDisplayModeRef b)
{
    return CGDisplayModeGetWidth(a) == CGDisplayModeGetWidth(b) &&
           CGDisplayModeGetHeight(a) == CGDisplayModeGetHeight(b) &&
           CGDisplayModeGetRefreshRate(a) == CGDisplayModeGetRefreshRate(b);
}

/* The emulated display (CGDisplayBounds, the current mode, CGDisplayAvailableModes) is measured in points, as the
   desktop is. On a Retina display the list macOS gives by default holds no mode in points: on Apple silicon MacBooks it
   is a few modes in pixels, every one larger than the desktop. A program that keeps only the modes that fit the desktop
   (BioShock Infinite does) is left with none, so the list also takes in the modes in points, one per size. The display's
   pixels are always in it: a program written for Retina displays switches to the largest mode there is, and then takes
   a point for a pixel. */
static CFArrayRef copy_modes(CGDirectDisplayID display, CFTypeRef asked)
{
    CFMutableDictionaryRef options =
        asked && CFGetTypeID(asked) == CFDictionaryGetTypeID()
            ? CFDictionaryCreateMutableCopy(NULL, 0, (CFDictionaryRef)asked)
            : CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(options, kCGDisplayShowDuplicateLowResolutionModes, kCFBooleanTrue);
    CFArrayRef all = CGDisplayCopyAllDisplayModes(display, options);
    CFRelease(options);
    if (!all) return NULL;
    CFMutableArrayRef modes = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    for (CFIndex k = 0; k < CFArrayGetCount(all); ++k) {
        CGDisplayModeRef mode = (CGDisplayModeRef)CFArrayGetValueAtIndex(all, k);
        int seen = 0;
        for (CFIndex j = 0; j < CFArrayGetCount(modes) && !seen; ++j)
            seen = same_mode(mode, (CGDisplayModeRef)CFArrayGetValueAtIndex(modes, j));
        if (!seen && s32_display_retina() && !is_desktop_mode(mode)) {
            uint32_t size[2], most[2];
            mode_size(mode, size);
            s32_display_desktop(&most[0], &most[1]);
            seen = size[0] > most[0] || size[1] > most[1] || !memcmp(size, most, sizeof(size));
        }
        if (!seen) CFArrayAppendValue(modes, mode);
    }
    CFRelease(all);
    uint32_t sizes[64][2], desktop[2], pixels[2], whole[2];
    s32_display_desktop(&desktop[0], &desktop[1]);
    s32_display_pixels(&pixels[0], &pixels[1]);
    s32_display_saved_whole(whole);
    int n = s32_is_display(display) ? s32_display_sizes(sizes, 64) : 0;
    for (int k = 0; k < n; ++k) {
        int seen = (sizes[k][0] > desktop[0] || sizes[k][1] > desktop[1]) && memcmp(sizes[k], pixels, sizeof(pixels)) && memcmp(sizes[k], whole, sizeof(whole));
        for (CFIndex j = 0; j < CFArrayGetCount(modes) && !seen; ++j) {
            uint32_t size[2];
            mode_size((CGDisplayModeRef)CFArrayGetValueAtIndex(modes, j), size);
            seen = size[0] == sizes[k][0] && size[1] == sizes[k][1];
        }
        if (!seen) CFArrayAppendValue(modes, s32_display_mode_dictionary(sizes[k][0], sizes[k][1], 32));
    }
    return modes;
}

BRIDGE(b_CGDisplayCopyAllDisplayModes)
{
    CFArrayRef modes = copy_modes(s32_host_display(A(c, 0)), obj(c, 1));
    R32(c, modes ? created(modes) : 0);
}

BRIDGE(b_CGDisplayCopyDisplayMode)
{
    CGDisplayModeRef mode = CGDisplayCopyDisplayMode(s32_host_display(A(c, 0)));
    CFArrayRef modes = mode && s32_is_display(A(c, 0)) && (s32_display_mode_switched() || s32_display_retina()) ? copy_modes(s32_host_display(A(c, 0)), NULL) : NULL;
    uint32_t width, height;
    s32_display_mode(&width, &height, NULL);
    for (CFIndex k = 0; modes && k < CFArrayGetCount(modes); ++k) {
        CGDisplayModeRef other = (CGDisplayModeRef)CFArrayGetValueAtIndex(modes, k);
        uint32_t size[2];
        mode_size(other, size);
        if (size[0] != width || size[1] != height) continue;
        CFRelease(mode);
        mode = (CGDisplayModeRef)CFRetain(other);
        break;
    }
    if (modes) CFRelease(modes);
    R32(c, mode ? created(mode) : 0);
}

BRIDGE(b_CGDisplaySetDisplayMode)
{
    struct config k = {CONFIG_MAGIC, 0, 0, 0, 0, 0};
    int ok = s32_is_display(A(c, 0)) && stage_display_mode(&k, obj(c, 1)) == kCGErrorSuccess;
    if (ok) s32_display_switch(k.width, k.height, k.depth);
    R32(c, ok ? kCGErrorSuccess : kCGErrorFailure);
}

BRIDGE(b_CGDisplaySetStereoOperation)
{
    if (!s32_is_display(A(c, 0))) {
        R32(c, kCGErrorIllegalArgument);
        return;
    }
    R32(c, A(c, 1) ? kCGErrorRangeCheck : kCGErrorSuccess);
}

BRIDGE(b_CGSetDisplayTransferByByteTable)
{
    uint32_t size = A(c, 1);
    uint32_t setter = bridge_lookup("_CGSetDisplayTransferByTable");
    if (!setter || !size || !A(c, 2) || !A(c, 3) || !A(c, 4)) {
        R32(c, kCGErrorIllegalArgument);
        return;
    }
    uint32_t tables = gcalloc(3 * (size_t)size, 4);
    for (int channel = 0; channel < 3; ++channel)
        for (uint32_t k = 0; k < size; ++k) pf(tables + 4 * (channel * size + k), gr8(A(c, 2 + channel) + k) / 255.0);
    const uint32_t args[] = {A(c, 0), size, tables, tables + 4 * size, tables + 8 * size};
    uint32_t e = (uint32_t)cpu_call(setter, args, 5);
    gfree(tables);
    R32(c, e);
}

BRIDGE(b_CGFontGetGlyphAdvancesForStyle)
{
    CGFontRef font = (CGFontRef)obj(c, 0);
    uint32_t style = A(c, 2), count = A(c, 4);
    if (!font || CFGetTypeID(font) != CGFontGetTypeID() || !A(c, 3) || !A(c, 5) || count > 0x1000000) {
        R32(c, 0);
        return;
    }
    CGAffineTransform m = CGAffineTransformIdentity;
    if (A(c, 1)) {
        float f[6];
        memcpy(f, AP(c, 1), sizeof(f));
        m = CGAffineTransformMake(f[0], f[1], f[2], f[3], f[4], f[5]);
    }
    CGGlyph *glyphs = malloc((size_t)count * sizeof(CGGlyph) + 2);
    int *units = calloc((size_t)count + 1, sizeof(int));
    int ok = glyphs && units;
    if (ok) {
        memcpy(glyphs, AP(c, 3), (size_t)count * sizeof(CGGlyph));
        ok = CGFontGetGlyphAdvances(font, glyphs, count, units);
    }
    double per_em = CGFontGetUnitsPerEm(font);
    for (uint32_t k = 0; ok && k < count; ++k) {
        CGSize advance = CGSizeApplyAffineTransform(CGSizeMake(units[k] / (per_em > 0 ? per_em : 1000), 0), m);
        if (!(style & 4)) advance = CGSizeMake(round(advance.width), round(advance.height));
        float out[2] = {(float)advance.width, (float)advance.height};
        memcpy(g2h(A(c, 5) + 8 * k), out, sizeof(out));
    }
    free(glyphs);
    free(units);
    R32(c, (uint32_t)ok);
}

BRIDGE(b_CGFontSetShouldUseMulticache) {}

BRIDGE(b_CGFontGetGlyphPath)
{
    CGFontRef font = (CGFontRef)obj(c, 0);
    CTFontRef text = font ? CTFontCreateWithGraphicsFont(font, 1, NULL, NULL) : NULL;
    const float *m = AP(c, 1);
    CGAffineTransform t = m ? CGAffineTransformMake(m[0], m[1], m[2], m[3], m[4], m[5]) : CGAffineTransformIdentity;
    CGPathRef path = text ? CTFontCreatePathForGlyph(text, (CGGlyph)A(c, 3), &t) : NULL;
    if (text) CFRelease(text);
    R32(c, created(path));
}

static const struct bridge_def defs[] = {
    BFN("_CGFontGetGlyphAdvancesForStyle", b_CGFontGetGlyphAdvancesForStyle),
    BFN("_CGFontGetGlyphPath", b_CGFontGetGlyphPath),
    BFN("_CGFontSetShouldUseMulticache", b_CGFontSetShouldUseMulticache),
    BFN("_CGColorCreate", b_CGColorCreate),
    BFN("_CGColorSpaceCreateLab", b_CGColorSpaceCreateLab),
    BFN("_CGColorSpaceCopyPropertyList", b_CGColorSpaceCopyPropertyList),
    BFN("_CGColorSpaceCreateWithPropertyList", b_CGColorSpaceCreateWithPropertyList),
    BFN("_CGGradientCreateWithColorComponents", b_CGGradientCreateWithColorComponents),
    BFN("_CGColorSpaceCreateICCBased", b_CGColorSpaceCreateICCBased),
    BFN("_CGColorCreateWithPattern", b_CGColorCreateWithPattern),
    BFN("_CGContextSetStrokeColor", b_CGContextSetStrokeColor),
    BFN("_CGContextSetFillPattern", b_CGContextSetFillPattern),
    BFN("_CGContextSetStrokePattern", b_CGContextSetStrokePattern),
    BFN("_CGGradientCreateWithColors", b_CGGradientCreateWithColors),
    BFN("_CGImageCreateWithMaskingColors", b_CGImageCreateWithMaskingColors),
    BFN("_CGImageGetDecode", b_CGImageGetDecode),
    BFN("_CGBitmapContextCreateWithData", b_CGBitmapContextCreateWithData),
    BFN("_CGDataConsumerCreate", b_CGDataConsumerCreate),
    BFN("_CGDataProviderCreateDirect", b_CGDataProviderCreateDirect),
    BFN("_CGDataProviderCreateSequential", b_CGDataProviderCreateSequential),
    BFN("_CGFunctionCreate", b_CGFunctionCreate),
    BFN("_CGPatternCreate", b_CGPatternCreate),
    BFN("_CGPSConverterCreate", b_CGPSConverterCreate),
    BFN("_CGPathApply", b_CGPathApply),
    BFN("_CGPathApplyWithBlock", b_CGPathApplyWithBlock),
    BFN("_CGEventPostToPSN", b_CGEventPostToPSN),
    BFN("_CGEventTapCreate", b_CGEventTapCreate),
    BFN("_CGEventTapCreateForPSN", b_CGEventTapCreateForPSN),
    BFN("_CGGetEventTapList", b_CGGetEventTapList),
    BFN("_CGPDFArrayGetName", b_CGPDFArrayGetName),
    BFN("_CGPDFDictionaryGetName", b_CGPDFDictionaryGetName),
    BFN("_CGPDFScannerPopName", b_CGPDFScannerPopName),
    BFN("_CGSNewRegionWithRect", b_CGSNewRegionWithRect),
    BFN("_CGSNewRegionWithRectList", b_CGSNewRegionWithRectList),
    BFN("_CGColorSpaceCreateDisplayRGB", b_CGColorSpaceCreateDisplayRGB),
    BFN("_CGContextGetFont", b_CGContextGetFont),
    BFN("_CGSMainConnectionID", b_CGSMainConnectionID),
    BFN("_CGSSetWindowAlpha", b_CGSSetWindowAlpha),
    BFN("_CGSSetWindowWarp", b_CGSSetWindowWarp),
    BFN("_CUIDraw", b_CUIDraw),
    BFN("_CGPDFStringGetBytePtr", b_CGPDFStringGetBytePtr),
    BFN("_CGPDFObjectGetValue", b_CGPDFObjectGetValue),
    BFN("_CGRegisterScreenRefreshCallback", b_CGRegisterScreenRefreshCallback),
    BFN("_CGUnregisterScreenRefreshCallback", b_CGUnregisterScreenRefreshCallback),
    BFN("_CGScreenRegisterMoveCallback", b_CGScreenRegisterMoveCallback),
    BFN("_CGScreenUnregisterMoveCallback", b_CGScreenUnregisterMoveCallback),
    BFN("_CGWaitForScreenRefreshRects", b_CGWaitForScreenRefreshRects),
    BFN("_CGWaitForScreenUpdateRects", b_CGWaitForScreenUpdateRects),
    BFN("_CGReleaseScreenRefreshRects", b_CGReleaseScreenRefreshRects),
    BFN("_CGBeginDisplayConfiguration", b_CGBeginDisplayConfiguration),
    BFN("_CGCancelDisplayConfiguration", b_CGCancelDisplayConfiguration),
    BFN("_CGConfigureDisplayMode", b_CGConfigureDisplayMode),
    BFN("_CGConfigureDisplayWithDisplayMode", b_CGConfigureDisplayWithDisplayMode),
    BFN("_CGConfigureDisplayOrigin", b_CGConfigureDisplayOrigin),
    BFN("_CGConfigureDisplayMirrorOfDisplay", b_CGConfigureDisplayMirrorOfDisplay),
    BFN("_CGConfigureDisplayFadeEffect", b_CGConfigureDisplayFadeEffect),
    BFN("_CGConfigureDisplayStereoOperation", b_CGConfigureDisplayStereoOperation),
    BFN("_CGCompleteDisplayConfiguration", b_CGCompleteDisplayConfiguration),
    BFN("_CGRestorePermanentDisplayConfiguration", b_CGRestorePermanentDisplayConfiguration),
    BFN("_CGDisplayCopyAllDisplayModes", b_CGDisplayCopyAllDisplayModes),
    BFN("_CGDisplayModeGetHeight", b_CGDisplayModeGetHeight),
    BFN("_CGDisplayModeGetWidth", b_CGDisplayModeGetWidth),
    BFN("_CGDisplayModeGetPixelHeight", b_CGDisplayModeGetPixelHeight),
    BFN("_CGDisplayModeGetPixelWidth", b_CGDisplayModeGetPixelWidth),
    BFN("_CGDisplayModeGetRefreshRate", b_CGDisplayModeGetRefreshRate),
    BFN("_CGDisplayModeCopyPixelEncoding", b_CGDisplayModeCopyPixelEncoding),
    BFN("_CGDisplayModeGetIOFlags", b_CGDisplayModeGetIOFlags),
    BFN("_CGDisplayModeGetIODisplayModeID", b_CGDisplayModeGetIODisplayModeID),
    BFN("_CGDisplayModeIsUsableForDesktopGUI", b_CGDisplayModeIsUsableForDesktopGUI),
    BFN("_CGDisplayModeRetain", b_CGDisplayModeRetain),
    BFN("_CGDisplayModeRelease", b_CGDisplayModeRelease),
    BFN("_CGDisplayCopyDisplayMode", b_CGDisplayCopyDisplayMode),
    BFN("_CGDisplaySetDisplayMode", b_CGDisplaySetDisplayMode),
    BFN("_CGDisplaySetStereoOperation", b_CGDisplaySetStereoOperation),
    BFN("_CGSetDisplayTransferByByteTable", b_CGSetDisplayTransferByByteTable),
};

void cg_extra_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
