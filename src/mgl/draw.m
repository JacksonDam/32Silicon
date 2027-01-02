#include "fixed.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "../log.h"
#include "transfer.h"

#define CTX                                                                                                            \
    struct mgl_ctx *ctx = mgl_current;                                                                                 \
    if (!ctx) return
#define CTXV(v)                                                                                                        \
    struct mgl_ctx *ctx = mgl_current;                                                                                 \
    if (!ctx) return v

enum { VISIBILITY_SLOTS = 16384 };

static inline NSUInteger slice_of(id<MTLTexture> t, int layer)
{
    return t.textureType == MTLTextureType3D ? 0 : (NSUInteger)layer;
}

static inline NSUInteger z_of(id<MTLTexture> t, int layer)
{
    return t.textureType == MTLTextureType3D ? (NSUInteger)layer : 0;
}

struct targets {
    struct mgl_pass_target color[MGL_DRAW_BUFFERS];
    struct mgl_pass_target depth, stencil;
    int fb0_color, fb0_depth; /* the color: 1 the back buffer, 2 the front one, 3 and on the auxiliary ones */
    int srgb;
};

static MTLPixelFormat linear_of(MTLPixelFormat f)
{
    switch (f) {
    case MTLPixelFormatRGBA8Unorm_sRGB: return MTLPixelFormatRGBA8Unorm;
    case MTLPixelFormatR8Unorm_sRGB: return MTLPixelFormatR8Unorm;
    case MTLPixelFormatBGRA8Unorm_sRGB: return MTLPixelFormatBGRA8Unorm;
    case MTLPixelFormatBC1_RGBA_sRGB: return MTLPixelFormatBC1_RGBA;
    case MTLPixelFormatBC2_RGBA_sRGB: return MTLPixelFormatBC2_RGBA;
    case MTLPixelFormatBC3_RGBA_sRGB: return MTLPixelFormatBC3_RGBA;
    case MTLPixelFormatBC7_RGBAUnorm_sRGB: return MTLPixelFormatBC7_RGBAUnorm;
    default: return MTLPixelFormatInvalid;
    }
}

static id<MTLTexture> render_view(struct mgl_texture *t, int srgb)
{
    if (!t->mtl || srgb) return t->mtl;
    MTLPixelFormat linear = linear_of(t->mtl.pixelFormat);
    if (linear == MTLPixelFormatInvalid) return t->mtl;
    if (!t->linear) t->linear = [t->mtl newTextureViewWithPixelFormat:linear];
    return t->linear;
}

static struct targets *ctx_targets(struct mgl_ctx *ctx);

/* the back buffer, or the only one, is 1, the front one 2 */
static int fb0_number(struct mgl_ctx *ctx, GLenum buffer)
{
    if (buffer >= MGL_AUX0 && buffer <= MGL_AUX3) return 3 + (int)(buffer - MGL_AUX0);
    return ctx->single_buffered || (buffer != GL_FRONT && buffer != GL_FRONT_LEFT) ? 1 : 2;
}

/* There is no picture of three channels in Metal: the fourth holds anything, and has to count as full. */
static int opaque(const struct mgl_texture *t) { return t && mgl_base_format(t->internal) == GL_RGB; }

static int draws_both(struct mgl_ctx *ctx)
{
    GLenum buffer = ctx->default_fb.draw_buffers[0];
    return !ctx->single_buffered && (buffer == GL_FRONT_AND_BACK || buffer == GL_LEFT);
}

static id<MTLTexture> fb0_pixels(struct mgl_ctx *ctx, int k) { return k < 2 ? ctx->fb0_color : ctx->fb0_other[k - 2]; }
static id<MTLTexture> fb0_samples(struct mgl_ctx *ctx, int k) { return k < 2 ? ctx->fb0_ms : ctx->fb0_other_ms[k - 2]; }

static id<MTLTexture> target_texture(struct mgl_ctx *ctx, const struct mgl_pass_target *t, int fb0, int depth)
{
    if (fb0 && depth) return ctx->fb0_depth;
    if (fb0) return fb0_samples(ctx, fb0) ? fb0_samples(ctx, fb0) : fb0_pixels(ctx, fb0);
    if (!t->texture) return nil;
    mgl_texture_realize(ctx, t->texture);
    return depth ? t->texture->mtl : render_view(t->texture, ctx_targets(ctx)->srgb);
}

static void compute_targets(struct mgl_ctx *ctx, struct targets *out)
{
    memset(out, 0, sizeof(*out));
    out->srgb = ctx->framebuffer_srgb;
    struct mgl_framebuffer *fb = ctx->draw_fb;
    if (!fb->name) {
        GLenum b = fb->draw_buffers[0];
        out->fb0_color = b == GL_NONE || !ctx->fb0_color ? 0 : fb0_number(ctx, b);
        if (out->fb0_color && !fb0_pixels(ctx, out->fb0_color)) out->fb0_color = 1;
        out->fb0_depth = ctx->fb0_depth != nil;
        return;
    }
    for (int k = 0; k < MGL_DRAW_BUFFERS; ++k) {
        GLenum b = fb->draw_buffers[k];
        if (b < GL_COLOR_ATTACHMENT0 || b >= GL_COLOR_ATTACHMENT0 + MGL_DRAW_BUFFERS) continue;
        struct mgl_attachment *a = &fb->att[b - GL_COLOR_ATTACHMENT0];
        if (!a->texture || mgl_format_is_depth(a->texture->format)) continue;
        out->color[k].texture = a->texture;
        out->color[k].level = a->level;
        out->color[k].layer = a->layer;
    }
    if (fb->att[MGL_DEPTH].texture && mgl_format_is_depth(fb->att[MGL_DEPTH].texture->format)) {
        out->depth.texture = fb->att[MGL_DEPTH].texture;
        out->depth.level = fb->att[MGL_DEPTH].level;
        out->depth.layer = fb->att[MGL_DEPTH].layer;
    }
    if (fb->att[MGL_STENCIL].texture) {
        out->stencil.texture = fb->att[MGL_STENCIL].texture;
        out->stencil.level = fb->att[MGL_STENCIL].level;
        out->stencil.layer = fb->att[MGL_STENCIL].layer;
    }
}

static struct targets *ctx_targets(struct mgl_ctx *ctx)
{
    if (!ctx->targets) ctx->targets = calloc(1, sizeof(struct targets));
    return ctx->targets;
}

/* The texture is about to get new pixels, maybe of another size. What was drawn goes to the old ones. */
void mgl_target_renewed(struct mgl_ctx *ctx, struct mgl_texture *t)
{
    struct targets *now = ctx_targets(ctx);
    int used = now->depth.texture == t || now->stencil.texture == t;
    for (int k = 0; k < MGL_DRAW_BUFFERS; ++k) used |= now->color[k].texture == t;
    if (!used) return;
    if (ctx->pass_open) mgl_end_pass(ctx);
    ctx->pass_dirty = 1;
}

static struct mgl_pass_target *target_at(struct targets *t, int k)
{
    return k < MGL_DRAW_BUFFERS ? &t->color[k] : k == MGL_DRAW_BUFFERS ? &t->depth : &t->stencil;
}

/* What is drawn into stays until something else is, also when the program or another context deletes it. */
static void take_targets(struct mgl_ctx *ctx, struct targets *fresh)
{
    struct targets *now = ctx_targets(ctx), old = *now;
    for (int k = 0; k < MGL_DRAW_BUFFERS + 2; ++k)
        if (target_at(fresh, k)->texture) __atomic_add_fetch(&target_at(fresh, k)->texture->refs, 1, __ATOMIC_RELAXED);
    *now = *fresh;
    for (int k = 0; k < MGL_DRAW_BUFFERS + 2; ++k)
        if (target_at(&old, k)->texture) mgl_texture_retire(ctx, target_at(&old, k)->texture);
}

void mgl_drop_targets(struct mgl_ctx *ctx)
{
    struct targets none;
    memset(&none, 0, sizeof(none));
    memset(&ctx->load, 0, sizeof(ctx->load));
    take_targets(ctx, &none);
    ctx->pass_dirty = 1;
}

static int same_targets(const struct targets *a, const struct targets *b)
{
    return !memcmp(a, b, sizeof(*a));
}

static void pass_size(struct mgl_ctx *ctx, const struct targets *t, int *w, int *h)
{
    *w = *h = 0;
    if (t->fb0_color || t->fb0_depth) {
        *w = ctx->fb0_width;
        *h = ctx->fb0_height;
        return;
    }
    const struct mgl_pass_target *all[MGL_DRAW_BUFFERS + 2];
    for (int k = 0; k < MGL_DRAW_BUFFERS; ++k) all[k] = &t->color[k];
    all[MGL_DRAW_BUFFERS] = &t->depth;
    all[MGL_DRAW_BUFFERS + 1] = &t->stencil;
    for (int k = 0; k < MGL_DRAW_BUFFERS + 2; ++k) {
        if (!all[k]->texture) continue;
        int lw = all[k]->texture->levels[0].width >> all[k]->level, lh = all[k]->texture->levels[0].height >> all[k]->level;
        if (lw < 1) lw = 1;
        if (lh < 1) lh = 1;
        if (!*w || lw < *w) *w = lw;
        if (!*h || lh < *h) *h = lh;
    }
}

static void begin_encoder(struct mgl_ctx *ctx);
static void mark_all_written(struct mgl_ctx *ctx);
static void draw_blit(struct mgl_ctx *ctx, id<MTLTexture> src, int src_level, int src_slice, id<MTLTexture> dst, int dst_level, int dst_slice,
                      GLint sx0, GLint sy0, GLint sx1, GLint sy1, GLint dx0, GLint dy0, GLint dx1, GLint dy1, GLenum filter, const MTLTextureSwizzleChannels *channels,
                      const MTLScissorRect *cut);

static void finish_drawing(struct mgl_ctx *ctx)
{
    if (ctx->load.pending && !ctx->pass_open) begin_encoder(ctx);
    if (ctx->pass_open) mgl_end_pass(ctx);
}

static int sample_count(struct mgl_ctx *ctx, const struct targets *t);

static id<MTLTexture> like_fb0(struct mgl_ctx *ctx, MTLPixelFormat format, int samples)
{
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format width:(NSUInteger)ctx->fb0_width
                                                                                height:(NSUInteger)ctx->fb0_height mipmapped:NO];
    if (samples > 1) d.textureType = MTLTextureType2DMultisample, d.sampleCount = (NSUInteger)samples;
    d.usage = MTLTextureUsageRenderTarget | (samples > 1 ? 0 : MTLTextureUsageShaderRead);
    d.storageMode = MTLStorageModePrivate;
    return [ctx->device newTextureWithDescriptor:d];
}

static void clear_picture(struct mgl_ctx *ctx, id<MTLTexture> t)
{
    mgl_end_blit(ctx);
    @autoreleasepool {
        MTLRenderPassDescriptor *d = [MTLRenderPassDescriptor renderPassDescriptor];
        d.colorAttachments[0].texture = t;
        d.colorAttachments[0].loadAction = MTLLoadActionClear;
        d.colorAttachments[0].storeAction = MTLStoreActionStore;
        [[mgl_command_buffer(ctx) renderCommandEncoderWithDescriptor:d] endEncoding];
    }
}

static void copy_to_front(struct mgl_ctx *ctx)
{
    [mgl_blit_encoder(ctx) copyFromTexture:ctx->fb0_color toTexture:ctx->fb0_other[0]];
    ctx->fb0_ms_stale[1] = 1;
}

/* What is on the screen is the last picture handed over. It is still in the back buffer, unless the program has started on
   the next one: then it is the one that waits for the display. */
static void fill_front(struct mgl_ctx *ctx)
{
    id<MTLTexture> last = ctx->fb0_drawn ? mgl_last_shown(ctx) : nil, front = ctx->fb0_other[0];
    if (!last) {
        copy_to_front(ctx);
        return;
    }
    int w = (int)last.width, h = (int)last.height, fw = (int)front.width, fh = (int)front.height;
    draw_blit(ctx, last, 0, 0, front, 0, 0, 0, 0, w, h, 0, fh, fw, 0, w == fw && h == fh ? GL_NEAREST : GL_LINEAR, NULL, NULL);
}

static void need_buffer(struct mgl_ctx *ctx, int k)
{
    if (k == 2) ctx->front_idle = 0;
    if (k < 2 || ctx->fb0_other[k - 2] || !ctx->fb0_color) return;
    finish_drawing(ctx);
    ctx->fb0_other[k - 2] = like_fb0(ctx, ctx->fb0_color.pixelFormat, 1);
    if (ctx->fb0_ms) ctx->fb0_other_ms[k - 2] = like_fb0(ctx, ctx->fb0_color.pixelFormat, ctx->fb0_samples);
    ctx->fb0_ms_stale[k - 1] = 1;
    if (k == 2) fill_front(ctx);
    else clear_picture(ctx, ctx->fb0_other[k - 2]);
    ctx->pass_dirty = 1;
}

static void drop_buffer(struct mgl_ctx *ctx, int k)
{
    [ctx->fb0_other[k - 2] release];
    [ctx->fb0_other_ms[k - 2] release];
    ctx->fb0_other[k - 2] = ctx->fb0_other_ms[k - 2] = nil;
    ctx->pass_dirty = 1;
}

void mgl_drop_other_buffers(struct mgl_ctx *ctx)
{
    for (int k = 2; k < 7; ++k) drop_buffer(ctx, k);
    ctx->front_drawn = 0;
}

/* a picture is handed over: a program that stopped using the front buffer no longer pays for it */
void mgl_front_follows(struct mgl_ctx *ctx)
{
    if (!ctx->fb0_other[0] || ctx->front_shown) return;
    finish_drawing(ctx);
    if (++ctx->front_idle > 120 && fb0_number(ctx, ctx->default_fb.draw_buffers[0]) != 2) drop_buffer(ctx, 2);
    else copy_to_front(ctx);
}

int mgl_draw_sample_buffers(struct mgl_ctx *ctx)
{
    struct targets t;
    if (ctx->surface_pending) mgl_apply_surface(ctx);
    compute_targets(ctx, &t);
    return sample_count(ctx, &t);
}

/* Counts the clears that were put off until something reads the texture, in all contexts. */
static unsigned put_off_clears;

static void note_clear_put_off(void) { __atomic_fetch_add(&put_off_clears, 1, __ATOMIC_RELEASE); }

void mgl_textures_changed(void) { note_clear_put_off(); }

static int defer_clears(struct mgl_ctx *ctx, struct targets *t)
{
    if (t->fb0_color || t->fb0_depth) return 0;
    for (int k = 0; k < MGL_DRAW_BUFFERS; ++k) {
        if (!(ctx->load.color_mask & (1u << k))) continue;
        struct mgl_texture *x = t->color[k].texture;
        if (!x || ((x->clear.color || x->clear.depth || x->clear.stencil) &&
                   (x->clear.level != t->color[k].level || x->clear.layer != t->color[k].layer)))
            return 0;
    }
    struct mgl_pass_target *ds[2] = {&t->depth, &t->stencil};
    for (int k = 0; k < 2; ++k) {
        if (!(k ? ctx->load.has_stencil : ctx->load.has_depth)) continue;
        struct mgl_texture *x = ds[k]->texture;
        if (!x || ((x->clear.color || x->clear.depth || x->clear.stencil) &&
                   (x->clear.level != ds[k]->level || x->clear.layer != ds[k]->layer)))
            return 0;
    }
    for (int k = 0; k < MGL_DRAW_BUFFERS; ++k) {
        if (!(ctx->load.color_mask & (1u << k))) continue;
        struct mgl_texture *x = t->color[k].texture;
        x->twin_fresh = 0;
        x->clear.color = 1;
        x->clear.level = t->color[k].level;
        x->clear.layer = t->color[k].layer;
        memcpy(x->clear.value, ctx->load.color[k], sizeof(x->clear.value));
    }
    if (ctx->load.has_depth) {
        struct mgl_texture *x = t->depth.texture;
        x->twin_fresh = 0;
        x->clear.depth = 1;
        x->clear.level = t->depth.level;
        x->clear.layer = t->depth.layer;
        x->clear.depth_value = ctx->load.depth;
    }
    if (ctx->load.has_stencil) {
        struct mgl_texture *x = t->stencil.texture;
        x->twin_fresh = 0;
        x->clear.stencil = 1;
        x->clear.level = t->stencil.level;
        x->clear.layer = t->stencil.layer;
        x->clear.stencil_value = ctx->load.stencil;
    }
    ctx->load.pending = 0;
    ctx->load.color_mask = 0;
    ctx->load.has_depth = ctx->load.has_stencil = 0;
    note_clear_put_off();
    return 1;
}

static int has_srgb(const struct targets *t)
{
    for (int k = 0; k < MGL_DRAW_BUFFERS; ++k)
        if (t->color[k].texture && linear_of(t->color[k].texture->format) != MTLPixelFormatInvalid) return 1;
    return 0;
}

static int writes_color(struct mgl_ctx *ctx)
{
    const struct targets *t = ctx_targets(ctx);
    for (int k = 0; k < MGL_DRAW_BUFFERS; ++k)
        if (t->color[k].texture && ctx->blend[k].mask) return 1;
    return 0;
}

static void note_extent(struct mgl_ctx *ctx, GLint x, GLint y, GLint w, GLint h)
{
    if (!ctx->whole[1] || x || y || w != ctx->whole[0]) return;
    ctx->drew_whole |= h == ctx->whole[1];
    ctx->drew_cut |= h == ctx->cut_height;
}

/* Turning sRGB on or off is a new pass only for something that writes colors. */
static void settle(struct mgl_ctx *ctx, int colors)
{
    if (ctx->full_view) mgl_fill_view(ctx);
    if (ctx->surface_pending) mgl_apply_surface(ctx);
    if (!ctx->draw_fb->name && !ctx->showing) {
        GLenum buffer = ctx->default_fb.draw_buffers[0];
        int into = fb0_number(ctx, buffer);
        need_buffer(ctx, into);
        if (into == 2) ctx->front_drawn = 1;
        if (draws_both(ctx)) ctx->front_drawn = 2;
        if (into == 1) {
            ctx->fb0_drawn = 1;
            ctx->fine_shown = 0;
        }
    }
    if (!ctx->pass_dirty && !(ctx->srgb_late && (colors || !ctx->pass_open))) {
        /* another context can have given a texture another size */
        if (!ctx->pass_open) pass_size(ctx, ctx_targets(ctx), &ctx->pass_width, &ctx->pass_height);
        return;
    }
    struct targets fresh;
    compute_targets(ctx, &fresh);
    struct targets *old = ctx_targets(ctx);
    ctx->srgb_late = 0;
    if (fresh.srgb != old->srgb && ctx->pass_open) {
        int srgb = old->srgb, plain = !has_srgb(&fresh);
        if (plain || !colors) {
            old->srgb = fresh.srgb;
            int same = same_targets(&fresh, old);
            if (!plain || !same) old->srgb = srgb;
            if (same) {
                ctx->pass_dirty = 0;
                ctx->srgb_late = !plain;
                return;
            }
        }
    }
    ctx->pass_dirty = 0;
    if (same_targets(&fresh, old) && (ctx->pass_open || ctx->load.pending)) {
        /* what a clear waits for can have another size by now */
        if (!ctx->pass_open) pass_size(ctx, old, &ctx->pass_width, &ctx->pass_height);
        return;
    }
    if (ctx->pass_open) mgl_end_pass(ctx);
    else if (ctx->load.pending && !defer_clears(ctx, old)) {
        begin_encoder(ctx);
        mgl_end_pass(ctx);
    }
    take_targets(ctx, &fresh);
    ++ctx->targets_serial;
    pass_size(ctx, old, &ctx->pass_width, &ctx->pass_height);
}

static void settle_targets(struct mgl_ctx *ctx) { settle(ctx, 1); }

static void set_slice(MTLRenderPassAttachmentDescriptor *d, id<MTLTexture> tex, const struct mgl_pass_target *t)
{
    d.texture = tex;
    d.level = (NSUInteger)t->level;
    if (tex.textureType == MTLTextureType3D) d.depthPlane = (NSUInteger)t->layer;
    else d.slice = (NSUInteger)t->layer;
}

static void clear_put_off(struct mgl_ctx *ctx, struct mgl_texture *t);

static void flush_mismatched(struct mgl_ctx *ctx, struct mgl_pass_target *pt)
{
    struct mgl_texture *x = pt->texture;
    if (x && (x->clear.color || x->clear.depth || x->clear.stencil) && (x->clear.level != pt->level || x->clear.layer != pt->layer))
        clear_put_off(ctx, x);
}

/* what was copied into the plain buffer goes back to where the samples are */
static void refill_samples(struct mgl_ctx *ctx, int k)
{
    id<MTLTexture> from = fb0_pixels(ctx, k), to = fb0_samples(ctx, k);
    if (!ctx->fb0_ms_stale[k - 1]) return;
    ctx->fb0_ms_stale[k - 1] = 0;
    if (!to || (ctx->load.pending && (ctx->load.color_mask & 1))) return;
    int w = ctx->fb0_width, h = ctx->fb0_height, pending = ctx->load.pending;
    ctx->load.pending = 0;
    draw_blit(ctx, from, 0, 0, to, 0, 0, 0, 0, w, h, 0, 0, w, h, GL_NEAREST, NULL, NULL);
    ctx->load.pending = pending;
}

static void begin_encoder(struct mgl_ctx *ctx)
{
    struct targets *t = ctx_targets(ctx);
    if (t->fb0_color) refill_samples(ctx, t->fb0_color);
    for (int k = 0; k < MGL_DRAW_BUFFERS; ++k) flush_mismatched(ctx, &t->color[k]);
    flush_mismatched(ctx, &t->depth);
    flush_mismatched(ctx, &t->stencil);
    int record = mgl_ahead_starts(ctx) && !ctx->enc;
    if (record || (ctx->flush_soon && ctx->cmd && !ctx->enc)) {
        ctx->flush_soon = 0;
        int pending = ctx->load.pending;
        ctx->load.pending = 0;
        mgl_flush(ctx);
        ctx->load.pending = pending;
        if (record) mgl_ahead_frame(ctx);
    }
    if (ctx->exec && ctx->exec == ctx->ahead_exec) mgl_ahead_frame(ctx);
    mgl_command_buffer(ctx);
    ctx->pass_depth = ctx->pass_stencil = 0;
    memset(&ctx->known, 0, sizeof(ctx->known));
    memset(&ctx->tail, 0, sizeof(ctx->tail));
    @autoreleasepool {
        MTLRenderPassDescriptor *d = [MTLRenderPassDescriptor renderPassDescriptor];
        int any = 0;
        ctx->pass_id++;
        for (int k = 0; k < MGL_DRAW_BUFFERS; ++k) {
            id<MTLTexture> tex = target_texture(ctx, &t->color[k], k == 0 ? t->fb0_color : 0, 0);
            if (!tex) continue;
            MTLRenderPassColorAttachmentDescriptor *c = d.colorAttachments[(NSUInteger)k];
            if (k == 0 && t->fb0_color) c.texture = tex;
            else set_slice(c, tex, &t->color[k]);
            struct mgl_texture *x = t->color[k].texture;
            if (ctx->load.pending && (ctx->load.color_mask & (1u << k))) {
                c.loadAction = MTLLoadActionClear;
                c.clearColor = MTLClearColorMake(ctx->load.color[k][0], ctx->load.color[k][1], ctx->load.color[k][2], ctx->load.color[k][3]);
                if (x) x->clear.color = 0;
            } else if (x && x->clear.color) {
                c.loadAction = MTLLoadActionClear;
                c.clearColor = MTLClearColorMake(x->clear.value[0], x->clear.value[1], x->clear.value[2], x->clear.value[3]);
                x->clear.color = 0;
            } else {
                c.loadAction = MTLLoadActionLoad;
            }
            c.storeAction = MTLStoreActionStore;
            if (k == 0 && t->fb0_color && tex.sampleCount > 1) {
                c.resolveTexture = fb0_pixels(ctx, t->fb0_color);
                c.storeAction = MTLStoreActionStoreAndMultisampleResolve;
            }
            int guess = x && x->resolve_count ? (x->resolve_last + 1) % x->resolve_count : -1;
            if (guess >= 0 && tex.sampleCount > 1 && x->resolve_ring[guess].pixelFormat == tex.pixelFormat &&
                !(k == 0 && t->fb0_color) && k < 8) {
                id<MTLTexture> into = x->resolve_ring[guess];
                c.resolveTexture = into;
                c.resolveLevel = (NSUInteger)x->resolve_at[guess][0];
                if (into.textureType == MTLTextureType3D) c.resolveDepthPlane = (NSUInteger)x->resolve_at[guess][1];
                else c.resolveSlice = (NSUInteger)x->resolve_at[guess][1];
                c.storeAction = MTLStoreActionUnknown;
                ctx->deferred_store |= 1u << k;
                ctx->pass_resolve[k] = x;
            }
            if (x) {
                x->used_serial = ctx->serial;
                mgl_texture_drawn(ctx, x);
            }
            any = 1;
        }
        id<MTLTexture> depth = target_texture(ctx, &t->depth, t->fb0_depth, 1);
        id<MTLTexture> stencil = t->fb0_depth ? (mgl_format_has_stencil(ctx->fb0_depth_format) ? ctx->fb0_depth : nil)
                                              : target_texture(ctx, &t->stencil, 0, 1);
        if (depth && depth.pixelFormat != MTLPixelFormatStencil8) {
            MTLRenderPassDepthAttachmentDescriptor *a = d.depthAttachment;
            if (t->fb0_depth) a.texture = depth;
            else set_slice(a, depth, &t->depth);
            struct mgl_texture *x = t->depth.texture;
            if (x) {
                x->used_serial = ctx->serial;
                mgl_texture_drawn(ctx, x);
            }
            if (ctx->load.pending && ctx->load.has_depth) {
                a.loadAction = MTLLoadActionClear;
                a.clearDepth = ctx->load.depth;
                if (x) x->clear.depth = 0;
            } else if (x && x->clear.depth) {
                a.loadAction = MTLLoadActionClear;
                a.clearDepth = x->clear.depth_value;
                x->clear.depth = 0;
            } else {
                a.loadAction = MTLLoadActionLoad;
            }
            ctx->known.depth = a.loadAction == MTLLoadActionClear;
            ctx->known.depth_value = a.clearDepth;
            a.storeAction = MTLStoreActionUnknown;
            ctx->pass_depth = 1;
            any = 1;
        }
        if (stencil && mgl_format_has_stencil(stencil.pixelFormat)) {
            MTLRenderPassStencilAttachmentDescriptor *a = d.stencilAttachment;
            if (t->fb0_depth) a.texture = stencil;
            else set_slice(a, stencil, t->stencil.texture ? &t->stencil : &t->depth);
            struct mgl_texture *x = t->stencil.texture ? t->stencil.texture : t->depth.texture;
            if (x) {
                x->used_serial = ctx->serial;
                mgl_texture_drawn(ctx, x);
            }
            if (ctx->load.pending && ctx->load.has_stencil) {
                a.loadAction = MTLLoadActionClear;
                a.clearStencil = (uint32_t)ctx->load.stencil;
                if (x) x->clear.stencil = 0;
            } else if (x && x->clear.stencil) {
                a.loadAction = MTLLoadActionClear;
                a.clearStencil = (uint32_t)x->clear.stencil_value;
                x->clear.stencil = 0;
            } else {
                a.loadAction = MTLLoadActionLoad;
            }
            ctx->known.stencil = a.loadAction == MTLLoadActionClear;
            ctx->known.stencil_value = (GLint)(a.clearStencil & 0xff);
            a.storeAction = MTLStoreActionUnknown;
            ctx->pass_stencil = 1;
            any = 1;
        }
        if (!any) {
            d.renderTargetWidth = (NSUInteger)(ctx->pass_width > 0 ? ctx->pass_width : 1);
            d.renderTargetHeight = (NSUInteger)(ctx->pass_height > 0 ? ctx->pass_height : 1);
            d.defaultRasterSampleCount = 1;
        }
        if (!ctx->visibility) ctx->visibility = [ctx->device newBufferWithLength:VISIBILITY_SLOTS * 8 options:MTLResourceStorageModeShared];
        d.visibilityResultBuffer = ctx->visibility;
        if (ctx->blit) {
            [ctx->blit endEncoding];
            [ctx->blit release];
            ctx->blit = nil;
        }
        ctx->enc = [[mgl_command_buffer(ctx) renderCommandEncoderWithDescriptor:d] retain];
        memset(&ctx->bound, 0, sizeof(ctx->bound));
        for (int k = 0; k < MGL_DRAW_BUFFERS; ++k) {
            [ctx->dbg_color[k] release];
            ctx->dbg_color[k] = [d.colorAttachments[(NSUInteger)k].texture retain];
        }
        [ctx->dbg_depth release];
        ctx->dbg_depth = [d.depthAttachment.texture retain];
        ctx->pass_draws = 0;
        char names[128];
        int at = 0;
        names[0] = 0;
        for (int k = 0; k < MGL_DRAW_BUFFERS && at < 100; ++k)
            if (t->color[k].texture)
                at += snprintf(names + at, sizeof(names) - (size_t)at, "c%d=%s%x/%d ", k, t->color[k].texture->is_renderbuffer ? "rb" : "t",
                               t->color[k].texture->name, t->color[k].layer);
        if (t->depth.texture && at < 100)
            snprintf(names + at, sizeof(names) - (size_t)at, "d=%s%x", t->depth.texture->is_renderbuffer ? "rb" : "t", t->depth.texture->name);
        if (t->fb0_color) snprintf(names, sizeof(names), "fb0");
        mgl_debug_targets(ctx, names);
        if (mgl_gpu_passes()) {
            id<MTLTexture> c0 = d.colorAttachments[0].texture, dt = d.depthAttachment.texture;
            mgl_gpu_note(ctx, "[%s %lux%lu x%lu c0 %lu %s d %lu %s ", names, (unsigned long)(c0 ? c0.width : dt.width),
                         (unsigned long)(c0 ? c0.height : dt.height), (unsigned long)(c0 ? c0.sampleCount : dt.sampleCount),
                         (unsigned long)c0.pixelFormat,
                         d.colorAttachments[0].loadAction == MTLLoadActionLoad ? "load" : "noload",
                         (unsigned long)dt.pixelFormat, d.depthAttachment.loadAction == MTLLoadActionLoad ? "load" : "noload");
        }
    }
    if (ctx->load.pending) mark_all_written(ctx);
    ctx->load.pending = 0;
    ctx->load.color_mask = 0;
    ctx->load.has_depth = ctx->load.has_stencil = 0;
    ctx->pass_open = 1;
    ctx->dirty = MGL_DIRTY_ALL;
    ctx->bound_pipeline = nil;
    ctx->bound_ds = nil;
    ctx->visibility_on = 0;
    for (int k = 0; k < 4; ++k)
        if (ctx->active_query[k]) {
            struct mgl_query *q = ctx->active_query[k];
            mgl_query_continue(ctx, q);
        }
}

