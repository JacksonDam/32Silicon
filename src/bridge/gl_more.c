#include "bridge.h"
#include "cf.h"
#include "cfm.h"
#include "cvtextures.h"
#include "glcontext.h"
#include "handles.h"
#include "cgdisplay.h"
#include "../log.h"

#include <CoreVideo/CoreVideo.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <OpenGL/glu.h>
#include <dlfcn.h>
#include <ffi/ffi.h>
#include <pthread.h>
#include <stdlib.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

#define W(v) ((uint32_t)(uintptr_t)(v))

enum { PBUFFER_MAGIC = 0x53335042u, PBUFFER_LEVELS = 16 };
#define S32_GL_INVALID_INDEX 0xFFFFFFFFu

struct s32_pbuffer {
    uint32_t magic;
    uint32_t handle;
    GLsizei width, height;
    GLenum target, internal;
    GLint max_level;
    int refs;
    struct cgl_ctx *attached;
    void *kept[6][PBUFFER_LEVELS]; /* what was drawn into the faces and levels no context draws into now */
};

struct binding {
    struct cgl_ctx *ctx;
    struct s32_pbuffer *pb;
    GLenum face;
    GLint level, screen;
    struct binding *next;
};

static struct binding *bindings;
static pthread_mutex_t pb_lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;

struct s32_pbuffer *s32_pbuffer_from_handle(uint32_t handle)
{
    struct s32_pbuffer *pb = handle && handle_is(handle) ? handle_host(handle) : NULL;
    return pb && pb->magic == PBUFFER_MAGIC ? pb : NULL;
}

int s32_pbuffer_create(GLsizei width, GLsizei height, GLenum target, GLenum internal, GLint max_level, uint32_t *out)
{
    *out = 0;
    if (width <= 0 || height <= 0 || max_level < 0 || max_level >= PBUFFER_LEVELS) return kCGLBadValue;
    if (target != GL_TEXTURE_2D && target != GL_TEXTURE_RECTANGLE_EXT && target != GL_TEXTURE_CUBE_MAP)
        return kCGLBadValue;
    if (internal != GL_RGB && internal != GL_RGBA && internal != GL_DEPTH_COMPONENT) return kCGLBadValue;
    if (target == GL_TEXTURE_CUBE_MAP && width != height) return kCGLBadValue;
    if (target == GL_TEXTURE_RECTANGLE_EXT && max_level) return kCGLBadValue;
    struct s32_pbuffer *pb = calloc(1, sizeof(*pb));
    *pb = (struct s32_pbuffer){PBUFFER_MAGIC, 0, width, height, target, internal, max_level, 1, NULL, {{NULL}}};
    pb->handle = handle_for_opaque(pb);
    *out = pb->handle;
    return kCGLNoError;
}

void s32_pbuffer_retain(struct s32_pbuffer *pb)
{
    pthread_mutex_lock(&pb_lock);
    ++pb->refs;
    pthread_mutex_unlock(&pb_lock);
}

void s32_pbuffer_release(struct s32_pbuffer *pb)
{
    pthread_mutex_lock(&pb_lock);
    int gone = --pb->refs <= 0;
    pthread_mutex_unlock(&pb_lock);
    if (!gone) return;
    pb->magic = 0;
    handle_drop(pb->handle);
    for (int k = 0; k < 6 * PBUFFER_LEVELS; ++k) free(pb->kept[0][k]);
    free(pb);
}

int s32_pbuffer_refs(struct s32_pbuffer *pb)
{
    pthread_mutex_lock(&pb_lock);
    int refs = pb->refs;
    for (struct binding *b = bindings; b; b = b->next) refs -= b->pb == pb;
    pthread_mutex_unlock(&pb_lock);
    return refs;
}

void s32_pbuffer_describe(struct s32_pbuffer *pb, GLsizei *width, GLsizei *height, GLenum *target, GLenum *internal,
                          GLint *max_level)
{
    *width = pb->width;
    *height = pb->height;
    *target = pb->target;
    *internal = pb->internal;
    *max_level = pb->max_level;
}

static struct binding *binding_of(struct cgl_ctx *ctx, int unlink)
{
    struct binding **link = &bindings;
    while (*link && (*link)->ctx != ctx) link = &(*link)->next;
    struct binding *b = *link;
    if (b && unlink) *link = b->next;
    return b;
}

int s32_pbuffer_get(struct cgl_ctx *ctx, uint32_t *pbuffer, GLenum *face, GLint *level, GLint *screen)
{
    pthread_mutex_lock(&pb_lock);
    struct binding *b = binding_of(ctx, 0);
    *pbuffer = b ? b->pb->handle : 0;
    *face = b ? b->face : 0;
    *level = b ? b->level : 0;
    *screen = b ? b->screen : 0;
    pthread_mutex_unlock(&pb_lock);
    return b != NULL;
}

struct pixel_state {
    GLint alignment, row, skip_rows, skip_pixels, swap, buffer;
};

#ifdef S32_MGL
void *s32_cgl_mgl_for_host(CGLContextObj host);
int s32_mgl_read_buffer(void *ctx, GLenum buffer, GLenum format, GLenum type, int width, int height, void *pixels);
void s32_mgl_tex_image(void *ctx, GLenum target, int level, GLenum internal, int width, int height, GLenum format, GLenum type,
                       const void *pixels);
void s32_mgl_fill_offscreen(void *ctx, int width, int height, int depth, const void *pixels);
void s32_mgl_leave_offscreen(void *ctx);
#endif

