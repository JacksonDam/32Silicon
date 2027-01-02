#include "mgl.h"

#include <stdlib.h>
#include <string.h>

#define CTX                                                                                                            \
    struct mgl_ctx *ctx = mgl_current;                                                                                 \
    if (!ctx) return
#define CTXV(v)                                                                                                        \
    struct mgl_ctx *ctx = mgl_current;                                                                                 \
    if (!ctx) return v

void mgl_framebuffer_changed(struct mgl_ctx *ctx, struct mgl_framebuffer *fb)
{
    ++fb->generation;
    if (fb == ctx->draw_fb) ctx->pass_dirty = 1;
}

struct mgl_framebuffer *mgl_framebuffer_for(struct mgl_ctx *ctx, GLenum target)
{
    switch (target) {
    case GL_FRAMEBUFFER: case GL_DRAW_FRAMEBUFFER: return ctx->draw_fb;
    case GL_READ_FRAMEBUFFER: return ctx->read_fb;
    default: return NULL;
    }
}

void mgl_glGenFramebuffers(GLsizei n, GLuint *names)
{
    CTX;
    for (GLsizei k = 0; k < n; ++k) {
        names[k] = mgl_names_gen(&ctx->framebuffers);
        struct mgl_framebuffer *fb = calloc(1, sizeof(*fb));
        fb->name = names[k];
        fb->draw_buffers[0] = GL_COLOR_ATTACHMENT0;
        fb->read_buffer = GL_COLOR_ATTACHMENT0;
        mgl_names_put(&ctx->framebuffers, names[k], fb);
    }
}

void mgl_glGenFramebuffersEXT(GLsizei n, GLuint *names) { mgl_glGenFramebuffers(n, names); }

void mgl_glBindFramebuffer(GLenum target, GLuint name)
{
    CTX;
    struct mgl_framebuffer *fb = &ctx->default_fb;
    if (name) {
        fb = mgl_names_get(&ctx->framebuffers, name);
        if (!fb) {
            fb = calloc(1, sizeof(*fb));
            fb->name = name;
            fb->draw_buffers[0] = GL_COLOR_ATTACHMENT0;
            fb->read_buffer = GL_COLOR_ATTACHMENT0;
            mgl_names_put(&ctx->framebuffers, name, fb);
        }
    }
    fb->used = 1;
    if (target == GL_FRAMEBUFFER || target == GL_DRAW_FRAMEBUFFER) {
        if (ctx->draw_fb != fb) {
            ctx->draw_fb = fb;
            ctx->pass_dirty = 1;
        }
    }
    if (target == GL_FRAMEBUFFER || target == GL_READ_FRAMEBUFFER) ctx->read_fb = fb;
    if (target != GL_FRAMEBUFFER && target != GL_DRAW_FRAMEBUFFER && target != GL_READ_FRAMEBUFFER)
        mgl_error(ctx, GL_INVALID_ENUM);
}

void mgl_glBindFramebufferEXT(GLenum target, GLuint name) { mgl_glBindFramebuffer(target, name); }

static void set_attachment(struct mgl_ctx *ctx, struct mgl_framebuffer *fb, int slot, struct mgl_texture *t, GLint level,
                           GLint layer)
{
    struct mgl_attachment *a = &fb->att[slot];
    if (a->texture == t && a->level == level && a->layer == layer) return;
    if (t) {
        __atomic_add_fetch(&t->refs, 1, __ATOMIC_RELAXED);
        t->drawn = 1;
    }
    if (a->texture) mgl_texture_retire(ctx, a->texture);
    a->texture = t;
    a->level = level;
    a->layer = layer;
    mgl_framebuffer_changed(ctx, fb);
}

static int attachment_slot(GLenum attachment, int *both)
{
    *both = 0;
    if (attachment >= GL_COLOR_ATTACHMENT0 && attachment < GL_COLOR_ATTACHMENT0 + MGL_DRAW_BUFFERS)
        return (int)(attachment - GL_COLOR_ATTACHMENT0);
    if (attachment == GL_DEPTH_ATTACHMENT) return MGL_DEPTH;
    if (attachment == GL_STENCIL_ATTACHMENT) return MGL_STENCIL;
    if (attachment == GL_DEPTH_STENCIL_ATTACHMENT) {
        *both = 1;
        return MGL_DEPTH;
    }
    return -1;
}