static void ensure_pass(struct mgl_ctx *ctx, int colors)
{
    settle(ctx, colors);
    if (!ctx->pass_open) begin_encoder(ctx);
}

void mgl_ensure_pass(struct mgl_ctx *ctx) { ensure_pass(ctx, 1); }

/* pipelines */

struct attr_key {
    uint8_t format, step, buffer;
    uint8_t pad;
    uint32_t stride, rate, offset;
};

struct pipeline_key {
    void *program, *fragment;
    unsigned serial, fragment_serial;
    MTLPixelFormat color[MGL_DRAW_BUFFERS];
    MTLPixelFormat depth, stencil;
    int samples;
    int alpha_to_coverage;
    int alpha_test;
    int coverage, alpha_to_one, points, clip;
    unsigned variant;
    struct {
        uint8_t enabled, mask;
        uint16_t eq_rgb, eq_alpha, src_rgb, dst_rgb, src_alpha, dst_alpha;
    } blend[MGL_DRAW_BUFFERS];
    struct attr_key attrs[MGL_ATTRIBS];
};

/* The pipelines looked up last; programs often go back and forth between a few. */
enum { PIPELINE_MEMOS = 4 };

struct pipeline_memo {
    unsigned last;
    struct pipeline_key key[PIPELINE_MEMOS];
    id<MTLRenderPipelineState> state[PIPELINE_MEMOS];
};

static MTLBlendOperation blend_op(GLenum e)
{
    switch (e) {
    case GL_FUNC_SUBTRACT: return MTLBlendOperationSubtract;
    case GL_FUNC_REVERSE_SUBTRACT: return MTLBlendOperationReverseSubtract;
    case GL_MIN: return MTLBlendOperationMin;
    case GL_MAX: return MTLBlendOperationMax;
    default: return MTLBlendOperationAdd;
    }
}

static MTLBlendFactor blend_factor(GLenum f)
{
    switch (f) {
    case GL_ZERO: return MTLBlendFactorZero;
    case GL_ONE: return MTLBlendFactorOne;
    case GL_SRC_COLOR: return MTLBlendFactorSourceColor;
    case GL_ONE_MINUS_SRC_COLOR: return MTLBlendFactorOneMinusSourceColor;
    case GL_DST_COLOR: return MTLBlendFactorDestinationColor;
    case GL_ONE_MINUS_DST_COLOR: return MTLBlendFactorOneMinusDestinationColor;
    case GL_SRC_ALPHA: return MTLBlendFactorSourceAlpha;
    case GL_ONE_MINUS_SRC_ALPHA: return MTLBlendFactorOneMinusSourceAlpha;
    case GL_DST_ALPHA: return MTLBlendFactorDestinationAlpha;
    case GL_ONE_MINUS_DST_ALPHA: return MTLBlendFactorOneMinusDestinationAlpha;
    case GL_CONSTANT_COLOR: return MTLBlendFactorBlendColor;
    case GL_ONE_MINUS_CONSTANT_COLOR: return MTLBlendFactorOneMinusBlendColor;
    case GL_CONSTANT_ALPHA: return MTLBlendFactorBlendAlpha;
    case GL_ONE_MINUS_CONSTANT_ALPHA: return MTLBlendFactorOneMinusBlendAlpha;
    case GL_SRC_ALPHA_SATURATE: return MTLBlendFactorSourceAlphaSaturated;
    case GL_SRC1_COLOR: return MTLBlendFactorSource1Color;
    case GL_ONE_MINUS_SRC1_COLOR: return MTLBlendFactorOneMinusSource1Color;
    case GL_SRC1_ALPHA: return MTLBlendFactorSource1Alpha;
    case GL_ONE_MINUS_SRC1_ALPHA: return MTLBlendFactorOneMinusSource1Alpha;
    default: return MTLBlendFactorOne;
    }
}

static MTLVertexFormat vertex_format(const struct mgl_attrib *a)
{
    int n = a->size == GL_BGRA ? 4 : a->size;
    int norm = a->normalized && !a->integer;
    int i = a->integer;
    if (a->size == GL_BGRA && a->type == GL_UNSIGNED_BYTE) return MTLVertexFormatUChar4Normalized_BGRA;
    switch (a->type) {
    case GL_FLOAT: {
        static const MTLVertexFormat f[5] = {MTLVertexFormatInvalid, MTLVertexFormatFloat, MTLVertexFormatFloat2, MTLVertexFormatFloat3, MTLVertexFormatFloat4};
        return n >= 1 && n <= 4 ? f[n] : MTLVertexFormatInvalid;
    }
    case GL_HALF_FLOAT: {
        static const MTLVertexFormat f[5] = {MTLVertexFormatInvalid, MTLVertexFormatHalf, MTLVertexFormatHalf2, MTLVertexFormatHalf3, MTLVertexFormatHalf4};
        return n >= 1 && n <= 4 ? f[n] : MTLVertexFormatInvalid;
    }
    case GL_UNSIGNED_BYTE: {
        static const MTLVertexFormat fn[5] = {MTLVertexFormatInvalid, MTLVertexFormatUCharNormalized, MTLVertexFormatUChar2Normalized, MTLVertexFormatUChar3Normalized, MTLVertexFormatUChar4Normalized};
        static const MTLVertexFormat fi[5] = {MTLVertexFormatInvalid, MTLVertexFormatUChar, MTLVertexFormatUChar2, MTLVertexFormatUChar3, MTLVertexFormatUChar4};
        if (n < 1 || n > 4) return MTLVertexFormatInvalid;
        return norm ? fn[n] : fi[n];
    }
    case GL_BYTE: {
        static const MTLVertexFormat fn[5] = {MTLVertexFormatInvalid, MTLVertexFormatCharNormalized, MTLVertexFormatChar2Normalized, MTLVertexFormatChar3Normalized, MTLVertexFormatChar4Normalized};
        static const MTLVertexFormat fi[5] = {MTLVertexFormatInvalid, MTLVertexFormatChar, MTLVertexFormatChar2, MTLVertexFormatChar3, MTLVertexFormatChar4};
        if (n < 1 || n > 4) return MTLVertexFormatInvalid;
        return norm ? fn[n] : fi[n];
    }
    case GL_UNSIGNED_SHORT: {
        static const MTLVertexFormat fn[5] = {MTLVertexFormatInvalid, MTLVertexFormatUShortNormalized, MTLVertexFormatUShort2Normalized, MTLVertexFormatUShort3Normalized, MTLVertexFormatUShort4Normalized};
        static const MTLVertexFormat fi[5] = {MTLVertexFormatInvalid, MTLVertexFormatUShort, MTLVertexFormatUShort2, MTLVertexFormatUShort3, MTLVertexFormatUShort4};
        if (n < 1 || n > 4) return MTLVertexFormatInvalid;
        return norm ? fn[n] : fi[n];
    }
    case GL_SHORT: {
        static const MTLVertexFormat fn[5] = {MTLVertexFormatInvalid, MTLVertexFormatShortNormalized, MTLVertexFormatShort2Normalized, MTLVertexFormatShort3Normalized, MTLVertexFormatShort4Normalized};
        static const MTLVertexFormat fi[5] = {MTLVertexFormatInvalid, MTLVertexFormatShort, MTLVertexFormatShort2, MTLVertexFormatShort3, MTLVertexFormatShort4};
        if (n < 1 || n > 4) return MTLVertexFormatInvalid;
        return norm ? fn[n] : fi[n];
    }
    case GL_UNSIGNED_INT: {
        static const MTLVertexFormat f[5] = {MTLVertexFormatInvalid, MTLVertexFormatUInt, MTLVertexFormatUInt2, MTLVertexFormatUInt3, MTLVertexFormatUInt4};
        return n >= 1 && n <= 4 && (i || !norm) ? f[n] : MTLVertexFormatInvalid;
    }
    case GL_INT: {
        static const MTLVertexFormat f[5] = {MTLVertexFormatInvalid, MTLVertexFormatInt, MTLVertexFormatInt2, MTLVertexFormatInt3, MTLVertexFormatInt4};
        return n >= 1 && n <= 4 ? f[n] : MTLVertexFormatInvalid;
    }
    case GL_INT_2_10_10_10_REV: return norm ? MTLVertexFormatInt1010102Normalized : MTLVertexFormatInvalid;
    case GL_UNSIGNED_INT_2_10_10_10_REV: return norm ? MTLVertexFormatUInt1010102Normalized : MTLVertexFormatInvalid;
    default: return MTLVertexFormatInvalid;
    }
}

static int natural_stride(const struct mgl_attrib *a)
{
    int n = a->size == GL_BGRA ? 4 : a->size;
    switch (a->type) {
    case GL_UNSIGNED_BYTE: case GL_BYTE: return n;
    case GL_UNSIGNED_SHORT: case GL_SHORT: case GL_HALF_FLOAT: return 2 * n;
    case GL_INT_2_10_10_10_REV: case GL_UNSIGNED_INT_2_10_10_10_REV: return 4;
    default: return 4 * n;
    }
}

static MTLPixelFormat color_format(struct mgl_ctx *ctx, const struct targets *t, int k)
{
    if (k == 0 && t->fb0_color) return ctx->fb0_color.pixelFormat;
    if (!t->color[k].texture) return MTLPixelFormatInvalid;
    MTLPixelFormat f = t->color[k].texture->format;
    if (!t->srgb && linear_of(f) != MTLPixelFormatInvalid) return linear_of(f);
    return f;
}

static int sample_count(struct mgl_ctx *ctx, const struct targets *t)
{
    if (t->fb0_color || t->fb0_depth) return ctx->fb0_ms ? ctx->fb0_samples : 1;
    for (int k = 0; k < MGL_DRAW_BUFFERS; ++k)
        if (t->color[k].texture) return t->color[k].texture->samples > 1 ? t->color[k].texture->samples : 1;
    if (t->depth.texture) return t->depth.texture->samples > 1 ? t->depth.texture->samples : 1;
    return 1;
}

static int integer_format(MTLPixelFormat f)
{
    switch (f) {
    case MTLPixelFormatR8Uint: case MTLPixelFormatR8Sint: case MTLPixelFormatR16Uint: case MTLPixelFormatR16Sint:
    case MTLPixelFormatR32Uint: case MTLPixelFormatR32Sint: case MTLPixelFormatRG8Uint: case MTLPixelFormatRG8Sint:
    case MTLPixelFormatRG16Uint: case MTLPixelFormatRG16Sint: case MTLPixelFormatRG32Uint: case MTLPixelFormatRG32Sint:
    case MTLPixelFormatRGBA8Uint: case MTLPixelFormatRGBA8Sint: case MTLPixelFormatRGBA16Uint: case MTLPixelFormatRGBA16Sint:
    case MTLPixelFormatRGBA32Uint: case MTLPixelFormatRGBA32Sint: case MTLPixelFormatRGB10A2Uint:
        return 1;
    default:
        return 0;
    }
}

static MTLPixelFormat depth_format(struct mgl_ctx *ctx, const struct targets *t)
{
    if (t->fb0_depth) return ctx->fb0_depth ? ctx->fb0_depth_format : MTLPixelFormatInvalid;
    if (t->depth.texture && t->depth.texture->format != MTLPixelFormatStencil8) return t->depth.texture->format;
    return MTLPixelFormatInvalid;
}

static MTLPixelFormat stencil_format(struct mgl_ctx *ctx, const struct targets *t)
{
    if (t->fb0_depth) return ctx->fb0_depth && mgl_format_has_stencil(ctx->fb0_depth_format) ? ctx->fb0_depth_format : MTLPixelFormatInvalid;
    struct mgl_texture *s = t->stencil.texture ? t->stencil.texture : NULL;
    if (s && mgl_format_has_stencil(s->format)) return s->format;
    return MTLPixelFormatInvalid;
}

/* A shader expects an array to start at least as aligned as its stride is; the rest of the offset goes into the pipeline. */
static inline uint32_t odd_offset(const struct mgl_attrib *a)
{
    uint32_t stride = (uint32_t)(a->stride ? a->stride : natural_stride(a));
    return a->offset & ((stride & -stride) - 1) & 3 ? (uint32_t)(a->offset & 3) : 0;
}

static inline void fill_attrs(struct mgl_ctx *ctx, struct mgl_program *p, struct attr_key *attrs)
{
    for (int k = 0; k < p->sl.nattributes; ++k) {
        int loc = p->sl.attributes[k].location;
        if (loc < 0 || loc >= MGL_ATTRIBS) continue;
        const struct mgl_attrib *a = &ctx->vao->attribs[loc];
        if (a->enabled && a->buffer) {
            attrs[loc].format = (uint8_t)vertex_format(a);
            attrs[loc].stride = (uint32_t)(a->stride ? a->stride : natural_stride(a));
            attrs[loc].offset = odd_offset(a);
            attrs[loc].step = a->divisor ? 2 : 1;
            attrs[loc].rate = a->divisor;
        } else {
            attrs[loc].format = (uint8_t)(p->sl.attributes[k].kind == GL_INT ? MTLVertexFormatInt4
                                          : p->sl.attributes[k].kind == GL_UNSIGNED_INT ? MTLVertexFormatUInt4
                                                                                         : MTLVertexFormatFloat4);
            attrs[loc].stride = 16;
            attrs[loc].step = 3;
        }
        attrs[loc].buffer = (uint8_t)(MGL_VERTEX_BUFFER_TOP - loc);
    }
}

static MTLVertexDescriptor *vertex_descriptor(const struct attr_key *attrs)
{
    MTLVertexDescriptor *v = [MTLVertexDescriptor vertexDescriptor];
    for (int loc = 0; loc < MGL_ATTRIBS; ++loc) {
        if (!attrs[loc].format) continue;
        v.attributes[(NSUInteger)loc].format = (MTLVertexFormat)attrs[loc].format;
        v.attributes[(NSUInteger)loc].offset = attrs[loc].offset;
        v.attributes[(NSUInteger)loc].bufferIndex = attrs[loc].buffer;
        MTLVertexBufferLayoutDescriptor *l = v.layouts[attrs[loc].buffer];
        l.stride = attrs[loc].step == 3 ? 16 : attrs[loc].stride;
        if (attrs[loc].step == 3) {
            l.stepFunction = MTLVertexStepFunctionConstant;
            l.stepRate = 0;
        } else if (attrs[loc].step == 2) {
            l.stepFunction = MTLVertexStepFunctionPerInstance;
            l.stepRate = attrs[loc].rate;
        }
    }
    return v;
}

static int logic_format(MTLPixelFormat f)
{
    switch (f) {
    case MTLPixelFormatRGBA8Unorm: case MTLPixelFormatRGBA8Unorm_sRGB: case MTLPixelFormatBGRA8Unorm: case MTLPixelFormatBGRA8Unorm_sRGB:
    case MTLPixelFormatR8Unorm: case MTLPixelFormatRG8Unorm: case MTLPixelFormatRGB10A2Unorm: case MTLPixelFormatB5G6R5Unorm:
    case MTLPixelFormatBGR5A1Unorm: case MTLPixelFormatA1BGR5Unorm: case MTLPixelFormatABGR4Unorm: return 1;
    default: return 0;
    }
}

static int usable(struct mgl_program *p);

/* Some games make their programs again with each level. The pipelines of the old ones are never found again, so now and then they go.
   What is recorded or on its way to the GPU keeps those it needs. */
static void drop_gone_pipelines(struct mgl_ctx *ctx)
{
    enum { MANY = 64 };
    unsigned now = mgl_program_serials_gone();
    if (now - ctx->pipes_checked < MANY) return;
    ctx->pipes_checked = now;
    mgl_cache_drop_gone(&ctx->pipe_cache);
    if (ctx->pipeline_memo) memset(ctx->pipeline_memo, 0, sizeof(struct pipeline_memo));
    ctx->bound_pipeline = nil; /* another one may get its address */
    ctx->dirty |= MGL_DIRTY_PIPELINE;
}

static id<MTLRenderPipelineState> pipeline(struct mgl_ctx *ctx, struct mgl_program *p, struct mgl_program *fp,
                                           const struct targets *t)
{
    struct pipeline_key key;
    memset(&key, 0, sizeof(key));
    key.program = p;
    key.serial = p->serial;
    key.fragment = fp;
    key.fragment_serial = fp ? fp->serial : 0;
    for (int k = 0; k < MGL_DRAW_BUFFERS; ++k) {
        key.color[k] = color_format(ctx, t, k);
        if (key.color[k] == MTLPixelFormatInvalid) continue;
        const struct mgl_blend *b = &ctx->blend[k];
        key.blend[k].enabled = (uint8_t)(b->enabled && !integer_format(key.color[k]));
        key.blend[k].mask = b->mask;
        if (key.blend[k].enabled) {
            key.blend[k].eq_rgb = (uint16_t)b->eq_rgb;
            key.blend[k].eq_alpha = (uint16_t)b->eq_alpha;
            key.blend[k].src_rgb = (uint16_t)b->src_rgb;
            key.blend[k].dst_rgb = (uint16_t)b->dst_rgb;
            key.blend[k].src_alpha = (uint16_t)b->src_alpha;
            key.blend[k].dst_alpha = (uint16_t)b->dst_alpha;
            if (opaque(t->color[k].texture)) {
                uint16_t *factors[] = {&key.blend[k].src_rgb, &key.blend[k].dst_rgb, &key.blend[k].src_alpha, &key.blend[k].dst_alpha};
                for (int f = 0; f < 4; ++f) *factors[f] = *factors[f] == GL_DST_ALPHA ? GL_ONE : *factors[f] == GL_ONE_MINUS_DST_ALPHA || (*factors[f] == GL_SRC_ALPHA_SATURATE && f < 2) ? GL_ZERO : *factors[f];
            }
        }
    }
    key.depth = depth_format(ctx, t);
    key.stencil = stencil_format(ctx, t);
    key.samples = sample_count(ctx, t);
    key.alpha_to_coverage = ctx->sample_alpha && key.samples > 1 && ctx->multisample;
    key.alpha_test = (fp ? fp : p)->sl.alpha_test && ctx->alpha_variant;
    if (key.samples > 1 && ctx->multisample) {
        key.coverage = ctx->sample_coverage || ctx->sample_mask_on;
        key.alpha_to_one = ctx->sample_alpha_one;
    }
    key.variant = ctx->fragment_variant | ((fp ? fp : p)->shadows ? ctx->depth_variant : 0);
    if (key.variant & MGL_FRAGMENT_LOGIC) {
        for (int k = 0; k < MGL_DRAW_BUFFERS; ++k) memset(&key.blend[k].eq_rgb, 0, 12), key.blend[k].enabled = 0;
        if (!logic_format(key.color[0]) || (key.variant >> MGL_FRAGMENT_OP & 15) == (GL_COPY & 15) || ![ctx->device supportsFamily:MTLGPUFamilyApple1])
            key.variant &= ~(unsigned)(MGL_FRAGMENT_LOGIC | 15 << MGL_FRAGMENT_OP);
    }
    key.points = ctx->points_variant;
    key.clip = ctx->clip_form;
    fill_attrs(ctx, p, key.attrs);
    struct pipeline_memo *memo = ctx->pipeline_memo;
    if (!memo) memo = ctx->pipeline_memo = calloc(1, sizeof(*memo));
    for (unsigned k = 0; k < PIPELINE_MEMOS; ++k) {
        unsigned at = (memo->last - k) % PIPELINE_MEMOS;
        if (memo->state[at] && !memcmp(&key, &memo->key[at], sizeof(key))) return memo->state[at];
    }
    id<MTLRenderPipelineState> state = mgl_cache_get(&ctx->pipe_cache, &key, sizeof(key));
    if (state && mgl_ahead_is(state)) {
        if (ctx->exec && !mgl_ahead_done(state)) return state; /* the record waits for it */
        if (!(state = mgl_ahead_state(state))) return nil;
    }
    if (state) {
        memo->key[++memo->last % PIPELINE_MEMOS] = key;
        memo->state[memo->last % PIPELINE_MEMOS] = state;
        return state;
    }
    drop_gone_pipelines(ctx);
    int ahead = !key.points && !key.clip && mgl_ahead_on(ctx);
    ctx->ahead_wanted = 1;
    if (!ahead && !(usable(p) && (!fp || usable(fp)))) return nil;
    MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
    id<MTLFunction> points = key.points == 2 ? mgl_program_line_function(ctx, p) : key.points ? mgl_program_points(ctx, p) : nil;
    if (!points && key.clip) points = mgl_clipped_function(ctx, p);
    d.vertexFunction = points ? points : p->functions[MGL_VERTEX];
    unsigned broadcast = 0;
    for (int k = 1; k < MGL_DRAW_BUFFERS; ++k)
        if (key.color[k] != MTLPixelFormatInvalid && !integer_format(key.color[k])) broadcast |= 1u << k;
    d.fragmentFunction = fp && !ahead ? mgl_program_fragment(ctx, fp, key.alpha_test, key.depth == MTLPixelFormatInvalid, broadcast,
                                                   key.coverage ? key.samples : 0, key.variant, p)
                            : nil;
    for (int k = 0; k < MGL_DRAW_BUFFERS; ++k) {
        if (key.color[k] == MTLPixelFormatInvalid) continue;
        MTLRenderPipelineColorAttachmentDescriptor *c = d.colorAttachments[(NSUInteger)k];
        c.pixelFormat = key.color[k];
        uint8_t m = key.blend[k].mask;
        c.writeMask = (m & 1 ? MTLColorWriteMaskRed : 0) | (m & 2 ? MTLColorWriteMaskGreen : 0) |
                      (m & 4 ? MTLColorWriteMaskBlue : 0) | (m & 8 ? MTLColorWriteMaskAlpha : 0);
        if (key.blend[k].enabled) {
            c.blendingEnabled = YES;
            c.rgbBlendOperation = blend_op(key.blend[k].eq_rgb);
            c.alphaBlendOperation = blend_op(key.blend[k].eq_alpha);
            c.sourceRGBBlendFactor = blend_factor(key.blend[k].src_rgb);
            c.destinationRGBBlendFactor = blend_factor(key.blend[k].dst_rgb);
            c.sourceAlphaBlendFactor = blend_factor(key.blend[k].src_alpha);
            c.destinationAlphaBlendFactor = blend_factor(key.blend[k].dst_alpha);
        }
    }
    d.depthAttachmentPixelFormat = key.depth;
    d.stencilAttachmentPixelFormat = key.stencil;
    d.rasterSampleCount = (NSUInteger)key.samples;
    d.alphaToCoverageEnabled = key.alpha_to_coverage ? YES : NO;
    d.alphaToOneEnabled = key.alpha_to_one ? YES : NO;
    d.vertexDescriptor = key.points == 2 ? nil : vertex_descriptor(key.attrs);
    if (ahead) {
        char *text = fp ? mgl_program_fragment_text(fp, key.depth == MTLPixelFormatInvalid, broadcast, key.coverage ? key.samples : 0, key.variant, p) : NULL;
        id made = mgl_ahead_begin(ctx, d, p, fp, text, key.alpha_test);
        free(text);
        [d release];
        mgl_cache_put_for(&ctx->pipe_cache, &key, sizeof(key), made, key.serial, key.fragment_serial);
        [made release];
        return made;
    }
    NSError *error = nil;
    int work = mgl_work_begin("Metal's pipeline for %s", p->title);
    state = [ctx->device newRenderPipelineStateWithDescriptor:d error:&error];
    mgl_work_end(work, MGL_WORK_PIPELINE);
    [d release];
    if (!state) {
        mgl_log("the pipeline for %s failed: %s", p->title, error.localizedDescription.UTF8String);
        return nil;
    }
    mgl_cache_put_for(&ctx->pipe_cache, &key, sizeof(key), state, key.serial, key.fragment_serial);
    [state release];
    memo->key[++memo->last % PIPELINE_MEMOS] = key;
    memo->state[memo->last % PIPELINE_MEMOS] = state;
    return state;
}

struct ds_key {
    uint8_t depth_test, depth_write, stencil_test, pad;
    uint16_t depth_func;
    struct {
        uint16_t func, fail, zfail, zpass;
        uint32_t mask, writemask;
    } face[2];
};

static MTLStencilOperation stencil_op(GLenum op)
{
    switch (op) {
    case GL_ZERO: return MTLStencilOperationZero;
    case GL_REPLACE: return MTLStencilOperationReplace;
    case GL_INCR: return MTLStencilOperationIncrementClamp;
    case GL_DECR: return MTLStencilOperationDecrementClamp;
    case GL_INVERT: return MTLStencilOperationInvert;
    case GL_INCR_WRAP: return MTLStencilOperationIncrementWrap;
    case GL_DECR_WRAP: return MTLStencilOperationDecrementWrap;
    default: return MTLStencilOperationKeep;
    }
}

static id<MTLDepthStencilState> depth_state_for(struct mgl_ctx *ctx, const struct ds_key *key)
{
    id<MTLDepthStencilState> state = mgl_cache_get(&ctx->ds_cache, key, sizeof(*key));
    if (state) return state;
    MTLDepthStencilDescriptor *d = [MTLDepthStencilDescriptor new];
    d.depthCompareFunction = key->depth_test ? mgl_compare(key->depth_func) : MTLCompareFunctionAlways;
    d.depthWriteEnabled = key->depth_write ? YES : NO;
    if (key->stencil_test) {
        for (int f = 0; f < 2; ++f) {
            MTLStencilDescriptor *s = [MTLStencilDescriptor new];
            s.stencilCompareFunction = mgl_compare(key->face[f].func);
            s.stencilFailureOperation = stencil_op(key->face[f].fail);
            s.depthFailureOperation = stencil_op(key->face[f].zfail);
            s.depthStencilPassOperation = stencil_op(key->face[f].zpass);
            s.readMask = key->face[f].mask;
            s.writeMask = key->face[f].writemask;
            if (f == 0) d.frontFaceStencil = s;
            else d.backFaceStencil = s;
            [s release];
        }
    }
    state = [ctx->device newDepthStencilStateWithDescriptor:d];
    [d release];
    mgl_cache_put(&ctx->ds_cache, key, sizeof(*key), state);
    [state release];
    return state;
}

static void bind_coverage(struct mgl_ctx *ctx, int samples)
{
    unsigned value = (unsigned)(ctx->coverage_value * 255 + 0.5f);
    struct {
        uint32_t steps, invert, mask;
    } c = {(value * 8 * (unsigned)samples + 255) / 510, ctx->coverage_invert, ctx->sample_mask_on ? ctx->sample_mask : ~0u};
    if (!ctx->sample_coverage) c.steps = 4 * (unsigned)samples, c.invert = 0;
    [ctx->enc setFragmentBytes:&c length:sizeof(c) atIndex:MGL_COVERAGE_BUFFER];
}

static id<MTLDepthStencilState> depth_state(struct mgl_ctx *ctx, int has_depth, int has_stencil)
{
    struct ds_key key;
    memset(&key, 0, sizeof(key));
    key.depth_test = (uint8_t)(ctx->depth_test && has_depth);
    key.depth_write = (uint8_t)(key.depth_test && ctx->depth_mask);
    key.depth_func = (uint16_t)ctx->depth_func;
    key.stencil_test = (uint8_t)(ctx->stencil_test && has_stencil);
    if (key.stencil_test)
        for (int f = 0; f < 2; ++f) {
            const struct mgl_stencil_face *s = &ctx->stencil[f ? ctx->stencil_back : 0];
            key.face[f].func = (uint16_t)s->func;
            key.face[f].fail = (uint16_t)s->fail;
            key.face[f].zfail = (uint16_t)s->zfail;
            key.face[f].zpass = (uint16_t)s->zpass;
            key.face[f].mask = s->mask & 0xff;
            key.face[f].writemask = s->writemask & 0xff;
        }
    return depth_state_for(ctx, &key);
}