static struct pixel_state plain_pixels(int pack)
{
    static const GLenum names[2][5] = {
        {GL_UNPACK_ALIGNMENT, GL_UNPACK_ROW_LENGTH, GL_UNPACK_SKIP_ROWS, GL_UNPACK_SKIP_PIXELS, GL_UNPACK_SWAP_BYTES},
        {GL_PACK_ALIGNMENT, GL_PACK_ROW_LENGTH, GL_PACK_SKIP_ROWS, GL_PACK_SKIP_PIXELS, GL_PACK_SWAP_BYTES}};
    struct pixel_state p;
    GLint *values = &p.alignment;
    for (int k = 0; k < 5; ++k) {
        glGetIntegerv(names[pack][k], values + k);
        glPixelStorei(names[pack][k], k == 0);
    }
    glGetIntegerv(pack ? GL_PIXEL_PACK_BUFFER_BINDING_ARB : GL_PIXEL_UNPACK_BUFFER_BINDING_ARB, &p.buffer);
    glBindBufferARB(pack ? GL_PIXEL_PACK_BUFFER_ARB : GL_PIXEL_UNPACK_BUFFER_ARB, 0);
    return p;
}

static void restore_pixels(int pack, const struct pixel_state *p)
{
    glPixelStorei(pack ? GL_PACK_ALIGNMENT : GL_UNPACK_ALIGNMENT, p->alignment);
    glPixelStorei(pack ? GL_PACK_ROW_LENGTH : GL_UNPACK_ROW_LENGTH, p->row);
    glPixelStorei(pack ? GL_PACK_SKIP_ROWS : GL_UNPACK_SKIP_ROWS, p->skip_rows);
    glPixelStorei(pack ? GL_PACK_SKIP_PIXELS : GL_UNPACK_SKIP_PIXELS, p->skip_pixels);
    glPixelStorei(pack ? GL_PACK_SWAP_BYTES : GL_UNPACK_SWAP_BYTES, p->swap);
    glBindBufferARB(pack ? GL_PIXEL_PACK_BUFFER_ARB : GL_PIXEL_UNPACK_BUFFER_ARB, (GLuint)p->buffer);
}

static GLenum pixel_format(const struct s32_pbuffer *pb) { return pb->internal == GL_DEPTH_COMPONENT ? GL_DEPTH_COMPONENT : GL_RGBA; }
static GLenum pixel_type(const struct s32_pbuffer *pb) { return pb->internal == GL_DEPTH_COMPONENT ? GL_FLOAT : GL_UNSIGNED_BYTE; }
static GLsizei side(GLsizei size, GLint level) { return size >> level ? size >> level : 1; }

static void *read_pixels(struct s32_pbuffer *pb, struct cgl_ctx *src, GLint level, GLenum source)
{
    GLsizei w = side(pb->width, level), h = side(pb->height, level);
    void *pixels = calloc((size_t)w * (size_t)h, 4);
    CGLContextObj host = s32_cgl_host(src), previous = CGLGetCurrentContext();
#ifdef S32_MGL
    void *metal = s32_cgl_mgl_for_host(host);
    if (metal) {
        s32_mgl_read_buffer(metal, source, pixel_format(pb), pixel_type(pb), w, h, pixels);
        return pixels;
    }
#endif
    (void)source;
    CGLSetCurrentContext(host);
    struct s32_vdf *v = s32_gl_vdf_current();
    GLint read = 0;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING_EXT, &read);
    struct pixel_state p = plain_pixels(1);
    glBindFramebufferEXT(GL_READ_FRAMEBUFFER_EXT, v ? v->fbo : 0);
    glReadPixels(0, 0, w, h, pixel_format(pb), pixel_type(pb), pixels);
    restore_pixels(1, &p);
    glBindFramebufferEXT(GL_READ_FRAMEBUFFER_EXT, (GLuint)read);
    CGLSetCurrentContext(previous);
    return pixels;
}

static int face_index(const struct s32_pbuffer *pb, GLenum face)
{
    return pb->target == GL_TEXTURE_CUBE_MAP ? (int)(face - GL_TEXTURE_CUBE_MAP_POSITIVE_X) : 0;
}

static void keep(struct s32_pbuffer *pb, const struct binding *b, GLenum source)
{
    void **kept = &pb->kept[face_index(pb, b->face)][b->level];
    free(*kept);
    *kept = read_pixels(pb, b->ctx, b->level, source);
}

static void write_pixels(struct cgl_ctx *ctx, GLsizei w, GLsizei h, int depth, const void *pixels)
{
    CGLContextObj host = s32_cgl_host(ctx), previous = CGLGetCurrentContext();
#ifdef S32_MGL
    void *metal = s32_cgl_mgl_for_host(host);
    if (metal) {
        s32_mgl_fill_offscreen(metal, w, h, depth, pixels);
        return;
    }
#endif
    CGLSetCurrentContext(host);
    struct s32_vdf *v = s32_gl_vdf_current();
    if (!v || (depth && !v->depth)) {
        CGLSetCurrentContext(previous);
        return;
    }
    s32_gl_changed();
    GLint draw = 0, read = 0, texture = 0, buffer = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING_EXT, &draw);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING_EXT, &read);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
    GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
    struct pixel_state p = plain_pixels(0);
    GLuint name, fbo;
    glGenTextures(1, &name);
    glBindTexture(GL_TEXTURE_2D, name);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    if (depth) {
        size_t count = (size_t)w * (size_t)h;
        uint32_t *packed = malloc(count * 4);
        for (size_t k = 0; k < count; ++k) {
            float d = ((const float *)pixels)[k];
            packed[k] = (uint32_t)((d > 0 ? d < 1 ? d : 1 : 0) * 16777215.0 + 0.5) << 8;
        }
        glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH24_STENCIL8_EXT, w, h, 0, GL_DEPTH_STENCIL_EXT, GL_UNSIGNED_INT_24_8_EXT, packed);
        free(packed);
    } else {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    }
    glGenFramebuffersEXT(1, &fbo);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fbo);
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, depth ? GL_DEPTH_ATTACHMENT_EXT : GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, name, 0);
    if (depth) glDrawBuffer(GL_NONE), glReadBuffer(GL_NONE);
    glBindFramebufferEXT(GL_DRAW_FRAMEBUFFER_EXT, v->fbo);
    glGetIntegerv(GL_DRAW_BUFFER, &buffer);
    glDrawBuffer(depth ? GL_NONE : GL_COLOR_ATTACHMENT0_EXT);
    if (scissor) glDisable(GL_SCISSOR_TEST);
    glBlitFramebufferEXT(0, 0, w, h, 0, 0, w, h, depth ? GL_DEPTH_BUFFER_BIT : GL_COLOR_BUFFER_BIT, GL_NEAREST);
    if (scissor) glEnable(GL_SCISSOR_TEST);
    glDrawBuffer((GLenum)buffer);
    glBindFramebufferEXT(GL_DRAW_FRAMEBUFFER_EXT, (GLuint)draw);
    glBindFramebufferEXT(GL_READ_FRAMEBUFFER_EXT, (GLuint)read);
    glDeleteFramebuffersEXT(1, &fbo);
    glBindTexture(GL_TEXTURE_2D, (GLuint)texture);
    glDeleteTextures(1, &name);
    restore_pixels(0, &p);
    CGLSetCurrentContext(previous);
}

