#import "mgl.h"
#include "../footprint.h"
#include <dlfcn.h>
#include <objc/runtime.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

/* For S32_MEMORY_REPORT: every Metal resource that is made, by the function that made it, until it is freed. */

struct made {
    char what[160];
    uint64_t live, bytes, all;
};

static struct made made[4096];
static unsigned made_count;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static id<MTLDevice> watched;
static struct mgl_share *watched_share; /* the newest */
static pthread_mutex_t share_lock = PTHREAD_MUTEX_INITIALIZER;

@interface S32MemoryMark : NSObject {
  @public
    unsigned at;
    uint64_t bytes;
}
@end

@implementation S32MemoryMark
- (void)dealloc
{
    pthread_mutex_lock(&lock);
    --made[at].live;
    made[at].bytes -= bytes;
    pthread_mutex_unlock(&lock);
    [super dealloc];
}
@end

static id note(id<MTLResource> r, const char *what)
{
    if (!r) return r;
    static char key;
    S32MemoryMark *mark = [S32MemoryMark new];
    mark->bytes = r.allocatedSize;
    pthread_mutex_lock(&lock);
    unsigned k = 0;
    while (k < made_count && strcmp(made[k].what, what)) ++k;
    if (k == made_count && k < 4095) snprintf(made[made_count++].what, sizeof(made[0].what), "%s", what);
    mark->at = k;
    ++made[k].live;
    made[k].bytes += mark->bytes;
    made[k].all += mark->bytes;
    pthread_mutex_unlock(&lock);
    objc_setAssociatedObject(r, &key, mark, OBJC_ASSOCIATION_RETAIN);
    [mark release];
    return r;
}

static const char *maker(void *address)
{
    Dl_info info;
    return dladdr(address, &info) && info.dli_sname ? info.dli_sname : "?";
}

static const char *const storages[] = {"shared", "managed", "private", "memoryless"};

static id (*texture_was)(id, SEL, MTLTextureDescriptor *);
static id texture_made(id self, SEL s, MTLTextureDescriptor *d)
{
    char what[160];
    snprintf(what, sizeof(what), "texture %s %lux%lux%lu format %lu levels %lu samples %lu usage %lx %s", storages[d.storageMode & 3], (unsigned long)d.width,
             (unsigned long)d.height, (unsigned long)(d.depth * d.arrayLength), (unsigned long)d.pixelFormat, (unsigned long)d.mipmapLevelCount,
             (unsigned long)d.sampleCount, (unsigned long)d.usage, maker(__builtin_return_address(0)));
    return note(texture_was(self, s, d), what);
}

static id (*surface_was)(id, SEL, MTLTextureDescriptor *, IOSurfaceRef, NSUInteger);
static id surface_made(id self, SEL s, MTLTextureDescriptor *d, IOSurfaceRef surface, NSUInteger plane)
{
    char what[160];
    snprintf(what, sizeof(what), "texture on an IOSurface %lux%lu format %lu %s", (unsigned long)d.width, (unsigned long)d.height,
             (unsigned long)d.pixelFormat, maker(__builtin_return_address(0)));
    return note(surface_was(self, s, d, surface, plane), what);
}

static id buffer(id made_one, MTLResourceOptions options, const char *by)
{
    char what[160];
    snprintf(what, sizeof(what), "buffer %s %s", storages[options >> MTLResourceStorageModeShift & 3], by);
    return note(made_one, what);
}

static id (*length_was)(id, SEL, NSUInteger, MTLResourceOptions);
static id length_made(id self, SEL s, NSUInteger length, MTLResourceOptions options)
{
    return buffer(length_was(self, s, length, options), options, maker(__builtin_return_address(0)));
}

static id (*bytes_was)(id, SEL, const void *, NSUInteger, MTLResourceOptions);
static id bytes_made(id self, SEL s, const void *bytes, NSUInteger length, MTLResourceOptions options)
{
    return buffer(bytes_was(self, s, bytes, length, options), options, maker(__builtin_return_address(0)));
}