static id<MTLTexture> dummy_texture(struct mgl_ctx *ctx, GLenum target, int depth)
{
    static id<MTLTexture> cache[8][2];
    static id<MTLTexture> buffer_dummy;
    if (target == GL_TEXTURE_BUFFER) {
        if (!buffer_dummy) {
            id<MTLBuffer> b = [ctx->device newBufferWithLength:256 options:MTLResourceStorageModeShared];
            MTLTextureDescriptor *d = [MTLTextureDescriptor textureBufferDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float
                                                                                             width:1
                                                                                   resourceOptions:MTLResourceStorageModeShared
                                                                                             usage:MTLTextureUsageShaderRead];
            buffer_dummy = [b newTextureWithDescriptor:d offset:0 bytesPerRow:256];
            [b release];
        }
        return buffer_dummy;
    }
    int slot = target == GL_TEXTURE_3D ? 1 : target == GL_TEXTURE_CUBE_MAP ? 2 : target == GL_TEXTURE_2D_ARRAY ? 3 :
               target == GL_TEXTURE_2D_MULTISAMPLE ? 4 : target == GL_TEXTURE_1D ? 5 : 0;
    if (cache[slot][depth]) return cache[slot][depth];
    MTLTextureDescriptor *d = [MTLTextureDescriptor new];
    d.textureType = slot == 1 ? MTLTextureType3D : slot == 2 ? MTLTextureTypeCube : slot == 3 ? MTLTextureType2DArray :
                    slot == 4 ? MTLTextureType2DMultisample : MTLTextureType2D;
    d.pixelFormat = depth ? MTLPixelFormatDepth32Float : MTLPixelFormatRGBA8Unorm;
    d.width = d.height = 1;
    if (slot == 4) d.sampleCount = 4;
    d.storageMode = MTLStorageModePrivate;
    d.usage = MTLTextureUsageShaderRead;
    id<MTLTexture> t = [ctx->device newTextureWithDescriptor:d];
    [d release];
    if (slot != 4) {
        static const uint8_t black[4] = {0, 0, 0, 255};
        static const float far = 1.0f;
        id<MTLBuffer> b = [ctx->device newBufferWithBytes:depth ? (const void *)&far : (const void *)black length:4
                                                  options:MTLResourceStorageModeShared];
        id<MTLCommandBuffer> cb = [ctx->share->queue commandBuffer];
        id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
        for (NSUInteger k = 0; k < (slot == 2 ? 6u : 1u); ++k)
            [blit copyFromBuffer:b sourceOffset:0 sourceBytesPerRow:4 sourceBytesPerImage:4 sourceSize:MTLSizeMake(1, 1, 1)
                       toTexture:t destinationSlice:k destinationLevel:0 destinationOrigin:MTLOriginMake(0, 0, 0)];
        [blit endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        [b release];
    }
    cache[slot][depth] = t;
    return t;
}

static int target_slot_of(GLenum target)
{
    switch (target) {
    case GL_TEXTURE_1D: return 0;
    case GL_TEXTURE_2D: return 1;
    case GL_TEXTURE_3D: return 2;
    case GL_TEXTURE_CUBE_MAP: return 3;
    case GL_TEXTURE_RECTANGLE: return 4;
    case GL_TEXTURE_2D_ARRAY: return 5;
    case GL_TEXTURE_BUFFER: return 6;
    case GL_TEXTURE_2D_MULTISAMPLE: return 7;
    default: return 1;
    }
}

static MTLTextureSwizzle swizzle_of(GLenum s)
{
    switch (s) {
    case GL_RED: return MTLTextureSwizzleRed;
    case GL_GREEN: return MTLTextureSwizzleGreen;
    case GL_BLUE: return MTLTextureSwizzleBlue;
    case GL_ALPHA: return MTLTextureSwizzleAlpha;
    case GL_ZERO: return MTLTextureSwizzleZero;
    default: return MTLTextureSwizzleOne;
    }
}

static int custom_swizzle(const struct mgl_texture *t)
{
    return t->swizzle[0] != GL_RED || t->swizzle[1] != GL_GREEN || t->swizzle[2] != GL_BLUE || t->swizzle[3] != GL_ALPHA;
}

id<MTLTexture> mgl_buffer_texture(struct mgl_ctx *ctx, struct mgl_texture *t);

static id<MTLTexture> texture_for_sampling(struct mgl_ctx *ctx, struct mgl_texture *t)
{
    if (t->clear.color || t->clear.depth || t->clear.stencil) mgl_texture_flush_clear(ctx, t);
    if (t->target == GL_TEXTURE_BUFFER) {
        id<MTLTexture> b = mgl_buffer_texture(ctx, t);
        if (b && t->buffer) t->buffer->used_serial = ctx->serial;
        return b;
    }
    if (!t->shown) mgl_texture_realize(ctx, t);
    if (!t->mtl) return nil;
    if (!mgl_texture_complete(t)) {
        static int noted;
        if (!noted++) mgl_log("a program reads texture %u, which has no first level or misses a face, and gets black", t->name);
        return nil;
    }
    int swizzled = custom_swizzle(t);
    int levels = (int)t->mtl.mipmapLevelCount;
    int base = t->base_level < 0 ? 0 : t->base_level >= levels ? levels - 1 : t->base_level;
    int top = t->max_level < base ? base : t->max_level >= levels ? levels - 1 : t->max_level;
    int defined_top = base;
    while (defined_top + 1 <= top && t->levels[defined_top + 1].defined) ++defined_top;
    top = defined_top;
    int full = base == 0 && top == levels - 1;
    if (!swizzled && full) return t->mtl;
    if (t->view) return t->view;
    NSUInteger slices = t->mtl.textureType == MTLTextureTypeCube ? 6 : t->mtl.arrayLength;
    if (swizzled && !mgl_format_is_depth(t->format)) {
        mgl_texture_allow_views(ctx, t);
        MTLTextureSwizzleChannels sw = MTLTextureSwizzleChannelsMake(swizzle_of(t->swizzle[0]), swizzle_of(t->swizzle[1]),
                                                                     swizzle_of(t->swizzle[2]), swizzle_of(t->swizzle[3]));
        t->view = [t->mtl newTextureViewWithPixelFormat:t->format
                                            textureType:t->mtl.textureType
                                                 levels:NSMakeRange((NSUInteger)base, (NSUInteger)(top - base + 1))
                                                 slices:NSMakeRange(0, slices)
                                                swizzle:sw];
    } else {
        t->view = [t->mtl newTextureViewWithPixelFormat:t->format
                                            textureType:t->mtl.textureType
                                                 levels:NSMakeRange((NSUInteger)base, (NSUInteger)(top - base + 1))
                                                 slices:NSMakeRange(0, slices)];
    }
    return t->view ? t->view : t->mtl;
}

/* A depth texture whose depth is not a luminance. */
static id<MTLTexture> depth_as_color(struct mgl_ctx *ctx, struct mgl_texture *t)
{
    id<MTLTexture> tex = texture_for_sampling(ctx, t);
    if (!tex || t->undecoded) return tex ? t->undecoded : nil;
    int alpha = t->depth_mode == 0x1906 /* GL_ALPHA */;
    MTLTextureSwizzle color = alpha ? MTLTextureSwizzleZero : MTLTextureSwizzleRed;
    mgl_texture_allow_views(ctx, t);
    tex = texture_for_sampling(ctx, t);
    t->undecoded = [tex newTextureViewWithPixelFormat:t->format
                                          textureType:tex.textureType
                                               levels:NSMakeRange(0, tex.mipmapLevelCount)
                                               slices:NSMakeRange(0, tex.textureType == MTLTextureTypeCube ? 6 : tex.arrayLength)
                                              swizzle:MTLTextureSwizzleChannelsMake(color, color, color, MTLTextureSwizzleRed)];
    return t->undecoded ? t->undecoded : tex;
}

static id<MTLTexture> undecoded(struct mgl_ctx *ctx, struct mgl_texture *t)
{
    id<MTLTexture> tex = texture_for_sampling(ctx, t);
    if (!tex || !t->mtl || linear_of(t->mtl.pixelFormat) == MTLPixelFormatInvalid) return tex;
    if (t->undecoded && t->undecoded_of == tex) return t->undecoded;
    if (custom_swizzle(t) && !(t->mtl.usage & MTLTextureUsagePixelFormatView)) {
        mgl_texture_allow_views(ctx, t);
        tex = texture_for_sampling(ctx, t);
        if (!tex) return tex;
    }
    [t->undecoded release];
    t->undecoded_of = tex;
    t->undecoded = [t->mtl newTextureViewWithPixelFormat:linear_of(t->mtl.pixelFormat)
                                             textureType:tex.textureType
                                                  levels:NSMakeRange(tex.parentRelativeLevel, tex.mipmapLevelCount)
                                                  slices:NSMakeRange(tex.parentRelativeSlice, tex.arrayLength * (tex.textureType == MTLTextureTypeCube ? 6 : 1))
                                                 swizzle:tex.swizzle];
    return t->undecoded ? t->undecoded : tex;
}

/* Metal knows three border colors: the channels that a format lacks must not choose among them. */
static id<MTLSamplerState> texture_sampler(struct mgl_ctx *ctx, const struct mgl_texture *t)
{
    struct mgl_sampler_params p = t->sampler;
    GLenum base = mgl_base_format(t->internal);
    if (base == GL_ALPHA) p.border[0] = p.border[1] = p.border[2] = p.border[3];
    else if (base != GL_RGBA && base != 0x190A && base != 0x8049) p.border[3] = 1;
    return mgl_sampler_state(ctx, &p);
}

static int is_target(const struct targets *t, const struct mgl_texture *tex)
{
    for (int k = 0; k < MGL_DRAW_BUFFERS; ++k)
        if (t->color[k].texture == tex) return 1;
    return t->depth.texture == tex || t->stencil.texture == tex;
}

static struct mgl_texture *sampled_texture(struct mgl_ctx *ctx, struct mgl_program *p, const struct mgl_sl_uniform *u, int e)
{
    GLint unit = p->sampler_units[u->slot + e];
    return unit >= 0 && unit < MGL_UNITS ? ctx->units[unit][target_slot_of(u->target)] : NULL;
}

static void refresh_twins(struct mgl_ctx *ctx, struct mgl_program *p)
{
    if (!p->nsampled) return;
    unsigned clears = __atomic_load_n(&put_off_clears, __ATOMIC_ACQUIRE);
    if (!(ctx->dirty & (MGL_DIRTY_TEXTURES | MGL_DIRTY_PIPELINE)) && ctx->untwinned.program == p && ctx->untwinned.serial == p->serial &&
        ctx->untwinned.targets == ctx->targets_serial && ctx->untwinned.clears == clears) return;
    int untwinned = 1;
    struct targets *t = ctx_targets(ctx);
    for (int k = 0; k < p->nsampled; ++k) {
        struct mgl_sl_uniform *u = &p->sl.uniforms[p->sampled[k]];
        for (int e = 0; e < u->array; ++e) {
            struct mgl_texture *tex = sampled_texture(ctx, p, u, e);
            if (tex && tex->shown) mgl_texture_follow(ctx, tex);
            if (tex && is_target(t, tex)) untwinned = 0;
            if (tex && (tex->clear.color || tex->clear.depth || tex->clear.stencil)) mgl_texture_flush_clear(ctx, tex);
            /* what is still to be copied goes before the pass that draws with it */
            if (tex && !tex->view && ctx->dirty & (MGL_DIRTY_TEXTURES | MGL_DIRTY_PIPELINE)) {
                mgl_texture_realize(ctx, tex);
                if (tex->mtl && !tex->needs_views && (mgl_format_is_depth(tex->format) ? ctx->ffp && tex->depth_mode != 0x1909 : custom_swizzle(tex))) mgl_texture_allow_views(ctx, tex);
            }
            if (!tex || !is_target(t, tex) || (tex->twin && tex->twin_fresh)) continue;
            mgl_texture_realize(ctx, tex);
            if (!tex->mtl) continue;
            if (ctx->pass_open) mgl_end_pass(ctx);
            else if (ctx->load.pending) {
                begin_encoder(ctx);
                mgl_end_pass(ctx);
            }
            /* the end of a pass can put off a clear and leave the texture as it was before */
            if (tex->clear.color || tex->clear.depth || tex->clear.stencil) mgl_texture_flush_clear(ctx, tex);
            if (!tex->twin) {
                MTLTextureDescriptor *d = [MTLTextureDescriptor new];
                d.textureType = tex->mtl.textureType;
                d.pixelFormat = tex->mtl.pixelFormat;
                d.width = tex->mtl.width;
                d.height = tex->mtl.height;
                d.depth = tex->mtl.depth;
                d.arrayLength = tex->mtl.arrayLength;
                d.mipmapLevelCount = tex->mtl.mipmapLevelCount;
                d.sampleCount = tex->mtl.sampleCount;
                d.storageMode = MTLStorageModePrivate;
                d.usage = MTLTextureUsageShaderRead;
                tex->twin = [ctx->device newTextureWithDescriptor:d];
                [d release];
            }
            [mgl_blit_encoder(ctx) copyFromTexture:tex->mtl toTexture:tex->twin];
            tex->twin_fresh = 1;
            mgl_use(MGL_USE_TWIN, NULL, tex->target, tex->internal);
        }
    }
    ctx->untwinned.program = untwinned ? p : NULL;
    ctx->untwinned.serial = p->serial;
    ctx->untwinned.targets = ctx->targets_serial;
    ctx->untwinned.clears = clears;
}

static void mark_written(struct mgl_ctx *ctx)
{
    struct targets *t = ctx_targets(ctx);
    for (int k = 0; k < MGL_DRAW_BUFFERS; ++k)
        if (t->color[k].texture && ctx->blend[k].mask) t->color[k].texture->twin_fresh = 0;
    if (t->depth.texture && ctx->depth_test && ctx->depth_mask) t->depth.texture->twin_fresh = 0;
    if (t->stencil.texture && ctx->stencil_test && ((ctx->stencil[0].writemask | ctx->stencil[ctx->stencil_back].writemask) & 0xff))
        t->stencil.texture->twin_fresh = 0;
}

static void mark_all_written(struct mgl_ctx *ctx)
{
    struct targets *t = ctx_targets(ctx);
    for (int k = 0; k < MGL_DRAW_BUFFERS; ++k)
        if (t->color[k].texture) t->color[k].texture->twin_fresh = 0;
    if (t->depth.texture) t->depth.texture->twin_fresh = 0;
    if (t->stencil.texture) t->stencil.texture->twin_fresh = 0;
}

static void bind_textures(struct mgl_ctx *ctx, struct mgl_program *p, unsigned stages)
{
    struct targets *targets = ctx_targets(ctx);
    for (int k = 0; k < p->nsampled; ++k) {
        struct mgl_sl_uniform *u = &p->sl.uniforms[p->sampled[k]];
        for (int e = 0; e < u->array; ++e) {
            int index = u->slot + e;
            GLint unit = p->sampler_units[index];
            struct mgl_texture *t = unit >= 0 && unit < MGL_UNITS ? ctx->units[unit][target_slot_of(u->target)] : NULL;
            struct mgl_sampler *so = unit >= 0 && unit < MGL_UNITS ? ctx->unit_samplers[unit] : NULL;
            int raw = t && (so ? so->params.srgb_decode : t->sampler.srgb_decode) == 0x8A4A;
            if (t) t->read_pass = ctx->pass_id;
            id<MTLTexture> tex = t ? (t->twin && is_target(targets, t) ? t->twin : raw ? undecoded(ctx, t) : texture_for_sampling(ctx, t)) : nil;
            int depth = t ? mgl_format_is_depth(t->format) : u->shadow;
            if (tex && u->shadow && !depth) tex = nil;
            if (tex && depth && !u->shadow && t->depth_mode != 0x1909 /* GL_LUMINANCE */ && ctx->ffp) tex = depth_as_color(ctx, t);
            if (!tex) tex = dummy_texture(ctx, u->target, u->shadow);
            id<MTLSamplerState> s;
            if (so) {
                if (!so->state) so->state = [mgl_sampler_state(ctx, &so->params) retain];
                s = so->state;
            } else if (t) {
                if (!t->sampler_state) t->sampler_state = [texture_sampler(ctx, t) retain];
                s = t->sampler_state;
            } else {
                struct mgl_sampler_params def;
                mgl_sampler_defaults(&def, GL_TEXTURE_2D);
                def.min_filter = GL_NEAREST;
                s = mgl_sampler_state(ctx, &def);
            }
            float bias = ctx->ffp && t && unit < MGL_FFP_UNITS ? ctx->ffp->s.env[unit].lod_bias : 0;
            if (bias != 0 && !u->shadow) {
                struct mgl_sampler_params cp = so ? so->params : t->sampler;
                cp.lod_bias += bias;
                s = mgl_sampler_state(ctx, &cp);
            }
            if (u->shadow && t) {
                struct mgl_sampler_params cp = so ? so->params : t->sampler;
                if (cp.compare_mode != GL_COMPARE_REF_TO_TEXTURE) {
                    cp.compare_mode = GL_COMPARE_REF_TO_TEXTURE;
                    s = mgl_sampler_state(ctx, &cp);
                }
            }
            (void)depth;
            if (u->used[MGL_VERTEX] && (stages & 1)) {
                if (index < 32 && ctx->bound.tex[MGL_VERTEX][index] != tex) {
                    [ctx->enc setVertexTexture:tex atIndex:(NSUInteger)index];
                    ctx->bound.tex[MGL_VERTEX][index] = tex;
                }
                if (index < 16 && ctx->bound.samp[MGL_VERTEX][index] != s) {
                    [ctx->enc setVertexSamplerState:s atIndex:(NSUInteger)index];
                    ctx->bound.samp[MGL_VERTEX][index] = s;
                }
            }
            if (u->used[MGL_FRAGMENT] && (stages & 2)) {
                if (index < 32 && ctx->bound.tex[MGL_FRAGMENT][index] != tex) {
                    [ctx->enc setFragmentTexture:tex atIndex:(NSUInteger)index];
                    ctx->bound.tex[MGL_FRAGMENT][index] = tex;
                }
                if (index < 16 && ctx->bound.samp[MGL_FRAGMENT][index] != s) {
                    [ctx->enc setFragmentSamplerState:s atIndex:(NSUInteger)index];
                    ctx->bound.samp[MGL_FRAGMENT][index] = s;
                }
            }
            if (t) t->used_serial = ctx->serial;
            if (t && __builtin_expect(mgl_pink_lists, 0)) mgl_pink_read(ctx, t);
        }
    }
}

static int bytes_bound(struct mgl_ctx *ctx, int stage, NSUInteger index, const void *owner, uint64_t version, intptr_t offset,
                       intptr_t size)
{
    if (index >= 32) return 0;
    typeof(ctx->bound.bytes[0][0]) *b = &ctx->bound.bytes[stage][index];
    if (b->owner == owner && b->version == version && b->offset == offset && b->size == size) return 1;
    b->owner = owner;
    b->version = version;
    b->offset = offset;
    b->size = size;
    return 0;
}

static void set_bytes(struct mgl_ctx *ctx, int stage, const void *bytes, NSUInteger size, NSUInteger index)
{
    if (size <= 4096) {
        if (stage == MGL_VERTEX) [ctx->enc setVertexBytes:bytes length:size atIndex:index];
        else [ctx->enc setFragmentBytes:bytes length:size atIndex:index];
        return;
    }
    NSUInteger offset;
    id<MTLBuffer> b = mgl_transient(ctx, bytes, size, &offset);
    if (stage == MGL_VERTEX) [ctx->enc setVertexBuffer:b offset:offset atIndex:index];
    else [ctx->enc setFragmentBuffer:b offset:offset atIndex:index];
}

static void bind_uniforms(struct mgl_ctx *ctx, struct mgl_program *p, int all, unsigned stages)
{
    for (int k = 0; k < p->sl.nblocks; ++k) {
        struct mgl_sl_block *blk = &p->sl.blocks[k];
        GLuint binding = p->block_bindings[k];
        struct mgl_buffer *b;
        GLintptr offset = 0;
        GLsizeiptr size;
        if (binding >= MGL_UNIFORM_BINDINGS) {
            b = p->bindables ? mgl_buffer_named(ctx, p->bindables[k]) : NULL;
            size = b ? b->size : 0;
        } else {
            b = ctx->ubo[binding].buffer;
            offset = ctx->ubo[binding].offset;
            size = ctx->ubo[binding].size < 0 ? b ? b->size - offset : 0 : ctx->ubo[binding].size;
        }
        if (!b || !b->data) continue;
        if (size > blk->size) size = blk->size;
        if (size <= 0) continue;
        if (blk->used[MGL_VERTEX] && (stages & 1) && !bytes_bound(ctx, MGL_VERTEX, (NSUInteger)k, b, ((uint64_t)(uintptr_t)b->data << 20) ^ b->version, offset, size))
            set_bytes(ctx, MGL_VERTEX, b->data + offset, (NSUInteger)size, (NSUInteger)k);
        if (blk->used[MGL_FRAGMENT] && (stages & 2) && !bytes_bound(ctx, MGL_FRAGMENT, (NSUInteger)k, b, ((uint64_t)(uintptr_t)b->data << 20) ^ b->version, offset, size))
            set_bytes(ctx, MGL_FRAGMENT, b->data + offset, (NSUInteger)size, (NSUInteger)k);
    }
    for (int s = 0; s < MGL_STAGES; ++s) {
        if (!(stages & (1u << s)) || p->sl.default_index[s] < 0 || !p->defaults[s]) continue;
        if (p->defaults_dirty[s]) {
            ++p->defaults_version[s];
            p->defaults_dirty[s] = 0;
        }
        if (bytes_bound(ctx, s, (NSUInteger)p->sl.default_index[s], p, ((uint64_t)p->serial << 32) | p->defaults_version[s], 0,
                        p->sl.default_size[s]))
            continue;
        (void)all;
        set_bytes(ctx, s, p->defaults[s], (NSUInteger)p->sl.default_size[s], (NSUInteger)p->sl.default_index[s]);
    }
}

static inline __attribute__((always_inline)) void bind_vertices(struct mgl_ctx *ctx, struct mgl_program *p)
{
    for (int k = 0; k < p->sl.nattributes; ++k) {
        int loc = p->sl.attributes[k].location;
        if (loc < 0 || loc >= MGL_ATTRIBS) continue;
        struct mgl_attrib *a = &ctx->vao->attribs[loc];
        NSUInteger index = (NSUInteger)(MGL_VERTEX_BUFFER_TOP - loc);
        if (a->enabled && a->buffer && a->buffer->mtl) {
            NSUInteger offset = a->offset - odd_offset(a);
            if (ctx->bound.vbuf[index] != a->buffer->mtl || ctx->bound.voff[index] != offset) {
                [ctx->enc setVertexBuffer:a->buffer->mtl offset:offset atIndex:index];
                ctx->bound.vbuf[index] = a->buffer->mtl;
                ctx->bound.voff[index] = offset;
            }
            a->buffer->used_serial = ctx->serial;
        } else {
            [ctx->enc setVertexBytes:ctx->current_attrib[loc] length:16 atIndex:index];
            ctx->bound.vbuf[index] = nil;
        }
    }
}

static MTLViewport viewport_of(struct mgl_ctx *ctx)
{
    MTLViewport v;
    v.originX = ctx->viewport[0];
    v.originY = ctx->viewport[1];
    v.width = ctx->viewport[2];
    v.height = ctx->viewport[3];
    v.znear = ctx->depth_range[0];
    v.zfar = ctx->depth_range[1];
    return v;
}

static int scissor_of(struct mgl_ctx *ctx, MTLScissorRect *r)
{
    int x0 = 0, y0 = 0, x1 = ctx->pass_width, y1 = ctx->pass_height;
    if (ctx->scissor_test) {
        if (ctx->scissor[0] > x0) x0 = ctx->scissor[0];
        if (ctx->scissor[1] > y0) y0 = ctx->scissor[1];
        if (mgl_scissor_end(ctx, 0) < x1) x1 = mgl_scissor_end(ctx, 0);
        if (mgl_scissor_end(ctx, 1) < y1) y1 = mgl_scissor_end(ctx, 1);
    }
    if (x1 <= x0 || y1 <= y0) return 0;
    r->x = (NSUInteger)x0;
    r->y = (NSUInteger)y0;
    r->width = (NSUInteger)(x1 - x0);
    r->height = (NSUInteger)(y1 - y0);
    return 1;
}

static inline int usable(struct mgl_program *p)
{
    if (p && __builtin_expect(p->building, 0)) mgl_program_finish(p);
    return p && p->linked;
}

/* finished: wait until Metal has compiled it too, which is not needed to ask what it reads */
static inline __attribute__((always_inline)) int choose_programs(struct mgl_ctx *ctx, struct mgl_program *out[MGL_STAGES], int finished)
{
    out[MGL_VERTEX] = out[MGL_FRAGMENT] = NULL;
    struct mgl_pipeline_obj *po = ctx->pipeline_obj;
    if (!ctx->program && po) {
        out[MGL_VERTEX] = po->stages[MGL_VERTEX];
        out[MGL_FRAGMENT] = po->stages[MGL_FRAGMENT];
        if (!usable(out[MGL_VERTEX]) || !out[MGL_VERTEX]->functions[MGL_VERTEX]) return 0;
        if (!usable(out[MGL_FRAGMENT]) || !out[MGL_FRAGMENT]->functions[MGL_FRAGMENT])
            out[MGL_FRAGMENT] = NULL;
        return 1;
    }
    struct mgl_program *p = mgl_draw_program(ctx);
    if (!(finished ? usable(p) : p && p->linked)) return 0;
    out[MGL_VERTEX] = out[MGL_FRAGMENT] = p;
    if (p->made[MGL_VERTEX] | p->made[MGL_FRAGMENT]) {
        int s = p->made[MGL_FRAGMENT] ? MGL_FRAGMENT : MGL_VERTEX;
        struct mgl_program *other = p == ctx->program ? mgl_arb_stage_program(ctx, s) : NULL;
        if (!usable(other) || !other->functions[s]) other = mgl_ffp_partner(ctx, s, p->varyings);
        if (other) out[s] = other;
    }
    if (out[MGL_VERTEX] != ctx->last_stages[MGL_VERTEX] || out[MGL_FRAGMENT] != ctx->last_stages[MGL_FRAGMENT]) {
        ctx->last_stages[MGL_VERTEX] = out[MGL_VERTEX];
        ctx->last_stages[MGL_FRAGMENT] = out[MGL_FRAGMENT];
        ctx->dirty |= MGL_DIRTY_PIPELINE | MGL_DIRTY_UNIFORMS | MGL_DIRTY_TEXTURES | MGL_DIRTY_VERTEX;
    }
    return 1;
}

static inline __attribute__((always_inline)) int draw_programs(struct mgl_ctx *ctx, struct mgl_program *out[MGL_STAGES]) { return choose_programs(ctx, out, 1); }

static void flush_tail(struct mgl_ctx *ctx);

static void note_depth_use(struct mgl_ctx *ctx, const struct targets *t)
{
    int depth = ctx->depth_test && depth_format(ctx, t) != MTLPixelFormatInvalid;
    int stencil = ctx->stencil_test && stencil_format(ctx, t) != MTLPixelFormatInvalid;
    if ((ctx->tail.depth || ctx->tail.stencil) && (depth || stencil)) flush_tail(ctx);
    if (depth && ctx->depth_mask) ctx->known.depth = 0;
    if (stencil) ctx->known.stencil = 0;
}

static void compare_depths(struct mgl_ctx *ctx, struct mgl_program *fp)
{
    unsigned v = 0;
    for (int k = 0; k < fp->nsampled; ++k) {
        const struct mgl_sl_uniform *u = &fp->sl.uniforms[fp->sampled[k]];
        if (!u->shadow || !u->used[MGL_FRAGMENT]) continue;
        for (int e = 0; e < u->array; ++e) {
            const struct mgl_texture *t = sampled_texture(ctx, fp, u, e);
            if (!t || !mgl_format_is_depth(t->format)) continue;
            if (t->internal == 0x81A7 || t->internal == 0x8CAC || t->internal == 0x8CAD || t->internal == 0x8DAB || t->internal == 0x8DAC) v |= MGL_FRAGMENT_DEPTH_FREE;
            if (fp->shadows < 2 || !ctx->ffp) continue;
            v |= t->depth_mode == 0x1906 ? MGL_FRAGMENT_DEPTH_ALPHA : t->depth_mode == 0x8049 ? MGL_FRAGMENT_DEPTH_INTENSITY : 0;
        }
    }
    if (v == ctx->depth_variant) return;
    ctx->depth_variant = v;
    ctx->dirty |= MGL_DIRTY_PIPELINE;
}

static void note_depth_kind(struct mgl_ctx *ctx, const struct mgl_program *p, const struct targets *t)
{
    unsigned kind = MGL_DEPTHS;
    if (ctx->depth_test && depth_format(ctx, t) != MTLPixelFormatInvalid) {
        int shader = ctx->program ? !ctx->program->made[MGL_VERTEX] : ctx->pipeline_obj != NULL;
        int stage = shader ? 3 : !ctx->arb_enabled[MGL_VERTEX] ? 0 : p->clip_from == MGL_CLIP_EYE ? 1 : 2;
        kind = (unsigned)((ctx->depth_mask ? MGL_DEPTHS_WRITTEN : 0) | (mgl_flat_shading(ctx) ? MGL_DEPTHS_FLAT : 0) |
                          (ctx->ffp && ctx->ffp->s.clip_enabled ? MGL_DEPTHS_CLIPPED : 0)) +
               MGL_DEPTHS_FUNC * (ctx->depth_func & 7) + MGL_DEPTHS_STAGE * (unsigned)stage;
    }
    ctx->depth_use = mgl_depth_uses[kind];
}

static int prepare(struct mgl_ctx *ctx)
{
    struct mgl_program *progs[MGL_STAGES];
    if (!choose_programs(ctx, progs, 0)) {
        mgl_left_out();
        return 0;
    }
    struct mgl_program *p = progs[MGL_VERTEX], *fp = progs[MGL_FRAGMENT];
    int split = fp && fp != p;
    mgl_debug_draw(ctx, p, fp);
    if (ctx->rasterizer_discard) return 0;
    if ((fp ? fp : p)->sl.alpha_test) {
        int on = mgl_alpha_test_on(ctx);
        if (on != ctx->alpha_variant) {
            ctx->alpha_variant = on;
            ctx->dirty |= MGL_DIRTY_PIPELINE;
        }
    }
    if ((fp ? fp : p)->shadows && ctx->dirty & (MGL_DIRTY_TEXTURES | MGL_DIRTY_PIPELINE)) compare_depths(ctx, fp ? fp : p);
    int form = ctx->ffp && ctx->ffp->s.clip_enabled ? mgl_clip_form(ctx, p) : 0;
    if (form != ctx->clip_form) {
        ctx->clip_form = form;
        ctx->dirty |= MGL_DIRTY_PIPELINE;
    }
    int colors = !(ctx->srgb_late || ctx->pass_dirty) || writes_color(ctx);
    settle(ctx, colors);
    if (__builtin_expect(ctx->ahead_wanted, 0) && ctx->pass_open && mgl_ahead_starts(ctx)) mgl_end_pass(ctx);
    refresh_twins(ctx, p);
    if (split) refresh_twins(ctx, fp);
    ensure_pass(ctx, colors);
    struct targets *t = ctx_targets(ctx);
    note_depth_use(ctx, t);
    if (ctx->dirty & (MGL_DIRTY_PIPELINE | MGL_DIRTY_VERTEX)) {
        if (p->bindables && !mgl_bindables_ready(ctx, p)) return 0;
        if (fp && fp != p && fp->bindables && !mgl_bindables_ready(ctx, fp)) return 0;
        id<MTLRenderPipelineState> state = pipeline(ctx, p, fp, t);
        if (!state) {
            mgl_left_out();
            return 0;
        }
        if (state != ctx->bound_pipeline) {
            [ctx->enc setRenderPipelineState:state];
            ctx->bound_pipeline = state;
        }
        if (ctx->sample_coverage || ctx->sample_mask_on) bind_coverage(ctx, sample_count(ctx, t));
        if (ctx->fragment_variant & MGL_FRAGMENT_STIPPLE) [ctx->enc setFragmentBytes:ctx->ffp->s.stipple length:sizeof(ctx->ffp->s.stipple) atIndex:MGL_STIPPLE_BUFFER];
        if (ctx->points_variant) {
            float size = fmaxf(ctx->point_size, 1);
            [ctx->enc setVertexBytes:&size length:sizeof(size) atIndex:MGL_POINT_BUFFER];
            ctx->bound.bytes[MGL_VERTEX][MGL_POINT_BUFFER].owner = NULL;
        }
    }
    if (!ctx->bound_pipeline) return 0;
    if (ctx->dirty & (MGL_DIRTY_PIPELINE | MGL_DIRTY_DEPTH)) note_depth_kind(ctx, p, t);
    ++ctx->depth_use[ctx->shape];
    if (form) mgl_clip_bind(ctx, p, form);
    if (ctx->dirty & MGL_DIRTY_DEPTH) {
        id<MTLDepthStencilState> ds = depth_state(ctx, depth_format(ctx, t) != MTLPixelFormatInvalid,
                                                  stencil_format(ctx, t) != MTLPixelFormatInvalid);
        if (ds != ctx->bound_ds) {
            [ctx->enc setDepthStencilState:ds];
            ctx->bound_ds = ds;
        }
    }
    if (ctx->dirty & MGL_DIRTY_STENCIL_REF)
        [ctx->enc setStencilFrontReferenceValue:(uint32_t)ctx->stencil[0].ref & 0xff
                             backReferenceValue:(uint32_t)ctx->stencil[ctx->stencil_back].ref & 0xff];
    if (ctx->dirty & MGL_DIRTY_BLEND_COLOR)
        [ctx->enc setBlendColorRed:ctx->blend_color[0] green:ctx->blend_color[1] blue:ctx->blend_color[2] alpha:ctx->blend_color[3]];
    if (ctx->dirty & MGL_DIRTY_RASTER) {
        MTLCullMode cull = MTLCullModeNone;
        if (ctx->cull) cull = ctx->cull_face == GL_FRONT ? MTLCullModeFront : ctx->cull_face == GL_BACK ? MTLCullModeBack : MTLCullModeNone;
        [ctx->enc setCullMode:cull];
        [ctx->enc setFrontFacingWinding:ctx->front_face == GL_CCW ? MTLWindingClockwise : MTLWindingCounterClockwise];
        int lines = (ctx->cull && ctx->cull_face == GL_FRONT ? ctx->polygon_mode_back : ctx->polygon_mode) == GL_LINE;
        [ctx->enc setTriangleFillMode:lines ? MTLTriangleFillModeLines : MTLTriangleFillModeFill];
        int offset = lines ? ctx->polygon_offset_line : ctx->polygon_offset_fill;
        if (offset) [ctx->enc setDepthBias:ctx->polygon_units slopeScale:ctx->polygon_factor clamp:0];
        else [ctx->enc setDepthBias:0 slopeScale:0 clamp:0];
        [ctx->enc setDepthClipMode:ctx->depth_clamp ? MTLDepthClipModeClamp : MTLDepthClipModeClip];
        if (ctx->share->last_vertex) [(id<S32ProvokingVertex>)ctx->enc setProvokingVertexMode:ctx->provoking != GL_FIRST_VERTEX_CONVENTION && !ctx->first_vertex];
    }
    if (ctx->dirty & MGL_DIRTY_VIEWPORT) {
        [ctx->enc setViewport:viewport_of(ctx)];
        if (!ctx->draw_fb->name) note_extent(ctx, ctx->viewport[0], ctx->viewport[1], ctx->viewport[2], ctx->viewport[3]);
    }
    if (ctx->dirty & (MGL_DIRTY_SCISSOR | MGL_DIRTY_VIEWPORT)) {
        MTLScissorRect r;
        if (!scissor_of(ctx, &r)) return 0;
        [ctx->enc setScissorRect:r];
    }
    if (p->nbuiltins) mgl_legacy_fill(ctx, p);
    if (split && fp->nbuiltins) mgl_legacy_fill(ctx, fp);
    if (ctx->dirty & (MGL_DIRTY_VERTEX | MGL_DIRTY_PIPELINE | MGL_DIRTY_CURRENT)) bind_vertices(ctx, p);
    int all = (ctx->dirty & (MGL_DIRTY_PIPELINE | MGL_DIRTY_UNIFORMS)) != 0;
    bind_uniforms(ctx, p, all, split || !fp ? 1 : 3);
    if (split) bind_uniforms(ctx, fp, all, 2);
    if (ctx->dirty & (MGL_DIRTY_TEXTURES | MGL_DIRTY_PIPELINE)) {
        bind_textures(ctx, p, split || !fp ? 1 : 3);
        if (split) bind_textures(ctx, fp, 2);
    }
    ctx->dirty = 0;
    mark_written(ctx);
    ++ctx->pass_draws;
    ++ctx->cmd_draws;
    if (ctx->cull && ctx->cull_face == GL_FRONT_AND_BACK) return 0;
    return 1;
}

void mgl_draw_prepare(struct mgl_ctx *ctx) { (void)prepare(ctx); }
int mgl_draw_ready(struct mgl_ctx *ctx) { return prepare(ctx); }

int mgl_draw_samples(struct mgl_ctx *ctx) { return ctx->multisample ? sample_count(ctx, ctx_targets(ctx)) : 1; }

struct mgl_program *mgl_vertex_stage(struct mgl_ctx *ctx)
{
    struct mgl_program *progs[MGL_STAGES];
    return draw_programs(ctx, progs) ? progs[MGL_VERTEX] : NULL;
}

struct mgl_program *mgl_vertex_translated(struct mgl_ctx *ctx)
{
    struct mgl_program *progs[MGL_STAGES];
    return choose_programs(ctx, progs, 0) ? progs[MGL_VERTEX] : NULL;
}

/* Draws whose program counts vertices or primitives cannot be put together. */
int mgl_draw_counts(struct mgl_ctx *ctx)
{
    struct mgl_program *progs[MGL_STAGES];
    return (ctx->program || ctx->pipeline_obj) && draw_programs(ctx, progs) && (progs[MGL_VERTEX]->counts || (progs[MGL_FRAGMENT] && progs[MGL_FRAGMENT]->counts));
}

static inline __attribute__((always_inline)) int primitive(GLenum mode, MTLPrimitiveType *out)
{
    switch (mode) {
    case GL_POINTS: *out = MTLPrimitiveTypePoint; return 1;
    case GL_LINES: *out = MTLPrimitiveTypeLine; return 1;
    case GL_LINE_STRIP: *out = MTLPrimitiveTypeLineStrip; return 1;
    case GL_TRIANGLES: *out = MTLPrimitiveTypeTriangle; return 1;
    case GL_TRIANGLE_STRIP: *out = MTLPrimitiveTypeTriangleStrip; return 1;
    default: return 0;
    }
}

/* A program that leaves the size of its points to glPointSize gets a vertex function that takes it from there. */
static void points_draw(struct mgl_ctx *ctx, int points)
{
    int on = 0;
    if (points && (ctx->program ? !ctx->program->made[MGL_VERTEX] : ctx->pipeline_obj || ctx->arb_enabled[MGL_VERTEX])) {
        struct mgl_program *progs[MGL_STAGES];
        on = draw_programs(ctx, progs) && !progs[MGL_VERTEX]->made[MGL_VERTEX] &&
             !(ctx->program_point_size && mgl_program_writes_point_size(progs[MGL_VERTEX]));
    }
    ctx->detour = (ctx->detour & ~(unsigned)MGL_DETOUR_POINTS) | (on ? MGL_DETOUR_POINTS : 0);
    if (on == ctx->points_variant) return;
    ctx->points_variant = on;
    ctx->dirty |= MGL_DIRTY_PIPELINE;
}

static MTLPrimitiveType take_colour(struct mgl_ctx *ctx, MTLPrimitiveType prim)
{
    int first = (prim & MGL_PRIMITIVE_FIRST) != 0;
    if (first != ctx->first_vertex) {
        ctx->first_vertex = first;
        ctx->dirty |= MGL_DIRTY_RASTER;
    }
    return prim & ~(MTLPrimitiveType)MGL_PRIMITIVE_FIRST;
}

int mgl_draw_indexed(struct mgl_ctx *ctx, MTLPrimitiveType prim, struct mgl_buffer *ib, size_t offset, size_t count)
{
    prim = take_colour(ctx, prim);
    ctx->shape = prim == MTLPrimitiveTypeTriangleStrip ? MGL_SHAPE_STRIPS : prim == MTLPrimitiveTypeTriangle ? MGL_SHAPE_JOINED : MGL_SHAPES;
    if (__builtin_expect((ctx->detour | (prim == MTLPrimitiveTypePoint)) != 0, 0)) {
        mgl_fragment_draw(ctx, prim == MTLPrimitiveTypePoint ? MGL_KIND_POINT : prim == MTLPrimitiveTypeLine ? MGL_KIND_LINE : MGL_KIND_POLYGON);
        points_draw(ctx, prim == MTLPrimitiveTypePoint);
    }
    if (!count || !prepare(ctx)) return 0;
    ib->used_serial = ctx->serial;
    [ctx->enc drawIndexedPrimitives:prim
                         indexCount:(NSUInteger)count
                          indexType:MTLIndexTypeUInt32
                        indexBuffer:ib->mtl
                  indexBufferOffset:(NSUInteger)offset];
    return 1;
}

/* the results of a vertex program, read back */

int mgl_vertex_program(struct mgl_ctx *ctx, struct mgl_program **out)
{
    struct mgl_program *progs[MGL_STAGES];
    int own = ctx->program ? !ctx->program->made[MGL_VERTEX] : ctx->pipeline_obj != NULL;
    *out = NULL;
    if (!own && !ctx->arb_enabled[MGL_VERTEX]) return 0;
    if (draw_programs(ctx, progs)) *out = progs[MGL_VERTEX];
    return 1;
}

static id<MTLRenderPipelineState> capture_pipeline(struct mgl_ctx *ctx, struct mgl_program *p, const struct mgl_capture *c)
{
    struct {
        int tag;
        unsigned serial;
        void *program;
        struct attr_key attrs[MGL_ATTRIBS];
    } key;
    memset(&key, 0, sizeof(key));
    key.tag = 0x43415054;
    key.serial = p->serial;
    key.program = p;
    fill_attrs(ctx, p, key.attrs);
    id<MTLRenderPipelineState> state = mgl_cache_get(&ctx->pipe_cache, &key, sizeof(key));
    if (state) return state;
    drop_gone_pipelines(ctx);
    MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
    d.vertexFunction = c->function;
    d.rasterizationEnabled = NO;
    d.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
    d.vertexDescriptor = vertex_descriptor(key.attrs);
    NSError *error = nil;
    state = [ctx->device newRenderPipelineStateWithDescriptor:d error:&error];
    [d release];
    if (!state) {
        mgl_log("the capture pipeline for %s failed: %s", p->title, error.localizedDescription.UTF8String);
        return nil;
    }
    mgl_cache_put_for(&ctx->pipe_cache, &key, sizeof(key), state, key.serial, 0);
    [state release];
    return state;
}

float *mgl_capture_vertices(struct mgl_ctx *ctx, struct mgl_program *p, GLint first, GLsizei count, GLsizei instances)
{
    const struct mgl_capture *c = mgl_program_capture(ctx, p);
    size_t size = c ? (size_t)count * (size_t)instances * (size_t)c->count * 16 : 0;
    if (!size) return NULL;
    float *out = NULL;
    @autoreleasepool {
        id<MTLRenderPipelineState> state = capture_pipeline(ctx, p, c);
        id<MTLBuffer> to = state ? [ctx->device newBufferWithLength:size options:MTLResourceStorageModeShared] : nil;
        if (!to) return NULL;
        refresh_twins(ctx, p);
        mgl_end_pass(ctx);
        MTLTextureDescriptor *t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:1 height:1 mipmapped:NO];
        t.usage = MTLTextureUsageRenderTarget;
        t.storageMode = MTLStorageModePrivate;
        id<MTLTexture> target = [ctx->device newTextureWithDescriptor:t];
        MTLRenderPassDescriptor *d = [MTLRenderPassDescriptor renderPassDescriptor];
        d.colorAttachments[0].texture = target;
        d.colorAttachments[0].loadAction = MTLLoadActionDontCare;
        d.colorAttachments[0].storeAction = MTLStoreActionDontCare;
        if (ctx->blit) {
            [ctx->blit endEncoding];
            [ctx->blit release];
            ctx->blit = nil;
        }
        ctx->enc = [[mgl_command_buffer(ctx) renderCommandEncoderWithDescriptor:d] retain];
        memset(&ctx->bound, 0, sizeof(ctx->bound));
        [ctx->enc setRenderPipelineState:state];
        if (p->nbuiltins) mgl_legacy_fill(ctx, p);
        bind_vertices(ctx, p);
        bind_uniforms(ctx, p, 1, 1);
        bind_textures(ctx, p, 1);
        const uint32_t from[4] = {(uint32_t)first, (uint32_t)count, 0, 0};
        [ctx->enc setVertexBuffer:to offset:0 atIndex:MGL_CAPTURE_BUFFER];
        [ctx->enc setVertexBytes:from length:sizeof(from) atIndex:MGL_CAPTURE_BUFFER - 1];
        [ctx->enc drawPrimitives:MTLPrimitiveTypePoint
                     vertexStart:(NSUInteger)first
                     vertexCount:(NSUInteger)count
                   instanceCount:(NSUInteger)instances];
        [ctx->enc endEncoding];
        [ctx->enc release];
        ctx->enc = nil;
        [target release];
        memset(&ctx->bound, 0, sizeof(ctx->bound));
        ctx->dirty = MGL_DIRTY_ALL;
        mgl_finish(ctx);
        out = malloc(size);
        memcpy(out, to.contents, size);
        [to release];
    }
    return out;
}