static void attach(GLenum target, GLenum attachment, struct mgl_texture *t, GLint level, GLint layer)
{
    CTX;
    struct mgl_framebuffer *fb = mgl_framebuffer_for(ctx, target);
    if (!fb || !fb->name) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    int both;
    int slot = attachment_slot(attachment, &both);
    if (slot < 0) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (t) mgl_use(MGL_USE_TARGET, NULL, t->is_renderbuffer ? 0 : t->target, t->internal);
    set_attachment(ctx, fb, slot, t, level, layer);
    if (both) set_attachment(ctx, fb, MGL_STENCIL, t, level, layer);
}

static struct mgl_texture *texture_by_name(struct mgl_ctx *ctx, GLuint name)
{
    if (!name) return NULL;
    pthread_mutex_lock(&ctx->share->lock);
    struct mgl_texture *t = mgl_names_get(&ctx->share->textures, name);
    pthread_mutex_unlock(&ctx->share->lock);
    return t;
}

void mgl_glFramebufferTexture2D(GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level)
{
    CTX;
    struct mgl_texture *t = texture_by_name(ctx, texture);
    if (texture && !t) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    GLint layer = 0;
    if (textarget >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && textarget <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z)
        layer = (GLint)(textarget - GL_TEXTURE_CUBE_MAP_POSITIVE_X);
    attach(target, attachment, t, level, layer);
}

void mgl_glFramebufferTexture2DEXT(GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level)
{
    mgl_glFramebufferTexture2D(target, attachment, textarget, texture, level);
}

void mgl_glFramebufferTexture1D(GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level)
{
    mgl_glFramebufferTexture2D(target, attachment, textarget, texture, level);
}

void mgl_glFramebufferTexture3D(GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level, GLint z)
{
    CTX;
    (void)textarget;
    attach(target, attachment, texture_by_name(ctx, texture), level, z);
}

void mgl_glFramebufferTextureLayer(GLenum target, GLenum attachment, GLuint texture, GLint level, GLint layer)
{
    CTX;
    attach(target, attachment, texture_by_name(ctx, texture), level, layer);
}

void mgl_glFramebufferTextureFaceEXT(GLenum target, GLenum attachment, GLuint texture, GLint level, GLenum face)
{
    CTX;
    if (texture && (face < GL_TEXTURE_CUBE_MAP_POSITIVE_X || face > GL_TEXTURE_CUBE_MAP_NEGATIVE_Z)) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    mgl_glFramebufferTexture2D(target, attachment, face, texture, level);
}

void mgl_glFramebufferTexture(GLenum target, GLenum attachment, GLuint texture, GLint level)
{
    CTX;
    attach(target, attachment, texture_by_name(ctx, texture), level, 0);
}

void mgl_glFramebufferRenderbuffer(GLenum target, GLenum attachment, GLenum rbtarget, GLuint name)
{
    CTX;
    (void)rbtarget;
    attach(target, attachment, name ? mgl_renderbuffer(ctx, name) : NULL, 0, 0);
}

void mgl_glFramebufferRenderbufferEXT(GLenum target, GLenum attachment, GLenum rbtarget, GLuint name)
{
    mgl_glFramebufferRenderbuffer(target, attachment, rbtarget, name);
}

int mgl_fb_size(struct mgl_ctx *ctx, struct mgl_framebuffer *fb, int *w, int *h)
{
    if (!fb->name) {
        *w = ctx->fb0_width;
        *h = ctx->fb0_height;
        return ctx->fb0_color != nil;
    }
    int found = 0;
    for (int k = 0; k < MGL_ATTACHMENTS; ++k) {
        struct mgl_attachment *a = &fb->att[k];
        if (!a->texture) continue;
        int lw = a->texture->levels[0].width >> a->level, lh = a->texture->levels[0].height >> a->level;
        if (lw < 1) lw = 1;
        if (lh < 1) lh = 1;
        if (!found || lw < *w) *w = lw;
        if (!found || lh < *h) *h = lh;
        found = 1;
    }
    return found;
}

GLenum mgl_framebuffer_status(struct mgl_ctx *ctx, struct mgl_framebuffer *fb)
{
    if (!fb->name) return GL_FRAMEBUFFER_COMPLETE;
    int any = 0;
    for (int k = 0; k < MGL_ATTACHMENTS; ++k) {
        struct mgl_texture *t = fb->att[k].texture;
        if (!t) continue;
        if (!t->levels[fb->att[k].level].defined || t->format == MTLPixelFormatInvalid)
            return GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT;
        if (k < MGL_DRAW_BUFFERS && mgl_format_is_depth(t->format)) return GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT;
        if (k == MGL_DEPTH && !mgl_format_is_depth(t->format)) return GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT;
        any = 1;
    }
    (void)ctx;
    return any ? GL_FRAMEBUFFER_COMPLETE : GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT;
}

