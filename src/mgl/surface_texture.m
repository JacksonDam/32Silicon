#include "fixed.h"
#include "encode.h"

#include <stdlib.h>

/* Textures that show what another context puts on its surface (aglSurfaceTexture and its relatives). Each swap of that context
   leaves a finished picture; a texture takes the newest one when it is used next, so what is drawn already keeps the old one. */

enum { PICTURES = 4, READERS = 4 };

struct mgl_picture {
    int refs, readers, busy;
    id<MTLTexture> mtl;
    id<MTLSharedEvent> event; /* reaches serial when the picture is finished */
    uint64_t serial;
    struct { id<MTLSharedEvent> event; uint64_t serial; } read[READERS];
};

struct mgl_shown {
    int refs;
    pthread_mutex_t lock;
    id<MTLCommandQueue> queue;
    struct mgl_picture *pictures[PICTURES], *newest, *coming;
};

static struct mgl_shown *shown_new(id<MTLCommandQueue> queue)
{
    struct mgl_shown *s = calloc(1, sizeof(*s));
    s->refs = 1;
    s->queue = [queue retain];
    pthread_mutex_init(&s->lock, NULL);
    return s;
}

static void forget_readers(struct mgl_picture *p)
{
    for (int k = 0; k < p->readers; ++k) [p->read[k].event release];
    p->readers = p->busy = 0;
}

static void picture_drop(struct mgl_picture *p)
{
    if (!p || --p->refs) return;
    forget_readers(p);
    [p->mtl release];
    [p->event release];
    free(p);
}

void mgl_shown_release(struct mgl_shown *s)
{
    if (!s) return;
    pthread_mutex_lock(&s->lock);
    int left = --s->refs;
    pthread_mutex_unlock(&s->lock);
    if (left) return;
    for (int k = 0; k < PICTURES; ++k) picture_drop(s->pictures[k]);
    [s->queue release];
    pthread_mutex_destroy(&s->lock);
    free(s);
}

static int unread(struct mgl_picture *p)
{
    if (p->refs > 1 || p->busy) return 0;
    for (int k = 0; k < p->readers; ++k)
        if (p->read[k].event.signaledValue < p->read[k].serial) return 0;
    return 1;
}

/* one that nobody reads any more, or a new one in place of the oldest */
static struct mgl_picture *next_picture(struct mgl_shown *s, id<MTLDevice> device, id<MTLTexture> like, int width, int height)
{
    int at = -1;
    for (int k = 0; k < PICTURES; ++k) {
        struct mgl_picture *p = s->pictures[k];
        if (p && p == s->newest) continue;
        if (!p || unread(p)) {
            at = k;
            if (p) break;
        } else if (at < 0 || (s->pictures[at] && !unread(s->pictures[at]) && p->serial < s->pictures[at]->serial)) {
            at = k;
        }
    }
    struct mgl_picture *p = s->pictures[at];
    MTLPixelFormat format = like ? like.pixelFormat : MTLPixelFormatRGBA8Unorm;
    if (p && unread(p) && p->mtl.width == (NSUInteger)width && p->mtl.height == (NSUInteger)height && p->mtl.pixelFormat == format) {
        forget_readers(p);
        return p;
    }
    picture_drop(p);
    p = s->pictures[at] = calloc(1, sizeof(*p));
    p->refs = 1;
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format width:(NSUInteger)width
                                                                                height:(NSUInteger)height mipmapped:NO];
    d.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget | MTLTextureUsagePixelFormatView;
    d.storageMode = MTLStorageModePrivate;
    p->mtl = [device newTextureWithDescriptor:d];
    return p;
}

static void finished_at(struct mgl_picture *p, id<MTLSharedEvent> event, uint64_t serial)
{
    [event retain];
    [p->event release];
    p->event = event;
    p->serial = serial;
}

static void copy_picture(id<MTLBlitCommandEncoder> blit, id<MTLTexture> from, id<MTLTexture> to)
{
    [blit copyFromTexture:from
              sourceSlice:0
              sourceLevel:0
             sourceOrigin:MTLOriginMake(0, 0, 0)
               sourceSize:MTLSizeMake(to.width, to.height, 1)
                toTexture:to
         destinationSlice:0
         destinationLevel:0
        destinationOrigin:MTLOriginMake(0, 0, 0)];
}

/* what waits in a worker's queue would find a later picture than the program meant */
static void leave_workers(struct mgl_ctx *ctx)
{
    mgl_w_leave(ctx, "it shares a surface with a texture");
    if (!ctx->exec) return;
    mgl_finish(ctx);
    if (ctx->exec == ctx->ahead_exec) mgl_ahead_leave(ctx);
    else mgl_exec_destroy(ctx->exec);
    ctx->exec = NULL;
}

/* before a swap, on the thread that draws; one that is queued already still runs on the worker */
void mgl_tied_swap(struct mgl_ctx *ctx)
{
    if (ctx->tied) leave_workers(ctx);
}

int mgl_ties;

/* a swap, before its commands go to the GPU */
void mgl_shown_draw(struct mgl_ctx *ctx)
{
    struct mgl_shown *s = ctx->shown;
    if (!s || !ctx->fb0_color) return;
    struct mgl_ctx *other = mgl_current == ctx ? NULL : s32_mgl_sync();
    if (other && other != ctx && other->tied && other->imm_pending) mgl_imm_flush(other);
    if (ctx->load.pending && !ctx->pass_open) mgl_ensure_pass(ctx);
    id<MTLBlitCommandEncoder> blit = mgl_blit_encoder(ctx);
    pthread_mutex_lock(&s->lock);
    struct mgl_picture *p = s->coming = next_picture(s, ctx->device, ctx->fb0_color, ctx->fb0_width, ctx->fb0_height);
    if (p->mtl) copy_picture(blit, ctx->fb0_color, p->mtl);
    finished_at(p, ctx->event, ctx->serial);
    pthread_mutex_unlock(&s->lock);
}