static int needs_conversion(struct mgl_ctx *ctx, GLenum mode, MTLPrimitiveType *prim)
{
    static const uint8_t shapes[] = {MGL_SHAPES, MGL_SHAPES, MGL_SHAPES, MGL_SHAPES, MGL_SHAPE_TRIANGLES, MGL_SHAPE_STRIPS, MGL_SHAPE_FANS, MGL_SHAPE_QUADS,
                                     MGL_SHAPE_QUADS, MGL_SHAPE_FANS};
    ctx->shape = mode < sizeof(shapes) ? shapes[mode] : MGL_SHAPES;
    if (!primitive(mode, prim) || (mode != GL_POINTS && mgl_vertex_order(ctx) == MGL_ORDER_LAST_FIRST)) return 1;
    take_colour(ctx, *prim);
    return 0;
}

static void draw_converted(struct mgl_ctx *ctx, GLenum mode, GLsizei count, GLenum type, const void *src, int64_t bias,
                           GLsizei instances, GLuint base_instance)
{
    size_t cap = mgl_index_capacity(mode, count);
    if (!cap) return;
    struct mgl_buffer *ib;
    size_t offset;
    uint32_t *out = mgl_stream_alloc(ctx, cap * sizeof(uint32_t), &ib, &offset);
    if (!out) return;
    size_t n = mgl_emit_indices(mode, count, type, src, bias, mgl_vertex_order(ctx), out);
    MTLPrimitiveType prim = take_colour(ctx, mgl_index_primitive(mode, mgl_vertex_order(ctx)));
    if (!n || !prepare(ctx)) return;
    ib->used_serial = ctx->serial;
    [ctx->enc drawIndexedPrimitives:prim
                         indexCount:(NSUInteger)n
                          indexType:MTLIndexTypeUInt32
                        indexBuffer:ib->mtl
                  indexBufferOffset:(NSUInteger)offset
                      instanceCount:(NSUInteger)instances
                         baseVertex:0
                       baseInstance:base_instance];
}

int mgl_detour(struct mgl_ctx *ctx, GLenum mode, GLint first, GLsizei count, GLenum type, const void *src, GLsizei instances)
{
    if (ctx->listing) {
        mgl_list_draw(ctx, mode, first, count, type, src, instances);
        return 1;
    }
    if (ctx->detour & MGL_DETOUR_SKIP) return 1;
    if (ctx->render_mode) {
        mgl_feedback_draw(ctx, mode, first, count, type, src, instances);
        return 1;
    }
    if ((ctx->detour & MGL_DETOUR_TRANSFORM) && mgl_transform_draw(ctx, mode, first, count, type, src, instances)) return 1;
    mgl_fragment_draw(ctx, mode == GL_POINTS ? MGL_KIND_POINT : mode < GL_TRIANGLES ? MGL_KIND_LINE : MGL_KIND_POLYGON);
    points_draw(ctx, mode == GL_POINTS);
    return (ctx->detour & MGL_DETOUR_LINES) && mgl_lines_draw(ctx, mode, first, count, type, src, instances);
}

static int valid_mode(GLenum mode) { return mode <= 0x0009; }

static void draw_arrays(GLenum mode, GLint first, GLsizei count, GLsizei instances, GLuint base_instance)
{
    CTX;
    if (count <= 0 || instances <= 0) return;
    if (!valid_mode(mode)) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (ctx->imm_pending) mgl_imm_flush(ctx);
    if (__builtin_expect(ctx->vao->others != NULL, 0)) mgl_vao_choose(ctx);
    if (__builtin_expect((ctx->detour | (mode == GL_POINTS)) != 0, 0) && mgl_detour(ctx, mode, first, count, 0, NULL, instances)) return;
    int shadow = mgl_client_arrays(ctx, first, first + count - 1);
    GLint start = shadow ? 0 : first;
    MTLPrimitiveType prim;
    if (needs_conversion(ctx, mode, &prim)) {
        draw_converted(ctx, mode, count, 0, NULL, start, instances, base_instance);
    } else if (prepare(ctx)) {
        [ctx->enc drawPrimitives:prim
                     vertexStart:(NSUInteger)start
                     vertexCount:(NSUInteger)count
                   instanceCount:(NSUInteger)instances
                    baseInstance:base_instance];
    }
    if (shadow) mgl_client_arrays_done(ctx);
}

void mgl_index_range(const void *src, GLenum type, GLsizei count, GLint *lo, GLint *hi)
{
    uint32_t mn = 0xffffffffu, mx = 0;
    if (type == GL_UNSIGNED_INT) {
        for (GLsizei k = 0; k < count; ++k) {
            uint32_t v;
            memcpy(&v, (const uint8_t *)src + 4 * (size_t)k, 4);
            if (v < mn) mn = v;
            if (v > mx) mx = v;
        }
    } else if (type == GL_UNSIGNED_SHORT) {
        for (GLsizei k = 0; k < count; ++k) {
            uint16_t v;
            memcpy(&v, (const uint8_t *)src + 2 * (size_t)k, 2);
            if (v < mn) mn = v;
            if (v > mx) mx = v;
        }
    } else {
        for (GLsizei k = 0; k < count; ++k) {
            uint8_t v = ((const uint8_t *)src)[k];
            if (v < mn) mn = v;
            if (v > mx) mx = v;
        }
    }
    *lo = (GLint)mn;
    *hi = (GLint)mx;
}

/* How many of a draw's indices lie in its element buffer, once the processor can read them. */
static GLsizei readable_indices(struct mgl_ctx *ctx, struct mgl_buffer *eb, const GLvoid *indices, GLenum type, GLsizei count)
{
    GLsizei left = mgl_indices_left(eb, (uintptr_t)indices, type);
    mgl_buffer_readable(ctx, eb);
    return MIN(count, left);
}

/* The least and the greatest index may be known already. */
static void draw_elements(GLenum mode, GLsizei count, GLenum type, const GLvoid *indices, GLsizei instances, GLint base_vertex, const GLint *range)
{
    CTX;
    if (count <= 0 || instances <= 0) return;
    if (!valid_mode(mode)) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    struct mgl_buffer *eb = ctx->vao->elements;
    const uint8_t *src = eb ? (eb->data ? eb->data + (uintptr_t)indices : NULL) : (const uint8_t *)indices;
    if (!src) return;
    if (ctx->imm_pending) mgl_imm_flush(ctx);
    if (__builtin_expect(ctx->vao->others != NULL, 0)) mgl_vao_choose(ctx);
    if (__builtin_expect((ctx->detour | (mode == GL_POINTS)) != 0, 0)) {
        GLsizei n = eb ? readable_indices(ctx, eb, indices, type, count) : count;
        if (!n || mgl_detour(ctx, mode, base_vertex, n, type, src, instances)) return;
    }
    MTLPrimitiveType prim;
    int convert = needs_conversion(ctx, mode, &prim);
    int client = mgl_client_arrays_needed(ctx);
    uintptr_t apart = type == GL_UNSIGNED_INT ? 3 : type == GL_UNSIGNED_SHORT ? 1 : 0;
    if (eb && (convert || client || !eb->mtl || !apart || ((uintptr_t)indices & apart))) {
        count = readable_indices(ctx, eb, indices, type, count);
        if (!count) return;
    }
    if (!convert && !client && eb && eb->mtl) {
        if (!prepare(ctx)) return;
        uintptr_t offset = (uintptr_t)indices;
        id<MTLBuffer> ib = eb->mtl;
        MTLIndexType itype = type == GL_UNSIGNED_INT ? MTLIndexTypeUInt32 : MTLIndexTypeUInt16;
        if (type == GL_UNSIGNED_BYTE || (offset & (type == GL_UNSIGNED_INT ? 3 : 1))) {
            draw_converted(ctx, mode, count, type, src, base_vertex, instances, 0);
            return;
        }
        eb->used_serial = ctx->serial;
        [ctx->enc drawIndexedPrimitives:prim
                             indexCount:(NSUInteger)count
                              indexType:itype
                            indexBuffer:ib
                      indexBufferOffset:offset
                          instanceCount:(NSUInteger)instances
                             baseVertex:base_vertex
                           baseInstance:0];
        return;
    }
    int64_t bias = base_vertex;
    int shadow = 0;
    uint32_t *picked = NULL;
    if (client) {
        GLint lo = 0, hi = -1;
        if (range) lo = range[0], hi = range[1];
        if (hi < lo) mgl_index_range(src, type, count, &lo, &hi);
        if (!ctx->primitive_restart && mgl_scattered(ctx, lo, hi, count)) {
            picked = malloc(2 * sizeof(uint32_t) * (size_t)count);
            for (GLsizei k = 0; k < count; ++k) picked[k] = mgl_index_at(src, type, k);
            shadow = mgl_picked_arrays(ctx, base_vertex, picked + count, mgl_pick_vertices(picked, count, picked + count));
            if (shadow) {
                src = (const uint8_t *)picked;
                type = GL_UNSIGNED_INT;
                bias = 0;
            }
        }
        if (!shadow) {
            shadow = mgl_client_arrays(ctx, lo + base_vertex, hi + base_vertex);
            if (shadow) bias = -(int64_t)lo;
        }
    }
    if (convert) {
        draw_converted(ctx, mode, count, type, src, bias, instances, 0);
    } else {
        struct mgl_buffer *ib;
        size_t offset;
        uint32_t *out = mgl_stream_alloc(ctx, (size_t)count * sizeof(uint32_t), &ib, &offset);
        if (out) {
            if (type == GL_UNSIGNED_INT && !bias) memcpy(out, src, (size_t)count * 4);
            else if (type == GL_UNSIGNED_SHORT) {
                for (GLsizei k = 0; k < count; ++k) {
                    uint16_t v;
                    memcpy(&v, src + 2 * (size_t)k, 2);
                    out[k] = (uint32_t)((int64_t)v + bias);
                }
            } else if (type == GL_UNSIGNED_INT) {
                for (GLsizei k = 0; k < count; ++k) {
                    uint32_t v;
                    memcpy(&v, src + 4 * (size_t)k, 4);
                    out[k] = (uint32_t)((int64_t)v + bias);
                }
            } else {
                for (GLsizei k = 0; k < count; ++k) out[k] = (uint32_t)((int64_t)src[k] + bias);
            }
            if (prepare(ctx)) {
                ib->used_serial = ctx->serial;
                [ctx->enc drawIndexedPrimitives:prim
                                     indexCount:(NSUInteger)count
                                      indexType:MTLIndexTypeUInt32
                                    indexBuffer:ib->mtl
                              indexBufferOffset:(NSUInteger)offset
                                  instanceCount:(NSUInteger)instances
                                     baseVertex:0
                                   baseInstance:0];
            }
        }
    }
    free(picked);
    if (shadow) mgl_client_arrays_done(ctx);
}

/* A draw that mgl_detour took over, or a part of it, the ordinary way. */
void mgl_draw_again(struct mgl_ctx *ctx, GLenum mode, GLint first, GLsizei count, GLenum type, const void *src, GLsizei instances)
{
    unsigned lines = ctx->detour & MGL_DETOUR_LINES;
    ctx->detour &= ~(unsigned)MGL_DETOUR_LINES;
    struct mgl_buffer *elements = ctx->vao->elements;
    ctx->vao->elements = NULL;
    if (src) draw_elements(mode, count, type, src, instances, first, NULL);
    else draw_arrays(mode, first, count, instances, 0);
    ctx->vao->elements = elements;
    ctx->detour |= lines;
}

static void draw_range(GLenum mode, GLsizei count, GLenum type, const GLvoid *indices)
{
    struct mgl_ctx *ctx = mgl_current;
    GLint range[2] = {0, -1};
    int join = ctx && indices ? mgl_join_elements(ctx, mode, count, type, indices, range) : MGL_JOIN_REFUSED;
    if (join == MGL_JOINED) return;
    draw_elements(mode, count, type, indices, 1, 0, range);
    if (join == MGL_JOIN_NEXT) ctx->imm_pending = MGL_PENDING_ALONE;
}

void mgl_glDrawArrays(GLenum mode, GLint first, GLsizei count)
{
    struct mgl_ctx *ctx = mgl_current;
    int join = ctx ? mgl_join_arrays(ctx, mode, &first, &count, 1) : MGL_JOIN_REFUSED;
    if (join == MGL_JOINED) return;
    draw_arrays(mode, first, count, 1, 0);
    if (join == MGL_JOIN_NEXT) ctx->imm_pending = MGL_PENDING_ALONE;
}
void mgl_glDrawArraysInstanced(GLenum mode, GLint first, GLsizei count, GLsizei n) { draw_arrays(mode, first, count, n, 0); }
void mgl_glDrawArraysInstancedARB(GLenum mode, GLint first, GLsizei count, GLsizei n) { draw_arrays(mode, first, count, n, 0); }
void mgl_glDrawElements(GLenum mode, GLsizei count, GLenum type, const GLvoid *indices) { draw_range(mode, count, type, indices); }
void mgl_glDrawRangeElements(GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type, const GLvoid *indices)
{
    (void)start;
    (void)end;
    draw_range(mode, count, type, indices);
}
void mgl_glDrawElementsBaseVertex(GLenum mode, GLsizei count, GLenum type, const GLvoid *indices, GLint base)
{
    draw_elements(mode, count, type, indices, 1, base, NULL);
}
void mgl_glDrawRangeElementsBaseVertex(GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type,
                                       const GLvoid *indices, GLint base)
{
    (void)start;
    (void)end;
    draw_elements(mode, count, type, indices, 1, base, NULL);
}
void mgl_glDrawElementsInstanced(GLenum mode, GLsizei count, GLenum type, const GLvoid *indices, GLsizei n)
{
    draw_elements(mode, count, type, indices, n, 0, NULL);
}
void mgl_glDrawElementsInstancedARB(GLenum mode, GLsizei count, GLenum type, const GLvoid *indices, GLsizei n)
{
    draw_elements(mode, count, type, indices, n, 0, NULL);
}
void mgl_glDrawElementsInstancedBaseVertex(GLenum mode, GLsizei count, GLenum type, const GLvoid *indices, GLsizei n, GLint base)
{
    draw_elements(mode, count, type, indices, n, base, NULL);
}

