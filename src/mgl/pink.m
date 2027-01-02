#include "mgl.h"

#import <QuartzCore/CABase.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void mgl_present_texture(struct mgl_ctx *ctx, id<MTLTexture> dst);

/* Memory of Apple's GPUs that nobody wrote to looks pink, and so does a picture drawn from it. A small copy of the picture
   is looked at five times a second. When a good part of one is pink, the log says once which textures the draws of the next
   one read, which of them hold that colour and how they came by it. */

enum { WIDTH = 32, HEIGHT = 18, MOST = 64, PLACES = 16, SHOWN = 3 };
enum { LOOKING, SEEN, LISTING, TELLING, DONE };

int mgl_pink_lists;
static _Atomic int state;

static struct read {
    struct mgl_texture *texture;
    id<MTLTexture> mtl; /* nil: of a kind that isn't looked at */
    char text[160];
} reads[MOST];
static int nreads;
static struct mgl_ctx *lister;

static int plain(id<MTLTexture> t)
{
    MTLPixelFormat f = t.pixelFormat;
    return (f == MTLPixelFormatRGBA8Unorm || f == MTLPixelFormatBGRA8Unorm || f == MTLPixelFormatRGBA8Unorm_sRGB || f == MTLPixelFormatBGRA8Unorm_sRGB) &&
           t.textureType == MTLTextureType2D;
}

static int pinks(const uint8_t *p, int n)
{
    int found = 0;
    for (int k = 0; k < n; ++k, p += 4) found += p[0] >= 0xf0 && p[1] < 0x10 && p[2] >= 0xf0;
    return found;
}

void mgl_pink_read(struct mgl_ctx *ctx, struct mgl_texture *t)
{
    if (ctx != lister || nreads == MOST || !t->mtl) return;
    for (int k = 0; k < nreads; ++k)
        if (reads[k].texture == t) return;
    struct read *r = &reads[nreads++];
    r->texture = t;
    r->mtl = plain(t->mtl) ? [t->mtl retain] : nil;
    int n = snprintf(r->text, sizeof(r->text), "texture %u (0x%04x, %lux%lu, defined with%s data", t->name, t->internal, (unsigned long)t->mtl.width,
                     (unsigned long)t->mtl.height, t->bare ? "out" : "");
    if (t->writes) n += snprintf(r->text + n, sizeof(r->text) - (size_t)n, ", writes: %u, the last %u pictures ago", t->writes, ctx->frames - t->written_frame);
    if (t->writes && t->written_from) n += snprintf(r->text + n, sizeof(r->text) - (size_t)n, " with texture %u", t->written_from);
    snprintf(r->text + n, sizeof(r->text) - (size_t)n, ")");
}

/* the picture, and PLACES of each of the n textures after it */
static id<MTLBuffer> copy_picture(struct mgl_ctx *ctx, const struct read *all, int n)
{
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:ctx->fb0_color.pixelFormat width:WIDTH height:HEIGHT mipmapped:NO];
    d.usage = MTLTextureUsageRenderTarget;
    d.storageMode = MTLStorageModePrivate;
    id<MTLTexture> small = [[ctx->device newTextureWithDescriptor:d] autorelease];
    id<MTLBuffer> copy = [[ctx->device newBufferWithLength:(NSUInteger)(WIDTH * HEIGHT + n * PLACES) * 4 options:MTLResourceStorageModeShared] autorelease];
    if (!small || !copy) return nil;
    mgl_present_texture(ctx, small);
    id<MTLBlitCommandEncoder> blit = mgl_blit_encoder(ctx);
    [blit copyFromTexture:small sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(WIDTH, HEIGHT, 1)
                 toBuffer:copy destinationOffset:0 destinationBytesPerRow:WIDTH * 4 destinationBytesPerImage:WIDTH * HEIGHT * 4];
    for (int k = 0; k < n * PLACES; ++k) {
        id<MTLTexture> from = all[k / PLACES].mtl;
        if (!from) continue;
        NSUInteger p = (NSUInteger)k % PLACES;
        [blit copyFromTexture:from sourceSlice:0 sourceLevel:0
                 sourceOrigin:MTLOriginMake(from.width * (p % 4 * 2 + 1) / 8, from.height * (p / 4 * 2 + 1) / 8, 0)
                   sourceSize:MTLSizeMake(1, 1, 1) toBuffer:copy destinationOffset:(NSUInteger)(WIDTH * HEIGHT + k) * 4
       destinationBytesPerRow:4 destinationBytesPerImage:4];
    }
    mgl_end_blit(ctx);
    return copy;
}

static int is_pink(id<MTLBuffer> copy)
{
    return pinks(copy.contents, WIDTH * HEIGHT) >= WIDTH * HEIGHT / 8;
}

static void look(struct mgl_ctx *ctx)
{
    id<MTLBuffer> copy = copy_picture(ctx, NULL, 0);
    if (!copy) return;
    [mgl_command_buffer(ctx) addCompletedHandler:^(id<MTLCommandBuffer> done) {
        (void)done;
        int before = LOOKING;
        if (is_pink(copy)) atomic_compare_exchange_strong(&state, &before, SEEN);
    }];
}

static void tell(struct mgl_ctx *ctx)
{
    struct read *all = memcpy(malloc(sizeof(reads)), reads, sizeof(reads));
    int n = nreads;
    unsigned frame = ctx->frames + 1;
    id<MTLBuffer> copy = copy_picture(ctx, all, n);
    [mgl_command_buffer(ctx) addCompletedHandler:^(id<MTLCommandBuffer> done) {
        (void)done;
        int pink = copy && is_pink(copy), found = 0, looked = 0;
        for (int k = 0; k < n; ++k) {
            int places = pink && all[k].mtl ? pinks((const uint8_t *)copy.contents + (WIDTH * HEIGHT + k * PLACES) * 4, PLACES) : 0;
            if (places >= PLACES / 4 && ++found <= SHOWN)
                mgl_log("a part of picture %u is pink, and so are %d of %d places of %s", frame, places, PLACES, all[k].text);
            looked += all[k].mtl != nil;
            [all[k].mtl release];
        }
        if (pink && !found) mgl_log("a part of picture %u is pink, but no texture is: looked at %d of the %d it was drawn with", frame, looked, n);
        free(all);
        atomic_store(&state, pink ? DONE : LOOKING);
    }];
}

/* at the end of a picture, before its commands go to the GPU */
void mgl_pink_frame(struct mgl_ctx *ctx)
{
    int now = atomic_load_explicit(&state, memory_order_relaxed);
    if (now == DONE || !ctx->fb0_color || !plain(ctx->fb0_color)) return;
    @autoreleasepool {
        if (now == LISTING && ctx == lister) {
            mgl_pink_lists = 0;
            atomic_store(&state, TELLING);
            tell(ctx);
        } else if (now == SEEN && atomic_compare_exchange_strong(&state, &now, LISTING)) {
            lister = ctx;
            nreads = 0;
            mgl_pink_lists = 1;
        } else if (now == LOOKING) {
            static _Atomic double next;
            double time = CACurrentMediaTime();
            if (time < atomic_load_explicit(&next, memory_order_relaxed)) return;
            atomic_store_explicit(&next, time + .2, memory_order_relaxed);
            look(ctx);
        }
    }
}