/* and after it */
void mgl_shown_ready(struct mgl_ctx *ctx)
{
    struct mgl_shown *s = ctx->shown;
    if (!s || !s->coming) return;
    pthread_mutex_lock(&s->lock);
    if (s->coming->mtl) s->newest = s->coming;
    s->coming = NULL;
    pthread_mutex_unlock(&s->lock);
    mgl_textures_changed();
}

/* what the surface shows at the time a texture is tied to it */
static void first_picture(struct mgl_shown *s, struct mgl_ctx *surface, int width, int height)
{
    id<MTLTexture> from = surface->fb0_color;
    if (from) {
        width = (int)from.width;
        height = (int)from.height;
    }
    struct mgl_picture *p = next_picture(s, surface->device, from, MAX(width, 1), MAX(height, 1));
    if (!p->mtl) return;
    @autoreleasepool {
        id<MTLSharedEvent> event = [surface->device newSharedEvent];
        id<MTLCommandBuffer> cb = [s->queue commandBuffer];
        if (from) {
            id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
            copy_picture(blit, from, p->mtl);
            [blit endEncoding];
        } else {
            MTLRenderPassDescriptor *d = [MTLRenderPassDescriptor renderPassDescriptor];
            d.colorAttachments[0].texture = p->mtl;
            d.colorAttachments[0].loadAction = MTLLoadActionClear;
            d.colorAttachments[0].storeAction = MTLStoreActionStore;
            [[cb renderCommandEncoderWithDescriptor:d] endEncoding];
        }
        [cb encodeSignalEvent:event value:1];
        [cb commit];
        finished_at(p, event, 1);
        [event release];
    }
    s->newest = p;
}

static void note_reader(struct mgl_picture *p, id<MTLSharedEvent> event, uint64_t serial)
{
    for (int k = 0; k < p->readers; ++k)
        if (p->read[k].event == event) {
            p->read[k].serial = serial;
            return;
        }
    if (p->readers == READERS) {
        p->busy = 1;
        return;
    }
    p->read[p->readers].event = [event retain];
    p->read[p->readers++].serial = serial;
}

void mgl_texture_follow(struct mgl_ctx *ctx, struct mgl_texture *t)
{
    struct mgl_shown *s = t->shown;
    pthread_mutex_lock(&s->lock);
    struct mgl_picture *p = s->newest;
    if (p && p != t->picture) {
        mgl_texture_retire_metal(ctx, t);
        picture_drop(t->picture);
        t->picture = p;
        ++p->refs;
        t->mtl = [p->mtl retain];
        t->mtl_levels = 1;
        memset(t->levels, 0, sizeof(t->levels));
        t->levels[0] = (struct mgl_level){.width = (GLsizei)p->mtl.width, .height = (GLsizei)p->mtl.height, .depth = 1, .defined = 1};
        t->drawn = 1;
        t->written_by = NULL;
        t->written_serial = 0;
    }
    int elsewhere = p && s->queue != ctx->share->queue && p->event.signaledValue < p->serial;
    if (p) note_reader(p, ctx->event, ctx->cmd ? ctx->serial : ctx->serial + 1);
    ctx->dirty |= MGL_DIRTY_TEXTURES;
    pthread_mutex_unlock(&s->lock);
    if (elsewhere) [mgl_between_passes(ctx) encodeWaitForEvent:p->event value:p->serial];
}

void mgl_texture_unfollow(struct mgl_ctx *ctx, struct mgl_texture *t)
{
    struct mgl_shown *s = t->shown;
    if (!s) return;
    mgl_texture_retire_metal(ctx, t);
    memset(t->levels, 0, sizeof(t->levels));
    pthread_mutex_lock(&s->lock);
    picture_drop(t->picture);
    pthread_mutex_unlock(&s->lock);
    t->picture = NULL;
    t->shown = NULL;
    mgl_shown_release(s);
}

int mgl_surface_texture(struct mgl_ctx *ctx, GLenum target, GLenum internal, struct mgl_ctx *surface)
{
    int width = surface->surface_w, height = surface->surface_h;
    if (mgl_pixel_format(internal) == MTLPixelFormatInvalid) internal = GL_RGBA8;
    leave_workers(ctx);
    if (surface->single_buffered) leave_workers(surface); /* else its next swap does it, on the thread that draws */
    else if (surface->exec) mgl_exec_drain(surface->exec);
    else mgl_w_drain(surface);
    ctx->tied = surface->tied = 1;
    __atomic_store_n(&mgl_ties, 1, __ATOMIC_RELAXED);
    struct mgl_texture *t = mgl_define_image(ctx, target, internal, MAX(width, 1), MAX(height, 1));
    if (!t) return 0;
    if (!surface->shown) surface->shown = shown_new(surface->share->queue);
    struct mgl_shown *s = surface->shown;
    pthread_mutex_lock(&s->lock);
    if (!s->newest) first_picture(s, surface, width, height);
    ++s->refs;
    pthread_mutex_unlock(&s->lock);
    t->shown = s;
    t->format = s->newest ? s->newest->mtl.pixelFormat : MTLPixelFormatRGBA8Unorm;
    mgl_texture_follow(ctx, t);
    mgl_texture_channels(t);
    return 1;
}