void s32_cgl_fill_offscreen(struct cgl_ctx *ctx, GLsizei width, GLsizei height, const uint8_t *rgba)
{
    write_pixels(ctx, width, height, 0, rgba);
}

int s32_pbuffer_bound(struct cgl_ctx *ctx)
{
    pthread_mutex_lock(&pb_lock);
    int bound = binding_of(ctx, 0) != NULL;
    pthread_mutex_unlock(&pb_lock);
    return bound;
}

/* The context gets another drawable or goes away. */
void s32_pbuffer_leave(struct cgl_ctx *ctx)
{
    if (!__atomic_load_n(&bindings, __ATOMIC_RELAXED)) return;
    pthread_mutex_lock(&pb_lock);
    struct binding *b = binding_of(ctx, 1);
    if (b && b->pb->attached == ctx) {
        b->pb->attached = NULL;
        if (b->pb->refs > 1) keep(b->pb, b, GL_BACK);
    }
#ifdef S32_MGL
    void *metal = b ? s32_cgl_mgl_for_host(s32_cgl_host(ctx)) : NULL;
    if (metal) s32_mgl_leave_offscreen(metal);
#endif
    if (b) s32_pbuffer_release(b->pb);
    free(b);
    pthread_mutex_unlock(&pb_lock);
}

int s32_pbuffer_attach(struct cgl_ctx *ctx, struct s32_pbuffer *pb, GLenum face, GLint level, GLint screen)
{
    if (level < 0 || level > pb->max_level) return kCGLBadValue;
    if (pb->target == GL_TEXTURE_CUBE_MAP && (face < GL_TEXTURE_CUBE_MAP_POSITIVE_X || face > GL_TEXTURE_CUBE_MAP_NEGATIVE_Z))
        return kCGLBadValue;
    pthread_mutex_lock(&pb_lock);
    struct binding *b = binding_of(ctx, 0);
    if (b && b->pb == pb && pb->attached == ctx && b->face == face && b->level == level) {
        b->screen = screen;
        pthread_mutex_unlock(&pb_lock);
        return kCGLNoError;
    }
    struct binding *other = pb->attached && pb->attached != ctx ? binding_of(pb->attached, 0) : NULL;
    if (other) keep(pb, other, GL_BACK);
    ++pb->refs;
    pthread_mutex_unlock(&pb_lock);
    s32_cgl_attach_pbuffer(ctx, side(pb->width, level), side(pb->height, level));
    pthread_mutex_lock(&pb_lock);
    b = calloc(1, sizeof(*b));
    *b = (struct binding){ctx, pb, face, level, screen, bindings};
    bindings = b;
    pb->attached = ctx;
    void **kept = &pb->kept[face_index(pb, face)][level];
    if (!*kept) {
        size_t count = (size_t)side(pb->width, level) * (size_t)side(pb->height, level);
        *kept = calloc(count, 4);
        if (pb->internal == GL_DEPTH_COMPONENT)
            for (size_t k = 0; k < count; ++k) ((float *)*kept)[k] = 1;
    }
    write_pixels(ctx, side(pb->width, level), side(pb->height, level), pb->internal == GL_DEPTH_COMPONENT, *kept);
    pthread_mutex_unlock(&pb_lock);
    return kCGLNoError;
}

static void upload(struct cgl_ctx *ctx, const struct s32_pbuffer *pb, GLenum target, GLint level, const void *pixels)
{
    GLsizei w = side(pb->width, level), h = side(pb->height, level);
#ifdef S32_MGL
    void *metal = s32_cgl_mgl_for_host(s32_cgl_host(ctx));
    if (metal) {
        s32_mgl_tex_image(metal, target, level, pb->internal, w, h, pixel_format(pb), pixel_type(pb), pixels);
        return;
    }
#endif
    CGLContextObj previous = CGLGetCurrentContext();
    CGLSetCurrentContext(s32_cgl_host(ctx));
    struct pixel_state p = plain_pixels(0);
    glTexImage2D(target, level, (GLint)pb->internal, w, h, 0, pixel_format(pb), pixel_type(pb), pixels);
    restore_pixels(0, &p);
    CGLSetCurrentContext(previous);
}