static id (*wrapped_was)(id, SEL, void *, NSUInteger, MTLResourceOptions, void (^)(void *, NSUInteger));
static id wrapped_made(id self, SEL s, void *bytes, NSUInteger length, MTLResourceOptions options, void (^done)(void *, NSUInteger))
{
    return buffer(wrapped_was(self, s, bytes, length, options, done), options, maker(__builtin_return_address(0)));
}

static int by_bytes(const void *a, const void *b)
{
    const struct made *x = a, *y = b;
    return x->bytes < y->bytes ? 1 : x->bytes > y->bytes ? -1 : 0;
}

static uint64_t bytes_of(id<MTLTexture> t) { return t && !t.parentTexture && !t.buffer ? t.allocatedSize : 0; }

/* what the program's textures and renderbuffers take, and how much of it is of use */
static void report_textures(FILE *f)
{
    enum { IDLE = 600 };
    struct { uint64_t count, bytes; } all[2] = {{0}}, never[2] = {{0}}, idle[2] = {{0}}, empty[2] = {{0}};
    uint64_t twins = 0, resolved = 0, kept = 0, last = 0;
    const double mb = 1 << 20;
    pthread_mutex_lock(&watched_share->lock);
    for (int pass = 0; pass < 2; ++pass)
        for (int r = 0; r < 2; ++r) {
            struct mgl_names *names = r ? &watched_share->renderbuffers : &watched_share->textures;
            for (uint32_t k = 0; k < names->capacity; ++k) {
                struct mgl_texture *t = names->keys[k] ? names->values[k] : NULL;
                if (!t) continue;
                if (!pass) {
                    last = MAX(last, t->used_serial);
                    continue;
                }
                uint64_t bytes = bytes_of(t->mtl);
                all[r].count++, all[r].bytes += bytes;
                if (!t->used_serial && !t->written_serial) empty[r].count++, empty[r].bytes += bytes;
                if (!t->used_serial) never[r].count++, never[r].bytes += bytes;
                else if (t->used_serial + IDLE < last) idle[r].count++, idle[r].bytes += bytes;
                twins += bytes_of(t->twin);
                for (int n = 0; n < 8; ++n) resolved += bytes_of(t->resolve_ring[n]);
                for (int l = 0; l < 16 && t->kept; ++l)
                    if (t->kept->bytes[l]) kept += 4ull * (uint64_t)t->kept->width[l] * (uint64_t)t->kept->height[l];
            }
        }
    pthread_mutex_unlock(&watched_share->lock);
    for (int r = 0; r < 2; ++r)
        fprintf(f, "[memory]   %-13s %6llu, %7.1f MB; never drawn with or into: %llu, %.1f MB (%llu, %.1f MB of them never filled either); not in the last %d command buffers: %llu, %.1f MB\n",
                r ? "renderbuffers" : "textures", all[r].count, all[r].bytes / mb, never[r].count, never[r].bytes / mb, empty[r].count, empty[r].bytes / mb, IDLE, idle[r].count, idle[r].bytes / mb);
    fprintf(f, "[memory]   second copies: %.1f MB to read from while drawing into, %.1f MB resolved, about %.1f MB for the CPU\n", twins / mb, resolved / mb, kept / mb);
}

static void report(FILE *f)
{
    static struct made now[4096];
    pthread_mutex_lock(&lock);
    unsigned n = made_count;
    memcpy(now, made, n * sizeof(*now));
    pthread_mutex_unlock(&lock);
    qsort(now, n, sizeof(*now), by_bytes);
    uint64_t textures = 0, buffers = 0;
    for (unsigned k = 0; k < n; ++k) *(now[k].what[0] == 't' ? &textures : &buffers) += now[k].bytes;
    const double mb = 1 << 20;
    fprintf(f, "[memory] Metal: %.1f MB by the device, %.1f MB textures, %.1f MB buffers\n", watched.currentAllocatedSize / mb, textures / mb, buffers / mb);
    pthread_mutex_lock(&share_lock);
    if (watched_share) report_textures(f);
    pthread_mutex_unlock(&share_lock);
    for (unsigned k = 0; k < n && k < 60 && now[k].bytes; ++k)
        fprintf(f, "[memory]   %8.2f MB %6llu  %s (%.1f MB in all)\n", now[k].bytes / mb, now[k].live, now[k].what, now[k].all / mb);
}