/* clears */

/* Metal's newest language takes ten times as long to compile a shader with a texture. */
static MTLCompileOptions *builtin_options(void)
{
    MTLCompileOptions *options = [[MTLCompileOptions new] autorelease];
    options.languageVersion = MTLLanguageVersion2_3;
    return options;
}

static id<MTLRenderPipelineState> clear_pipeline(struct mgl_ctx *ctx, const struct targets *t, unsigned color_mask,
                                                  const uint8_t *write_masks, int samples)
{
    struct {
        int tag;
        MTLPixelFormat color[MGL_DRAW_BUFFERS];
        uint8_t masks[MGL_DRAW_BUFFERS];
        MTLPixelFormat depth, stencil;
        int samples;
        unsigned mask;
    } key;
    memset(&key, 0, sizeof(key));
    key.tag = 0x434c5251;
    for (int k = 0; k < MGL_DRAW_BUFFERS; ++k) {
        key.color[k] = color_format(ctx, t, k);
        key.masks[k] = (color_mask & (1u << k)) ? write_masks[k] : 0;
    }
    key.depth = depth_format(ctx, t);
    key.stencil = stencil_format(ctx, t);
    key.samples = samples;
    key.mask = color_mask;
    id<MTLRenderPipelineState> state = mgl_cache_get(&ctx->pipe_cache, &key, sizeof(key));
    if (state) {
        return state;
    }
    NSMutableString *src = [NSMutableString stringWithString:
        @"#include <metal_stdlib>\nusing namespace metal;\n"
         "struct ClearIn { float4 color[8]; int4 icolor[8]; float depth; };\n"
         "struct VOut { float4 pos [[position]]; };\n"
         "vertex VOut clear_vs(uint vid [[vertex_id]], constant ClearIn &c [[buffer(0)]]) {\n"
         "  float2 p = float2((vid << 1) & 2, vid & 2);\n"
         "  VOut o; o.pos = float4(p * 2.0 - 1.0, c.depth, 1.0); return o; }\n"
         "struct FOut {\n"];
    for (int k = 0; k < MGL_DRAW_BUFFERS; ++k) {
        if (key.color[k] == MTLPixelFormatInvalid) continue;
        const char *type = !integer_format(key.color[k]) ? "float4" : mgl_format_signed(key.color[k]) ? "int4" : "uint4";
        [src appendFormat:@"  %s c%d [[color(%d)]];\n", type, k, k];
    }
    [src appendString:@"};\nfragment FOut clear_fs(constant ClearIn &c [[buffer(0)]]) {\n  FOut o;\n"];
    for (int k = 0; k < MGL_DRAW_BUFFERS; ++k) {
        if (key.color[k] == MTLPixelFormatInvalid) continue;
        if (integer_format(key.color[k])) [src appendFormat:@"  o.c%d = %s(c.icolor[%d]);\n", k, mgl_format_signed(key.color[k]) ? "int4" : "uint4", k];
        else [src appendFormat:@"  o.c%d = c.color[%d];\n", k, k];
    }
    [src appendString:@"  return o; }\n"];
    NSError *error = nil;
    id<MTLLibrary> lib = [ctx->device newLibraryWithSource:src options:builtin_options() error:&error];
    if (!lib) {
        mgl_log("clear shader: %s", error.localizedDescription.UTF8String);
        return nil;
    }
    MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
    id<MTLFunction> vs = [lib newFunctionWithName:@"clear_vs"], fs = [lib newFunctionWithName:@"clear_fs"];
    d.vertexFunction = vs;
    d.fragmentFunction = fs;
    for (int k = 0; k < MGL_DRAW_BUFFERS; ++k) {
        if (key.color[k] == MTLPixelFormatInvalid) continue;
        d.colorAttachments[(NSUInteger)k].pixelFormat = key.color[k];
        uint8_t m = key.masks[k];
        d.colorAttachments[(NSUInteger)k].writeMask = (m & 1 ? MTLColorWriteMaskRed : 0) | (m & 2 ? MTLColorWriteMaskGreen : 0) |
                                                     (m & 4 ? MTLColorWriteMaskBlue : 0) | (m & 8 ? MTLColorWriteMaskAlpha : 0);
    }
    d.depthAttachmentPixelFormat = key.depth;
    d.stencilAttachmentPixelFormat = key.stencil;
    d.rasterSampleCount = (NSUInteger)samples;
    state = [ctx->device newRenderPipelineStateWithDescriptor:d error:&error];
    if (!state) mgl_log("clear pipeline: %s", error.localizedDescription.UTF8String);
    [d release];
    [vs release];
    [fs release];
    [lib release];
    if (state) {
        mgl_cache_put(&ctx->pipe_cache, &key, sizeof(key), state);
        [state release];
    }
    return state;
}

struct clear_request {
    unsigned color_mask;
    GLfloat color[MGL_DRAW_BUFFERS][4];
    GLint icolor[MGL_DRAW_BUFFERS][4];
    int depth, stencil;
    GLdouble depth_value;
    GLint stencil_value;
};

static void clear_quad(struct mgl_ctx *ctx, const struct clear_request *r, int whole)
{
    if (!whole) ensure_pass(ctx, r->color_mask != 0);
    struct targets *t = ctx_targets(ctx);
    uint8_t masks[MGL_DRAW_BUFFERS];
    for (int k = 0; k < MGL_DRAW_BUFFERS; ++k) masks[k] = ctx->blend[k].mask;
    id<MTLRenderPipelineState> state = clear_pipeline(ctx, t, r->color_mask, masks, sample_count(ctx, t));
    if (!state) return;
    struct ds_key key;
    memset(&key, 0, sizeof(key));
    int has_depth = depth_format(ctx, t) != MTLPixelFormatInvalid, has_stencil = stencil_format(ctx, t) != MTLPixelFormatInvalid;
    key.depth_test = (uint8_t)(r->depth && has_depth);
    key.depth_write = (uint8_t)(r->depth && has_depth && (whole || ctx->depth_mask));
    key.depth_func = GL_ALWAYS;
    key.stencil_test = (uint8_t)(r->stencil && has_stencil);
    for (int f = 0; f < 2; ++f) {
        key.face[f].func = GL_ALWAYS;
        key.face[f].fail = key.face[f].zfail = GL_KEEP;
        key.face[f].zpass = GL_REPLACE;
        key.face[f].mask = 0xff;
        key.face[f].writemask = whole ? 0xff : ctx->stencil[0].writemask & 0xff;
    }
    struct {
        float color[8][4];
        int32_t icolor[8][4];
        float depth;
        float pad[3];
    } constants;
    memset(&constants, 0, sizeof(constants));
    memcpy(constants.color, r->color, sizeof(constants.color));
    memcpy(constants.icolor, r->icolor, sizeof(constants.icolor));
    constants.depth = (float)r->depth_value;
    [ctx->enc setRenderPipelineState:state];
    [ctx->enc setDepthStencilState:depth_state_for(ctx, &key)];
    if (key.stencil_test) [ctx->enc setStencilReferenceValue:(uint32_t)r->stencil_value & 0xff];
    [ctx->enc setCullMode:MTLCullModeNone];
    [ctx->enc setTriangleFillMode:MTLTriangleFillModeFill];
    [ctx->enc setDepthBias:0 slopeScale:0 clamp:0];
    MTLViewport v = {0, 0, (double)ctx->pass_width, (double)ctx->pass_height, 0, 1};
    [ctx->enc setViewport:v];
    MTLScissorRect sr = {0, 0, (NSUInteger)ctx->pass_width, (NSUInteger)ctx->pass_height};
    if (!whole && !scissor_of(ctx, &sr)) {
        ctx->dirty = MGL_DIRTY_ALL;
        return;
    }
    [ctx->enc setScissorRect:sr];
    [ctx->enc setVertexBytes:&constants length:sizeof(constants) atIndex:0];
    [ctx->enc setFragmentBytes:&constants length:sizeof(constants) atIndex:0];
    ctx->bound.bytes[MGL_VERTEX][0].owner = ctx->bound.bytes[MGL_FRAGMENT][0].owner = NULL;
    [ctx->enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    ctx->bound_pipeline = nil;
    ctx->bound_ds = nil;
    ctx->dirty = MGL_DIRTY_ALL;
    mark_all_written(ctx);
}

static void draw_quad(struct mgl_ctx *ctx, id<MTLFunction> fragment, const void *constants, size_t size, id<MTLTexture> texture,
                      const struct ds_key *ds, int colors)
{
    struct targets *t = ctx_targets(ctx);
    struct {
        int tag, samples;
        void *fragment;
        MTLPixelFormat color[MGL_DRAW_BUFFERS], depth, stencil;
        uint8_t masks[MGL_DRAW_BUFFERS];
    } key;
    memset(&key, 0, sizeof(key));
    key.tag = 0x51554144;
    key.samples = sample_count(ctx, t);
    key.fragment = fragment;
    key.depth = depth_format(ctx, t);
    key.stencil = stencil_format(ctx, t);
    for (int k = 0; k < MGL_DRAW_BUFFERS; ++k) {
        key.color[k] = color_format(ctx, t, k);
        key.masks[k] = colors ? ctx->blend[k].mask : 0;
    }
    id<MTLRenderPipelineState> state = mgl_cache_get(&ctx->pipe_cache, &key, sizeof(key));
    if (!state) {
        id<MTLFunction> vertex = mgl_compile_msl(ctx, "#include <metal_stdlib>\nusing namespace metal;\n"
                                                      "struct V { float4 at [[position]]; };\n"
                                                      "vertex V main0(uint k [[vertex_id]])\n"
                                                      "{ V v; v.at = float4(float2((k << 1) & 2, k & 2) * 2 - 1, 0, 1); return v; }\n");
        MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
        d.vertexFunction = vertex;
        d.fragmentFunction = fragment;
        for (int k = 0; k < MGL_DRAW_BUFFERS; ++k) {
            if (key.color[k] == MTLPixelFormatInvalid) continue;
            uint8_t m = key.masks[k];
            d.colorAttachments[(NSUInteger)k].pixelFormat = key.color[k];
            d.colorAttachments[(NSUInteger)k].writeMask = (m & 1 ? MTLColorWriteMaskRed : 0) | (m & 2 ? MTLColorWriteMaskGreen : 0) |
                                                         (m & 4 ? MTLColorWriteMaskBlue : 0) | (m & 8 ? MTLColorWriteMaskAlpha : 0);
        }
        d.depthAttachmentPixelFormat = key.depth;
        d.stencilAttachmentPixelFormat = key.stencil;
        d.rasterSampleCount = (NSUInteger)key.samples;
        NSError *error = nil;
        state = [ctx->device newRenderPipelineStateWithDescriptor:d error:&error];
        [d release];
        [vertex release];
        if (!state) {
            mgl_log("quad: %s", error.localizedDescription.UTF8String);
            return;
        }
        mgl_cache_put(&ctx->pipe_cache, &key, sizeof(key), state);
        [state release];
    }
    MTLScissorRect r;
    ctx->dirty = MGL_DIRTY_ALL;
    if (!scissor_of(ctx, &r)) return;
    MTLViewport v = {0, 0, (double)ctx->pass_width, (double)ctx->pass_height, 0, 1};
    [ctx->enc setRenderPipelineState:state];
    [ctx->enc setDepthStencilState:depth_state_for(ctx, ds)];
    [ctx->enc setCullMode:MTLCullModeNone];
    [ctx->enc setTriangleFillMode:MTLTriangleFillModeFill];
    [ctx->enc setDepthBias:0 slopeScale:0 clamp:0];
    [ctx->enc setViewport:v];
    [ctx->enc setScissorRect:r];
    [ctx->enc setFragmentBytes:constants length:size atIndex:0];
    [ctx->enc setFragmentTexture:texture atIndex:0];
    memset(&ctx->bound, 0, sizeof(ctx->bound));
    [ctx->enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    ctx->bound_pipeline = nil;
    ctx->bound_ds = nil;
    mark_all_written(ctx);
}

/* Covers what the scissor leaves of the draw buffers with one fragment function. */
void mgl_draw_quad(struct mgl_ctx *ctx, id<MTLFunction> fragment, const void *constants, size_t size, id<MTLTexture> texture)
{
    struct ds_key ds;
    memset(&ds, 0, sizeof(ds));
    ds.depth_func = GL_ALWAYS;
    settle_targets(ctx);
    mgl_ensure_pass(ctx);
    draw_quad(ctx, fragment, constants, size, texture, &ds, 1);
}

/* Puts depths, stencil values or both into the buffers, past every test but the scissor's. */
int mgl_draw_values(struct mgl_ctx *ctx, const float *depths, const float *stencils, int w, int h, const float raster[2], const float zoom[2])
{
    settle_targets(ctx);
    struct targets *t = ctx_targets(ctx);
    if ((depths && depth_format(ctx, t) == MTLPixelFormatInvalid) || (stencils && stencil_format(ctx, t) == MTLPixelFormatInvalid)) return 0;
    int which = (depths != NULL) | (stencils != NULL) << 1;
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRG32Float width:(NSUInteger)w height:(NSUInteger)h mipmapped:NO];
    d.usage = MTLTextureUsageShaderRead;
    d.storageMode = MTLStorageModeShared;
    id<MTLTexture> image = [ctx->device newTextureWithDescriptor:d];
    float *both = malloc((size_t)w * (size_t)h * 8);
    for (size_t k = 0; k < (size_t)w * (size_t)h; ++k) {
        both[2 * k] = depths ? depths[k] : 0;
        both[2 * k + 1] = stencils ? stencils[k] : 0;
    }
    [image replaceRegion:MTLRegionMake2D(0, 0, (NSUInteger)w, (NSUInteger)h) mipmapLevel:0 withBytes:both bytesPerRow:(NSUInteger)w * 8];
    free(both);
    if (!ctx->value_quads[which]) {
        char text[1200];
        snprintf(text, sizeof(text), "#include <metal_stdlib>\nusing namespace metal;\n"
                 "struct C { float2 raster, zoom; };\n"
                 "struct O { %s %s };\n"
                 "fragment O main0(float4 at [[position]], constant C &c [[buffer(0)]], texture2d<float> image [[texture(0)]])\n"
                 "{ float2 p = floor((at.xy - c.raster) / c.zoom);\n"
                 "if (any(p < 0) || p.x >= image.get_width() || p.y >= image.get_height()) discard_fragment();\n"
                 "float2 v = image.read(uint2(max(p, 0))).xy; O o; %s %s return o; }\n",
                 depths ? "float depth [[depth(any)]];" : "", stencils ? "uint stencil [[stencil]];" : "", depths ? "o.depth = v.x;" : "",
                 stencils ? "o.stencil = uint(v.y);" : "");
        ctx->value_quads[which] = mgl_compile_msl(ctx, text);
    }
    struct ds_key ds;
    memset(&ds, 0, sizeof(ds));
    ds.depth_func = GL_ALWAYS;
    ds.depth_test = depths != NULL;
    ds.depth_write = depths && ctx->depth_mask;
    ds.stencil_test = stencils != NULL;
    for (int f = 0; f < 2; ++f) {
        ds.face[f].func = GL_ALWAYS;
        ds.face[f].fail = ds.face[f].zfail = GL_KEEP;
        ds.face[f].zpass = GL_REPLACE;
        ds.face[f].mask = 0xff;
        ds.face[f].writemask = ctx->stencil[0].writemask & 0xff;
    }
    const float constants[4] = {raster[0], raster[1], zoom[0], zoom[1]};
    if (ctx->value_quads[which]) {
        mgl_ensure_pass(ctx);
        draw_quad(ctx, ctx->value_quads[which], constants, sizeof(constants), image, &ds, 0);
    }
    [image release];
    return 1;
}

/* Gives a buffer without a window, drawn into before, its picture back: colors, depths or both. */
void mgl_fill_offscreen(struct mgl_ctx *ctx, int w, int h, const void *rgba, const float *depths)
{
    struct mgl_framebuffer *draw = ctx->draw_fb;
    GLenum buffer = ctx->default_fb.draw_buffers[0];
    int scissor = ctx->scissor_test;
    GLboolean mask = ctx->depth_mask;
    ctx->draw_fb = &ctx->default_fb;
    ctx->default_fb.draw_buffers[0] = ctx->single_buffered ? GL_FRONT : GL_BACK;
    ctx->scissor_test = 0;
    ctx->depth_mask = 1;
    ctx->pass_dirty = 1;
    settle_targets(ctx);
    finish_drawing(ctx);
    mgl_drop_other_buffers(ctx);
    static const float from[2] = {0, 0}, one[2] = {1, 1};
    if (depths) mgl_draw_values(ctx, depths, NULL, w, h, from, one);
    if (depths) finish_drawing(ctx);
    if (rgba && ctx->fb0_color) {
        id<MTLBuffer> pixels = [ctx->device newBufferWithBytes:rgba length:(NSUInteger)w * (NSUInteger)h * 4 options:MTLResourceStorageModeShared];
        [mgl_blit_encoder(ctx) copyFromBuffer:pixels
                                 sourceOffset:0
                            sourceBytesPerRow:(NSUInteger)w * 4
                          sourceBytesPerImage:(NSUInteger)w * (NSUInteger)h * 4
                                   sourceSize:MTLSizeMake((NSUInteger)MIN(w, ctx->fb0_width), (NSUInteger)MIN(h, ctx->fb0_height), 1)
                                    toTexture:ctx->fb0_color
                             destinationSlice:0
                             destinationLevel:0
                            destinationOrigin:MTLOriginMake(0, 0, 0)];
        ctx->fb0_ms_stale[0] = 1;
        [pixels release];
    }
    ctx->draw_fb = draw;
    ctx->default_fb.draw_buffers[0] = buffer;
    ctx->scissor_test = scissor;
    ctx->depth_mask = mask;
    ctx->fb0_drawn = 0;
    ctx->pass_dirty = 1;
    ctx->dirty = MGL_DIRTY_ALL;
}

static void clear_with_quad(struct mgl_ctx *ctx, const struct clear_request *r) { clear_quad(ctx, r, 0); }

static int covers_all(struct mgl_ctx *ctx)
{
    if (!ctx->scissor_test) return 1;
    return ctx->scissor[0] <= 0 && ctx->scissor[1] <= 0 && mgl_scissor_end(ctx, 0) >= ctx->pass_width && mgl_scissor_end(ctx, 1) >= ctx->pass_height;
}

static void flush_tail(struct mgl_ctx *ctx)
{
    struct clear_request r;
    memset(&r, 0, sizeof(r));
    r.depth = ctx->tail.depth;
    r.depth_value = ctx->tail.depth_value;
    r.stencil = ctx->tail.stencil;
    r.stencil_value = ctx->tail.stencil_value;
    ctx->tail.depth = ctx->tail.stencil = 0;
    clear_quad(ctx, &r, 1);
}

static int defer_tail(struct mgl_ctx *ctx, const struct clear_request *r)
{
    if (!ctx->pass_open || r->color_mask || !covers_all(ctx) || ctx->load.pending) return 0;
    unsigned writemask = ctx->stencil[0].writemask & 0xff;
    if (r->stencil && writemask && writemask != 0xff) return 0;
    struct targets *t = ctx_targets(ctx);
    if (t->depth.texture) t->depth.texture->twin_fresh = 0;
    if (t->stencil.texture) t->stencil.texture->twin_fresh = 0;
    if (r->depth && ctx->depth_mask && !(ctx->known.depth && ctx->known.depth_value == r->depth_value)) {
        ctx->tail.depth = ctx->known.depth = 1;
        ctx->tail.depth_value = ctx->known.depth_value = r->depth_value;
    }
    GLint stencil = r->stencil_value & 0xff;
    if (r->stencil && writemask && !(ctx->known.stencil && ctx->known.stencil_value == stencil)) {
        ctx->tail.stencil = ctx->known.stencil = 1;
        ctx->tail.stencil_value = ctx->known.stencil_value = stencil;
    }
    return 1;
}

static int clear_clashes(const struct mgl_texture *x, const struct mgl_pass_target *pt)
{
    return (x->clear.color || x->clear.depth || x->clear.stencil) && (x->clear.level != pt->level || x->clear.layer != pt->layer);
}

void mgl_pass_finish(struct mgl_ctx *ctx)
{
    struct targets *t = ctx_targets(ctx);
    int drop_depth = 0, drop_stencil = 0;
    if (ctx->tail.depth || ctx->tail.stencil) {
        struct mgl_texture *dx = t->fb0_depth ? NULL : t->depth.texture;
        const struct mgl_pass_target *spt = t->stencil.texture ? &t->stencil : &t->depth;
        struct mgl_texture *sx = t->fb0_depth ? NULL : spt->texture;
        int ok = (!ctx->tail.depth || (dx && !clear_clashes(dx, &t->depth))) &&
                 (!ctx->tail.stencil || (sx && !clear_clashes(sx, spt)));
        if (ok) {
            if (ctx->tail.depth) {
                dx->clear.depth = 1;
                dx->clear.level = t->depth.level;
                dx->clear.layer = t->depth.layer;
                dx->clear.depth_value = ctx->tail.depth_value;
                drop_depth = 1;
            }
            if (ctx->tail.stencil) {
                sx->clear.stencil = 1;
                sx->clear.level = spt->level;
                sx->clear.layer = spt->layer;
                sx->clear.stencil_value = ctx->tail.stencil_value;
                drop_stencil = 1;
            }
            ctx->tail.depth = ctx->tail.stencil = 0;
            note_clear_put_off();
        } else {
            flush_tail(ctx);
        }
    }
    if (ctx->pass_depth) [ctx->enc setDepthStoreAction:drop_depth ? MTLStoreActionDontCare : MTLStoreActionStore];
    if (ctx->pass_stencil) [ctx->enc setStencilStoreAction:drop_stencil ? MTLStoreActionDontCare : MTLStoreActionStore];
    ctx->pass_depth = ctx->pass_stencil = 0;
}

static void do_clear(struct mgl_ctx *ctx, const struct clear_request *r)
{
    settle(ctx, r->color_mask != 0);
    struct targets *t = ctx_targets(ctx);
    if (!ctx->pass_open && covers_all(ctx)) {
        int ok = 1;
        for (int k = 0; k < MGL_DRAW_BUFFERS; ++k)
            if ((r->color_mask & (1u << k)) && (ctx->blend[k].mask != 0xf || integer_format(color_format(ctx, t, k)))) ok = 0;
        if (r->depth && !ctx->depth_mask) ok = 0;
        if (r->stencil && (ctx->stencil[0].writemask & 0xff) != 0xff) ok = 0;
        if (ok) {
            for (int k = 0; k < MGL_DRAW_BUFFERS; ++k)
                if (r->color_mask & (1u << k)) {
                    memcpy(ctx->load.color[k], r->color[k], sizeof(ctx->load.color[k]));
                    ctx->load.color_mask |= 1u << k;
                }
            if (r->depth) {
                ctx->load.has_depth = 1;
                ctx->load.depth = r->depth_value;
            }
            if (r->stencil) {
                ctx->load.has_stencil = 1;
                ctx->load.stencil = r->stencil_value;
            }
            ctx->load.pending = 1;
            return;
        }
    }
    if (defer_tail(ctx, r)) return;
    if (ctx->tail.depth || ctx->tail.stencil) flush_tail(ctx);
    if (r->depth) ctx->known.depth = 0;
    if (r->stencil) ctx->known.stencil = 0;
    clear_with_quad(ctx, r);
}

/* One set of bits is behind both kinds of clear color, as in Apple's OpenGL. */
static void clear_words(struct mgl_ctx *ctx, MTLPixelFormat format, struct clear_request *r, int k)
{
    if (!integer_format(format)) {
        memcpy(r->color[k], ctx->clear_integer, sizeof(r->color[k]));
        for (int c = 0; c < 4; ++c)
            if (r->color[k][c] != r->color[k][c]) r->color[k][c] = 0;
        return;
    }
    GLint v[4];
    memcpy(v, ctx->clear_is_integer ? (const void *)ctx->clear_integer : ctx->clear_color, sizeof(v));
    mgl_pixel wide, back;
    uint8_t texel[16];
    int is_signed = mgl_format_signed(format);
    for (int c = 0; c < 4; ++c) wide[c] = is_signed ? (double)v[c] : (double)(GLuint)v[c];
    if (mgl_store_row(format, &wide, 1, texel) && mgl_load_row(format, texel, 1, &back))
        for (int c = 0; c < 4; ++c) v[c] = is_signed ? (GLint)back[c] : (GLint)(GLuint)back[c];
    memcpy(r->icolor[k], v, sizeof(v));
}

void mgl_glClear(GLbitfield mask)
{
    CTX;
    if (ctx->ffp) MGL_LISTED(ctx, mgl_glClear(mask));
    if (ctx->rasterizer_discard || ctx->render_mode || (ctx->detour & MGL_DETOUR_SKIP)) return;
    if ((mask & 0x200 /* GL_ACCUM_BUFFER_BIT */) && ctx->ffp) mgl_accum_clear(ctx);
    GLenum *buffer = &ctx->default_fb.draw_buffers[0], both = *buffer;
    if ((mask & GL_COLOR_BUFFER_BIT) && !ctx->draw_fb->name && draws_both(ctx)) {
        *buffer = GL_FRONT;
        ctx->pass_dirty = 1;
        mgl_glClear(GL_COLOR_BUFFER_BIT);
        *buffer = GL_BACK;
        ctx->pass_dirty = 1;
        mgl_glClear(mask & ~(GLbitfield)0x200);
        *buffer = both;
        return;
    }
    settle(ctx, (mask & GL_COLOR_BUFFER_BIT) != 0);
    struct targets *t = ctx_targets(ctx);
    struct clear_request r;
    memset(&r, 0, sizeof(r));
    if (mask & GL_COLOR_BUFFER_BIT)
        for (int k = 0; k < MGL_DRAW_BUFFERS; ++k) {
            if (color_format(ctx, t, k) == MTLPixelFormatInvalid) continue;
            r.color_mask |= 1u << k;
            memcpy(r.color[k], ctx->clear_color, sizeof(r.color[k]));
            if (ctx->clear_is_integer || integer_format(color_format(ctx, t, k))) clear_words(ctx, color_format(ctx, t, k), &r, k);
        }
    r.depth = (mask & GL_DEPTH_BUFFER_BIT) && depth_format(ctx, t) != MTLPixelFormatInvalid;
    r.stencil = (mask & GL_STENCIL_BUFFER_BIT) && stencil_format(ctx, t) != MTLPixelFormatInvalid;
    r.depth_value = ctx->clear_depth;
    r.stencil_value = ctx->clear_stencil;
    if (!r.color_mask && !r.depth && !r.stencil) return;
    do_clear(ctx, &r);
}

static void clear_buffer(GLenum buffer, GLint drawbuffer, const GLfloat *f, const GLint *i, const GLuint *u, GLfloat depth,
                         GLint stencil)
{
    CTX;
    if (ctx->rasterizer_discard) return;
    settle(ctx, buffer == GL_COLOR);
    struct targets *t = ctx_targets(ctx);
    struct clear_request r;
    memset(&r, 0, sizeof(r));
    if (buffer == GL_COLOR) {
        if (drawbuffer < 0 || drawbuffer >= MGL_DRAW_BUFFERS || color_format(ctx, t, drawbuffer) == MTLPixelFormatInvalid) return;
        r.color_mask = 1u << drawbuffer;
        for (int k = 0; k < 4; ++k) {
            if (f) r.color[drawbuffer][k] = f[k];
            if (i) r.icolor[drawbuffer][k] = i[k];
            if (u) r.icolor[drawbuffer][k] = (GLint)u[k];
            if (!f) r.color[drawbuffer][k] = i ? (GLfloat)i[k] : (GLfloat)u[k];
        }
    } else {
        if (buffer == GL_DEPTH || buffer == GL_DEPTH_STENCIL) {
            r.depth = depth_format(ctx, t) != MTLPixelFormatInvalid;
            r.depth_value = depth < 0 ? 0 : depth > 1 ? 1 : depth;
        }
        if (buffer == GL_STENCIL || buffer == GL_DEPTH_STENCIL) {
            r.stencil = stencil_format(ctx, t) != MTLPixelFormatInvalid;
            r.stencil_value = stencil;
        }
    }
    if (!r.color_mask && !r.depth && !r.stencil) return;
    do_clear(ctx, &r);
}

void mgl_glClearBufferfv(GLenum buffer, GLint drawbuffer, const GLfloat *v)
{
    if (buffer == GL_DEPTH) clear_buffer(buffer, drawbuffer, NULL, NULL, NULL, v[0], 0);
    else clear_buffer(buffer, drawbuffer, v, NULL, NULL, 0, 0);
}

void mgl_glClearBufferiv(GLenum buffer, GLint drawbuffer, const GLint *v)
{
    if (buffer == GL_STENCIL) clear_buffer(buffer, drawbuffer, NULL, NULL, NULL, 0, v[0]);
    else clear_buffer(buffer, drawbuffer, NULL, v, NULL, 0, 0);
}

void mgl_glClearBufferuiv(GLenum buffer, GLint drawbuffer, const GLuint *v) { clear_buffer(buffer, drawbuffer, NULL, NULL, v, 0, 0); }

void mgl_glClearBufferfi(GLenum buffer, GLint drawbuffer, GLfloat depth, GLint stencil)
{
    clear_buffer(buffer, drawbuffer, NULL, NULL, NULL, depth, stencil);
}

/* blits and reads */

enum { BOTH_VALUES = GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT };

static void resolve_depth(struct mgl_ctx *ctx, id<MTLTexture> from, id<MTLTexture> to, int level, int slice, GLbitfield parts)
{
    if (ctx->pass_open) mgl_end_pass(ctx);
    if (ctx->blit) {
        [ctx->blit endEncoding];
        [ctx->blit release];
        ctx->blit = nil;
    }
    @autoreleasepool {
        MTLRenderPassDescriptor *d = [MTLRenderPassDescriptor renderPassDescriptor];
        if (parts & GL_DEPTH_BUFFER_BIT && from.pixelFormat != MTLPixelFormatStencil8) {
            d.depthAttachment.texture = from;
            d.depthAttachment.resolveTexture = to;
            d.depthAttachment.resolveLevel = (NSUInteger)level;
            d.depthAttachment.resolveSlice = (NSUInteger)slice;
            d.depthAttachment.loadAction = MTLLoadActionLoad;
            d.depthAttachment.storeAction = MTLStoreActionStoreAndMultisampleResolve;
        }
        if (parts & GL_STENCIL_BUFFER_BIT && mgl_format_has_stencil(from.pixelFormat)) {
            d.stencilAttachment.texture = from;
            d.stencilAttachment.resolveTexture = to;
            d.stencilAttachment.resolveLevel = (NSUInteger)level;
            d.stencilAttachment.resolveSlice = (NSUInteger)slice;
            d.stencilAttachment.loadAction = MTLLoadActionLoad;
            d.stencilAttachment.storeAction = MTLStoreActionStoreAndMultisampleResolve;
        }
        [[mgl_command_buffer(ctx) renderCommandEncoderWithDescriptor:d] endEncoding];
    }
}

static id<MTLTexture> plain_depth(struct mgl_ctx *ctx)
{
    if (!ctx->fb0_depth || ctx->fb0_depth.sampleCount < 2) return ctx->fb0_depth;
    finish_drawing(ctx);
    if (!ctx->fb0_depth_plain) ctx->fb0_depth_plain = like_fb0(ctx, ctx->fb0_depth_format, 1);
    resolve_depth(ctx, ctx->fb0_depth, ctx->fb0_depth_plain, 0, 0, BOTH_VALUES);
    return ctx->fb0_depth_plain;
}

static id<MTLTexture> read_source(struct mgl_ctx *ctx, int depth_stencil, int *level, int *slice, struct mgl_texture **owner)
{
    struct mgl_framebuffer *fb = ctx->read_fb;
    *level = *slice = 0;
    *owner = NULL;
    if (!fb->name && depth_stencil) return plain_depth(ctx);
    if (!fb->name) {
        int from = fb0_number(ctx, fb->read_buffer == GL_LEFT ? GL_FRONT : fb->read_buffer);
        need_buffer(ctx, from);
        return fb->read_buffer == GL_NONE ? nil : fb0_pixels(ctx, from);
    }
    struct mgl_attachment *a = depth_stencil ? (fb->att[MGL_DEPTH].texture ? &fb->att[MGL_DEPTH] : &fb->att[MGL_STENCIL])
                                             : mgl_fb_color(ctx, fb, fb->read_buffer);
    if (!a || !a->texture) return nil;
    *level = a->level;
    *slice = a->layer;
    *owner = a->texture;
    mgl_texture_flush_clear(ctx, a->texture);
    return mgl_attachment_texture(ctx, a);
}

static id<MTLRenderPipelineState> blit_pipeline(struct mgl_ctx *ctx, MTLPixelFormat dst, int samples)
{
    struct {
        int tag;
        MTLPixelFormat dst;
        int samples;
    } key = {0x424c4954, dst, samples};
    id<MTLRenderPipelineState> state = mgl_cache_get(&ctx->pipe_cache, &key, sizeof(key));
    if (state) {
        return state;
    }
    static NSString *source = @"#include <metal_stdlib>\nusing namespace metal;\n"
                               "struct BlitIn { float4 uv; float4 lod; };\n"
                               "struct VOut { float4 pos [[position]]; float2 uv; };\n"
                               "vertex VOut blit_vs(uint vid [[vertex_id]], constant BlitIn &b [[buffer(0)]]) {\n"
                               "  float2 p = float2((vid << 1) & 2, vid & 2);\n"
                               "  VOut o; o.pos = float4(p.x * 2.0 - 1.0, 1.0 - p.y * 2.0, 0.0, 1.0);\n"
                               "  o.uv = float2(mix(b.uv.x, b.uv.z, p.x * 0.5) * 1.0, mix(b.uv.y, b.uv.w, p.y * 0.5));\n"
                               "  o.uv = float2(b.uv.x + (b.uv.z - b.uv.x) * p.x, b.uv.y + (b.uv.w - b.uv.y) * p.y);\n"
                               "  return o; }\n"
                               "fragment float4 blit_fs(VOut in [[stage_in]], texture2d<float> t [[texture(0)]],\n"
                               "  sampler s [[sampler(0)]], constant BlitIn &b [[buffer(0)]]) {\n"
                               "  return t.sample(s, in.uv, level(b.lod.x)); }\n";
    NSError *error = nil;
    id<MTLLibrary> lib = [ctx->device newLibraryWithSource:source options:builtin_options() error:&error];
    if (!lib) {
        mgl_log("blit shader: %s", error.localizedDescription.UTF8String);
        return nil;
    }
    MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
    id<MTLFunction> vs = [lib newFunctionWithName:@"blit_vs"], fs = [lib newFunctionWithName:@"blit_fs"];
    d.vertexFunction = vs;
    d.fragmentFunction = fs;
    d.colorAttachments[0].pixelFormat = dst;
    d.rasterSampleCount = (NSUInteger)samples;
    state = [ctx->device newRenderPipelineStateWithDescriptor:d error:&error];
    if (!state) mgl_log("blit pipeline: %s", error.localizedDescription.UTF8String);
    [d release];
    [vs release];
    [fs release];
    [lib release];
    if (state) {
        mgl_cache_put(&ctx->pipe_cache, &key, sizeof(key), state);
        [state release];
    }
    return state;
}

static void draw_blit(struct mgl_ctx *ctx, id<MTLTexture> src, int src_level, int src_slice, id<MTLTexture> dst,
                      int dst_level, int dst_slice, GLint sx0, GLint sy0, GLint sx1, GLint sy1, GLint dx0, GLint dy0,
                      GLint dx1, GLint dy1, GLenum filter, const MTLTextureSwizzleChannels *channels, const MTLScissorRect *cut)
{
    id<MTLTexture> view = src;
    if (channels) {
        view = [src newTextureViewWithPixelFormat:src.pixelFormat
                                      textureType:MTLTextureType2D
                                           levels:NSMakeRange((NSUInteger)src_level, 1)
                                           slices:NSMakeRange((NSUInteger)src_slice, 1)
                                          swizzle:*channels];
        src_level = 0;
    } else if (src.textureType != MTLTextureType2D || src_slice) {
        view = [src newTextureViewWithPixelFormat:src.pixelFormat
                                      textureType:MTLTextureType2D
                                           levels:NSMakeRange((NSUInteger)src_level, 1)
                                           slices:NSMakeRange((NSUInteger)src_slice, 1)];
        src_level = 0;
    } else {
        [view retain];
    }
    id<MTLRenderPipelineState> state = blit_pipeline(ctx, dst.pixelFormat, dst.sampleCount > 1 ? (int)dst.sampleCount : 1);
    if (!state) {
        [view release];
        return;
    }
    if (ctx->pass_open) mgl_end_pass(ctx);
    @autoreleasepool {
        MTLRenderPassDescriptor *d = [MTLRenderPassDescriptor renderPassDescriptor];
        d.colorAttachments[0].texture = dst;
        d.colorAttachments[0].level = (NSUInteger)dst_level;
        if (dst.textureType == MTLTextureType3D) d.colorAttachments[0].depthPlane = (NSUInteger)dst_slice;
        else d.colorAttachments[0].slice = (NSUInteger)dst_slice;
        d.colorAttachments[0].loadAction = MTLLoadActionLoad;
        d.colorAttachments[0].storeAction = MTLStoreActionStore;
        if (ctx->blit) {
            [ctx->blit endEncoding];
            [ctx->blit release];
            ctx->blit = nil;
        }
        id<MTLRenderCommandEncoder> e = [mgl_command_buffer(ctx) renderCommandEncoderWithDescriptor:d];
        double sw = (double)(view.width >> src_level), sh = (double)(view.height >> src_level);
        if (sw < 1) sw = 1;
        if (sh < 1) sh = 1;
        int flip_x = (dx0 > dx1) != (sx0 > sx1), flip_y = (dy0 > dy1) != (sy0 > sy1);
        GLint ux0 = sx0 < sx1 ? sx0 : sx1, ux1 = sx0 < sx1 ? sx1 : sx0;
        GLint uy0 = sy0 < sy1 ? sy0 : sy1, uy1 = sy0 < sy1 ? sy1 : sy0;
        struct {
            float uv[4];
            float lod[4];
        } c = {{(float)((flip_x ? ux1 : ux0) / sw), (float)((flip_y ? uy1 : uy0) / sh), (float)((flip_x ? ux0 : ux1) / sw),
                (float)((flip_y ? uy0 : uy1) / sh)},
               {(float)src_level, 0, 0, 0}};
        GLint vx0 = dx0 < dx1 ? dx0 : dx1, vx1 = dx0 < dx1 ? dx1 : dx0;
        GLint vy0 = dy0 < dy1 ? dy0 : dy1, vy1 = dy0 < dy1 ? dy1 : dy0;
        MTLViewport vp = {(double)vx0, (double)vy0, (double)vx1 - vx0, (double)vy1 - vy0, 0, 1};
        [e setRenderPipelineState:state];
        [e setViewport:vp];
        if (cut) [e setScissorRect:*cut];
        struct mgl_sampler_params sp;
        mgl_sampler_defaults(&sp, GL_TEXTURE_2D);
        sp.min_filter = sp.mag_filter = filter == GL_NEAREST ? GL_NEAREST : GL_LINEAR;
        sp.wrap[0] = sp.wrap[1] = GL_CLAMP_TO_EDGE;
        [e setFragmentTexture:view atIndex:0];
        [e setFragmentSamplerState:mgl_sampler_state(ctx, &sp) atIndex:0];
        [e setVertexBytes:&c length:sizeof(c) atIndex:0];
        [e setFragmentBytes:&c length:sizeof(c) atIndex:0];
        [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [e endEncoding];
    }
    [view release];
}

static void note_resolve(struct mgl_texture *owner, id<MTLTexture> dst, int level, int slice)
{
    for (int k = 0; k < owner->resolve_count; ++k)
        if (owner->resolve_ring[k] == dst && owner->resolve_at[k][0] == level && owner->resolve_at[k][1] == slice) {
            owner->resolve_last = k;
            return;
        }
    int k = owner->resolve_count < 8 ? owner->resolve_count++ : (owner->resolve_last + 1) % 8;
    if (k < owner->resolve_count - 1 || owner->resolve_count == 8) [owner->resolve_ring[k] release];
    owner->resolve_ring[k] = [dst retain];
    owner->resolve_at[k][0] = level;
    owner->resolve_at[k][1] = slice;
    owner->resolve_last = k;
}

static int resolve_at_pass_end(struct mgl_ctx *ctx, GLint sx0, GLint sy0, GLint sx1, GLint sy1, GLint dx0, GLint dy0,
                               GLint dx1, GLint dy1)
{
    if (!ctx->pass_open || !ctx->deferred_store || sx0 || sy0 || dx0 || dy0 || sx1 != dx1 || sy1 != dy1) return 0;
    int level, slice;
    struct mgl_texture *owner;
    id<MTLTexture> src = read_source(ctx, 0, &level, &slice, &owner);
    if (!src || !owner || !owner->resolve_count) return 0;
    int guess = (owner->resolve_last + 1) % owner->resolve_count;
    int k = 0;
    while (k < 8 && !((ctx->deferred_store & (1u << k)) && ctx->pass_resolve[k] == owner)) ++k;
    if (k == 8 || (int)(src.width >> level) != sx1 || (int)(src.height >> level) != sy1) return 0;
    struct targets nt;
    compute_targets(ctx, &nt);
    struct mgl_texture *dt = nt.color[0].texture;
    if (nt.fb0_color || !dt || dt->mtl != owner->resolve_ring[guess] || nt.color[0].level != owner->resolve_at[guess][0] ||
        nt.color[0].layer != owner->resolve_at[guess][1])
        return 0;
    /* tiles finish one by one, and this pass may still read the picture that a finished tile would resolve over */
    if (dt->read_pass == ctx->pass_id) return 0;
    owner->resolve_last = guess;
    for (int j = 1; j < MGL_DRAW_BUFFERS; ++j)
        if (nt.color[j].texture) return 0;
    ctx->resolve_now |= 1u << k;
    mgl_end_pass(ctx);
    mgl_texture_written(ctx, dt);
    dt->used_serial = ctx->serial;
    owner->used_serial = ctx->serial;
    return 1;
}

static int chain_learned(struct mgl_ctx *ctx, const struct mgl_chain *c)
{
    for (int k = 0; k < 4; ++k) {
        const struct mgl_chain *l = &ctx->chain_learned[k];
        if (l->texture == c->texture && l->scratch == c->scratch && l->texture_name == c->texture_name &&
            l->scratch_name == c->scratch_name)
            return 1;
    }
    return 0;
}

static int mip_chain(struct mgl_ctx *ctx, GLint sx0, GLint sy0, GLint sx1, GLint sy1, GLint dx0, GLint dy0, GLint dx1,
                     GLint dy1, GLbitfield mask, GLenum filter)
{
    struct mgl_chain was = ctx->chain;
    memset(&ctx->chain, 0, sizeof(ctx->chain));
    if (mask != GL_COLOR_BUFFER_BIT || sx0 || sy0 || dx0 || dy0 || sx1 <= 0 || sy1 <= 0) return 0;
    struct mgl_framebuffer *rf = ctx->read_fb;
    struct targets *t = ctx_targets(ctx);
    if (!rf->name || t->fb0_color || !t->color[0].texture) return 0;
    for (int k = 1; k < MGL_DRAW_BUFFERS; ++k)
        if (t->color[k].texture) return 0;
    struct mgl_attachment *a = mgl_fb_color(ctx, rf, rf->read_buffer);
    if (!a || !a->texture) return 0;
    struct mgl_texture *src = a->texture, *dst = t->color[0].texture;
    if (src->is_renderbuffer && !dst->is_renderbuffer) {
        if (was.texture == dst && was.scratch == src && t->color[0].level == was.level + 1 && t->color[0].layer == was.layer &&
            sx1 == was.width && sy1 == was.height && dx1 == was.width && dy1 == was.height && !chain_learned(ctx, &was))
            ctx->chain_learned[ctx->chain_next++ % 4] = was;
        return 0;
    }
    if (src->is_renderbuffer || !dst->is_renderbuffer || filter != GL_LINEAR) return 0;
    if (src->target != GL_TEXTURE_2D && src->target != GL_TEXTURE_CUBE_MAP) return 0;
    mgl_texture_realize(ctx, src);
    mgl_texture_realize(ctx, dst);
    id<MTLTexture> s = src->mtl, d = dst->mtl;
    if (!s || !d || s.pixelFormat != d.pixelFormat || s.sampleCount != 1 || d.sampleCount != 1) return 0;
    if (linear_of(s.pixelFormat) != MTLPixelFormatInvalid || integer_format(s.pixelFormat) || mgl_format_is_depth(s.pixelFormat))
        return 0;
    int level = a->level, layer = a->layer;
    int w = (int)(s.width >> level), h = (int)(s.height >> level);
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    int w2 = w > 1 ? w / 2 : 1, h2 = h > 1 ? h / 2 : 1;
    if ((w == 1 && h == 1) || sx1 != w || sy1 != h || dx1 != w2 || dy1 != h2 || (NSUInteger)level + 1 >= s.mipmapLevelCount ||
        (int)d.width < w2 || (int)d.height < h2)
        return 0;
    ctx->chain = (struct mgl_chain){src, dst, src->name, dst->name, level, layer, w2, h2};
    if (!chain_learned(ctx, &ctx->chain)) return 0;
    mgl_texture_flush_clear(ctx, src);
    mgl_texture_flush_clear(ctx, dst);
    id<MTLBlitCommandEncoder> b = mgl_blit_encoder(ctx);
    id<MTLTexture> view = [s newTextureViewWithPixelFormat:s.pixelFormat
                                               textureType:MTLTextureType2D
                                                    levels:NSMakeRange((NSUInteger)level, 2)
                                                    slices:NSMakeRange((NSUInteger)layer, 1)];
    [b generateMipmapsForTexture:view];
    [b copyFromTexture:s
              sourceSlice:(NSUInteger)layer
              sourceLevel:(NSUInteger)level + 1
             sourceOrigin:MTLOriginMake(0, 0, 0)
               sourceSize:MTLSizeMake((NSUInteger)w2, (NSUInteger)h2, 1)
                toTexture:d
         destinationSlice:0
         destinationLevel:0
        destinationOrigin:MTLOriginMake(0, 0, 0)];
    [view release];
    mgl_texture_written(ctx, src);
    mgl_texture_written(ctx, dst);
    return 1;
}

/* Source games draw in the size chosen in their settings and shrink that to the window, which counts points. Shown is what
   was drawn, as far as the display has the pixels, unless something else is drawn over the shrunk picture. */
static void keep_fine(struct mgl_ctx *ctx, id<MTLTexture> src, int level, int slice, GLint sx0, GLint sy0, GLint sx1, GLint sy1,
                      GLint dx0, GLint dy0, GLint dx1, GLint dy1)
{
    int w = ctx->fb0_width, h = ctx->fb0_height;
    int fw = abs(sx1 - sx0) < ctx->fine_limit[0] ? abs(sx1 - sx0) : ctx->fine_limit[0];
    int fh = abs(sy1 - sy0) < ctx->fine_limit[1] ? abs(sy1 - sy0) : ctx->fine_limit[1];
    if (fw <= w || fh <= h || (dx0 && dx1) || (dy0 && dy1) || abs(dx1 - dx0) != w || abs(dy1 - dy0) != h || dx0 + dx1 != w || dy0 + dy1 != h)
        return;
    if (!ctx->fine || (int)ctx->fine.width != fw || (int)ctx->fine.height != fh) {
        MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:ctx->fb0_color.pixelFormat width:(NSUInteger)fw
                                                                                    height:(NSUInteger)fh mipmapped:NO];
        d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        d.storageMode = MTLStorageModePrivate;
        [ctx->fine release];
        ctx->fine = [ctx->device newTextureWithDescriptor:d];
    }
    draw_blit(ctx, src, level, slice, ctx->fine, 0, 0, sx0, sy0, sx1, sy1, dx0 ? fw : 0, dy0 ? fh : 0, dx1 ? fw : 0, dy1 ? fh : 0, GL_LINEAR, NULL, NULL);
    ctx->fine_shown = ctx->fine != nil;
}

static void stop_blitting(struct mgl_ctx *ctx)
{
    [ctx->blit endEncoding];
    [ctx->blit release];
    ctx->blit = nil;
}

static id<MTLTexture> raw_view(id<MTLTexture> t)
{
    MTLPixelFormat raw = linear_of(t.pixelFormat);
    return raw == MTLPixelFormatInvalid ? t : [[t newTextureViewWithPixelFormat:raw] autorelease];
}

static void resolve_color(struct mgl_ctx *ctx, id<MTLTexture> from, id<MTLTexture> to, int level, int slice)
{
    @autoreleasepool {
        MTLRenderPassDescriptor *d = [MTLRenderPassDescriptor renderPassDescriptor];
        d.colorAttachments[0].texture = from;
        d.colorAttachments[0].loadAction = MTLLoadActionLoad;
        d.colorAttachments[0].storeAction = MTLStoreActionStoreAndMultisampleResolve;
        d.colorAttachments[0].resolveTexture = to;
        d.colorAttachments[0].resolveLevel = (NSUInteger)level;
        d.colorAttachments[0].resolveSlice = (NSUInteger)slice;
        stop_blitting(ctx);
        [[mgl_command_buffer(ctx) renderCommandEncoderWithDescriptor:d] endEncoding];
    }
}

/* A level of a texture as a picture that can be read while the texture is written, with one sample a pixel. */
static id<MTLTexture> plain_copy(struct mgl_ctx *ctx, id<MTLTexture> src, int level, int slice)
{
    int depth = mgl_format_is_depth(src.pixelFormat);
    NSUInteger w = src.width >> level ? src.width >> level : 1, h = src.height >> level ? src.height >> level : 1;
    if (!depth) src = raw_view(src);
    id<MTLTexture> copy = ctx->blit_copy[depth];
    if (!copy || copy.pixelFormat != src.pixelFormat || copy.width != w || copy.height != h) {
        MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:src.pixelFormat width:w height:h mipmapped:NO];
        d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        d.storageMode = MTLStorageModePrivate;
        [copy release];
        copy = ctx->blit_copy[depth] = [ctx->device newTextureWithDescriptor:d];
    }
    if (src.sampleCount > 1 && depth) resolve_depth(ctx, src, copy, 0, 0, BOTH_VALUES);
    else if (src.sampleCount > 1) resolve_color(ctx, src, copy, 0, 0);
    else
        [mgl_blit_encoder(ctx) copyFromTexture:src
                                   sourceSlice:slice_of(src, slice)
                                   sourceLevel:(NSUInteger)level
                                  sourceOrigin:MTLOriginMake(0, 0, z_of(src, slice))
                                    sourceSize:MTLSizeMake(w, h, 1)
                                     toTexture:copy
                              destinationSlice:0
                              destinationLevel:0
                             destinationOrigin:MTLOriginMake(0, 0, 0)];
    return copy;
}