int s32_pbuffer_tex_image(struct cgl_ctx *ctx, struct s32_pbuffer *pb, GLenum source)
{
    if (source != GL_FRONT && source != GL_BACK && source != GL_FRONT_LEFT && source != GL_BACK_LEFT &&
        !(source >= GL_AUX0 && source <= GL_AUX3))
        return kCGLBadValue;
    pthread_mutex_lock(&pb_lock);
    struct cgl_ctx *src = pb->attached;
    struct binding *b = src ? binding_of(src, 0) : NULL;
    if (b && b->pb == pb) keep(pb, b, source);
    int cube = pb->target == GL_TEXTURE_CUBE_MAP;
    void *empty = calloc((size_t)pb->width * (size_t)pb->height, 4);
    for (int face = 0; face < (cube ? 6 : 1); ++face)
        for (int level = 0; level <= pb->max_level; ++level) {
            const void *pixels = pb->kept[face][level] ? pb->kept[face][level] : level ? NULL : empty;
            if (pixels) upload(ctx, pb, cube ? (GLenum)(GL_TEXTURE_CUBE_MAP_POSITIVE_X + face) : pb->target, level, pixels);
        }
    free(empty);
    pthread_mutex_unlock(&pb_lock);
    return kCGLNoError;
}

BRIDGE(b_CGLCreatePBuffer)
{
    uint32_t handle = 0;
    CGLError e = A(c, 5) ? s32_pbuffer_create((GLsizei)A(c, 0), (GLsizei)A(c, 1), A(c, 2), A(c, 3), (GLint)A(c, 4), &handle)
                         : kCGLBadAddress;
    if (A(c, 5)) gw32(A(c, 5), handle);
    R32(c, (uint32_t)e);
}

#define WITH_PBUFFER(name, index, error)                                    \
    struct s32_pbuffer *name = s32_pbuffer_from_handle(A(c, index));        \
    if (!name) {                                                            \
        R32(c, (uint32_t)(error));                                          \
        return;                                                             \
    }

BRIDGE(b_CGLDestroyPBuffer)
{
    WITH_PBUFFER(pb, 0, kCGLBadAddress);
    s32_pbuffer_release(pb);
    R32(c, kCGLNoError);
}

BRIDGE(b_CGLDescribePBuffer)
{
    WITH_PBUFFER(pb, 0, kCGLBadAddress);
    GLsizei w, h;
    GLenum target, internal;
    GLint level;
    s32_pbuffer_describe(pb, &w, &h, &target, &internal, &level);
    if (A(c, 1)) gw32(A(c, 1), (uint32_t)w);
    if (A(c, 2)) gw32(A(c, 2), (uint32_t)h);
    if (A(c, 3)) gw32(A(c, 3), target);
    if (A(c, 4)) gw32(A(c, 4), internal);
    if (A(c, 5)) gw32(A(c, 5), (uint32_t)level);
    R32(c, kCGLNoError);
}

BRIDGE(b_CGLRetainPBuffer)
{
    struct s32_pbuffer *pb = s32_pbuffer_from_handle(A(c, 0));
    if (pb) s32_pbuffer_retain(pb);
    R32(c, pb ? A(c, 0) : 0);
}

BRIDGE(b_CGLReleasePBuffer)
{
    struct s32_pbuffer *pb = s32_pbuffer_from_handle(A(c, 0));
    if (pb) s32_pbuffer_release(pb);
}

BRIDGE(b_CGLGetPBufferRetainCount)
{
    struct s32_pbuffer *pb = s32_pbuffer_from_handle(A(c, 0));
    R32(c, pb ? (uint32_t)s32_pbuffer_refs(pb) : 0);
}

BRIDGE(b_CGLSetPBuffer)
{
    struct cgl_ctx *ctx = s32_cgl_from_guest(A(c, 0));
    if (!ctx) {
        R32(c, kCGLBadContext);
        return;
    }
    WITH_PBUFFER(pb, 1, kCGLBadAddress);
    R32(c, (uint32_t)s32_pbuffer_attach(ctx, pb, A(c, 2), (GLint)A(c, 3), (GLint)A(c, 4)));
}

BRIDGE(b_CGLGetPBuffer)
{
    struct cgl_ctx *ctx = s32_cgl_from_guest(A(c, 0));
    if (!ctx) {
        R32(c, kCGLBadContext);
        return;
    }
    uint32_t pb;
    GLenum face;
    GLint level, screen;
    s32_pbuffer_get(ctx, &pb, &face, &level, &screen);
    if (A(c, 1)) gw32(A(c, 1), pb);
    if (A(c, 2)) gw32(A(c, 2), face);
    if (A(c, 3)) gw32(A(c, 3), (uint32_t)level);
    if (A(c, 4)) gw32(A(c, 4), (uint32_t)screen);
    R32(c, kCGLNoError);
}

BRIDGE(b_CGLTexImagePBuffer)
{
    struct cgl_ctx *ctx = s32_cgl_from_guest(A(c, 0));
    if (!ctx) {
        R32(c, kCGLBadContext);
        return;
    }
    WITH_PBUFFER(pb, 1, kCGLBadAddress);
    R32(c, (uint32_t)s32_pbuffer_tex_image(ctx, pb, A(c, 2)));
}

static void *gl_symbol(const char *name)
{
    return dlsym(RTLD_DEFAULT, name);
}