GLenum mgl_glCheckFramebufferStatus(GLenum target)
{
    CTXV(0);
    struct mgl_framebuffer *fb = mgl_framebuffer_for(ctx, target);
    if (!fb) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return 0;
    }
    GLenum status = mgl_framebuffer_status(ctx, fb);
    if (status != GL_FRAMEBUFFER_COMPLETE) mgl_use(MGL_USE_ERROR, __func__, status, 0);
    return status;
}

GLenum mgl_glCheckFramebufferStatusEXT(GLenum target) { return mgl_glCheckFramebufferStatus(target); }

void mgl_glDeleteFramebuffers(GLsizei n, const GLuint *names)
{
    CTX;
    for (GLsizei k = 0; k < n; ++k) {
        struct mgl_framebuffer *fb = mgl_names_remove(&ctx->framebuffers, names[k]);
        if (!fb) continue;
        if (ctx->draw_fb == fb) {
            ctx->draw_fb = &ctx->default_fb;
            ctx->pass_dirty = 1;
        }
        if (ctx->read_fb == fb) ctx->read_fb = &ctx->default_fb;
        for (int a = 0; a < MGL_ATTACHMENTS; ++a)
            if (fb->att[a].texture) mgl_texture_retire(ctx, fb->att[a].texture);
        free(fb);
    }
}

void mgl_glDeleteFramebuffersEXT(GLsizei n, const GLuint *names) { mgl_glDeleteFramebuffers(n, names); }

GLboolean mgl_glIsFramebuffer(GLuint name)
{
    CTXV(GL_FALSE);
    struct mgl_framebuffer *fb = mgl_names_get(&ctx->framebuffers, name);
    return fb && fb->used;
}

static GLenum buffer_error(struct mgl_ctx *ctx, const struct mgl_framebuffer *fb, GLenum buffer, int reading)
{
    if (buffer == GL_NONE) return GL_NO_ERROR;
    if (buffer >= GL_COLOR_ATTACHMENT0 && buffer < GL_COLOR_ATTACHMENT0 + MGL_DRAW_BUFFERS) return fb->name ? GL_NO_ERROR : GL_INVALID_OPERATION;
    if (buffer < GL_FRONT_LEFT || buffer > MGL_AUX3 || (reading && buffer == GL_FRONT_AND_BACK)) return GL_INVALID_ENUM;
    if (fb->name) return GL_INVALID_OPERATION;
    switch (buffer) {
    case GL_FRONT_LEFT: case GL_FRONT: case GL_LEFT: case GL_FRONT_AND_BACK: return GL_NO_ERROR;
    case GL_BACK_LEFT: case GL_BACK: return ctx->single_buffered ? GL_INVALID_OPERATION : GL_NO_ERROR;
    default: return buffer >= MGL_AUX0 && buffer < MGL_AUX0 + (GLenum)ctx->aux_buffers ? GL_NO_ERROR : GL_INVALID_OPERATION;
    }
}

static void set_draw_buffers(struct mgl_ctx *ctx, GLsizei n, const GLenum *bufs)
{
    struct mgl_framebuffer *fb = ctx->draw_fb;
    int changed = 0;
    for (int k = 0; k < MGL_DRAW_BUFFERS; ++k) {
        GLenum b = k < n ? bufs[k] : GL_NONE;
        if (fb->draw_buffers[k] != b) changed = 1;
        fb->draw_buffers[k] = b;
    }
    if (changed) mgl_framebuffer_changed(ctx, fb);
    ctx->dirty |= MGL_DIRTY_PIPELINE;
}

void mgl_glDrawBuffers(GLsizei n, const GLenum *bufs)
{
    if (n > 0) MGL_LISTS_COPY(bufs, sizeof(GLenum) * (size_t)n, mgl_glDrawBuffers(n, kept));
    CTX;
    struct mgl_framebuffer *fb = ctx->draw_fb;
    if (n < 0 || n > MGL_DRAW_BUFFERS) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    for (int k = 0; k < n; ++k) {
        GLenum error = buffer_error(ctx, fb, bufs[k], 0);
        if (!error && !fb->name && (bufs[k] == GL_FRONT || bufs[k] == GL_BACK || bufs[k] == GL_LEFT || bufs[k] == GL_FRONT_AND_BACK)) error = GL_INVALID_OPERATION;
        for (int j = 0; j < k && !error; ++j)
            if (bufs[k] != GL_NONE && bufs[k] == bufs[j]) error = GL_INVALID_OPERATION;
        if (error) {
            mgl_error(ctx, error);
            return;
        }
    }
    set_draw_buffers(ctx, n, bufs);
}