/* Depths, stencil values or both, by way of buffers: from any place to any other, scaled, turned round and cut off. */
static void blit_values(struct mgl_ctx *ctx, id<MTLTexture> src, int level, int slice, id<MTLTexture> dst, int dlevel, int dslice, const GLint *s,
                        const GLint *d, const MTLScissorRect *cut, GLbitfield parts)
{
    int w = (int)(src.width >> level), h = (int)(src.height >> level), sixteen = src.pixelFormat == MTLPixelFormatDepth16Unorm;
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    if (src.pixelFormat == MTLPixelFormatStencil8 || dst.pixelFormat == MTLPixelFormatStencil8) parts &= ~(GLbitfield)GL_DEPTH_BUFFER_BIT;
    if (!mgl_format_has_stencil(src.pixelFormat) || !mgl_format_has_stencil(dst.pixelFormat)) parts &= ~(GLbitfield)GL_STENCIL_BUFFER_BIT;
    if (!parts) return;
    int which = (parts & GL_DEPTH_BUFFER_BIT ? 1 : 0) | (parts & GL_STENCIL_BUFFER_BIT ? 2 : 0);
    if (!ctx->blit_quads[which]) {
        char text[1400];
        snprintf(text, sizeof(text), "#include <metal_stdlib>\nusing namespace metal;\n"
                 "struct C { float4 map; int4 size; };\n"
                 "struct O { %s %s };\n"
                 "fragment O main0(float4 at [[position]], constant C &c [[buffer(0)]], const device float *depths [[buffer(1)]],\n"
                 "  const device uchar *stencils [[buffer(2)]], const device ushort *shorts [[buffer(3)]])\n"
                 "{ int2 p = clamp(int2(floor(c.map.xy + at.xy * c.map.zw)), int2(0), c.size.xy - 1);\n"
                 "int k = p.y * c.size.x + p.x; O o; %s %s return o; }\n",
                 which & 1 ? "float depth [[depth(any)]];" : "", which & 2 ? "uint stencil [[stencil]];" : "",
                 which & 1 ? "o.depth = c.size.z ? shorts[k] / 65535.0f : depths[k];" : "", which & 2 ? "o.stencil = stencils[k];" : "");
        ctx->blit_quads[which] = mgl_compile_msl(ctx, text);
    }
    struct {
        int tag, samples;
        void *fragment;
        MTLPixelFormat depth, stencil;
    } key;
    memset(&key, 0, sizeof(key));
    key.tag = 0x44424c54;
    key.samples = (int)dst.sampleCount;
    key.fragment = ctx->blit_quads[which];
    key.depth = which & 1 ? dst.pixelFormat : MTLPixelFormatInvalid;
    key.stencil = which & 2 ? dst.pixelFormat : MTLPixelFormatInvalid;
    id<MTLRenderPipelineState> state = mgl_cache_get(&ctx->pipe_cache, &key, sizeof(key));
    if (!state && ctx->blit_quads[which]) {
        id<MTLFunction> vertex = mgl_compile_msl(ctx, "#include <metal_stdlib>\nusing namespace metal;\n"
                                                      "struct V { float4 at [[position]]; };\n"
                                                      "vertex V main0(uint k [[vertex_id]])\n"
                                                      "{ V v; v.at = float4(float2((k << 1) & 2, k & 2) * 2 - 1, 0, 1); return v; }\n");
        MTLRenderPipelineDescriptor *p = [MTLRenderPipelineDescriptor new];
        p.vertexFunction = vertex;
        p.fragmentFunction = ctx->blit_quads[which];
        p.depthAttachmentPixelFormat = key.depth;
        p.stencilAttachmentPixelFormat = key.stencil;
        p.rasterSampleCount = dst.sampleCount;
        NSError *error = nil;
        state = [ctx->device newRenderPipelineStateWithDescriptor:p error:&error];
        [p release];
        [vertex release];
        if (state) {
            mgl_cache_put(&ctx->pipe_cache, &key, sizeof(key), state);
            [state release];
        }
    }
    if (!state) return;
    for (int part = 0; part < 2; ++part) {
        if (!(which & (1 << part))) continue;
        NSUInteger row = (NSUInteger)w * (part ? 1 : sixteen ? 2 : 4), size = row * (NSUInteger)h;
        if (ctx->blit_values[part].length < size) {
            [ctx->blit_values[part] release];
            ctx->blit_values[part] = [ctx->device newBufferWithLength:size options:MTLResourceStorageModePrivate];
        }
        int both = src.pixelFormat == MTLPixelFormatDepth32Float_Stencil8;
        [mgl_blit_encoder(ctx) copyFromTexture:src
                                   sourceSlice:slice_of(src, slice)
                                   sourceLevel:(NSUInteger)level
                                  sourceOrigin:MTLOriginMake(0, 0, 0)
                                    sourceSize:MTLSizeMake((NSUInteger)w, (NSUInteger)h, 1)
                                      toBuffer:ctx->blit_values[part]
                             destinationOffset:0
                        destinationBytesPerRow:row
                      destinationBytesPerImage:size
                                       options:!both ? MTLBlitOptionNone : part ? MTLBlitOptionStencilFromDepthStencil : MTLBlitOptionDepthFromDepthStencil];
    }
    stop_blitting(ctx);
    struct ds_key ds;
    memset(&ds, 0, sizeof(ds));
    ds.depth_func = GL_ALWAYS;
    ds.depth_test = ds.depth_write = which & 1;
    ds.stencil_test = which >> 1;
    for (int f = 0; f < 2; ++f) {
        ds.face[f].func = GL_ALWAYS;
        ds.face[f].fail = ds.face[f].zfail = GL_KEEP;
        ds.face[f].zpass = GL_REPLACE;
        ds.face[f].mask = ds.face[f].writemask = 0xff;
    }
    struct {
        float map[4];
        int size[4];
    } constants = {{0}, {w, h, sixteen, 0}};
    for (int k = 0; k < 2; ++k) {
        constants.map[2 + k] = (float)(s[2 + k] - s[k]) / (float)(d[2 + k] - d[k]);
        constants.map[k] = (float)s[k] - (float)d[k] * constants.map[2 + k];
    }
    @autoreleasepool {
        MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
        MTLRenderPassAttachmentDescriptor *at[2] = {pass.depthAttachment, pass.stencilAttachment};
        for (int part = 0; part < 2; ++part) {
            if (!(which & (1 << part))) continue;
            at[part].texture = dst;
            at[part].level = (NSUInteger)dlevel;
            at[part].slice = (NSUInteger)dslice;
            at[part].loadAction = MTLLoadActionLoad;
            at[part].storeAction = MTLStoreActionStore;
        }
        id<MTLRenderCommandEncoder> e = [mgl_command_buffer(ctx) renderCommandEncoderWithDescriptor:pass];
        [e setRenderPipelineState:state];
        [e setDepthStencilState:depth_state_for(ctx, &ds)];
        [e setScissorRect:*cut];
        [e setFragmentBytes:&constants length:sizeof(constants) atIndex:0];
        [e setFragmentBuffer:ctx->blit_values[0] ? ctx->blit_values[0] : ctx->blit_values[1] offset:0 atIndex:1];
        [e setFragmentBuffer:ctx->blit_values[1] ? ctx->blit_values[1] : ctx->blit_values[0] offset:0 atIndex:2];
        [e setFragmentBuffer:ctx->blit_values[0] ? ctx->blit_values[0] : ctx->blit_values[1] offset:0 atIndex:3];
        [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [e endEncoding];
    }
}

/* the part of the destination a blit reaches: 0 for none of it */
static int blit_reaches(struct mgl_ctx *ctx, const GLint *s, const GLint *d, const int *ssize, const int *dsize, MTLScissorRect *cut)
{
    int64_t low[2], high[2];
    for (int k = 0; k < 2; ++k) {
        int64_t a = s[k] < s[k + 2] ? s[k] : s[k + 2], b = s[k] < s[k + 2] ? s[k + 2] : s[k];
        int turned = (s[k] > s[k + 2]) != (d[k] > d[k + 2]);
        low[k] = d[k] < d[k + 2] ? d[k] : d[k + 2];
        high[k] = d[k] < d[k + 2] ? d[k + 2] : d[k];
        if (a >= b || low[k] >= high[k]) return 0;
        double scale = (double)(high[k] - low[k]) / (double)(b - a);
        int64_t before = a < 0 ? (int64_t)ceil((double)-a * scale - 0.5) : 0, after = b > ssize[k] ? (int64_t)ceil((double)(b - ssize[k]) * scale - 0.5) : 0;
        low[k] += turned ? after : before;
        high[k] -= turned ? before : after;
        if (low[k] < 0) low[k] = 0;
        if (high[k] > dsize[k]) high[k] = dsize[k];
        if (ctx->scissor_test && ctx->scissor[k] > low[k]) low[k] = ctx->scissor[k];
        if (ctx->scissor_test && mgl_scissor_end(ctx, k) < high[k]) high[k] = mgl_scissor_end(ctx, k);
        if (low[k] >= high[k]) return 0;
    }
    *cut = (MTLScissorRect){(NSUInteger)low[0], (NSUInteger)low[1], (NSUInteger)(high[0] - low[0]), (NSUInteger)(high[1] - low[1])};
    return 1;
}

static int scissor_cuts(struct mgl_ctx *ctx, GLint x0, GLint y0, GLint x1, GLint y1)
{
    const GLint *s = ctx->scissor;
    return ctx->scissor_test && (s[0] > (x0 < x1 ? x0 : x1) || s[1] > (y0 < y1 ? y0 : y1) || mgl_scissor_end(ctx, 0) < (x0 < x1 ? x1 : x0) || mgl_scissor_end(ctx, 1) < (y0 < y1 ? y1 : y0));
}

void mgl_glBlitFramebuffer(GLint sx0, GLint sy0, GLint sx1, GLint sy1, GLint dx0, GLint dy0, GLint dx1, GLint dy1,
                           GLbitfield mask, GLenum filter)
{
    CTX;
    if (mask & ~(GLbitfield)(GL_COLOR_BUFFER_BIT | BOTH_VALUES)) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if ((mask & BOTH_VALUES) && filter == GL_LINEAR) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    int scissored = scissor_cuts(ctx, dx0, dy0, dx1, dy1);
    if ((mask & GL_COLOR_BUFFER_BIT) && !scissored && resolve_at_pass_end(ctx, sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1)) {
        mask &= ~(GLbitfield)GL_COLOR_BUFFER_BIT;
        if (!mask) return;
    }
    settle_targets(ctx);
    if (ctx->load.pending && !ctx->pass_open) begin_encoder(ctx);
    if (!scissored && mip_chain(ctx, sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1, mask, filter)) return;
    const GLint from[4] = {sx0, sy0, sx1, sy1}, into[4] = {dx0, dy0, dx1, dy1};
    int same_amount = llabs((long long)sx1 - sx0) == llabs((long long)dx1 - dx0) && llabs((long long)sy1 - sy0) == llabs((long long)dy1 - dy0);
    int same_size = same_amount && (sx1 > sx0) == (dx1 > dx0) && (sy1 > sy0) == (dy1 > dy0);
    for (int pass = 0; pass < 2; ++pass) {
        GLbitfield parts = mask & (GLbitfield)(pass == 0 ? GL_COLOR_BUFFER_BIT : BOTH_VALUES);
        if (!parts) continue;
        int level, slice;
        struct mgl_texture *owner;
        id<MTLTexture> src = read_source(ctx, pass == 1, &level, &slice, &owner);
        if (!src) continue;
        struct targets *t = ctx_targets(ctx);
        int ndst = pass == 0 ? MGL_DRAW_BUFFERS : 1;
        for (int k = 0; k < ndst; ++k) {
            id<MTLTexture> dst;
            struct mgl_texture *dt = NULL;
            int dlevel = 0, dslice = 0;
            if (pass == 0) {
                if (k == 0 && t->fb0_color) {
                    finish_drawing(ctx);
                    dst = fb0_pixels(ctx, t->fb0_color);
                } else {
                    dst = target_texture(ctx, &t->color[k], 0, 1);
                    dlevel = t->color[k].level;
                    dslice = t->color[k].layer;
                    dt = t->color[k].texture;
                }
            } else {
                dst = t->fb0_depth ? ctx->fb0_depth : target_texture(ctx, &t->depth, 0, 1);
                if (!t->fb0_depth) dlevel = t->depth.level, dslice = t->depth.layer, dt = t->depth.texture;
                if (!dst && t->stencil.texture) dst = target_texture(ctx, &t->stencil, 0, 1), dlevel = t->stencil.level, dslice = t->stencil.layer, dt = t->stencil.texture;
            }
            if (!dst) continue;
            int scales = filter == GL_SCALED_RESOLVE_FASTEST_EXT || filter == GL_SCALED_RESOLVE_NICEST_EXT;
            if (!same_amount && ((src.sampleCount > 1 && owner && !scales) || (dst.sampleCount > 1 && dt))) {
                mgl_error(ctx, GL_INVALID_OPERATION);
                return;
            }
            if (dt) mgl_texture_flush_clear(ctx, dt);
            if (ctx->pass_open) mgl_end_pass(ctx);
            if (pass == 0 && t->fb0_color && !dt) note_extent(ctx, dx0 < dx1 ? dx0 : dx1, dy0 < dy1 ? dy0 : dy1, abs(dx1 - dx0), abs(dy1 - dy0));
            int ssize[2] = {(int)(src.width >> level), (int)(src.height >> level)}, dsize[2] = {(int)(dst.width >> dlevel), (int)(dst.height >> dlevel)};
            for (int a = 0; a < 2; ++a) {
                if (ssize[a] < 1) ssize[a] = 1;
                if (dsize[a] < 1) dsize[a] = 1;
            }
            MTLScissorRect cut;
            if (!blit_reaches(ctx, from, into, ssize, dsize, &cut)) continue;
            int whole = same_size && cut.x == 0 && cut.y == 0 && (sx0 < sx1 ? sx0 : sx1) == (dx0 < dx1 ? dx0 : dx1) &&
                        (sy0 < sy1 ? sy0 : sy1) == (dy0 < dy1 ? dy0 : dy1) && (int)cut.width == ssize[0] && (int)cut.height == ssize[1];
            int alone = pass == 0 ? opaque(dt) || !opaque(owner) : parts == BOTH_VALUES || !mgl_format_has_stencil(dst.pixelFormat) || dst.pixelFormat == MTLPixelFormatStencil8;
            if (pass == 0 && t->fb0_color) ctx->fb0_ms_stale[t->fb0_color - 1] = 1;
            if (pass == 1 && src.sampleCount > 1 && dst.sampleCount == 1 && src.pixelFormat == dst.pixelFormat && whole) {
                resolve_depth(ctx, src, dst, dlevel, dslice, parts);
            } else if (same_size && alone && src.pixelFormat == dst.pixelFormat && src.sampleCount == dst.sampleCount) {
                GLint x0 = (sx0 < sx1 ? sx0 : sx1) + (GLint)cut.x - (dx0 < dx1 ? dx0 : dx1), y0 = (sy0 < sy1 ? sy0 : sy1) + (GLint)cut.y - (dy0 < dy1 ? dy0 : dy1);
                [mgl_blit_encoder(ctx) copyFromTexture:src
                                           sourceSlice:slice_of(src, slice)
                                           sourceLevel:(NSUInteger)level
                                          sourceOrigin:MTLOriginMake((NSUInteger)x0, (NSUInteger)y0, z_of(src, slice))
                                            sourceSize:MTLSizeMake(cut.width, cut.height, 1)
                                             toTexture:dst
                                      destinationSlice:slice_of(dst, dslice)
                                      destinationLevel:(NSUInteger)dlevel
                                     destinationOrigin:MTLOriginMake(cut.x, cut.y, z_of(dst, dslice))];
            } else if (pass == 1) {
                id<MTLTexture> plain = src.sampleCount > 1 ? plain_copy(ctx, src, level, slice) : src;
                blit_values(ctx, plain, plain == src ? level : 0, plain == src ? slice : 0, dst, dlevel, dslice, from, into, &cut, parts);
            } else @autoreleasepool {
                id<MTLTexture> to = dt && dt->mtl == dst ? render_view(dt, 0) : raw_view(dst);
                if (alone && src.sampleCount > 1 && dst.sampleCount == 1 && whole && raw_view(src).pixelFormat == to.pixelFormat) {
                    id<MTLTexture> ms = raw_view(src);
                    if (owner && ms == src && to == dst) note_resolve(owner, dst, dlevel, dslice);
                    resolve_color(ctx, ms, to, dlevel, dslice);
                } else {
                    id<MTLTexture> plain = src.sampleCount > 1 || src == dst ? plain_copy(ctx, src, level, slice) : nil;
                    id<MTLTexture> view = plain ? plain : owner && owner->mtl == src ? render_view(owner, 0) : raw_view(src);
                    int l = plain ? 0 : level, z = plain ? 0 : slice;
                    const MTLTextureSwizzleChannels full = {MTLTextureSwizzleRed, MTLTextureSwizzleGreen, MTLTextureSwizzleBlue, MTLTextureSwizzleOne};
                    draw_blit(ctx, view, l, z, to, dlevel, dslice, sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1, filter, opaque(owner) ? &full : NULL, &cut);
                    if (dst == ctx->fb0_color && !scissored) keep_fine(ctx, view, l, z, sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1);
                }
            }
            if (pass == 0 && dt) mgl_texture_written(ctx, dt);
        }
        if (owner) owner->used_serial = ctx->serial;
    }
}

void mgl_glBlitFramebufferEXT(GLint sx0, GLint sy0, GLint sx1, GLint sy1, GLint dx0, GLint dy0, GLint dx1, GLint dy1,
                              GLbitfield mask, GLenum filter)
{
    mgl_glBlitFramebuffer(sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1, mask, filter);
}

void mgl_texture_written(struct mgl_ctx *ctx, struct mgl_texture *t)
{
    t->twin_fresh = 0;
    mgl_texture_drawn(ctx, t);
    t->used_serial = ctx->serial;
}

void mgl_note_texture_use(struct mgl_ctx *ctx, struct mgl_texture *t) { t->used_serial = ctx->serial; }

uint8_t *mgl_read_texels(struct mgl_ctx *ctx, id<MTLTexture> src, int level, int slice, GLint x, GLint y, GLsizei w, GLsizei h, size_t *row)
{
    int blocks = mgl_format_compressed(src.pixelFormat), bytes = mgl_texel_bytes(src.pixelFormat);
    NSUInteger line = (NSUInteger)((blocks ? (w + 3) / 4 : w) * bytes), size = line * (NSUInteger)(blocks ? (h + 3) / 4 : h);
    id<MTLBuffer> staging = [ctx->device newBufferWithLength:size options:MTLResourceStorageModeShared];
    if (!staging) return NULL;
    [mgl_blit_encoder(ctx) copyFromTexture:src
                               sourceSlice:slice_of(src, slice)
                               sourceLevel:(NSUInteger)level
                              sourceOrigin:MTLOriginMake((NSUInteger)x, (NSUInteger)y, z_of(src, slice))
                                sourceSize:MTLSizeMake((NSUInteger)w, (NSUInteger)h, 1)
                                  toBuffer:staging
                         destinationOffset:0
                    destinationBytesPerRow:line
                  destinationBytesPerImage:size];
    mgl_finish(ctx);
    uint8_t *out = malloc(size);
    memcpy(out, staging.contents, size);
    [staging release];
    *row = line;
    return out;
}

/* What lies outside the picture is left as it is. */
static void clip_read(id<MTLTexture> src, int level, GLint *x, GLint *y, GLsizei *w, GLsizei *h, GLint *to_x, GLint *to_y)
{
    int sw = (int)(src.width >> level), sh = (int)(src.height >> level);
    if (sw < 1) sw = 1;
    if (sh < 1) sh = 1;
    if (*x < 0) *w += *x, *to_x -= *x, *x = 0;
    if (*y < 0) *h += *y, *to_y -= *y, *y = 0;
    if (*w > sw - *x) *w = sw - *x;
    if (*h > sh - *y) *h = sh - *y;
}

static id<MTLBuffer> read_encode(struct mgl_ctx *ctx, id<MTLTexture> src, int level, int slice, GLint x, GLint y, GLsizei w,
                                 GLsizei h, GLenum format, int *bpp_out)
{
    int bpp = mgl_texel_bytes(src.pixelFormat);
    MTLBlitOption option = MTLBlitOptionNone;
    if (src.pixelFormat == MTLPixelFormatDepth32Float_Stencil8) {
        option = format == GL_STENCIL_INDEX ? MTLBlitOptionStencilFromDepthStencil : MTLBlitOptionDepthFromDepthStencil;
        bpp = format == GL_STENCIL_INDEX ? 1 : 4;
    }
    int sw = (int)(src.width >> level), sh = (int)(src.height >> level);
    if (x < 0 || y < 0 || x + w > sw || y + h > sh || w <= 0 || h <= 0) return nil;
    NSUInteger row = (NSUInteger)(w * bpp);
    id<MTLBuffer> staging = [ctx->device newBufferWithLength:row * (NSUInteger)h options:MTLResourceStorageModeShared];
    [mgl_blit_encoder(ctx) copyFromTexture:src
                               sourceSlice:slice_of(src, slice)
                               sourceLevel:(NSUInteger)level
                              sourceOrigin:MTLOriginMake((NSUInteger)x, (NSUInteger)y, z_of(src, slice))
                                sourceSize:MTLSizeMake((NSUInteger)w, (NSUInteger)h, 1)
                                  toBuffer:staging
                         destinationOffset:0
                    destinationBytesPerRow:row
                  destinationBytesPerImage:row * (NSUInteger)h
                                   options:option];
    *bpp_out = bpp;
    return staging;
}

static int read_simply(MTLPixelFormat source, GLenum format, GLenum type)
{
    switch (source) {
    case MTLPixelFormatDepth32Float: case MTLPixelFormatDepth32Float_Stencil8: return 1;
    case MTLPixelFormatRGBA16Float: case MTLPixelFormatRGBA32Float: case MTLPixelFormatBGRA8Unorm: case MTLPixelFormatBGRA8Unorm_sRGB:
    case MTLPixelFormatRGBA8Unorm: case MTLPixelFormatRGBA8Unorm_sRGB: case MTLPixelFormatR8Unorm: case MTLPixelFormatRG8Unorm:
        break;
    default: return 0;
    }
    if (format != GL_RGBA && format != GL_BGRA && format != GL_RGB && format != GL_RED) return 0;
    return type == GL_UNSIGNED_BYTE || type == GL_FLOAT || (type == GL_HALF_FLOAT && format != GL_RED) ||
           (type == GL_UNSIGNED_INT_8_8_8_8_REV && (format == GL_RGBA || format == GL_BGRA));
}

/* The pixels are stored as the program wants them, or with red and blue swapped. */
static int read_plainly(MTLPixelFormat source, const uint8_t *in, size_t row, GLsizei w, GLsizei h, GLenum base, GLenum format, GLenum type,
                        uint8_t *out, int row_out)
{
    int bgra = 0;
    size_t texel = 0;
    switch (source) {
    case MTLPixelFormatBGRA8Unorm: case MTLPixelFormatBGRA8Unorm_sRGB:
        bgra = 1;
        /* fall through */
    case MTLPixelFormatRGBA8Unorm: case MTLPixelFormatRGBA8Unorm_sRGB:
        if ((base != GL_RGBA && base != GL_RGB) || (format != GL_RGBA && format != GL_BGRA) ||
            (type != GL_UNSIGNED_BYTE && type != GL_UNSIGNED_INT_8_8_8_8_REV))
            return 0;
        break;
    case MTLPixelFormatRGBA16Unorm:
        if (base == GL_RGBA && format == GL_RGBA && type == GL_UNSIGNED_SHORT) texel = 8;
        break;
    case MTLPixelFormatRGBA16Float:
        if (base == GL_RGBA && format == GL_RGBA && type == GL_HALF_FLOAT) texel = 8;
        break;
    default: return 0;
    }
    if (texel) {
        for (int r = 0; r < h; ++r) memcpy(out + (size_t)r * (size_t)row_out, in + (size_t)r * row, (size_t)w * texel);
        return 1;
    }
    if (source == MTLPixelFormatRGBA16Unorm || source == MTLPixelFormatRGBA16Float) return 0;
    int swap = bgra != (format == GL_BGRA);
    uint32_t opaque = base == GL_RGB ? 0xff000000u : 0;
    for (int r = 0; r < h; ++r) {
        const uint8_t *s = in + (size_t)r * row;
        uint8_t *o = out + (size_t)r * (size_t)row_out;
        if (!swap && !opaque) {
            memcpy(o, s, (size_t)w * 4);
            continue;
        }
        for (int x = 0; x < w; ++x) {
            uint32_t v;
            memcpy(&v, s + 4 * x, 4);
            if (swap) v = (v & 0xff00ff00u) | (v >> 16 & 0xff) | (v & 0xff) << 16;
            v |= opaque;
            memcpy(o + 4 * x, &v, 4);
        }
    }
    return 1;
}

static void read_generally(MTLPixelFormat source, const uint8_t *in, size_t row, GLsizei w, GLsizei h, GLenum internal, int opaque, GLenum format,
                           GLenum type, uint8_t *out, int row_out)
{
    mgl_pixel *line = malloc(sizeof(*line) * (size_t)w);
    for (int r = 0; r < h; ++r) {
        if (!mgl_load_row(source, in + (size_t)r * row, w, line)) {
            static int noted;
            if (!noted++) mgl_log("pixels of Metal format %lu cannot be read yet", (unsigned long)source);
            break;
        }
        if (internal) mgl_from_channels(internal, line, w);
        else if (format == 0x1909 || format == 0x190A)
            for (int x = 0; x < w; ++x) line[x][0] += line[x][1] + line[x][2];
        for (int x = 0; opaque && x < w; ++x) line[x][3] = 1;
        mgl_pack_row(format, type, line, w, out + (size_t)r * (size_t)row_out);
    }
    free(line);
}

static void read_convert(MTLPixelFormat source, int opaque, int bpp, const uint8_t *in, GLsizei w, GLsizei h, GLenum format,
                         GLenum type, uint8_t *out, int row_out)
{
    NSUInteger row = (NSUInteger)(w * bpp);
    if (read_plainly(source, in, row, w, h, opaque ? GL_RGB : GL_RGBA, format, type, out, row_out)) return;
    if (!read_simply(source, format, type)) {
        read_generally(source, in, row, w, h, 0, opaque, format, type, out, row_out);
        return;
    }
    for (int r = 0; r < h; ++r) {
        const uint8_t *s = in + (size_t)r * row;
        uint8_t *o = out + (size_t)r * (size_t)row_out;
        for (int c = 0; c < w; ++c) {
            float px[4] = {0, 0, 0, 1};
            const uint8_t *p = s + c * bpp;
            switch (source) {
            case MTLPixelFormatRGBA16Float:
                for (int k = 0; k < 4; ++k) { __fp16 hv; memcpy(&hv, p + 2 * k, 2); px[k] = (float)hv; }
                break;
            case MTLPixelFormatRGBA32Float: memcpy(px, p, 16); break;
            case MTLPixelFormatBGRA8Unorm: case MTLPixelFormatBGRA8Unorm_sRGB:
                px[0] = p[2] / 255.0f; px[1] = p[1] / 255.0f; px[2] = p[0] / 255.0f; px[3] = p[3] / 255.0f;
                break;
            case MTLPixelFormatDepth32Float: case MTLPixelFormatDepth32Float_Stencil8:
                if (bpp == 1) px[0] = p[0];
                else memcpy(&px[0], p, 4);
                break;
            case MTLPixelFormatR8Unorm: px[0] = p[0] / 255.0f; px[1] = px[2] = 0; break;
            case MTLPixelFormatRG8Unorm: px[0] = p[0] / 255.0f; px[1] = p[1] / 255.0f; px[2] = 0; break;
            default:
                for (int k = 0; k < 4; ++k) px[k] = p[k] / 255.0f;
                break;
            }
            if (opaque) px[3] = 1;
            if (format == GL_DEPTH_COMPONENT || format == GL_STENCIL_INDEX || format == GL_RED || format == 0x1909) {
                if (type == GL_FLOAT) memcpy(o + 4 * c, &px[0], 4);
                else if (type == GL_UNSIGNED_INT) { uint32_t v = (uint32_t)(px[0] * 4294967295.0); memcpy(o + 4 * c, &v, 4); }
                else if (type == GL_UNSIGNED_SHORT) { uint16_t v = (uint16_t)(px[0] * 65535.0f + 0.5f); memcpy(o + 2 * c, &v, 2); }
                else o[c] = format == GL_STENCIL_INDEX ? (uint8_t)px[0] : (uint8_t)(px[0] * 255.0f + 0.5f);
                continue;
            }
            int bgra = format == GL_BGRA;
            int n = format == GL_RGB || format == GL_BGR ? 3 : 4;
            for (int k = 0; k < n; ++k) {
                int ch = bgra && k < 3 ? 2 - k : k;
                float v = px[ch];
                if (type == GL_FLOAT) memcpy(o + (c * n + k) * 4, &v, 4);
                else if (type == GL_HALF_FLOAT) { __fp16 hv = (__fp16)v; memcpy(o + (c * n + k) * 2, &hv, 2); }
                else {
                    if (v < 0) v = 0;
                    if (v > 1) v = 1;
                    o[c * n + k] = (uint8_t)(v * 255.0f + 0.5f);
                }
            }
        }
    }
}

static int read_direct(struct mgl_ctx *ctx, struct mgl_texture *owner, id<MTLTexture> src, int level, int slice, GLint x,
                       GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, uint8_t *out, int row_out)
{
    if (!owner || owner->mtl != src || owner->buffer || src.storageMode != MTLStorageModeShared || src.sampleCount != 1 ||
        mgl_format_is_depth(src.pixelFormat) || owner->clear.color || owner->clear.depth || owner->clear.stencil ||
        (owner->written_by && owner->written_by != ctx))
        return 0;
    int sw = (int)(src.width >> level), sh = (int)(src.height >> level);
    if (x < 0 || y < 0 || w <= 0 || h <= 0 || x + w > sw || y + h > sh || w * h > 64) return 0;
    uint64_t serial = owner->written_serial;
    if (serial && !mgl_serial_done(ctx, serial)) {
        if (serial >= ctx->serial) return 0;
        mgl_wait_serial(ctx, serial);
    }
    int bpp = mgl_texel_bytes(src.pixelFormat);
    uint8_t texels[64 * 16];
    [src getBytes:texels
        bytesPerRow:(NSUInteger)(w * bpp)
      bytesPerImage:(NSUInteger)(w * h * bpp)
         fromRegion:MTLRegionMake3D((NSUInteger)x, (NSUInteger)y, z_of(src, slice), (NSUInteger)w, (NSUInteger)h, 1)
        mipmapLevel:(NSUInteger)level
              slice:slice_of(src, slice)];
    read_convert(src.pixelFormat, opaque(owner), bpp, texels, w, h, format, type, out, row_out);
    return 1;
}

static int read_into(struct mgl_ctx *ctx, const struct mgl_texture *owner, id<MTLTexture> src, int level, int slice, GLint x, GLint y, GLsizei w, GLsizei h,
                     GLenum format, GLenum type, uint8_t *out, int row_out)
{
    int bpp;
    id<MTLBuffer> staging = read_encode(ctx, src, level, slice, x, y, w, h, format, &bpp);
    if (!staging) return 0;
    mgl_finish(ctx);
    read_convert(src.pixelFormat, opaque(owner), bpp, staging.contents, w, h, format, type, out, row_out);
    [staging release];
    return 1;
}

struct mgl_readback {
    id<MTLBuffer> staging;
    MTLPixelFormat source;
    int bpp, row_out, opaque;
    GLsizei w, h;
    GLenum format, type;
    uintptr_t offset;
    uint64_t serial;
    struct mgl_readback *next;
};

/* A program may read into a buffer again and again before it looks there, or never look: no more than this waits for it. */
enum { MOST_READ = 64 << 20 };

static void read_later(struct mgl_ctx *ctx, struct mgl_buffer *b, struct mgl_readback *r)
{
    size_t waiting = 0;
    for (const struct mgl_readback *k = b->readbacks; k; k = k->next) waiting += k->staging.length;
    if (waiting >= MOST_READ) mgl_buffer_resolve(ctx, b, 1);
    struct mgl_readback **end = (struct mgl_readback **)&b->readbacks;
    while (*end) end = &(*end)->next;
    *end = r;
}

void mgl_buffer_resolve(struct mgl_ctx *ctx, struct mgl_buffer *b, int keep)
{
    struct mgl_readback *r = b->readbacks;
    if (!r) return;
    b->readbacks = NULL;
    if (keep) {
        uint64_t serial = 0;
        for (struct mgl_readback *k = r; k; k = k->next)
            if (k->serial > serial) serial = k->serial;
        mgl_wait_serial(ctx, serial);
    }
    while (r) {
        struct mgl_readback *next = r->next;
        if (keep && b->data && r->offset < (uintptr_t)b->size)
            read_convert(r->source, r->opaque, r->bpp, r->staging.contents, r->w, r->h, r->format, r->type, b->data + r->offset, r->row_out);
        [r->staging release];
        free(r);
        r = next;
    }
}

void mgl_glReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, GLvoid *pixels)
{
    CTX;
    if (w < 0 || h < 0) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    settle_targets(ctx);
    if (ctx->load.pending && !ctx->pass_open) begin_encoder(ctx);
    int depth = format == GL_DEPTH_COMPONENT || format == GL_STENCIL_INDEX || format == GL_DEPTH_STENCIL;
    int level, slice;
    struct mgl_texture *owner;
    id<MTLTexture> src = read_source(ctx, depth, &level, &slice, &owner);
    if (!src || src.sampleCount > 1) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    if (__builtin_expect(ctx->transfer_touched, 0) && mgl_transfer_read(ctx, x, y, w, h, format, type, pixels)) return;
    int px = mgl_pixel_size(format, type);
    int row = (ctx->pack_row_length > 0 ? ctx->pack_row_length : w) * px;
    int align = ctx->pack_alignment > 0 ? ctx->pack_alignment : 1;
    row = (row + align - 1) / align * align;
    uint8_t *out = pixels;
    if (ctx->pack_buffer) {
        if (!ctx->pack_buffer->data) return;
        out = ctx->pack_buffer->data + (uintptr_t)pixels;
    }
    GLint left = ctx->pack_skip_pixels, below = ctx->pack_skip_rows;
    clip_read(src, level, &x, &y, &w, &h, &left, &below);
    if (w <= 0 || h <= 0) return;
    out += (size_t)below * (size_t)row + (size_t)left * (size_t)px;
    if (ctx->pack_buffer) {
        int bpp;
        id<MTLBuffer> staging = read_encode(ctx, src, level, slice, x, y, w, h, format, &bpp);
        if (!staging) {
            mgl_error(ctx, GL_INVALID_VALUE);
            return;
        }
        struct mgl_readback *r = calloc(1, sizeof(*r));
        r->staging = staging;
        r->source = src.pixelFormat;
        r->bpp = bpp;
        r->opaque = opaque(owner);
        r->row_out = row;
        r->w = w;
        r->h = h;
        r->format = format;
        r->type = type;
        r->offset = (uintptr_t)(out - ctx->pack_buffer->data);
        r->serial = ctx->serial;
        read_later(ctx, ctx->pack_buffer, r);
        ctx->flush_soon = 1;
        return;
    }
    if (read_direct(ctx, owner, src, level, slice, x, y, w, h, format, type, out, row)) return;
    if (!read_into(ctx, owner, src, level, slice, x, y, w, h, format, type, out, row)) mgl_error(ctx, GL_INVALID_VALUE);
}