#define GL_FN(type, name, args)                                \
    static type(*name##_fn) args;                              \
    static int name##_ready(void)                              \
    {                                                          \
        if (!name##_fn) name##_fn = gl_symbol(#name);          \
        return name##_fn != NULL;                              \
    }

GL_FN(void, glGetActiveUniformBlockName, (GLuint, GLuint, GLsizei, GLsizei *, GLchar *))
GL_FN(void, glGetActiveUniformBlockiv, (GLuint, GLuint, GLenum, GLint *))
GL_FN(void, glGetActiveUniformName, (GLuint, GLuint, GLsizei, GLsizei *, GLchar *))
GL_FN(void, glGetActiveUniformsiv, (GLuint, GLsizei, const GLuint *, GLenum, GLint *))
GL_FN(GLuint, glGetUniformBlockIndex, (GLuint, const GLchar *))
GL_FN(void, glGetUniformIndices, (GLuint, GLsizei, const GLchar *const *, GLuint *))
GL_FN(void, glUniformBlockBinding, (GLuint, GLuint, GLuint))
GL_FN(void, glLockArraysEXT, (GLint, GLsizei))
GL_FN(void, glUnlockArraysEXT, (void))
GL_FN(void, glPNTrianglesiATI, (GLenum, GLint))
GL_FN(void, glPNTrianglesfATI, (GLenum, GLfloat))
GL_FN(void, glPNTrianglesiATIX, (GLenum, GLint))
GL_FN(void, glPNTrianglesfATIX, (GLenum, GLfloat))
GL_FN(void, glSamplePass, (GLenum))
GL_FN(void, glSamplePassARB, (GLenum))

static void missing(const char *name)
{
    static int warned;
    if (!warned++) s32_warn("opengl: the host has no %s; the call does nothing", name);
}

#define CALL(name, ...)                         \
    do {                                        \
        if (name##_ready()) name##_fn(__VA_ARGS__); \
        else missing(#name);                    \
    } while (0)

BRIDGE(b_glGetActiveUniformBlockName) { CALL(glGetActiveUniformBlockName, A(c, 0), A(c, 1), (GLsizei)A(c, 2), AP(c, 3), AP(c, 4)); }
BRIDGE(b_glGetActiveUniformBlockiv) { CALL(glGetActiveUniformBlockiv, A(c, 0), A(c, 1), A(c, 2), AP(c, 3)); }
BRIDGE(b_glGetActiveUniformName) { CALL(glGetActiveUniformName, A(c, 0), A(c, 1), (GLsizei)A(c, 2), AP(c, 3), AP(c, 4)); }
BRIDGE(b_glGetActiveUniformsiv) { CALL(glGetActiveUniformsiv, A(c, 0), (GLsizei)A(c, 1), AP(c, 2), A(c, 3), AP(c, 4)); }
BRIDGE(b_glUniformBlockBinding) { CALL(glUniformBlockBinding, A(c, 0), A(c, 1), A(c, 2)); }
BRIDGE(b_glLockArraysEXT) { CALL(glLockArraysEXT, (GLint)A(c, 0), (GLsizei)A(c, 1)); }
BRIDGE(b_glUnlockArraysEXT) { CALL(glUnlockArraysEXT); }
BRIDGE(b_glPNTrianglesiATI) { CALL(glPNTrianglesiATI, A(c, 0), (GLint)A(c, 1)); }
BRIDGE(b_glPNTrianglesfATI) { CALL(glPNTrianglesfATI, A(c, 0), AF(c, 1)); }
BRIDGE(b_glPNTrianglesiATIX) { CALL(glPNTrianglesiATIX, A(c, 0), (GLint)A(c, 1)); }
BRIDGE(b_glPNTrianglesfATIX) { CALL(glPNTrianglesfATIX, A(c, 0), AF(c, 1)); }
BRIDGE(b_glSamplePass) { CALL(glSamplePass, A(c, 0)); }
BRIDGE(b_glSamplePassARB) { CALL(glSamplePassARB, A(c, 0)); }

BRIDGE(b_glGetUniformBlockIndex)
{
    R32(c, glGetUniformBlockIndex_ready() ? glGetUniformBlockIndex_fn(A(c, 0), AS(c, 1)) : S32_GL_INVALID_INDEX);
}

BRIDGE(b_glGetUniformIndices)
{
    GLsizei n = (GLsizei)A(c, 1);
    if (n <= 0 || !A(c, 2) || !A(c, 3)) {
        CALL(glGetUniformIndices, A(c, 0), n, NULL, AP(c, 3));
        return;
    }
    const GLchar **names = calloc((size_t)n, sizeof(*names));
    for (GLsizei k = 0; k < n; ++k) names[k] = gp(gr32(A(c, 2) + 4 * (uint32_t)k));
    CALL(glGetUniformIndices, A(c, 0), n, names, AP(c, 3));
    free(names);
}

enum {
    CB_ENUM,
    CB_ENUM_DATA,
    CB_BOOL,
    CB_BOOL_DATA,
    CB_POINTER,
    CB_POINTER_DATA,
    CB_VOID,
    CB_DATA,
    CB_COMBINE,
    CB_COMBINE_DATA,
    CB_FLOATS,
    CB_FLOATS_DATA,
    CB_NORMAL,
    CB_NORMAL_DATA,
};

struct glu_closure {
    uint32_t function;
    int kind;
    ffi_closure *closure;
    void *code;
    ffi_cif cif;
    ffi_type *types[5];
    struct glu_closure *next;
};

static struct glu_closure *glu_closures;
static pthread_mutex_t glu_lock = PTHREAD_MUTEX_INITIALIZER;

static uint32_t guest_data(void *p)
{
    return p && h_in_guest(p) ? h2g(p) : 0;
}

static uint32_t float_copy(const GLfloat *v, int n)
{
    uint32_t g = gcalloc(4, 4);
    if (v) memcpy(g2h(g), v, 4 * (size_t)n);
    return g;
}

static void glu_handler(ffi_cif *cif, void *ret, void **args, void *user)
{
    struct glu_closure *k = user;
    uint32_t a[5] = {0};
    unsigned n = 0;
    uint32_t scratch = 0;
    switch (k->kind) {
    case CB_ENUM: a[n++] = *(GLenum *)args[0]; break;
    case CB_ENUM_DATA: a[n++] = *(GLenum *)args[0]; a[n++] = guest_data(*(void **)args[1]); break;
    case CB_BOOL: a[n++] = *(GLboolean *)args[0]; break;
    case CB_BOOL_DATA: a[n++] = *(GLboolean *)args[0]; a[n++] = guest_data(*(void **)args[1]); break;
    case CB_POINTER: a[n++] = guest_data(*(void **)args[0]); break;
    case CB_POINTER_DATA: a[n++] = guest_data(*(void **)args[0]); a[n++] = guest_data(*(void **)args[1]); break;
    case CB_VOID: break;
    case CB_DATA: a[n++] = guest_data(*(void **)args[0]); break;
    case CB_FLOATS:
    case CB_FLOATS_DATA:
    case CB_NORMAL:
    case CB_NORMAL_DATA:
        scratch = float_copy(*(GLfloat **)args[0], k->kind == CB_NORMAL || k->kind == CB_NORMAL_DATA ? 3 : 4);
        a[n++] = scratch;
        if (k->kind == CB_FLOATS_DATA || k->kind == CB_NORMAL_DATA) a[n++] = guest_data(*(void **)args[1]);
        break;
    case CB_COMBINE:
    case CB_COMBINE_DATA: {
        GLdouble *coords = *(GLdouble **)args[0];
        void **vertices = *(void ***)args[1];
        GLfloat *weights = *(GLfloat **)args[2];
        void **out = *(void ***)args[3];
        scratch = gcalloc(1, 24 + 16 + 16 + 4);
        memcpy(g2h(scratch), coords, 24);
        for (int i = 0; i < 4; ++i) gw32(scratch + 24 + 4 * (uint32_t)i, vertices ? guest_data(vertices[i]) : 0);
        if (weights) memcpy(g2h(scratch + 40), weights, 16);
        a[n++] = scratch;
        a[n++] = scratch + 24;
        a[n++] = scratch + 40;
        a[n++] = scratch + 56;
        if (k->kind == CB_COMBINE_DATA) a[n++] = guest_data(*(void **)args[4]);
        cpu_call(k->function, a, n);
        if (out) *out = gp(gr32(scratch + 56));
        gfree(scratch);
        return;
    }
    }
    cpu_call(k->function, a, n);
    if (scratch) gfree(scratch);
}

static void *glu_trampoline(uint32_t function, int kind)
{
    if (!function) return NULL;
    pthread_mutex_lock(&glu_lock);
    struct glu_closure *k = glu_closures;
    while (k && !(k->function == function && k->kind == kind)) k = k->next;
    if (k) {
        pthread_mutex_unlock(&glu_lock);
        return k->code;
    }
    k = calloc(1, sizeof(*k));
    k->function = function;
    k->kind = kind;
    unsigned n = 0;
    switch (kind) {
    case CB_ENUM: k->types[n++] = &ffi_type_uint32; break;
    case CB_ENUM_DATA: k->types[n++] = &ffi_type_uint32; k->types[n++] = &ffi_type_pointer; break;
    case CB_BOOL: k->types[n++] = &ffi_type_uint8; break;
    case CB_BOOL_DATA: k->types[n++] = &ffi_type_uint8; k->types[n++] = &ffi_type_pointer; break;
    case CB_POINTER: case CB_DATA: case CB_FLOATS: case CB_NORMAL: k->types[n++] = &ffi_type_pointer; break;
    case CB_POINTER_DATA: case CB_FLOATS_DATA: case CB_NORMAL_DATA:
        k->types[n++] = &ffi_type_pointer;
        k->types[n++] = &ffi_type_pointer;
        break;
    case CB_VOID: break;
    case CB_COMBINE: case CB_COMBINE_DATA:
        for (int i = 0; i < 4; ++i) k->types[n++] = &ffi_type_pointer;
        if (kind == CB_COMBINE_DATA) k->types[n++] = &ffi_type_pointer;
        break;
    }
    k->closure = ffi_closure_alloc(sizeof(ffi_closure), &k->code);
    if (!k->closure || ffi_prep_cif(&k->cif, FFI_DEFAULT_ABI, n, &ffi_type_void, k->types) != FFI_OK ||
        ffi_prep_closure_loc(k->closure, &k->cif, glu_handler, k, k->code) != FFI_OK)
        s32_fatal("could not make a GLU callback trampoline");
    k->next = glu_closures;
    glu_closures = k;
    pthread_mutex_unlock(&glu_lock);
    return k->code;
}

static int tess_kind(GLenum which)
{
    switch (which) {
    case GLU_TESS_BEGIN: return CB_ENUM;
    case GLU_TESS_BEGIN_DATA: return CB_ENUM_DATA;
    case GLU_TESS_EDGE_FLAG: return CB_BOOL;
    case GLU_TESS_EDGE_FLAG_DATA: return CB_BOOL_DATA;
    case GLU_TESS_VERTEX: return CB_POINTER;
    case GLU_TESS_VERTEX_DATA: return CB_POINTER_DATA;
    case GLU_TESS_END: return CB_VOID;
    case GLU_TESS_END_DATA: return CB_DATA;
    case GLU_TESS_ERROR: return CB_ENUM;
    case GLU_TESS_ERROR_DATA: return CB_ENUM_DATA;
    case GLU_TESS_COMBINE: return CB_COMBINE;
    case GLU_TESS_COMBINE_DATA: return CB_COMBINE_DATA;
    }
    return -1;
}

static int nurbs_kind(GLenum which)
{
    switch (which) {
    case GLU_NURBS_ERROR: return CB_ENUM;
    case GLU_NURBS_BEGIN: return CB_ENUM;
    case GLU_NURBS_BEGIN_DATA: return CB_ENUM_DATA;
    case GLU_NURBS_VERTEX: case GLU_NURBS_COLOR: case GLU_NURBS_TEXTURE_COORD: return CB_FLOATS;
    case GLU_NURBS_VERTEX_DATA: case GLU_NURBS_COLOR_DATA: case GLU_NURBS_TEXTURE_COORD_DATA: return CB_FLOATS_DATA;
    case GLU_NURBS_NORMAL: return CB_NORMAL;
    case GLU_NURBS_NORMAL_DATA: return CB_NORMAL_DATA;
    case GLU_NURBS_END: return CB_VOID;
    case GLU_NURBS_END_DATA: return CB_DATA;
    }
    return -1;
}

typedef void (*glu_fn)(void);

BRIDGE(b_gluTessCallback)
{
    GLUtesselator *tess = handle_host(A(c, 0));
    int kind = tess_kind(A(c, 1));
    if (!tess || kind < 0) return;
    gluTessCallback(tess, A(c, 1), (glu_fn)glu_trampoline(A(c, 2), kind));
}

BRIDGE(b_gluQuadricCallback)
{
    GLUquadric *quad = handle_host(A(c, 0));
    if (!quad || A(c, 1) != GLU_ERROR) return;
    gluQuadricCallback(quad, A(c, 1), (glu_fn)glu_trampoline(A(c, 2), CB_ENUM));
}

BRIDGE(b_gluNurbsCallback)
{
    GLUnurbs *nurb = handle_host(A(c, 0));
    int kind = nurbs_kind(A(c, 1));
    if (!nurb || kind < 0) return;
    gluNurbsCallback(nurb, A(c, 1), (glu_fn)glu_trampoline(A(c, 2), kind));
}

static CGLContextObj host_context(uint32_t guest)
{
    struct cgl_ctx *ctx = s32_cgl_from_guest(guest);
    return ctx ? s32_cgl_host(ctx) : NULL;
}

static CGLPixelFormatObj host_format(uint32_t guest)
{
    struct cgl_pf *pf = s32_cgl_pf_from_handle(guest);
    return pf ? s32_cgl_pf_host(pf) : NULL;
}

BRIDGE(b_CVDisplayLinkCreateWithCGDisplays)
{
    CGDirectDisplayID displays[32];
    uint32_t n = A(c, 1);
    for (uint32_t k = 0; A(c, 0) && k < n && k < 32; ++k) displays[k] = s32_host_display(gr32(A(c, 0) + 4 * k));
    CVDisplayLinkRef link = NULL;
    CVReturn r = A(c, 0) && A(c, 2) && n <= 32 ? CVDisplayLinkCreateWithCGDisplays(displays, n, &link) : kCVReturnInvalidArgument;
    if (!r) gw32(A(c, 2), cf_give(link));
    R32(c, (uint32_t)r);
}

BRIDGE(b_CVDisplayLinkSetCurrentCGDisplayFromOpenGLContext)
{
    CVDisplayLinkRef link = (CVDisplayLinkRef)s32_cf_from_guest(A(c, 0));
    CGLContextObj ctx = host_context(A(c, 1));
    CGLPixelFormatObj pf = host_format(A(c, 2));
    if (!link || !ctx || !pf) {
        R32(c, (uint32_t)kCVReturnInvalidArgument);
        return;
    }
    R32(c, (uint32_t)CVDisplayLinkSetCurrentCGDisplayFromOpenGLContext(link, ctx, pf));
}

BRIDGE(b_CVOpenGLBufferAttach)
{
    CVOpenGLBufferRef buffer = (CVOpenGLBufferRef)s32_cf_from_guest(A(c, 0));
    CGLContextObj ctx = host_context(A(c, 1));
    if (!buffer || !ctx) {
        R32(c, (uint32_t)kCVReturnInvalidArgument);
        return;
    }
    R32(c, (uint32_t)CVOpenGLBufferAttach(buffer, ctx, A(c, 2), (GLint)A(c, 3), (GLint)A(c, 4)));
}

/* The texture caches of the program with the context each belongs to. */
static struct cache_context {
    CVOpenGLTextureCacheRef cache;
    CGLContextObj ctx;
    CFTypeRef names;
    struct cache_context *next;
} *caches;
static pthread_mutex_t caches_lock = PTHREAD_MUTEX_INITIALIZER;

CVReturn s32_cv_cache_create(CFAllocatorRef allocator, CFDictionaryRef attributes, CGLContextObj ctx, CGLPixelFormatObj format,
                             CFDictionaryRef texture_attributes, CVOpenGLTextureCacheRef *out)
{
    CVReturn r = CVOpenGLTextureCacheCreate(allocator, attributes, ctx, format, texture_attributes, out);
    if (r || !*out) return r;
    pthread_mutex_lock(&caches_lock);
    struct cache_context *k = caches;
    while (k && k->cache != *out) k = k->next;
    if (!k) {
        k = calloc(1, sizeof(*k));
        k->cache = *out;
        k->next = caches;
        caches = k;
    }
    k->ctx = ctx;
    CFTypeRef stale = k->names;
    k->names = NULL;
    pthread_mutex_unlock(&caches_lock);
    if (stale) CFRelease(stale);
    return r;
}

CVReturn s32_cv_texture_create(CFAllocatorRef allocator, CVOpenGLTextureCacheRef cache, CVImageBufferRef image,
                               CFDictionaryRef attributes, CVOpenGLTextureRef *out)
{
    CVReturn r = CVOpenGLTextureCacheCreateTextureFromImage(allocator, cache, image, attributes, out);
    s32_gl_forget_textures();
    /* CoreVideo crashes when a cache ends while another thread releases a texture from it */
    if (!r && *out) CVBufferSetAttachment(*out, CFSTR("S32TextureCache"), cache, kCVAttachmentMode_ShouldNotPropagate);
#ifdef S32_MGL
    if (r || !*out || CFGetTypeID(image) != CVPixelBufferGetTypeID()) return r;
    pthread_mutex_lock(&caches_lock);
    struct cache_context *k = caches;
    while (k && k->cache != cache) k = k->next;
    if (k && !k->names) k->names = s32_cv_names_create();
    CGLContextObj ctx = k ? k->ctx : NULL;
    CFTypeRef names = k ? CFRetain(k->names) : NULL;
    pthread_mutex_unlock(&caches_lock);
    if (ctx) s32_cv_texture_attach(names, ctx, (CVPixelBufferRef)image, *out);
    if (names) CFRelease(names);
#endif
    return r;
}

BRIDGE(b_CVOpenGLTextureCacheCreateTextureFromImage)
{
    CVOpenGLTextureCacheRef cache = (CVOpenGLTextureCacheRef)s32_cf_from_guest(A(c, 1));
    CVImageBufferRef image = (CVImageBufferRef)s32_cf_from_guest(A(c, 2));
    CVOpenGLTextureRef texture = NULL;
    CVReturn r = cache && image && A(c, 4) ? s32_cv_texture_create(cf_allocator_in(A(c, 0)), cache, image, s32_cf_from_guest(A(c, 3)), &texture)
                                           : kCVReturnInvalidArgument;
    if (A(c, 4)) gw32(A(c, 4), texture ? s32_cf_to_guest(texture) : 0);
    R32(c, (uint32_t)r);
}

BRIDGE(b_CVOpenGLTextureGetName)
{
    CVOpenGLTextureRef texture = (CVOpenGLTextureRef)s32_cf_from_guest(A(c, 0));
    GLuint name = 0;
#ifdef S32_MGL
    name = s32_cv_texture_name(texture);
#endif
    R32(c, name ? name : texture ? CVOpenGLTextureGetName(texture) : 0);
}

BRIDGE(b_CVOpenGLTextureCacheCreate)
{
    CGLContextObj ctx = host_context(A(c, 2));
    CGLPixelFormatObj pf = host_format(A(c, 3));
    CVOpenGLTextureCacheRef cache = NULL;
    CVReturn r = ctx && pf ? s32_cv_cache_create(cf_allocator_in(A(c, 0)), s32_cf_from_guest(A(c, 1)), ctx, pf,
                                                        s32_cf_from_guest(A(c, 4)), &cache)
                           : kCVReturnInvalidArgument;
    if (A(c, 5)) gw32(A(c, 5), cache ? s32_cf_to_guest(cache) : 0);
    R32(c, (uint32_t)r);
}

static const struct bridge_def defs[] = {
    BFN("_CGLCreatePBuffer", b_CGLCreatePBuffer),
    BFN("_CGLDestroyPBuffer", b_CGLDestroyPBuffer),
    BFN("_CGLDescribePBuffer", b_CGLDescribePBuffer),
    BFN("_CGLRetainPBuffer", b_CGLRetainPBuffer),
    BFN("_CGLReleasePBuffer", b_CGLReleasePBuffer),
    BFN("_CGLGetPBufferRetainCount", b_CGLGetPBufferRetainCount),
    BFN("_CGLSetPBuffer", b_CGLSetPBuffer),
    BFN("_CGLGetPBuffer", b_CGLGetPBuffer),
    BFN("_CGLTexImagePBuffer", b_CGLTexImagePBuffer),
    BFN("_glGetActiveUniformBlockName", b_glGetActiveUniformBlockName),
    BFN("_glGetActiveUniformBlockiv", b_glGetActiveUniformBlockiv),
    BFN("_glGetActiveUniformName", b_glGetActiveUniformName),
    BFN("_glGetActiveUniformsiv", b_glGetActiveUniformsiv),
    BFN("_glGetUniformBlockIndex", b_glGetUniformBlockIndex),
    BFN("_glGetUniformIndices", b_glGetUniformIndices),
    BFN("_glUniformBlockBinding", b_glUniformBlockBinding),
    BFN("_glLockArraysEXT", b_glLockArraysEXT),
    BFN("_glUnlockArraysEXT", b_glUnlockArraysEXT),
    BFN("_glPNTrianglesiATI", b_glPNTrianglesiATI),
    BFN("_glPNTrianglesfATI", b_glPNTrianglesfATI),
    BFN("_glPNTrianglesiATIX", b_glPNTrianglesiATIX),
    BFN("_glPNTrianglesfATIX", b_glPNTrianglesfATIX),
    BFN("_glSamplePass", b_glSamplePass),
    BFN("_glSamplePassARB", b_glSamplePassARB),
    BFN("_gluTessCallback", b_gluTessCallback),
    BFN("_gluQuadricCallback", b_gluQuadricCallback),
    BFN("_gluNurbsCallback", b_gluNurbsCallback),
    BFN("_CVDisplayLinkCreateWithCGDisplays", b_CVDisplayLinkCreateWithCGDisplays),
    BFN("_CVDisplayLinkSetCurrentCGDisplayFromOpenGLContext", b_CVDisplayLinkSetCurrentCGDisplayFromOpenGLContext),
    BFN("_CVOpenGLBufferAttach", b_CVOpenGLBufferAttach),
    BFN("_CVOpenGLTextureCacheCreate", b_CVOpenGLTextureCacheCreate),
    BFN("_CVOpenGLTextureCacheCreateTextureFromImage", b_CVOpenGLTextureCacheCreateTextureFromImage),
    BFN("_CVOpenGLTextureGetName", b_CVOpenGLTextureGetName),
};

void gl_more_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