void mgl_glDrawBuffersARB(GLsizei n, const GLenum *bufs) { mgl_glDrawBuffers(n, bufs); }

void mgl_glDrawBuffer(GLenum buf)
{
    MGL_LISTS(mgl_glDrawBuffer(buf));
    CTX;
    GLenum error = buffer_error(ctx, ctx->draw_fb, buf, 0);
    if (error) mgl_error(ctx, error);
    else set_draw_buffers(ctx, 1, &buf);
}

void mgl_glReadBuffer(GLenum buf)
{
    MGL_LISTS(mgl_glReadBuffer(buf));
    CTX;
    GLenum error = buffer_error(ctx, ctx->read_fb, buf, 1);
    if (error) mgl_error(ctx, error);
    else ctx->read_fb->read_buffer = buf;
}

struct mgl_attachment *mgl_fb_color(struct mgl_ctx *ctx, struct mgl_framebuffer *fb, GLenum buffer)
{
    (void)ctx;
    if (!fb->name) return NULL;
    if (buffer >= GL_COLOR_ATTACHMENT0 && buffer < GL_COLOR_ATTACHMENT0 + MGL_DRAW_BUFFERS) {
        struct mgl_attachment *a = &fb->att[buffer - GL_COLOR_ATTACHMENT0];
        return a->texture ? a : NULL;
    }
    return NULL;
}

id<MTLTexture> mgl_attachment_texture(struct mgl_ctx *ctx, const struct mgl_attachment *a)
{
    if (!a || !a->texture) return nil;
    mgl_texture_realize(ctx, a->texture);
    return a->texture->mtl;
}

void mgl_glGetFramebufferAttachmentParameteriv(GLenum target, GLenum attachment, GLenum pname, GLint *out)
{
    CTX;
    struct mgl_framebuffer *fb = mgl_framebuffer_for(ctx, target);
    if (!fb) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (!fb->name) {
        switch (pname) {
        case GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE: *out = GL_FRAMEBUFFER_DEFAULT; break;
        case GL_FRAMEBUFFER_ATTACHMENT_COLOR_ENCODING: *out = GL_LINEAR; break;
        case GL_FRAMEBUFFER_ATTACHMENT_COMPONENT_TYPE: *out = GL_UNSIGNED_NORMALIZED; break;
        case GL_FRAMEBUFFER_ATTACHMENT_DEPTH_SIZE: *out = ctx->fb0_has_depth ? 24 : 0; break;
        case GL_FRAMEBUFFER_ATTACHMENT_STENCIL_SIZE: *out = ctx->fb0_has_stencil ? 8 : 0; break;
        default: *out = 8; break;
        }
        return;
    }
    int both;
    int slot = attachment_slot(attachment, &both);
    struct mgl_attachment *a = slot >= 0 ? &fb->att[slot] : NULL;
    if (!a) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    switch (pname) {
    case GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE:
        *out = !a->texture ? GL_NONE : a->texture->is_renderbuffer ? GL_RENDERBUFFER : GL_TEXTURE;
        break;
    case GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME: *out = a->texture ? (GLint)a->texture->name : 0; break;
    case GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_LEVEL: *out = a->level; break;
    case GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_LAYER: *out = a->layer; break;
    case GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_CUBE_MAP_FACE:
        *out = a->texture && a->texture->target == GL_TEXTURE_CUBE_MAP ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + a->layer : 0;
        break;
    case GL_FRAMEBUFFER_ATTACHMENT_COLOR_ENCODING:
        *out = a->texture && (a->texture->format == MTLPixelFormatRGBA8Unorm_sRGB || a->texture->format == MTLPixelFormatBGRA8Unorm_sRGB)
                   ? GL_SRGB
                   : GL_LINEAR;
        break;
    case GL_FRAMEBUFFER_ATTACHMENT_COMPONENT_TYPE: *out = GL_UNSIGNED_NORMALIZED; break;
    default: *out = a->texture ? 8 : 0; break;
    }
}