static int face_of(GLenum target)
{
    return target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z ? (int)(target - GL_TEXTURE_CUBE_MAP_POSITIVE_X) : 0;
}

uint8_t *mgl_pack_target(struct mgl_ctx *ctx, GLvoid *pixels, size_t size)
{
    struct mgl_buffer *b = ctx->pack_buffer;
    if (!b) return pixels;
    if (!b->data) return NULL;
    if ((uintptr_t)pixels + size > (uintptr_t)b->size) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return NULL;
    }
    mgl_buffer_resolve(ctx, b, 1);
    if (b->used_serial) mgl_wait_serial(ctx, b->used_serial);
    return b->data + (uintptr_t)pixels;
}

static void blocks_to_pixels(MTLPixelFormat format, const uint8_t *in, size_t row, GLsizei w, GLsizei h, mgl_pixel *out)
{
    mgl_pixel block[16];
    int bytes = mgl_texel_bytes(format);
    for (int y = 0; y < h; y += 4)
        for (int x = 0; x < w; x += 4) {
            if (!mgl_load_block(format, in + (size_t)(y / 4) * row + (size_t)(x / 4) * (size_t)bytes, block)) {
                static int noted;
                if (!noted++) mgl_log("blocks of Metal format %lu cannot be read yet", (unsigned long)format);
                memset(block, 0, sizeof(block));
            }
            for (int r = 0; r < 4 && y + r < h; ++r)
                for (int c = 0; c < 4 && x + c < w; ++c) memcpy(out[(y + r) * w + x + c], block[r * 4 + c], sizeof(block[0]));
        }
}