static void *swap(id<MTLDevice> device, SEL selector, void *with)
{
    Method m = class_getInstanceMethod(object_getClass(device), selector);
    return m ? (void *)method_setImplementation(m, (IMP)with) : NULL;
}

static id (*unfilled_was)(id, SEL, MTLTextureDescriptor *);
static id<MTLCommandQueue> fill_queue;

static id filled_made(id self, SEL s, MTLTextureDescriptor *d)
{
    id<MTLTexture> t = unfilled_was(self, s, d);
    if (!t || d.storageMode != MTLStorageModePrivate || !(d.usage & MTLTextureUsageRenderTarget)) return t;
    MTLPixelFormat f = t.pixelFormat;
    int depth = mgl_format_is_depth(f), stencil = mgl_format_has_stencil(f), solid = t.textureType == MTLTextureType3D;
    @autoreleasepool {
        id<MTLCommandBuffer> cb = [fill_queue commandBuffer];
        for (NSUInteger l = 0; l < t.mipmapLevelCount; ++l) {
            NSUInteger layers = solid ? MAX(t.depth >> l, 1) : t.arrayLength * (t.textureType == MTLTextureTypeCube ? 6 : 1);
            for (NSUInteger z = 0; z < layers; ++z) {
                MTLRenderPassDescriptor *p = [MTLRenderPassDescriptor renderPassDescriptor];
                MTLRenderPassAttachmentDescriptor *all[] = {p.colorAttachments[0], p.depthAttachment, p.stencilAttachment};
                int used[] = {!depth && !stencil, depth, stencil};
                p.colorAttachments[0].clearColor = MTLClearColorMake(1, 0, 1, 1);
                p.depthAttachment.clearDepth = .37;
                p.stencilAttachment.clearStencil = 0x5a;
                for (int k = 0; k < 3; ++k) {
                    if (!used[k]) continue;
                    all[k].texture = t;
                    all[k].level = l;
                    if (solid) all[k].depthPlane = z;
                    else all[k].slice = z;
                    all[k].loadAction = MTLLoadActionClear;
                    all[k].storeAction = MTLStoreActionStore;
                }
                [[cb renderCommandEncoderWithDescriptor:p] endEncoding];
            }
        }
        [cb commit];
        [cb waitUntilCompleted];
    }
    return t;
}

/* S32_MGL_FILL_NEW=1: new textures are pink on every Mac, so that a picture shows what nobody wrote */
static void fill_new(id<MTLDevice> device)
{
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        const char *text = getenv("S32_MGL_FILL_NEW");
        if (!text || !atoi(text)) return;
        fill_queue = [device newCommandQueue];
        *(void **)&unfilled_was = swap(device, @selector(newTextureWithDescriptor:), (void *)filled_made);
        mgl_log("new textures are filled with pink");
    });
}

void mgl_watch_memory(struct mgl_share *share, int leaves)
{
    if (!leaves) fill_new(share->device);
    if (!s32_memory_reporting) return;
    pthread_mutex_lock(&share_lock);
    if (!leaves) watched_share = share;
    else if (watched_share == share) watched_share = NULL;
    pthread_mutex_unlock(&share_lock);
    if (watched) return;
    id<MTLDevice> device = watched = [share->device retain];
    *(void **)&texture_was = swap(device, @selector(newTextureWithDescriptor:), (void *)texture_made);
    *(void **)&surface_was = swap(device, @selector(newTextureWithDescriptor:iosurface:plane:), (void *)surface_made);
    *(void **)&length_was = swap(device, @selector(newBufferWithLength:options:), (void *)length_made);
    *(void **)&bytes_was = swap(device, @selector(newBufferWithBytes:length:options:), (void *)bytes_made);
    *(void **)&wrapped_was = swap(device, @selector(newBufferWithBytesNoCopy:length:options:deallocator:), (void *)wrapped_made);
    s32_memory_graphics = report;
}