mgl_pixel *mgl_texture_pixels(struct mgl_ctx *ctx, struct mgl_texture *t, int level, int slice, GLint x, GLint y, GLsizei w, GLsizei h)
{
    size_t row;
    uint8_t *raw = mgl_read_texels(ctx, t->mtl, level, slice, x, y, w, h, &row);
    if (!raw) return NULL;
    mgl_pixel *out = malloc(sizeof(*out) * (size_t)w * (size_t)h);
    if (mgl_format_compressed(t->format)) blocks_to_pixels(t->format, raw, row, w, h, out);
    else
        for (int r = 0; r < h; ++r) mgl_load_row(t->format, raw + (size_t)r * row, w, out + (size_t)r * (size_t)w);
    free(raw);
    return out;
}

/* A level's stored bytes, without waiting for the GPU from the third time on. */
static const uint8_t *kept_texels(struct mgl_ctx *ctx, struct mgl_texture *t, int level, GLsizei w, GLsizei h)
{
    enum { MOST = 4 << 20 };
    if (t->drawn || t->buffer || t->mtl.iosurface || (t->target != GL_TEXTURE_2D && t->target != GL_TEXTURE_RECTANGLE) ||
        mgl_format_compressed(t->format) || mgl_format_is_depth(t->format) || (size_t)w * (size_t)h * (size_t)mgl_texel_bytes(t->format) > MOST) {
        mgl_texture_forget(t);
        return NULL;
    }
    if (!t->kept && !(t->kept = calloc(1, sizeof(*t->kept)))) return NULL;
    struct mgl_kept *kept = t->kept;
    kept->unread = 0;
    if (kept->bytes[level] && kept->width[level] == w && kept->height[level] == h) return kept->bytes[level];
    if (kept->reads[level] < 1) {
        ++kept->reads[level];
        return NULL;
    }
    size_t row;
    free(kept->bytes[level]);
    kept->bytes[level] = mgl_read_texels(ctx, t->mtl, level, 0, 0, 0, w, h, &row);
    kept->width[level] = w;
    kept->height[level] = h;
    return kept->bytes[level];
}

void mgl_glGetTexImage(GLenum target, GLint level, GLenum format, GLenum type, GLvoid *pixels)
{
    CTX;
    struct mgl_texture *t = mgl_texture_object(ctx, target);
    if (!t || level < 0 || level >= 16) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    mgl_texture_realize(ctx, t);
    mgl_texture_flush_clear(ctx, t);
    if (!t->mtl || !t->levels[level].defined || (int)t->mtl.mipmapLevelCount <= level) return;
    GLsizei w = t->levels[level].width, h = t->levels[level].height;
    GLsizei d = t->target == GL_TEXTURE_3D || t->target == GL_TEXTURE_2D_ARRAY ? t->levels[level].depth : 1;
    int px = mgl_pixel_size(format, type);
    int row = (ctx->pack_row_length > 0 ? ctx->pack_row_length : w) * px;
    int align = ctx->pack_alignment > 0 ? ctx->pack_alignment : 1;
    row = (row + align - 1) / align * align;
    size_t image = (size_t)row * (size_t)(d > 1 && ctx->pack_image_height > 0 ? ctx->pack_image_height : h);
    size_t skip = (size_t)ctx->pack_skip_rows * (size_t)row + (size_t)ctx->pack_skip_pixels * (size_t)px +
                  (t->target == GL_TEXTURE_3D || t->target == GL_TEXTURE_2D_ARRAY ? (size_t)ctx->pack_skip_images * image : 0);
    uint8_t *out = mgl_pack_target(ctx, pixels, skip + image * (size_t)(d - 1) + (size_t)row * (size_t)(h - 1) + (size_t)w * (size_t)px);
    if (!out) return;
    out += skip;
    GLenum base = mgl_base_format(t->internal);
    int simple = mgl_format_is_depth(t->format) || (read_simply(t->format, format, type) && base == GL_RGBA);
    const uint8_t *kept = kept_texels(ctx, t, level, w, h);
    if (kept) {
        int bpp = mgl_texel_bytes(t->format);
        size_t line = (size_t)w * (size_t)bpp;
        if (read_plainly(t->format, kept, line, w, h, base, format, type, out, row)) return;
        if (simple) read_convert(t->format, 0, bpp, kept, w, h, format, type, out, row);
        else read_generally(t->format, kept, line, w, h, t->internal, 0, format, type, out, row);
        return;
    }
    for (int z = 0; z < d; ++z, out += image) {
        int slice = d > 1 ? z : face_of(target);
        if (simple) {
            read_into(ctx, NULL, t->mtl, level, slice, 0, 0, w, h, format, type, out, row);
            continue;
        }
        if (!mgl_format_compressed(t->format)) {
            size_t line;
            uint8_t *raw = mgl_read_texels(ctx, t->mtl, level, slice, 0, 0, w, h, &line);
            if (!raw) return;
            if (!read_plainly(t->format, raw, line, w, h, base, format, type, out, row))
                read_generally(t->format, raw, line, w, h, t->internal, 0, format, type, out, row);
            free(raw);
            continue;
        }
        mgl_pixel *all = mgl_texture_pixels(ctx, t, level, slice, 0, 0, w, h);
        if (!all) return;
        for (int r = 0; r < h; ++r) {
            mgl_pixel *line = all + (size_t)r * (size_t)w;
            mgl_from_channels(t->internal, line, w);
            mgl_pack_row(format, type, line, w, out + (size_t)r * (size_t)row);
        }
        free(all);
    }
}

void mgl_glGetCompressedTexImage(GLenum target, GLint level, GLvoid *data)
{
    CTX;
    int faces = target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z;
    if (!faces && target != GL_TEXTURE_1D && target != GL_TEXTURE_2D && target != GL_TEXTURE_3D && target != GL_TEXTURE_RECTANGLE &&
        target != GL_TEXTURE_2D_ARRAY) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (level < 0 || level >= 16) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    struct mgl_texture *t = mgl_texture_object(ctx, target);
    if (!t || !mgl_format_compressed(t->format)) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    mgl_texture_realize(ctx, t);
    if (!t->mtl || !t->levels[level].defined || (int)t->mtl.mipmapLevelCount <= level) return;
    GLsizei w = t->levels[level].width, h = t->levels[level].height, d = t->target == GL_TEXTURE_2D_ARRAY ? t->levels[level].depth : 1;
    size_t row = (size_t)((w + 3) / 4 * mgl_texel_bytes(t->format)), image = row * (size_t)((h + 3) / 4);
    uint8_t *out = mgl_pack_target(ctx, data, image * (size_t)d);
    if (!out) return;
    for (int z = 0; z < d; ++z) {
        uint8_t *raw = mgl_read_texels(ctx, t->mtl, level, d > 1 ? z : face_of(target), 0, 0, w, h, &row);
        if (raw) memcpy(out + (size_t)z * image, raw, image);
        free(raw);
    }
}

/* Depths of one kind go straight into a texture of another when both are stored as floats. */
static int copy_depths(struct mgl_ctx *ctx, id<MTLTexture> src, int slevel, int sslice, id<MTLTexture> dst, int level, int slice, GLint x,
                       GLint y, GLint xoff, GLint yoff, GLsizei w, GLsizei h)
{
    int bpp;
    if (src.pixelFormat != MTLPixelFormatDepth32Float && src.pixelFormat != MTLPixelFormatDepth32Float_Stencil8) return 0;
    if (dst.pixelFormat != MTLPixelFormatDepth32Float && dst.pixelFormat != MTLPixelFormatDepth32Float_Stencil8) return 0;
    id<MTLBuffer> between = read_encode(ctx, src, slevel, sslice, x, y, w, h, GL_DEPTH_COMPONENT, &bpp);
    if (!between) return 0;
    [mgl_blit_encoder(ctx) copyFromBuffer:between
                             sourceOffset:0
                        sourceBytesPerRow:(NSUInteger)w * 4
                      sourceBytesPerImage:(NSUInteger)w * (NSUInteger)h * 4
                               sourceSize:MTLSizeMake((NSUInteger)w, (NSUInteger)h, 1)
                                toTexture:dst
                         destinationSlice:slice_of(dst, slice)
                         destinationLevel:(NSUInteger)level
                        destinationOrigin:MTLOriginMake((NSUInteger)xoff, (NSUInteger)yoff, z_of(dst, slice))
                                  options:dst.pixelFormat == MTLPixelFormatDepth32Float ? MTLBlitOptionNone : MTLBlitOptionDepthFromDepthStencil];
    [between release];
    return 1;
}

static void copy_to_texture(struct mgl_ctx *ctx, struct mgl_texture *t, GLenum target, GLint level, int slice, GLint xoff, GLint yoff, GLint x,
                            GLint y, GLsizei w, GLsizei h)
{
    mgl_use(MGL_USE_COPY, NULL, t->target, t->internal);
    settle_targets(ctx);
    if (ctx->load.pending && !ctx->pass_open) begin_encoder(ctx);
    int slevel, sslice, depth = mgl_format_is_depth(t->format);
    struct mgl_texture *owner;
    id<MTLTexture> src = read_source(ctx, depth, &slevel, &sslice, &owner);
    if (!src || src.sampleCount > 1 || (!depth && integer_format(src.pixelFormat) != integer_format(t->format))) {
        static int noted;
        if (!noted++) mgl_log("refused to copy the picture into texture %u: %s", t->name, !src ? "there is none" : src.sampleCount > 1 ? "it has samples" : "another kind of format");
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    clip_read(src, slevel, &x, &y, &w, &h, &xoff, &yoff);
    if (w <= 0 || h <= 0) return;
    mgl_texture_realize(ctx, t);
    mgl_texture_flush_clear(ctx, t);
    if (!t->mtl) return;
    GLenum base = mgl_base_format(t->internal), from = owner ? mgl_base_format(owner->internal) : GL_RGBA;
    int moved = !depth && (base == GL_ALPHA || base == 0x190A || (from != GL_RGBA && from != base));
    if (src.pixelFormat == t->mtl.pixelFormat && !moved) {
        [mgl_blit_encoder(ctx) copyFromTexture:src
                                   sourceSlice:slice_of(src, sslice)
                                   sourceLevel:(NSUInteger)slevel
                                  sourceOrigin:MTLOriginMake((NSUInteger)x, (NSUInteger)y, z_of(src, sslice))
                                    sourceSize:MTLSizeMake((NSUInteger)w, (NSUInteger)h, 1)
                                     toTexture:t->mtl
                              destinationSlice:slice_of(t->mtl, slice)
                              destinationLevel:(NSUInteger)level
                             destinationOrigin:MTLOriginMake((NSUInteger)xoff, (NSUInteger)yoff, z_of(t->mtl, slice))];
    } else if (depth && copy_depths(ctx, src, slevel, sslice, t->mtl, level, slice, x, y, xoff, yoff, w, h)) {
    } else if (depth || mgl_format_compressed(t->format) || integer_format(t->format) || src.textureType == MTLTextureType3D) {
        mgl_copy_by_hand(ctx, target, level, xoff, yoff, slice, x, y, w, h, depth ? GL_DEPTH_COMPONENT : integer_format(t->format) ? GL_RGBA_INTEGER : GL_RGBA);
        return;
    } else {
        MTLTextureSwizzle r = MTLTextureSwizzleRed, a = from == GL_RGBA || from == GL_ALPHA || from == 0x190A ? MTLTextureSwizzleAlpha : MTLTextureSwizzleOne;
        MTLTextureSwizzleChannels c = {r, MTLTextureSwizzleGreen, MTLTextureSwizzleBlue, a};
        if (base == GL_ALPHA) c.red = a;
        if (base == 0x190A) c.green = t->format == MTLPixelFormatRGBA8Unorm_sRGB ? r : a, c.blue = r;
        @autoreleasepool {
            draw_blit(ctx, owner && owner->mtl == src ? render_view(owner, 0) : raw_view(src), slevel, sslice, render_view(t, 0), level, slice, x, y, x + w, y + h, xoff,
                      yoff, xoff + w, yoff + h, GL_NEAREST, &c, NULL);
        }
    }
    mgl_texture_written(ctx, t);
    if (owner) owner->used_serial = ctx->serial;
}

static int copy_fits(struct mgl_ctx *ctx, struct mgl_texture *t, GLint level, GLint xoff, GLint yoff, GLsizei w, GLsizei h)
{
    if (!t || level < 0 || level >= 16 || !t->levels[level].defined) mgl_error(ctx, GL_INVALID_OPERATION);
    else if (w < 0 || h < 0 || xoff < 0 || yoff < 0 || xoff + w > t->levels[level].width || yoff + h > t->levels[level].height)
        mgl_error(ctx, GL_INVALID_VALUE);
    else return w && h;
    return 0;
}

void mgl_glCopyTexSubImage2D(GLenum target, GLint level, GLint xoff, GLint yoff, GLint x, GLint y, GLsizei w, GLsizei h)
{
    MGL_LISTS(mgl_glCopyTexSubImage2D(target, level, xoff, yoff, x, y, w, h));
    CTX;
    struct mgl_texture *t = mgl_texture_object(ctx, target);
    if (!copy_fits(ctx, t, level, xoff, yoff, w, h)) return;
    if (__builtin_expect(ctx->transfer_touched, 0) && mgl_transfer_copy(ctx, target, level, 0, 0, xoff, yoff, 0, x, y, w, h)) return;
    copy_to_texture(ctx, t, target, level, face_of(target), xoff, yoff, x, y, w, h);
}

void mgl_glCopyTexSubImage3D(GLenum target, GLint level, GLint xoff, GLint yoff, GLint zoff, GLint x, GLint y, GLsizei w, GLsizei h)
{
    MGL_LISTS(mgl_glCopyTexSubImage3D(target, level, xoff, yoff, zoff, x, y, w, h));
    CTX;
    if (target != GL_TEXTURE_3D && target != GL_TEXTURE_2D_ARRAY) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    struct mgl_texture *t = mgl_texture_object(ctx, target);
    if (level < 0 || level >= 16) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    const struct mgl_level *l = t ? &t->levels[level] : NULL;
    if (!l || !l->defined) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    if (w < 0 || h < 0 || xoff < 0 || yoff < 0 || zoff < 0 || xoff + w > l->width || yoff + h > l->height || zoff >= l->depth) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (__builtin_expect(ctx->transfer_touched, 0) && mgl_transfer_copy(ctx, target, level, 0, 0, xoff, yoff, zoff, x, y, w, h)) return;
    if (w && h) copy_to_texture(ctx, t, target, level, zoff, xoff, yoff, x, y, w, h);
}

void mgl_glCopyTexImage2D(GLenum target, GLint level, GLenum internal, GLint x, GLint y, GLsizei w, GLsizei h, GLint border)
{
    MGL_LISTS(mgl_glCopyTexImage2D(target, level, internal, x, y, w, h, border));
    extern void mgl_glTexImage2D(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const GLvoid *);
    CTX;
    if (internal <= 4 || internal == GL_STENCIL_INDEX || internal == GL_GREEN || internal == GL_BGR || internal == GL_BGRA) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (__builtin_expect(ctx->transfer_touched, 0) && mgl_transfer_copy(ctx, target, level, internal, 1, 0, 0, 0, x, y, w, h)) return;
    mgl_glTexImage2D(target, level, (GLint)internal, w, h, border, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    mgl_glCopyTexSubImage2D(target, level, 0, 0, x, y, w, h);
}

/* queries */

void mgl_query_continue(struct mgl_ctx *ctx, struct mgl_query *q)
{
    if (!ctx->enc || (q->target != GL_SAMPLES_PASSED && q->target != GL_ANY_SAMPLES_PASSED)) return;
    if (q->nslots >= 16) {
        [ctx->enc setVisibilityResultMode:MTLVisibilityResultModeCounting offset:q->slots[15] * 8];
        ctx->visibility_on = 1;
        return;
    }
    uint32_t slot = ctx->visibility_next++ % VISIBILITY_SLOTS;
    ((uint64_t *)ctx->visibility.contents)[slot] = 0;
    q->slots[q->nslots++] = slot;
    [ctx->enc setVisibilityResultMode:q->target == GL_ANY_SAMPLES_PASSED ? MTLVisibilityResultModeBoolean : MTLVisibilityResultModeCounting
                               offset:slot * 8];
    ctx->visibility_on = 1;
}

static struct mgl_query *query_named(struct mgl_ctx *ctx, GLuint name, int create)
{
    struct mgl_query *q = mgl_names_get(&ctx->queries, name);
    if (!q && create && name) {
        q = calloc(1, sizeof(*q));
        q->name = name;
        mgl_names_put(&ctx->queries, name, q);
    }
    return q;
}

void mgl_glGenQueries(GLsizei n, GLuint *names)
{
    CTX;
    for (GLsizei k = 0; k < n; ++k) names[k] = mgl_names_gen(&ctx->queries);
}

void mgl_glDeleteQueries(GLsizei n, const GLuint *names)
{
    CTX;
    for (GLsizei k = 0; k < n; ++k) {
        struct mgl_query *q = mgl_names_remove(&ctx->queries, names[k]);
        if (!q) continue;
        for (int a = 0; a < 4; ++a)
            if (ctx->active_query[a] == q) ctx->active_query[a] = NULL;
        free(q);
    }
}

GLboolean mgl_glIsQuery(GLuint name)
{
    CTXV(GL_FALSE);
    return (GLboolean)(query_named(ctx, name, 0) != NULL);
}

static int query_slot(GLenum target)
{
    switch (target) {
    case GL_SAMPLES_PASSED: case GL_ANY_SAMPLES_PASSED: return 0;
    case GL_TIME_ELAPSED: return 1;
    case GL_PRIMITIVES_GENERATED: return 2;
    case GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN: return 3;
    default: return -1;
    }
}

void mgl_glBeginQuery(GLenum target, GLuint name)
{
    MGL_LISTS(mgl_glBeginQuery(target, name));
    CTX;
    int slot = query_slot(target);
    if (slot < 0) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    struct mgl_query *q = query_named(ctx, name, 1);
    if (!q || ctx->active_query[slot]) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    q->target = target;
    q->nslots = 0;
    q->ready = 0;
    q->value = 0;
    q->active = 1;
    ctx->active_query[slot] = q;
    mgl_transform_query(ctx);
    if (ctx->enc) mgl_query_continue(ctx, q);
}

void mgl_glEndQuery(GLenum target)
{
    MGL_LISTS(mgl_glEndQuery(target));
    CTX;
    int slot = query_slot(target);
    if (slot < 0 || !ctx->active_query[slot]) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    struct mgl_query *q = ctx->active_query[slot];
    ctx->active_query[slot] = NULL;
    mgl_transform_query(ctx);
    q->active = 0;
    q->serial = ctx->cmd ? ctx->serial : ctx->serial;
    if (ctx->enc && ctx->visibility_on) {
        [ctx->enc setVisibilityResultMode:MTLVisibilityResultModeDisabled offset:0];
        ctx->visibility_on = 0;
    }
    if (!q->nslots) q->ready = 1;
    else ctx->flush_soon = 1;
}

void mgl_glBeginQueryARB(GLenum target, GLuint name) { mgl_glBeginQuery(target, name); }
void mgl_glEndQueryARB(GLenum target) { mgl_glEndQuery(target); }
void mgl_glGenQueriesARB(GLsizei n, GLuint *names) { mgl_glGenQueries(n, names); }
void mgl_glDeleteQueriesARB(GLsizei n, const GLuint *names) { mgl_glDeleteQueries(n, names); }

void mgl_query_resolve(struct mgl_ctx *ctx, struct mgl_query *q, int wait)
{
    if (q->ready) return;
    if (!mgl_serial_done(ctx, q->serial)) {
        if (!wait) return;
        mgl_wait_serial(ctx, q->serial);
    }
    uint64_t total = 0;
    const uint64_t *results = ctx->visibility.contents;
    for (int k = 0; k < q->nslots; ++k) total += results[q->slots[k]];
    q->value = q->target == GL_ANY_SAMPLES_PASSED ? total != 0 : total;
    q->ready = 1;
}

void mgl_glBeginConditionalRender(GLuint name, GLenum mode)
{
    CTX;
    struct mgl_query *q = query_named(ctx, name, 0);
    if (mode < GL_QUERY_WAIT || mode > GL_QUERY_BY_REGION_NO_WAIT) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (ctx->conditional || !q || q->active || (q->target != GL_SAMPLES_PASSED && q->target != GL_ANY_SAMPLES_PASSED)) {
        mgl_error(ctx, ctx->conditional || q ? GL_INVALID_OPERATION : GL_INVALID_VALUE);
        return;
    }
    mgl_query_resolve(ctx, q, mode == GL_QUERY_WAIT || mode == GL_QUERY_BY_REGION_WAIT);
    ctx->conditional = 1;
    if (q->ready && !q->value) ctx->detour |= MGL_DETOUR_SKIP;
}

void mgl_glEndConditionalRender(void)
{
    CTX;
    if (!ctx->conditional) mgl_error(ctx, GL_INVALID_OPERATION);
    ctx->conditional = 0;
    ctx->detour &= ~(unsigned)MGL_DETOUR_SKIP;
}

void mgl_glBeginConditionalRenderNV(GLuint name, GLenum mode) { mgl_glBeginConditionalRender(name, mode); }
void mgl_glEndConditionalRenderNV(void) { mgl_glEndConditionalRender(); }

void mgl_queries_frame(struct mgl_ctx *ctx) { mgl_collect_storage(ctx); }

static void get_query(GLuint name, GLenum pname, uint64_t *out)
{
    CTX;
    struct mgl_query *q = query_named(ctx, name, 0);
    if (!q || q->active) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    if (pname == GL_QUERY_RESULT_AVAILABLE) {
        mgl_query_resolve(ctx, q, 0);
        if (!q->ready && ctx->cmd && q->serial >= ctx->serial) mgl_flush(ctx);
        *out = q->ready;
        return;
    }
    mgl_query_resolve(ctx, q, 1);
    *out = q->value;
}

void mgl_glGetQueryObjectuiv(GLuint name, GLenum pname, GLuint *out)
{
    uint64_t v = 0;
    get_query(name, pname, &v);
    *out = (GLuint)(v > 0xffffffffu ? 0xffffffffu : v);
}

void mgl_glGetQueryObjectiv(GLuint name, GLenum pname, GLint *out)
{
    uint64_t v = 0;
    get_query(name, pname, &v);
    *out = (GLint)(v > 0x7fffffff ? 0x7fffffff : v);
}

void mgl_glGetQueryObjectui64v(GLuint name, GLenum pname, GLuint64 *out)
{
    uint64_t v = 0;
    get_query(name, pname, &v);
    *out = v;
}

void mgl_glGetQueryObjecti64v(GLuint name, GLenum pname, GLint64 *out)
{
    uint64_t v = 0;
    get_query(name, pname, &v);
    *out = (GLint64)v;
}

void mgl_glGetQueryObjectuivARB(GLuint name, GLenum pname, GLuint *out) { mgl_glGetQueryObjectuiv(name, pname, out); }
void mgl_glGetQueryObjectivARB(GLuint name, GLenum pname, GLint *out) { mgl_glGetQueryObjectiv(name, pname, out); }

void mgl_glGetQueryiv(GLenum target, GLenum pname, GLint *out)
{
    CTX;
    int slot = query_slot(target);
    if (pname == GL_CURRENT_QUERY) *out = slot >= 0 && ctx->active_query[slot] ? (GLint)ctx->active_query[slot]->name : 0;
    else if (pname == GL_QUERY_COUNTER_BITS) *out = 64;
    else *out = 0;
}

void mgl_glGetQueryivARB(GLenum target, GLenum pname, GLint *out) { mgl_glGetQueryiv(target, pname, out); }

/* syncs and fences */

uint64_t mgl_fence(struct mgl_ctx *ctx)
{
    if (!ctx->cmd && ctx->load.pending) mgl_ensure_pass(ctx);
    return ctx->serial;
}

GLenum mgl_client_wait(struct mgl_ctx *ctx, uint64_t serial, GLbitfield flags, GLuint64 timeout)
{
    if (mgl_serial_done(ctx, serial)) return GL_ALREADY_SIGNALED;
    if ((flags & GL_SYNC_FLUSH_COMMANDS_BIT) && ctx->cmd && serial >= ctx->serial) mgl_flush(ctx);
    if (!timeout) return GL_TIMEOUT_EXPIRED;
    if (ctx->cmd && serial >= ctx->serial) mgl_flush(ctx);
    mgl_wait_serial(ctx, serial);
    return GL_CONDITION_SATISFIED;
}

int mgl_sync_done(struct mgl_ctx *ctx, uint64_t serial) { return mgl_serial_done(ctx, serial); }

void mgl_present_texture(struct mgl_ctx *ctx, id<MTLTexture> dst)
{
    settle_targets(ctx);
    if (ctx->load.pending && !ctx->pass_open) begin_encoder(ctx);
    if (ctx->pass_open) mgl_end_pass(ctx);
    if (!ctx->fb0_color) return;
    mgl_front_follows(ctx);
    if (ctx->front_shown && ctx->front_drawn == 2 && ctx->fb0_other[0]) copy_to_front(ctx);
    id<MTLTexture> shown = ctx->front_shown && ctx->fb0_other[0] ? ctx->fb0_other[0] : ctx->fine_shown ? ctx->fine : ctx->fb0_color;
    int w = (int)shown.width, h = (int)shown.height;
    int dw = (int)dst.width, dh = (int)dst.height;
    int sharp = (dw == w && dh == h) || (ctx->shown_sharp && dw >= w && dh >= h);
    draw_blit(ctx, shown, 0, 0, dst, 0, 0, 0, 0, w, h, 0, dh, dw, 0, sharp ? GL_NEAREST : GL_LINEAR, NULL, NULL);
}

/* Something other than a drawing is about to read or write the texture: the clears before it are made first. */
void mgl_texture_flush_clear(struct mgl_ctx *ctx, struct mgl_texture *t)
{
    if (((ctx->load.pending && !ctx->pass_open) || ctx->tail.depth || ctx->tail.stencil) && is_target(ctx_targets(ctx), t)) finish_drawing(ctx);
    clear_put_off(ctx, t);
}

static void clear_put_off(struct mgl_ctx *ctx, struct mgl_texture *t)
{
    if (!t->clear.color && !t->clear.depth && !t->clear.stencil) return;
    mgl_texture_realize(ctx, t);
    if (!t->mtl) {
        t->clear.color = t->clear.depth = t->clear.stencil = 0;
        return;
    }
    if (ctx->pass_open) mgl_end_pass(ctx);
    if (ctx->blit) {
        [ctx->blit endEncoding];
        [ctx->blit release];
        ctx->blit = nil;
    }
    @autoreleasepool {
        MTLRenderPassDescriptor *d = [MTLRenderPassDescriptor renderPassDescriptor];
        struct mgl_pass_target pt = {t, t->clear.level, t->clear.layer};
        if (t->clear.color) {
            set_slice(d.colorAttachments[0], render_view(t, ctx->framebuffer_srgb), &pt);
            d.colorAttachments[0].loadAction = MTLLoadActionClear;
            d.colorAttachments[0].clearColor = MTLClearColorMake(t->clear.value[0], t->clear.value[1], t->clear.value[2], t->clear.value[3]);
            d.colorAttachments[0].storeAction = MTLStoreActionStore;
        }
        if (t->clear.depth && t->format != MTLPixelFormatStencil8) {
            set_slice(d.depthAttachment, t->mtl, &pt);
            d.depthAttachment.loadAction = MTLLoadActionClear;
            d.depthAttachment.clearDepth = t->clear.depth_value;
            d.depthAttachment.storeAction = MTLStoreActionStore;
        }
        if (t->clear.stencil && mgl_format_has_stencil(t->format)) {
            set_slice(d.stencilAttachment, t->mtl, &pt);
            d.stencilAttachment.loadAction = MTLLoadActionClear;
            d.stencilAttachment.clearStencil = (uint32_t)t->clear.stencil_value;
            d.stencilAttachment.storeAction = MTLStoreActionStore;
        }
        [[mgl_command_buffer(ctx) renderCommandEncoderWithDescriptor:d] endEncoding];
    }
    t->clear.color = t->clear.depth = t->clear.stencil = 0;
    t->used_serial = ctx->serial;
    mgl_texture_drawn(ctx, t);
}
