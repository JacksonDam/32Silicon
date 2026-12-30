#define GL_DO_NOT_WARN_IF_MULTI_GL_VERSION_HEADERS_INCLUDED
#include "../bridge/bridge.h"
#include "fixed.h"

#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <stdlib.h>
#include <string.h>

#include "api.h"

static inline float snorm8(GLbyte v) { return v < -127 ? -1 : v / 127.0f; }
static inline float snorm16(GLshort v) { return v < -32767 ? -1 : v / 32767.0f; }
static inline float snorm32(GLint v) { return v < -2147483647 ? -1 : (float)(v / 2147483647.0); }
static inline float unorm8(GLubyte v) { return v / 255.0f; }
static inline float unorm16(GLushort v) { return v / 65535.0f; }
static inline float unorm32(GLuint v) { return (float)(v / 4294967295.0); }

static void attr(struct mgl_ctx *ctx, int loc, float x, float y, float z, float w)
{
    if (ctx->listing) {
        float a[5] = {(float)loc, x, y, z, w};
        if (mgl_list_record(ctx, MGL_OP_ATTRIB, a, 5)) return;
    }
    float *a = ctx->current_attrib[loc];
    a[0] = x;
    a[1] = y;
    a[2] = z;
    a[3] = w;
    ctx->dirty |= MGL_DIRTY_CURRENT;
}

static void grow_vertices(struct mgl_imm *im, size_t floats)
{
    if (im->cap_verts >= floats) return;
    size_t cap = im->cap_verts ? im->cap_verts : 4096;
    while (cap < floats) cap *= 2;
    im->verts = realloc(im->verts, cap * sizeof(float));
    im->cap_verts = cap;
}

static void grow_indices(struct mgl_imm *im, size_t count)
{
    if (im->cap_idx >= count) return;
    size_t cap = im->cap_idx ? im->cap_idx : 4096;
    while (cap < count) cap *= 2;
    im->idx = realloc(im->idx, cap * sizeof(uint32_t));
    im->cap_idx = cap;
}

static void vertex(struct mgl_ctx *ctx, float x, float y, float z, float w)
{
    struct mgl_ffp *f = ctx->ffp;
    if (ctx->listing) {
        float a[4] = {x, y, z, w};
        if (mgl_list_record(ctx, MGL_OP_VERTEX, a, 4)) return;
    }
    struct mgl_imm *im = &f->imm;
    if (!im->active) return;
    size_t stride = (size_t)im->stride;
    grow_vertices(im, (im->nverts + 1) * stride);
    float *v = im->verts + im->nverts * stride;
    v[0] = x;
    v[1] = y;
    v[2] = z;
    v[3] = w;
    for (int k = 1; k < im->nlocs; ++k) memcpy(v + 4 * k, ctx->current_attrib[im->locs[k]], 16);
    ++im->nverts;
}

/* Between glBegin and glEnd a thread's context stays the same, so its calls can come here directly. An owner is never
   freed, and only its own thread writes itself into it. */
struct mgl_imm_owner {
    uintptr_t thread;
    struct mgl_ctx *ctx;
};

static struct mgl_imm_owner nobody, *owner = &nobody;

static inline uintptr_t this_thread(void) { return __builtin_arm_rsr64("TPIDRRO_EL0") & ~(uintptr_t)7; }

static inline struct mgl_ctx *begun(void)
{
    struct mgl_imm_owner *o = __atomic_load_n(&owner, __ATOMIC_ACQUIRE);
    return __atomic_load_n(&o->thread, __ATOMIC_RELAXED) == this_thread() ? o->ctx : NULL;
}

static void begin_direct(struct mgl_ctx *ctx)
{
    struct mgl_imm *im = &ctx->ffp->imm;
    if (!im->owner) {
        im->owner = calloc(1, sizeof(*im->owner));
        im->owner->ctx = ctx;
    }
    __atomic_store_n(&im->owner->thread, this_thread(), __ATOMIC_RELAXED);
    __atomic_store_n(&owner, im->owner, __ATOMIC_RELEASE);
}

void mgl_imm_end_direct(struct mgl_imm *im)
{
    if (im->owner) __atomic_store_n(&im->owner->thread, 0, __ATOMIC_RELAXED);
}

/* the thread has another context now */
void mgl_imm_left(void)
{
    struct mgl_imm_owner *o = __atomic_load_n(&owner, __ATOMIC_ACQUIRE);
    if (__atomic_load_n(&o->thread, __ATOMIC_RELAXED) == this_thread()) __atomic_store_n(&o->thread, 0, __ATOMIC_RELAXED);
}

void mgl_imm_vertex(struct mgl_ctx *ctx, float x, float y, float z, float w)
{
    if (ctx->ffp) vertex(ctx, x, y, z, w);
}

#define ATTR(loc, x, y, z, w)                                                                                          \
    do {                                                                                                               \
        struct mgl_ctx *ctx = mgl_current;                                                                             \
        if (ctx) attr(ctx, loc, x, y, z, w);                                                                           \
    } while (0)
#define VERTEX(x, y, z, w)                                                                                             \
    do {                                                                                                               \
        struct mgl_ctx *ctx = mgl_current;                                                                             \
        if (ctx && ctx->ffp) vertex(ctx, x, y, z, w);                                                                  \
    } while (0)
#define UNIT(u) (MGL_ATTRIB_TEXCOORD0 + (((u) - GL_TEXTURE0) & 7))

void mgl_glColor3b(GLbyte x, GLbyte y, GLbyte z) { ATTR(MGL_ATTRIB_COLOR, snorm8(x), snorm8(y), snorm8(z), 1.0f); }
void mgl_glColor3bv(const GLbyte *v) { ATTR(MGL_ATTRIB_COLOR, snorm8(v[0]), snorm8(v[1]), snorm8(v[2]), 1.0f); }
void mgl_glColor3s(GLshort x, GLshort y, GLshort z) { ATTR(MGL_ATTRIB_COLOR, snorm16(x), snorm16(y), snorm16(z), 1.0f); }
void mgl_glColor3sv(const GLshort *v) { ATTR(MGL_ATTRIB_COLOR, snorm16(v[0]), snorm16(v[1]), snorm16(v[2]), 1.0f); }
void mgl_glColor3i(GLint x, GLint y, GLint z) { ATTR(MGL_ATTRIB_COLOR, snorm32(x), snorm32(y), snorm32(z), 1.0f); }
void mgl_glColor3iv(const GLint *v) { ATTR(MGL_ATTRIB_COLOR, snorm32(v[0]), snorm32(v[1]), snorm32(v[2]), 1.0f); }
void mgl_glColor3f(GLfloat x, GLfloat y, GLfloat z) { ATTR(MGL_ATTRIB_COLOR, (float)x, (float)y, (float)z, 1.0f); }
void mgl_glColor3fv(const GLfloat *v) { ATTR(MGL_ATTRIB_COLOR, (float)v[0], (float)v[1], (float)v[2], 1.0f); }
void mgl_glColor3d(GLdouble x, GLdouble y, GLdouble z) { ATTR(MGL_ATTRIB_COLOR, (float)x, (float)y, (float)z, 1.0f); }
void mgl_glColor3dv(const GLdouble *v) { ATTR(MGL_ATTRIB_COLOR, (float)v[0], (float)v[1], (float)v[2], 1.0f); }
void mgl_glColor3ub(GLubyte x, GLubyte y, GLubyte z) { ATTR(MGL_ATTRIB_COLOR, unorm8(x), unorm8(y), unorm8(z), 1.0f); }
void mgl_glColor3ubv(const GLubyte *v) { ATTR(MGL_ATTRIB_COLOR, unorm8(v[0]), unorm8(v[1]), unorm8(v[2]), 1.0f); }
void mgl_glColor3us(GLushort x, GLushort y, GLushort z) { ATTR(MGL_ATTRIB_COLOR, unorm16(x), unorm16(y), unorm16(z), 1.0f); }
void mgl_glColor3usv(const GLushort *v) { ATTR(MGL_ATTRIB_COLOR, unorm16(v[0]), unorm16(v[1]), unorm16(v[2]), 1.0f); }
void mgl_glColor3ui(GLuint x, GLuint y, GLuint z) { ATTR(MGL_ATTRIB_COLOR, unorm32(x), unorm32(y), unorm32(z), 1.0f); }
void mgl_glColor3uiv(const GLuint *v) { ATTR(MGL_ATTRIB_COLOR, unorm32(v[0]), unorm32(v[1]), unorm32(v[2]), 1.0f); }
void mgl_glColor4b(GLbyte x, GLbyte y, GLbyte z, GLbyte w) { ATTR(MGL_ATTRIB_COLOR, snorm8(x), snorm8(y), snorm8(z), snorm8(w)); }
void mgl_glColor4bv(const GLbyte *v) { ATTR(MGL_ATTRIB_COLOR, snorm8(v[0]), snorm8(v[1]), snorm8(v[2]), snorm8(v[3])); }
void mgl_glColor4s(GLshort x, GLshort y, GLshort z, GLshort w) { ATTR(MGL_ATTRIB_COLOR, snorm16(x), snorm16(y), snorm16(z), snorm16(w)); }
void mgl_glColor4sv(const GLshort *v) { ATTR(MGL_ATTRIB_COLOR, snorm16(v[0]), snorm16(v[1]), snorm16(v[2]), snorm16(v[3])); }
void mgl_glColor4i(GLint x, GLint y, GLint z, GLint w) { ATTR(MGL_ATTRIB_COLOR, snorm32(x), snorm32(y), snorm32(z), snorm32(w)); }
void mgl_glColor4iv(const GLint *v) { ATTR(MGL_ATTRIB_COLOR, snorm32(v[0]), snorm32(v[1]), snorm32(v[2]), snorm32(v[3])); }
void mgl_glColor4f(GLfloat x, GLfloat y, GLfloat z, GLfloat w) { ATTR(MGL_ATTRIB_COLOR, (float)x, (float)y, (float)z, (float)w); }
void mgl_glColor4fv(const GLfloat *v) { ATTR(MGL_ATTRIB_COLOR, (float)v[0], (float)v[1], (float)v[2], (float)v[3]); }
void mgl_glColor4d(GLdouble x, GLdouble y, GLdouble z, GLdouble w) { ATTR(MGL_ATTRIB_COLOR, (float)x, (float)y, (float)z, (float)w); }
void mgl_glColor4dv(const GLdouble *v) { ATTR(MGL_ATTRIB_COLOR, (float)v[0], (float)v[1], (float)v[2], (float)v[3]); }
void mgl_glColor4ub(GLubyte x, GLubyte y, GLubyte z, GLubyte w) { ATTR(MGL_ATTRIB_COLOR, unorm8(x), unorm8(y), unorm8(z), unorm8(w)); }
void mgl_glColor4ubv(const GLubyte *v) { ATTR(MGL_ATTRIB_COLOR, unorm8(v[0]), unorm8(v[1]), unorm8(v[2]), unorm8(v[3])); }
void mgl_glColor4us(GLushort x, GLushort y, GLushort z, GLushort w) { ATTR(MGL_ATTRIB_COLOR, unorm16(x), unorm16(y), unorm16(z), unorm16(w)); }
void mgl_glColor4usv(const GLushort *v) { ATTR(MGL_ATTRIB_COLOR, unorm16(v[0]), unorm16(v[1]), unorm16(v[2]), unorm16(v[3])); }
void mgl_glColor4ui(GLuint x, GLuint y, GLuint z, GLuint w) { ATTR(MGL_ATTRIB_COLOR, unorm32(x), unorm32(y), unorm32(z), unorm32(w)); }
void mgl_glColor4uiv(const GLuint *v) { ATTR(MGL_ATTRIB_COLOR, unorm32(v[0]), unorm32(v[1]), unorm32(v[2]), unorm32(v[3])); }
void mgl_glSecondaryColor3b(GLbyte x, GLbyte y, GLbyte z) { ATTR(MGL_ATTRIB_SECONDARY_COLOR, snorm8(x), snorm8(y), snorm8(z), 1.0f); }
void mgl_glSecondaryColor3bv(const GLbyte *v) { ATTR(MGL_ATTRIB_SECONDARY_COLOR, snorm8(v[0]), snorm8(v[1]), snorm8(v[2]), 1.0f); }
void mgl_glSecondaryColor3s(GLshort x, GLshort y, GLshort z) { ATTR(MGL_ATTRIB_SECONDARY_COLOR, snorm16(x), snorm16(y), snorm16(z), 1.0f); }
void mgl_glSecondaryColor3sv(const GLshort *v) { ATTR(MGL_ATTRIB_SECONDARY_COLOR, snorm16(v[0]), snorm16(v[1]), snorm16(v[2]), 1.0f); }
void mgl_glSecondaryColor3i(GLint x, GLint y, GLint z) { ATTR(MGL_ATTRIB_SECONDARY_COLOR, snorm32(x), snorm32(y), snorm32(z), 1.0f); }
void mgl_glSecondaryColor3iv(const GLint *v) { ATTR(MGL_ATTRIB_SECONDARY_COLOR, snorm32(v[0]), snorm32(v[1]), snorm32(v[2]), 1.0f); }
void mgl_glSecondaryColor3f(GLfloat x, GLfloat y, GLfloat z) { ATTR(MGL_ATTRIB_SECONDARY_COLOR, (float)x, (float)y, (float)z, 1.0f); }
void mgl_glSecondaryColor3fv(const GLfloat *v) { ATTR(MGL_ATTRIB_SECONDARY_COLOR, (float)v[0], (float)v[1], (float)v[2], 1.0f); }
void mgl_glSecondaryColor3d(GLdouble x, GLdouble y, GLdouble z) { ATTR(MGL_ATTRIB_SECONDARY_COLOR, (float)x, (float)y, (float)z, 1.0f); }
void mgl_glSecondaryColor3dv(const GLdouble *v) { ATTR(MGL_ATTRIB_SECONDARY_COLOR, (float)v[0], (float)v[1], (float)v[2], 1.0f); }
void mgl_glSecondaryColor3ub(GLubyte x, GLubyte y, GLubyte z) { ATTR(MGL_ATTRIB_SECONDARY_COLOR, unorm8(x), unorm8(y), unorm8(z), 1.0f); }
void mgl_glSecondaryColor3ubv(const GLubyte *v) { ATTR(MGL_ATTRIB_SECONDARY_COLOR, unorm8(v[0]), unorm8(v[1]), unorm8(v[2]), 1.0f); }
void mgl_glSecondaryColor3us(GLushort x, GLushort y, GLushort z) { ATTR(MGL_ATTRIB_SECONDARY_COLOR, unorm16(x), unorm16(y), unorm16(z), 1.0f); }
void mgl_glSecondaryColor3usv(const GLushort *v) { ATTR(MGL_ATTRIB_SECONDARY_COLOR, unorm16(v[0]), unorm16(v[1]), unorm16(v[2]), 1.0f); }
void mgl_glSecondaryColor3ui(GLuint x, GLuint y, GLuint z) { ATTR(MGL_ATTRIB_SECONDARY_COLOR, unorm32(x), unorm32(y), unorm32(z), 1.0f); }
void mgl_glSecondaryColor3uiv(const GLuint *v) { ATTR(MGL_ATTRIB_SECONDARY_COLOR, unorm32(v[0]), unorm32(v[1]), unorm32(v[2]), 1.0f); }
void mgl_glNormal3b(GLbyte x, GLbyte y, GLbyte z) { ATTR(MGL_ATTRIB_NORMAL, snorm8(x), snorm8(y), snorm8(z), 1.0f); }
void mgl_glNormal3bv(const GLbyte *v) { ATTR(MGL_ATTRIB_NORMAL, snorm8(v[0]), snorm8(v[1]), snorm8(v[2]), 1.0f); }
void mgl_glNormal3s(GLshort x, GLshort y, GLshort z) { ATTR(MGL_ATTRIB_NORMAL, snorm16(x), snorm16(y), snorm16(z), 1.0f); }
void mgl_glNormal3sv(const GLshort *v) { ATTR(MGL_ATTRIB_NORMAL, snorm16(v[0]), snorm16(v[1]), snorm16(v[2]), 1.0f); }
void mgl_glNormal3i(GLint x, GLint y, GLint z) { ATTR(MGL_ATTRIB_NORMAL, snorm32(x), snorm32(y), snorm32(z), 1.0f); }
void mgl_glNormal3iv(const GLint *v) { ATTR(MGL_ATTRIB_NORMAL, snorm32(v[0]), snorm32(v[1]), snorm32(v[2]), 1.0f); }
void mgl_glNormal3f(GLfloat x, GLfloat y, GLfloat z) { ATTR(MGL_ATTRIB_NORMAL, (float)x, (float)y, (float)z, 1.0f); }
void mgl_glNormal3fv(const GLfloat *v) { ATTR(MGL_ATTRIB_NORMAL, (float)v[0], (float)v[1], (float)v[2], 1.0f); }
void mgl_glNormal3d(GLdouble x, GLdouble y, GLdouble z) { ATTR(MGL_ATTRIB_NORMAL, (float)x, (float)y, (float)z, 1.0f); }
void mgl_glNormal3dv(const GLdouble *v) { ATTR(MGL_ATTRIB_NORMAL, (float)v[0], (float)v[1], (float)v[2], 1.0f); }
void mgl_glTexCoord1s(GLshort x) { ATTR(MGL_ATTRIB_TEXCOORD0, (float)x, 0, 0, 1.0f); }
void mgl_glTexCoord1sv(const GLshort *v) { ATTR(MGL_ATTRIB_TEXCOORD0, (float)v[0], 0, 0, 1.0f); }
void mgl_glTexCoord1i(GLint x) { ATTR(MGL_ATTRIB_TEXCOORD0, (float)x, 0, 0, 1.0f); }
void mgl_glTexCoord1iv(const GLint *v) { ATTR(MGL_ATTRIB_TEXCOORD0, (float)v[0], 0, 0, 1.0f); }
void mgl_glTexCoord1f(GLfloat x) { ATTR(MGL_ATTRIB_TEXCOORD0, (float)x, 0, 0, 1.0f); }
void mgl_glTexCoord1fv(const GLfloat *v) { ATTR(MGL_ATTRIB_TEXCOORD0, (float)v[0], 0, 0, 1.0f); }
void mgl_glTexCoord1d(GLdouble x) { ATTR(MGL_ATTRIB_TEXCOORD0, (float)x, 0, 0, 1.0f); }
void mgl_glTexCoord1dv(const GLdouble *v) { ATTR(MGL_ATTRIB_TEXCOORD0, (float)v[0], 0, 0, 1.0f); }
void mgl_glTexCoord2s(GLshort x, GLshort y) { ATTR(MGL_ATTRIB_TEXCOORD0, (float)x, (float)y, 0, 1.0f); }
void mgl_glTexCoord2sv(const GLshort *v) { ATTR(MGL_ATTRIB_TEXCOORD0, (float)v[0], (float)v[1], 0, 1.0f); }
void mgl_glTexCoord2i(GLint x, GLint y) { ATTR(MGL_ATTRIB_TEXCOORD0, (float)x, (float)y, 0, 1.0f); }
void mgl_glTexCoord2iv(const GLint *v) { ATTR(MGL_ATTRIB_TEXCOORD0, (float)v[0], (float)v[1], 0, 1.0f); }
void mgl_glTexCoord2f(GLfloat x, GLfloat y) { ATTR(MGL_ATTRIB_TEXCOORD0, (float)x, (float)y, 0, 1.0f); }
void mgl_glTexCoord2fv(const GLfloat *v) { ATTR(MGL_ATTRIB_TEXCOORD0, (float)v[0], (float)v[1], 0, 1.0f); }
void mgl_glTexCoord2d(GLdouble x, GLdouble y) { ATTR(MGL_ATTRIB_TEXCOORD0, (float)x, (float)y, 0, 1.0f); }
void mgl_glTexCoord2dv(const GLdouble *v) { ATTR(MGL_ATTRIB_TEXCOORD0, (float)v[0], (float)v[1], 0, 1.0f); }
void mgl_glTexCoord3s(GLshort x, GLshort y, GLshort z) { ATTR(MGL_ATTRIB_TEXCOORD0, (float)x, (float)y, (float)z, 1.0f); }
void mgl_glTexCoord3sv(const GLshort *v) { ATTR(MGL_ATTRIB_TEXCOORD0, (float)v[0], (float)v[1], (float)v[2], 1.0f); }
void mgl_glTexCoord3i(GLint x, GLint y, GLint z) { ATTR(MGL_ATTRIB_TEXCOORD0, (float)x, (float)y, (float)z, 1.0f); }
void mgl_glTexCoord3iv(const GLint *v) { ATTR(MGL_ATTRIB_TEXCOORD0, (float)v[0], (float)v[1], (float)v[2], 1.0f); }
void mgl_glTexCoord3f(GLfloat x, GLfloat y, GLfloat z) { ATTR(MGL_ATTRIB_TEXCOORD0, (float)x, (float)y, (float)z, 1.0f); }
void mgl_glTexCoord3fv(const GLfloat *v) { ATTR(MGL_ATTRIB_TEXCOORD0, (float)v[0], (float)v[1], (float)v[2], 1.0f); }
void mgl_glTexCoord3d(GLdouble x, GLdouble y, GLdouble z) { ATTR(MGL_ATTRIB_TEXCOORD0, (float)x, (float)y, (float)z, 1.0f); }
void mgl_glTexCoord3dv(const GLdouble *v) { ATTR(MGL_ATTRIB_TEXCOORD0, (float)v[0], (float)v[1], (float)v[2], 1.0f); }
void mgl_glTexCoord4s(GLshort x, GLshort y, GLshort z, GLshort w) { ATTR(MGL_ATTRIB_TEXCOORD0, (float)x, (float)y, (float)z, (float)w); }
void mgl_glTexCoord4sv(const GLshort *v) { ATTR(MGL_ATTRIB_TEXCOORD0, (float)v[0], (float)v[1], (float)v[2], (float)v[3]); }
void mgl_glTexCoord4i(GLint x, GLint y, GLint z, GLint w) { ATTR(MGL_ATTRIB_TEXCOORD0, (float)x, (float)y, (float)z, (float)w); }
void mgl_glTexCoord4iv(const GLint *v) { ATTR(MGL_ATTRIB_TEXCOORD0, (float)v[0], (float)v[1], (float)v[2], (float)v[3]); }
void mgl_glTexCoord4f(GLfloat x, GLfloat y, GLfloat z, GLfloat w) { ATTR(MGL_ATTRIB_TEXCOORD0, (float)x, (float)y, (float)z, (float)w); }
void mgl_glTexCoord4fv(const GLfloat *v) { ATTR(MGL_ATTRIB_TEXCOORD0, (float)v[0], (float)v[1], (float)v[2], (float)v[3]); }
void mgl_glTexCoord4d(GLdouble x, GLdouble y, GLdouble z, GLdouble w) { ATTR(MGL_ATTRIB_TEXCOORD0, (float)x, (float)y, (float)z, (float)w); }
void mgl_glTexCoord4dv(const GLdouble *v) { ATTR(MGL_ATTRIB_TEXCOORD0, (float)v[0], (float)v[1], (float)v[2], (float)v[3]); }
void mgl_glMultiTexCoord1s(GLenum unit, GLshort x) { ATTR(UNIT(unit), (float)x, 0, 0, 1.0f); }
void mgl_glMultiTexCoord1sv(GLenum unit, const GLshort *v) { ATTR(UNIT(unit), (float)v[0], 0, 0, 1.0f); }
void mgl_glMultiTexCoord1i(GLenum unit, GLint x) { ATTR(UNIT(unit), (float)x, 0, 0, 1.0f); }
void mgl_glMultiTexCoord1iv(GLenum unit, const GLint *v) { ATTR(UNIT(unit), (float)v[0], 0, 0, 1.0f); }
void mgl_glMultiTexCoord1f(GLenum unit, GLfloat x) { ATTR(UNIT(unit), (float)x, 0, 0, 1.0f); }
void mgl_glMultiTexCoord1fv(GLenum unit, const GLfloat *v) { ATTR(UNIT(unit), (float)v[0], 0, 0, 1.0f); }
void mgl_glMultiTexCoord1d(GLenum unit, GLdouble x) { ATTR(UNIT(unit), (float)x, 0, 0, 1.0f); }
void mgl_glMultiTexCoord1dv(GLenum unit, const GLdouble *v) { ATTR(UNIT(unit), (float)v[0], 0, 0, 1.0f); }
void mgl_glMultiTexCoord2s(GLenum unit, GLshort x, GLshort y) { ATTR(UNIT(unit), (float)x, (float)y, 0, 1.0f); }
void mgl_glMultiTexCoord2sv(GLenum unit, const GLshort *v) { ATTR(UNIT(unit), (float)v[0], (float)v[1], 0, 1.0f); }
void mgl_glMultiTexCoord2i(GLenum unit, GLint x, GLint y) { ATTR(UNIT(unit), (float)x, (float)y, 0, 1.0f); }
void mgl_glMultiTexCoord2iv(GLenum unit, const GLint *v) { ATTR(UNIT(unit), (float)v[0], (float)v[1], 0, 1.0f); }
void mgl_glMultiTexCoord2f(GLenum unit, GLfloat x, GLfloat y) { ATTR(UNIT(unit), (float)x, (float)y, 0, 1.0f); }
void mgl_glMultiTexCoord2fv(GLenum unit, const GLfloat *v) { ATTR(UNIT(unit), (float)v[0], (float)v[1], 0, 1.0f); }
void mgl_glMultiTexCoord2d(GLenum unit, GLdouble x, GLdouble y) { ATTR(UNIT(unit), (float)x, (float)y, 0, 1.0f); }
void mgl_glMultiTexCoord2dv(GLenum unit, const GLdouble *v) { ATTR(UNIT(unit), (float)v[0], (float)v[1], 0, 1.0f); }
void mgl_glMultiTexCoord3s(GLenum unit, GLshort x, GLshort y, GLshort z) { ATTR(UNIT(unit), (float)x, (float)y, (float)z, 1.0f); }
void mgl_glMultiTexCoord3sv(GLenum unit, const GLshort *v) { ATTR(UNIT(unit), (float)v[0], (float)v[1], (float)v[2], 1.0f); }
void mgl_glMultiTexCoord3i(GLenum unit, GLint x, GLint y, GLint z) { ATTR(UNIT(unit), (float)x, (float)y, (float)z, 1.0f); }
void mgl_glMultiTexCoord3iv(GLenum unit, const GLint *v) { ATTR(UNIT(unit), (float)v[0], (float)v[1], (float)v[2], 1.0f); }
void mgl_glMultiTexCoord3f(GLenum unit, GLfloat x, GLfloat y, GLfloat z) { ATTR(UNIT(unit), (float)x, (float)y, (float)z, 1.0f); }
void mgl_glMultiTexCoord3fv(GLenum unit, const GLfloat *v) { ATTR(UNIT(unit), (float)v[0], (float)v[1], (float)v[2], 1.0f); }
void mgl_glMultiTexCoord3d(GLenum unit, GLdouble x, GLdouble y, GLdouble z) { ATTR(UNIT(unit), (float)x, (float)y, (float)z, 1.0f); }
void mgl_glMultiTexCoord3dv(GLenum unit, const GLdouble *v) { ATTR(UNIT(unit), (float)v[0], (float)v[1], (float)v[2], 1.0f); }
void mgl_glMultiTexCoord4s(GLenum unit, GLshort x, GLshort y, GLshort z, GLshort w) { ATTR(UNIT(unit), (float)x, (float)y, (float)z, (float)w); }
void mgl_glMultiTexCoord4sv(GLenum unit, const GLshort *v) { ATTR(UNIT(unit), (float)v[0], (float)v[1], (float)v[2], (float)v[3]); }
void mgl_glMultiTexCoord4i(GLenum unit, GLint x, GLint y, GLint z, GLint w) { ATTR(UNIT(unit), (float)x, (float)y, (float)z, (float)w); }
void mgl_glMultiTexCoord4iv(GLenum unit, const GLint *v) { ATTR(UNIT(unit), (float)v[0], (float)v[1], (float)v[2], (float)v[3]); }
void mgl_glMultiTexCoord4f(GLenum unit, GLfloat x, GLfloat y, GLfloat z, GLfloat w) { ATTR(UNIT(unit), (float)x, (float)y, (float)z, (float)w); }
void mgl_glMultiTexCoord4fv(GLenum unit, const GLfloat *v) { ATTR(UNIT(unit), (float)v[0], (float)v[1], (float)v[2], (float)v[3]); }
void mgl_glMultiTexCoord4d(GLenum unit, GLdouble x, GLdouble y, GLdouble z, GLdouble w) { ATTR(UNIT(unit), (float)x, (float)y, (float)z, (float)w); }
void mgl_glMultiTexCoord4dv(GLenum unit, const GLdouble *v) { ATTR(UNIT(unit), (float)v[0], (float)v[1], (float)v[2], (float)v[3]); }
void mgl_glFogCoordf(GLfloat x) { ATTR(MGL_ATTRIB_FOG_COORD, x, 0, 0, 1.0f); }
void mgl_glFogCoordfv(const GLfloat *v) { ATTR(MGL_ATTRIB_FOG_COORD, v[0], 0, 0, 1.0f); }
void mgl_glFogCoordd(GLdouble x) { ATTR(MGL_ATTRIB_FOG_COORD, (float)x, 0, 0, 1.0f); }
void mgl_glFogCoorddv(const GLdouble *v) { ATTR(MGL_ATTRIB_FOG_COORD, (float)v[0], 0, 0, 1.0f); }
void mgl_glVertex2s(GLshort x, GLshort y) { VERTEX((float)x, (float)y, 0, 1.0f); }
void mgl_glVertex2sv(const GLshort *v) { VERTEX((float)v[0], (float)v[1], 0, 1.0f); }
void mgl_glVertex2i(GLint x, GLint y) { VERTEX((float)x, (float)y, 0, 1.0f); }
void mgl_glVertex2iv(const GLint *v) { VERTEX((float)v[0], (float)v[1], 0, 1.0f); }
void mgl_glVertex2f(GLfloat x, GLfloat y) { VERTEX((float)x, (float)y, 0, 1.0f); }
void mgl_glVertex2fv(const GLfloat *v) { VERTEX((float)v[0], (float)v[1], 0, 1.0f); }
void mgl_glVertex2d(GLdouble x, GLdouble y) { VERTEX((float)x, (float)y, 0, 1.0f); }
void mgl_glVertex2dv(const GLdouble *v) { VERTEX((float)v[0], (float)v[1], 0, 1.0f); }
void mgl_glVertex3s(GLshort x, GLshort y, GLshort z) { VERTEX((float)x, (float)y, (float)z, 1.0f); }
void mgl_glVertex3sv(const GLshort *v) { VERTEX((float)v[0], (float)v[1], (float)v[2], 1.0f); }
void mgl_glVertex3i(GLint x, GLint y, GLint z) { VERTEX((float)x, (float)y, (float)z, 1.0f); }
void mgl_glVertex3iv(const GLint *v) { VERTEX((float)v[0], (float)v[1], (float)v[2], 1.0f); }
void mgl_glVertex3f(GLfloat x, GLfloat y, GLfloat z) { VERTEX((float)x, (float)y, (float)z, 1.0f); }
void mgl_glVertex3fv(const GLfloat *v) { VERTEX((float)v[0], (float)v[1], (float)v[2], 1.0f); }
void mgl_glVertex3d(GLdouble x, GLdouble y, GLdouble z) { VERTEX((float)x, (float)y, (float)z, 1.0f); }
void mgl_glVertex3dv(const GLdouble *v) { VERTEX((float)v[0], (float)v[1], (float)v[2], 1.0f); }
void mgl_glVertex4s(GLshort x, GLshort y, GLshort z, GLshort w) { VERTEX((float)x, (float)y, (float)z, (float)w); }
void mgl_glVertex4sv(const GLshort *v) { VERTEX((float)v[0], (float)v[1], (float)v[2], (float)v[3]); }
void mgl_glVertex4i(GLint x, GLint y, GLint z, GLint w) { VERTEX((float)x, (float)y, (float)z, (float)w); }
void mgl_glVertex4iv(const GLint *v) { VERTEX((float)v[0], (float)v[1], (float)v[2], (float)v[3]); }
void mgl_glVertex4f(GLfloat x, GLfloat y, GLfloat z, GLfloat w) { VERTEX((float)x, (float)y, (float)z, (float)w); }
void mgl_glVertex4fv(const GLfloat *v) { VERTEX((float)v[0], (float)v[1], (float)v[2], (float)v[3]); }
void mgl_glVertex4d(GLdouble x, GLdouble y, GLdouble z, GLdouble w) { VERTEX((float)x, (float)y, (float)z, (float)w); }
void mgl_glVertex4dv(const GLdouble *v) { VERTEX((float)v[0], (float)v[1], (float)v[2], (float)v[3]); }
void mgl_glSecondaryColor3bEXT(GLbyte x, GLbyte y, GLbyte z) { mgl_glSecondaryColor3b(x, y, z); }
void mgl_glSecondaryColor3bvEXT(const GLbyte *v) { mgl_glSecondaryColor3bv(v); }
void mgl_glSecondaryColor3sEXT(GLshort x, GLshort y, GLshort z) { mgl_glSecondaryColor3s(x, y, z); }
void mgl_glSecondaryColor3svEXT(const GLshort *v) { mgl_glSecondaryColor3sv(v); }
void mgl_glSecondaryColor3iEXT(GLint x, GLint y, GLint z) { mgl_glSecondaryColor3i(x, y, z); }
void mgl_glSecondaryColor3ivEXT(const GLint *v) { mgl_glSecondaryColor3iv(v); }
void mgl_glSecondaryColor3fEXT(GLfloat x, GLfloat y, GLfloat z) { mgl_glSecondaryColor3f(x, y, z); }
void mgl_glSecondaryColor3fvEXT(const GLfloat *v) { mgl_glSecondaryColor3fv(v); }
void mgl_glSecondaryColor3dEXT(GLdouble x, GLdouble y, GLdouble z) { mgl_glSecondaryColor3d(x, y, z); }
void mgl_glSecondaryColor3dvEXT(const GLdouble *v) { mgl_glSecondaryColor3dv(v); }
void mgl_glSecondaryColor3ubEXT(GLubyte x, GLubyte y, GLubyte z) { mgl_glSecondaryColor3ub(x, y, z); }
void mgl_glSecondaryColor3ubvEXT(const GLubyte *v) { mgl_glSecondaryColor3ubv(v); }
void mgl_glSecondaryColor3usEXT(GLushort x, GLushort y, GLushort z) { mgl_glSecondaryColor3us(x, y, z); }
void mgl_glSecondaryColor3usvEXT(const GLushort *v) { mgl_glSecondaryColor3usv(v); }
void mgl_glSecondaryColor3uiEXT(GLuint x, GLuint y, GLuint z) { mgl_glSecondaryColor3ui(x, y, z); }
void mgl_glSecondaryColor3uivEXT(const GLuint *v) { mgl_glSecondaryColor3uiv(v); }
void mgl_glMultiTexCoord1sARB(GLenum unit, GLshort x) { mgl_glMultiTexCoord1s(unit, x); }
void mgl_glMultiTexCoord1svARB(GLenum unit, const GLshort *v) { mgl_glMultiTexCoord1sv(unit, v); }
void mgl_glMultiTexCoord1iARB(GLenum unit, GLint x) { mgl_glMultiTexCoord1i(unit, x); }
void mgl_glMultiTexCoord1ivARB(GLenum unit, const GLint *v) { mgl_glMultiTexCoord1iv(unit, v); }
void mgl_glMultiTexCoord1fARB(GLenum unit, GLfloat x) { mgl_glMultiTexCoord1f(unit, x); }
void mgl_glMultiTexCoord1fvARB(GLenum unit, const GLfloat *v) { mgl_glMultiTexCoord1fv(unit, v); }
void mgl_glMultiTexCoord1dARB(GLenum unit, GLdouble x) { mgl_glMultiTexCoord1d(unit, x); }
void mgl_glMultiTexCoord1dvARB(GLenum unit, const GLdouble *v) { mgl_glMultiTexCoord1dv(unit, v); }
void mgl_glMultiTexCoord2sARB(GLenum unit, GLshort x, GLshort y) { mgl_glMultiTexCoord2s(unit, x, y); }
void mgl_glMultiTexCoord2svARB(GLenum unit, const GLshort *v) { mgl_glMultiTexCoord2sv(unit, v); }
void mgl_glMultiTexCoord2iARB(GLenum unit, GLint x, GLint y) { mgl_glMultiTexCoord2i(unit, x, y); }
void mgl_glMultiTexCoord2ivARB(GLenum unit, const GLint *v) { mgl_glMultiTexCoord2iv(unit, v); }
void mgl_glMultiTexCoord2fARB(GLenum unit, GLfloat x, GLfloat y) { mgl_glMultiTexCoord2f(unit, x, y); }
void mgl_glMultiTexCoord2fvARB(GLenum unit, const GLfloat *v) { mgl_glMultiTexCoord2fv(unit, v); }
void mgl_glMultiTexCoord2dARB(GLenum unit, GLdouble x, GLdouble y) { mgl_glMultiTexCoord2d(unit, x, y); }
void mgl_glMultiTexCoord2dvARB(GLenum unit, const GLdouble *v) { mgl_glMultiTexCoord2dv(unit, v); }
void mgl_glMultiTexCoord3sARB(GLenum unit, GLshort x, GLshort y, GLshort z) { mgl_glMultiTexCoord3s(unit, x, y, z); }
void mgl_glMultiTexCoord3svARB(GLenum unit, const GLshort *v) { mgl_glMultiTexCoord3sv(unit, v); }
void mgl_glMultiTexCoord3iARB(GLenum unit, GLint x, GLint y, GLint z) { mgl_glMultiTexCoord3i(unit, x, y, z); }
void mgl_glMultiTexCoord3ivARB(GLenum unit, const GLint *v) { mgl_glMultiTexCoord3iv(unit, v); }
void mgl_glMultiTexCoord3fARB(GLenum unit, GLfloat x, GLfloat y, GLfloat z) { mgl_glMultiTexCoord3f(unit, x, y, z); }
void mgl_glMultiTexCoord3fvARB(GLenum unit, const GLfloat *v) { mgl_glMultiTexCoord3fv(unit, v); }
void mgl_glMultiTexCoord3dARB(GLenum unit, GLdouble x, GLdouble y, GLdouble z) { mgl_glMultiTexCoord3d(unit, x, y, z); }
void mgl_glMultiTexCoord3dvARB(GLenum unit, const GLdouble *v) { mgl_glMultiTexCoord3dv(unit, v); }
void mgl_glMultiTexCoord4sARB(GLenum unit, GLshort x, GLshort y, GLshort z, GLshort w) { mgl_glMultiTexCoord4s(unit, x, y, z, w); }
void mgl_glMultiTexCoord4svARB(GLenum unit, const GLshort *v) { mgl_glMultiTexCoord4sv(unit, v); }
void mgl_glMultiTexCoord4iARB(GLenum unit, GLint x, GLint y, GLint z, GLint w) { mgl_glMultiTexCoord4i(unit, x, y, z, w); }
void mgl_glMultiTexCoord4ivARB(GLenum unit, const GLint *v) { mgl_glMultiTexCoord4iv(unit, v); }
void mgl_glMultiTexCoord4fARB(GLenum unit, GLfloat x, GLfloat y, GLfloat z, GLfloat w) { mgl_glMultiTexCoord4f(unit, x, y, z, w); }
void mgl_glMultiTexCoord4fvARB(GLenum unit, const GLfloat *v) { mgl_glMultiTexCoord4fv(unit, v); }
void mgl_glMultiTexCoord4dARB(GLenum unit, GLdouble x, GLdouble y, GLdouble z, GLdouble w) { mgl_glMultiTexCoord4d(unit, x, y, z, w); }
void mgl_glMultiTexCoord4dvARB(GLenum unit, const GLdouble *v) { mgl_glMultiTexCoord4dv(unit, v); }
void mgl_glFogCoordfEXT(GLfloat x) { mgl_glFogCoordf(x); }
void mgl_glFogCoordfvEXT(const GLfloat *v) { mgl_glFogCoordfv(v); }
void mgl_glFogCoorddEXT(GLdouble x) { mgl_glFogCoordd(x); }
void mgl_glFogCoorddvEXT(const GLdouble *v) { mgl_glFogCoorddv(v); }

static inline void color(struct mgl_ctx *ctx, GLubyte r, GLubyte g, GLubyte b, GLubyte a)
{
    attr(ctx, MGL_ATTRIB_COLOR, unorm8(r), unorm8(g), unorm8(b), unorm8(a));
}

#define LEAVES(X)                                                                                                      \
    X(glVertex2f, vertex(ctx, f[0], f[1], 0, 1))                                                                       \
    X(glVertex3f, vertex(ctx, f[0], f[1], f[2], 1))                                                                    \
    X(glVertex2fv, vertex(ctx, v[0], v[1], 0, 1))                                                                      \
    X(glVertex3fv, vertex(ctx, v[0], v[1], v[2], 1))                                                                   \
    X(glNormal3f, attr(ctx, MGL_ATTRIB_NORMAL, f[0], f[1], f[2], 1))                                                   \
    X(glNormal3fv, attr(ctx, MGL_ATTRIB_NORMAL, v[0], v[1], v[2], 1))                                                  \
    X(glColor3f, attr(ctx, MGL_ATTRIB_COLOR, f[0], f[1], f[2], 1))                                                     \
    X(glColor3fv, attr(ctx, MGL_ATTRIB_COLOR, v[0], v[1], v[2], 1))                                                    \
    X(glColor4f, attr(ctx, MGL_ATTRIB_COLOR, f[0], f[1], f[2], f[3]))                                                  \
    X(glColor4fv, attr(ctx, MGL_ATTRIB_COLOR, v[0], v[1], v[2], v[3]))                                                 \
    X(glColor3ub, color(ctx, (GLubyte)a[0], (GLubyte)a[1], (GLubyte)a[2], 255))                                        \
    X(glColor4ub, color(ctx, (GLubyte)a[0], (GLubyte)a[1], (GLubyte)a[2], (GLubyte)a[3]))                              \
    X(glColor3ubv, color(ctx, b[0], b[1], b[2], 255))                                                                  \
    X(glColor4ubv, color(ctx, b[0], b[1], b[2], b[3]))                                                                 \
    X(glTexCoord2f, attr(ctx, MGL_ATTRIB_TEXCOORD0, f[0], f[1], 0, 1))                                                 \
    X(glTexCoord2fv, attr(ctx, MGL_ATTRIB_TEXCOORD0, v[0], v[1], 0, 1))                                                \
    X(glMultiTexCoord2f, attr(ctx, UNIT(a[0]), f[1], f[2], 0, 1))                                                      \
    X(glMultiTexCoord2fARB, attr(ctx, UNIT(a[0]), f[1], f[2], 0, 1))                                                   \
    X(glMultiTexCoord2fv, attr(ctx, UNIT(a[0]), w[0], w[1], 0, 1))                                                     \
    X(glMultiTexCoord2fvARB, attr(ctx, UNIT(a[0]), w[0], w[1], 0, 1))

#define LEAF(name, call)                                                                                               \
    static uint32_t l_##name(const uint32_t *a)                                                                        \
    {                                                                                                                  \
        static uint32_t id;                                                                                            \
        struct mgl_ctx *ctx = begun();                                                                                 \
        if (__builtin_expect(!ctx, 0)) return bridge_leaf_general("_" #name, &id, a);                                  \
        const float *f = (const float *)(const void *)a, *v = gp(a[0]), *w = gp(a[1]);                                 \
        const GLubyte *b = gp(a[0]);                                                                                   \
        (void)f, (void)v, (void)w, (void)b;                                                                            \
        call;                                                                                                          \
        return 0;                                                                                                      \
    }
LEAVES(LEAF)

bridge_leaf_fn mgl_w_leaf(const char *name);

bridge_leaf_fn s32_mgl_leaf(const char *name)
{
#define ENTRY(fn, call) {"_" #fn, l_##fn},
    static const struct { const char *name; bridge_leaf_fn leaf; } table[] = {LEAVES(ENTRY)};
#undef ENTRY
    for (size_t k = 0; k < sizeof(table) / sizeof(table[0]); ++k)
        if (!strcmp(table[k].name, name)) return table[k].leaf;
    return mgl_w_leaf(name);
}

/* primitives as indexed lists; the provoking vertex comes first when that matters */

size_t mgl_index_capacity(GLenum mode, GLsizei n)
{
    if (n <= 0) return 0;
    switch (mode) {
    case GL_POINTS: case GL_LINES: case GL_TRIANGLES: return (size_t)n;
    case GL_LINE_STRIP: return n > 1 ? (size_t)(n - 1) * 2 : 0;
    case GL_LINE_LOOP: return n > 1 ? (size_t)n * 2 : 0;
    case GL_TRIANGLE_STRIP: case GL_TRIANGLE_FAN: case GL_POLYGON: return n > 2 ? (size_t)(n - 2) * 3 : 0;
    case GL_QUADS: return (size_t)(n / 4) * 6;
    case GL_QUAD_STRIP: return n >= 4 ? (size_t)(n / 2 - 1) * 6 : 0;
    default: return 0;
    }
}

MTLPrimitiveType mgl_index_primitive(GLenum mode)
{
    if (mode == GL_POINTS) return MTLPrimitiveTypePoint;
    if (mode == GL_LINES || mode == GL_LINE_STRIP || mode == GL_LINE_LOOP) return MTLPrimitiveTypeLine;
    return MTLPrimitiveTypeTriangle;
}

static inline uint32_t fetch_index(const void *src, GLenum type, GLsizei i)
{
    if (type == GL_UNSIGNED_INT) {
        uint32_t v;
        memcpy(&v, (const uint8_t *)src + 4 * (size_t)i, 4);
        return v;
    }
    if (type == GL_UNSIGNED_SHORT) {
        uint16_t v;
        memcpy(&v, (const uint8_t *)src + 2 * (size_t)i, 2);
        return v;
    }
    return ((const uint8_t *)src)[i];
}

size_t mgl_emit_indices(GLenum mode, GLsizei n, GLenum type, const void *src, int64_t bias, int flat, uint32_t *out)
{
    uint32_t *o = out;
    int last = flat == 1, first = flat == 2;
#define I(i) ((uint32_t)((src ? (int64_t)fetch_index(src, type, (GLsizei)(i)) : (int64_t)(i)) + bias))
    switch (mode) {
    case GL_POINTS:
        for (GLsizei i = 0; i < n; ++i) *o++ = I(i);
        break;
    case GL_LINES:
        for (GLsizei i = 0; i + 1 < n; i += 2) {
            *o++ = I(i + last);
            *o++ = I(i + !last);
        }
        break;
    case GL_LINE_STRIP: case GL_LINE_LOOP:
        for (GLsizei i = 0; i + 1 < n; ++i) {
            *o++ = I(i + last);
            *o++ = I(i + !last);
        }
        if (mode == GL_LINE_LOOP && n > 1) {
            *o++ = I(last ? 0 : n - 1);
            *o++ = I(last ? n - 1 : 0);
        }
        break;
    case GL_TRIANGLES:
        for (GLsizei i = 0; i + 2 < n; i += 3) {
            *o++ = I(first ? i : i + 2);
            *o++ = I(first ? i + 1 : i);
            *o++ = I(first ? i + 2 : i + 1);
        }
        break;
    case GL_TRIANGLE_STRIP:
        for (GLsizei i = 0; i + 2 < n; ++i) {
            if (first) *o++ = I(i);
            *o++ = I(first && !(i & 1) ? i + 1 : i + 2);
            *o++ = I(first ? (i & 1 ? i + 1 : i + 2) : i & 1 ? i + 1 : i);
            if (!first) *o++ = I(i & 1 ? i : i + 1);
        }
        break;
    case GL_TRIANGLE_FAN:
        for (GLsizei i = 0; i + 2 < n; ++i) {
            *o++ = I(first ? i + 1 : i + 2);
            *o++ = I(first ? i + 2 : 0);
            *o++ = I(first ? 0 : i + 1);
        }
        break;
    case GL_POLYGON:
        for (GLsizei i = 0; i + 2 < n; ++i) {
            *o++ = I(0);
            *o++ = I(i + 1);
            *o++ = I(i + 2);
        }
        break;
    case GL_QUADS:
        for (GLsizei q = 0; q + 3 < n; q += 4) {
            if (last) {
                *o++ = I(q + 3); *o++ = I(q); *o++ = I(q + 1);
                *o++ = I(q + 3); *o++ = I(q + 1); *o++ = I(q + 2);
            } else {
                *o++ = I(q); *o++ = I(q + 1); *o++ = I(q + 2);
                *o++ = I(q); *o++ = I(q + 2); *o++ = I(q + 3);
            }
        }
        break;
    case GL_QUAD_STRIP:
        for (GLsizei i = 0; i + 3 < n; i += 2) {
            if (first) {
                *o++ = I(i); *o++ = I(i + 1); *o++ = I(i + 3);
                *o++ = I(i); *o++ = I(i + 3); *o++ = I(i + 2);
            } else {
                *o++ = I(i + 3); *o++ = I(i); *o++ = I(i + 1);
                *o++ = I(i + 3); *o++ = I(i + 2); *o++ = I(i);
            }
        }
        break;
    default:
        break;
    }
#undef I
    return (size_t)(o - out);
}

/* immediate mode */

void mgl_glBegin(GLenum mode)
{
    struct mgl_ctx *ctx = mgl_current;
    if (!ctx || !ctx->ffp) return;
    struct mgl_ffp *f = ctx->ffp;
    if (ctx->listing) {
        float a = (float)mode;
        if (mgl_list_record(ctx, MGL_OP_BEGIN, &a, 1)) return;
    }
    struct mgl_imm *im = &f->imm;
    if (im->active) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    if (mode > GL_POLYGON) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (ctx->imm_pending >= MGL_PENDING_JOINED) mgl_imm_flush(ctx);
    struct mgl_program *p = mgl_draw_program(ctx);
    unsigned layout = ctx->begin_layout;
    if (p)
        for (int k = 0; k < p->sl.nattributes; ++k) {
            int loc = p->sl.attributes[k].location;
            if (loc >= 0 && loc < MGL_ATTRIBS) layout |= 1u << loc;
        }
    int prim = mode == GL_POINTS ? 0 : mode <= GL_LINE_STRIP ? 1 : 2;
    if (ctx->imm_pending && (im->prim != prim || im->layout != layout || im->program != p)) mgl_imm_flush(ctx);
    if (!ctx->imm_pending) {
        im->nverts = im->nidx = 0;
        im->prim = prim;
        im->layout = layout;
        im->program = p;
        im->nlocs = 0;
        for (int loc = 0; loc <= MGL_ATTRIBS; ++loc)
            if (layout & (1u << loc)) im->locs[im->nlocs++] = (uint8_t)loc;
        im->stride = im->nlocs * 4;
    }
    im->active = 1;
    im->mode = mode;
    im->begin_vertex = im->nverts;
    begin_direct(ctx);
}

static int record_transform(struct mgl_ctx *ctx, GLsizei n)
{
    struct mgl_imm *im = &ctx->ffp->imm;
    struct mgl_vao *vao = ctx->vao, *mine = n > 0 ? mgl_imm_vao(ctx, im->verts + im->begin_vertex * (size_t)im->stride, (size_t)n) : NULL;
    if (!mine) return 1;
    ctx->vao = mine;
    int refused = mgl_transform_draw(ctx, im->mode, 0, n, 0, NULL, 1);
    ctx->vao = vao;
    ctx->dirty |= MGL_DIRTY_VERTEX | MGL_DIRTY_PIPELINE;
    if (refused) im->nverts = im->begin_vertex;
    return !refused;
}

/* Draws the primitive that ends here by itself if Metal cannot; returns 0 when it belongs with the others. */
static int draw_lines(struct mgl_ctx *ctx, GLsizei n)
{
    struct mgl_ffp *f = ctx->ffp;
    struct mgl_imm *im = &f->imm;
    if (im->mode == GL_POINTS || n <= 0) return 0;
    if (ctx->imm_pending) {
        im->active = 1;
        mgl_imm_flush(ctx);
        im->active = 0;
    }
    const float *from = im->verts + im->begin_vertex * (size_t)im->stride;
    struct mgl_vao *vao = ctx->vao, *mine = mgl_imm_vao(ctx, from, (size_t)n);
    if (!mine) return 0;
    struct mgl_attrib edges = f->edge_flags;
    f->edge_flags.enabled = 0;
    for (int k = 0; k < im->nlocs; ++k) {
        if (im->locs[k] != MGL_ATTRIB_EDGE_FLAG) continue;
        int hidden = 0;
        for (GLsizei i = 0; i < n && !hidden; ++i) hidden = from[(size_t)i * (size_t)im->stride + 4 * (size_t)k] == 0;
        if (!hidden) continue;
        f->edge_flags = mine->attribs[im->locs[0]];
        f->edge_flags.offset += (size_t)k * 16;
        f->edge_flags.size = 1;
    }
    ctx->vao = mine;
    ctx->dirty |= MGL_DIRTY_VERTEX | MGL_DIRTY_PIPELINE;
    int drawn = mgl_lines_draw(ctx, im->mode, 0, n, 0, NULL, 1);
    ctx->vao = vao;
    ctx->dirty |= MGL_DIRTY_VERTEX | MGL_DIRTY_PIPELINE;
    f->edge_flags = edges;
    if (drawn) im->nverts = im->begin_vertex;
    return drawn;
}

void mgl_glEnd(void)
{
    struct mgl_ctx *ctx = mgl_current;
    if (!ctx || !ctx->ffp) return;
    struct mgl_ffp *f = ctx->ffp;
    if (ctx->listing && mgl_list_record(ctx, MGL_OP_END, NULL, 0)) return;
    struct mgl_imm *im = &f->imm;
    if (!im->active) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    im->active = 0;
    mgl_imm_end_direct(im);
    GLsizei n = (GLsizei)(im->nverts - im->begin_vertex);
    if (__builtin_expect((ctx->detour & (MGL_DETOUR_MODE | MGL_DETOUR_TRANSFORM | MGL_DETOUR_SKIP | MGL_DETOUR_LINES)) != 0, 0)) {
        if (ctx->detour & MGL_DETOUR_SKIP) {
            im->nverts = im->begin_vertex;
            return;
        }
        if (ctx->render_mode) {
            mgl_feedback_immediate(ctx);
            return;
        }
        if ((ctx->detour & MGL_DETOUR_TRANSFORM) && !record_transform(ctx, n)) return;
        if ((im->mode < GL_TRIANGLES ? ctx->detour : mgl_polygon_detour(ctx)) & MGL_DETOUR_LINES && draw_lines(ctx, n)) return;
    }
    size_t cap = mgl_index_capacity(im->mode, n);
    if (!cap) {
        im->nverts = im->begin_vertex;
        return;
    }
    grow_indices(im, im->nidx + cap);
    im->nidx += mgl_emit_indices(im->mode, n, 0, NULL, (int64_t)im->begin_vertex, mgl_flat_shading(ctx), im->idx + im->nidx);
    ctx->imm_pending = MGL_PENDING_PRIMITIVES;
    if (im->nverts >= 65536) mgl_imm_flush(ctx);
}

struct mgl_vao *mgl_imm_vao(struct mgl_ctx *ctx, const float *verts, size_t count)
{
    struct mgl_imm *im = &ctx->ffp->imm;
    size_t stride = (size_t)im->stride * sizeof(float), offset;
    struct mgl_buffer *b;
    float *to = mgl_stream_alloc(ctx, count * stride, &b, &offset);
    if (!to) return NULL;
    memcpy(to, verts, count * stride);
    struct mgl_vao *v = &im->vao;
    memset(v, 0, sizeof(*v));
    for (int k = 0; k < im->nlocs; ++k) {
        if (im->locs[k] >= MGL_ATTRIBS) continue;
        struct mgl_attrib *a = &v->attribs[im->locs[k]];
        a->enabled = 1;
        a->buffer = b;
        a->size = 4;
        a->type = GL_FLOAT;
        a->stride = (GLsizei)stride;
        a->offset = offset + (size_t)k * 16;
    }
    for (int k = 0; im->program && k < im->program->sl.nattributes; ++k) {
        __auto_type s = &im->program->sl.attributes[k];
        if ((s->kind != GL_INT && s->kind != GL_UNSIGNED_INT) || s->location < 0 || s->location >= MGL_ATTRIBS) continue;
        v->attribs[s->location].type = s->kind;
        v->attribs[s->location].integer = 1;
    }
    return v;
}

void mgl_imm_flush(struct mgl_ctx *ctx)
{
    int waiting = ctx->imm_pending;
    ctx->imm_pending = 0;
    if (!ctx->worker || ctx->worker_off) mgl_w_others(ctx);
    struct mgl_ffp *f = ctx->ffp;
    if (!f) return;
    if (waiting >= MGL_PENDING_JOINED) {
        if (waiting == MGL_PENDING_JOINED) mgl_joined_flush(ctx);
        return;
    }
    struct mgl_imm *im = &f->imm;
    size_t done = im->active ? im->begin_vertex : im->nverts;
    if (im->nidx && done) {
        struct mgl_buffer *ib = NULL;
        size_t ioff = 0;
        struct mgl_vao *v = mgl_imm_vao(ctx, im->verts, done);
        uint32_t *idst = v ? mgl_stream_alloc(ctx, im->nidx * sizeof(uint32_t), &ib, &ioff) : NULL;
        if (idst) {
            memcpy(idst, im->idx, im->nidx * sizeof(uint32_t));
            struct mgl_vao *saved = ctx->vao;
            ctx->vao = v;
            ctx->dirty |= MGL_DIRTY_VERTEX | MGL_DIRTY_PIPELINE;
            MTLPrimitiveType prim = im->prim == 0 ? MTLPrimitiveTypePoint : im->prim == 1 ? MTLPrimitiveTypeLine : MTLPrimitiveTypeTriangle;
            mgl_draw_indexed(ctx, prim, ib, ioff, im->nidx);
            ctx->vao = saved;
            ctx->dirty |= MGL_DIRTY_VERTEX | MGL_DIRTY_PIPELINE;
        }
    }
    if (im->active && done) {
        memmove(im->verts, im->verts + done * (size_t)im->stride, (im->nverts - done) * (size_t)im->stride * sizeof(float));
        im->nverts -= done;
        im->begin_vertex = 0;
    } else if (!im->active) {
        im->nverts = 0;
    }
    im->nidx = 0;
}

void mgl_glRectf(GLfloat x1, GLfloat y1, GLfloat x2, GLfloat y2)
{
    struct mgl_ctx *ctx = mgl_current;
    if (!ctx || !ctx->ffp) return;
    mgl_glBegin(GL_POLYGON);
    vertex(ctx, x1, y1, 0, 1);
    vertex(ctx, x2, y1, 0, 1);
    vertex(ctx, x2, y2, 0, 1);
    vertex(ctx, x1, y2, 0, 1);
    mgl_glEnd();
}

void mgl_glRectd(GLdouble x1, GLdouble y1, GLdouble x2, GLdouble y2) { mgl_glRectf((GLfloat)x1, (GLfloat)y1, (GLfloat)x2, (GLfloat)y2); }
void mgl_glRecti(GLint x1, GLint y1, GLint x2, GLint y2) { mgl_glRectf((GLfloat)x1, (GLfloat)y1, (GLfloat)x2, (GLfloat)y2); }
void mgl_glRects(GLshort x1, GLshort y1, GLshort x2, GLshort y2) { mgl_glRectf(x1, y1, x2, y2); }
void mgl_glRectfv(const GLfloat *a, const GLfloat *b) { mgl_glRectf(a[0], a[1], b[0], b[1]); }
void mgl_glRectdv(const GLdouble *a, const GLdouble *b) { mgl_glRectd(a[0], a[1], b[0], b[1]); }
void mgl_glRectiv(const GLint *a, const GLint *b) { mgl_glRecti(a[0], a[1], b[0], b[1]); }
void mgl_glRectsv(const GLshort *a, const GLshort *b) { mgl_glRects(a[0], a[1], b[0], b[1]); }

void mgl_glVertexPointSizefAPPLE(GLfloat size)
{
    struct mgl_ctx *ctx = mgl_current;
    if (!ctx || !ctx->ffp) return;
    mgl_point_size_attribute(ctx);
    ATTR(MGL_ATTRIB_POINT_SIZE, size, 0, 0, 1.0f);
}

void mgl_glEdgeFlag(GLboolean flag) { ATTR(MGL_ATTRIB_EDGE_FLAG, flag != 0, 0, 0, 1.0f); }
void mgl_glEdgeFlagv(const GLboolean *flag) { mgl_glEdgeFlag(*flag); }

/* client arrays */

static void weights(struct mgl_ctx *ctx, GLint n, const double *v, double most)
{
    float f[MGL_VERTEX_UNITS] = {0};
    if (n < 0 || n > MGL_VERTEX_UNITS) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    for (int k = 0; k < n; ++k) f[k] = (float)(v[k] / most);
    mgl_weight_attribute(ctx);
    attr(ctx, MGL_ATTRIB_WEIGHT, f[0], f[1], f[2], f[3]);
}

#define WEIGHTS(most)                                                                                                  \
    struct mgl_ctx *ctx = mgl_current;                                                                                 \
    double d[MGL_VERTEX_UNITS] = {0};                                                                                  \
    if (!ctx || !ctx->ffp) return;                                                                                     \
    for (int k = 0; k < n && k < MGL_VERTEX_UNITS; ++k) d[k] = v[k];                                                   \
    weights(ctx, n, d, most)

void mgl_glWeightbvARB(GLint n, const GLbyte *v) { WEIGHTS(127); }
void mgl_glWeightsvARB(GLint n, const GLshort *v) { WEIGHTS(32767); }
void mgl_glWeightivARB(GLint n, const GLint *v) { WEIGHTS(2147483647); }
void mgl_glWeightfvARB(GLint n, const GLfloat *v) { WEIGHTS(1); }
void mgl_glWeightdvARB(GLint n, const GLdouble *v) { WEIGHTS(1); }
void mgl_glWeightubvARB(GLint n, const GLubyte *v) { WEIGHTS(255); }
void mgl_glWeightusvARB(GLint n, const GLushort *v) { WEIGHTS(65535); }
void mgl_glWeightuivARB(GLint n, const GLuint *v) { WEIGHTS(4294967295.0); }

int mgl_attrib_bytes(const struct mgl_attrib *a)
{
    int n = a->size == GL_BGRA ? 4 : a->size;
    switch (a->type) {
    case GL_UNSIGNED_BYTE: case GL_BYTE: return n;
    case GL_UNSIGNED_SHORT: case GL_SHORT: case GL_HALF_FLOAT: return 2 * n;
    case GL_DOUBLE: return 8 * n;
    default: return 4 * n;
    }
}

static float component(const uint8_t *p, GLenum type, int normalized, int k)
{
    switch (type) {
    case GL_UNSIGNED_BYTE: return normalized ? p[k] / 255.0f : p[k];
    case GL_BYTE: return normalized ? snorm8((GLbyte)p[k]) : (GLbyte)p[k];
    case GL_UNSIGNED_SHORT: { uint16_t v; memcpy(&v, p + 2 * k, 2); return normalized ? v / 65535.0f : v; }
    case GL_SHORT: { int16_t v; memcpy(&v, p + 2 * k, 2); return normalized ? snorm16(v) : v; }
    case GL_UNSIGNED_INT: { uint32_t v; memcpy(&v, p + 4 * k, 4); return normalized ? unorm32(v) : (float)v; }
    case GL_INT: { int32_t v; memcpy(&v, p + 4 * k, 4); return normalized ? snorm32(v) : (float)v; }
    case GL_DOUBLE: { double v; memcpy(&v, p + 8 * k, 8); return (float)v; }
    case GL_HALF_FLOAT: { __fp16 v; memcpy(&v, p + 2 * k, 2); return (float)v; }
    default: { float v; memcpy(&v, p + 4 * k, 4); return v; }
    }
}

static const uint8_t *element(const struct mgl_attrib *a, GLint i)
{
    int stride = a->stride ? a->stride : mgl_attrib_bytes(a);
    const uint8_t *base = a->buffer ? (a->buffer->data ? a->buffer->data + a->offset : NULL) : (const uint8_t *)a->offset;
    return base ? base + (size_t)i * (size_t)stride : NULL;
}

static float integer_component(const uint8_t *p, GLenum type, int k)
{
    GLint i = 0;
    switch (type) {
    case GL_UNSIGNED_BYTE: i = p[k]; break;
    case GL_BYTE: i = (GLbyte)p[k]; break;
    case GL_UNSIGNED_SHORT: { uint16_t v; memcpy(&v, p + 2 * k, 2); i = v; break; }
    case GL_SHORT: { int16_t v; memcpy(&v, p + 2 * k, 2); i = v; break; }
    default: memcpy(&i, p + 4 * k, 4); break;
    }
    float bits;
    memcpy(&bits, &i, 4);
    return bits;
}

static int fetch(const struct mgl_attrib *a, GLint i, float *v)
{
    if (!a->enabled) return 0;
    const uint8_t *p = element(a, i);
    if (!p) return 0;
    v[0] = v[1] = v[2] = 0;
    v[3] = 1;
    int n = a->size == GL_BGRA ? 4 : a->size;
    if (a->integer) {
        GLint one = 1;
        memcpy(&v[3], &one, 4);
        for (int k = 0; k < n && k < 4; ++k) v[k] = integer_component(p, a->type, k);
        return 1;
    }
    for (int k = 0; k < n && k < 4; ++k) v[k] = component(p, a->type, a->normalized, k);
    if (a->size == GL_BGRA) {
        float t = v[0];
        v[0] = v[2];
        v[2] = t;
    }
    return 1;
}

static int short_weights(struct mgl_ctx *ctx)
{
    const struct mgl_attrib *a = mgl_vao_kept(ctx->vao, MGL_ATTRIB_WEIGHT, 1);
    return ctx->ffp->s.vertex_blend && a->enabled && a->size < 4;
}

void mgl_fetch_vertex(struct mgl_ctx *ctx, unsigned arrays, GLint i, float raw[][4])
{
    for (int loc = 0; loc < MGL_ATTRIBS; ++loc)
        if (arrays >> loc & 1) fetch(&ctx->vao->attribs[loc], i, raw[loc]);
    if (short_weights(ctx)) raw[MGL_ATTRIB_WEIGHT][3] = 0;
    if (arrays >> MGL_ATTRIB_EDGE_FLAG & 1) fetch(&ctx->ffp->edge_flags, i, raw[MGL_ATTRIB_EDGE_FLAG]);
}

/* the edge flags for mgl_fetch_vertex, if outlines of these primitives have any */
unsigned mgl_edge_array(GLenum mode)
{
    return (unsigned)(mode == GL_TRIANGLES || mode == GL_QUADS || mode == GL_POLYGON) << MGL_ATTRIB_EDGE_FLAG;
}

void mgl_glArrayElement(GLint i)
{
    struct mgl_ctx *ctx = mgl_current;
    if (!ctx || !ctx->ffp) return;
    if (__builtin_expect(ctx->vao->others != NULL, 0)) mgl_vao_choose(ctx);
    float v[4];
    if (fetch(&ctx->ffp->edge_flags, i, v)) mgl_glEdgeFlag(v[0] != 0);
    for (int loc = MGL_ATTRIBS - 1; loc >= 0; --loc) {
        if (!fetch(&ctx->vao->attribs[loc], i, v)) continue;
        if (loc == MGL_ATTRIB_WEIGHT && short_weights(ctx)) v[3] = 0;
        if (loc == MGL_ATTRIB_VERTEX) vertex(ctx, v[0], v[1], v[2], v[3]);
        else attr(ctx, loc, v[0], v[1], v[2], v[3]);
    }
}

/* those of the arrays a draw reads that Metal cannot read itself */
static unsigned copied_arrays(struct mgl_ctx *ctx)
{
    unsigned found = 0;
    for (int k = 0; k < MGL_ATTRIBS; ++k) {
        const struct mgl_attrib *a = &ctx->vao->attribs[k];
        found |= (unsigned)(a->enabled && ((!a->buffer && a->offset) || mgl_attrib_turned(a))) << k;
    }
    return found ? found & mgl_arrays_read(ctx) : 0;
}

int mgl_client_arrays_needed(struct mgl_ctx *ctx)
{
    return ctx->ffp && !ctx->ffp->shadowed && copied_arrays(ctx);
}

enum { COPIED = 255 };

/* Finds the arrays that lie in one structure with that of own[0] and copies them together; 0 when there are none. */
static int copy_structure(struct mgl_ctx *ctx, struct mgl_attrib *attribs, uint8_t *own, int nown, int size, int stride, GLint lo, size_t count)
{
    const uint8_t *src[MGL_ATTRIBS], *from = src[0] = element(&attribs[own[0]], lo), *to = from + size;
    int found = 0;
    for (int k = 1; k < nown; ++k) {
        src[k] = NULL;
        if (own[k] == COPIED) continue;
        const struct mgl_attrib *a = &attribs[own[k]];
        if (a->stride != stride || a->buffer || mgl_attrib_turned(a)) continue;
        const uint8_t *at = element(a, lo), *start = MIN(from, at), *end = MAX(to, at + mgl_attrib_bytes(a));
        if (end - start > stride || (at - from) % 4) continue;
        src[k] = at;
        from = start;
        to = end;
        found = 1;
    }
    if (!found) return 0;
    struct mgl_buffer *b;
    size_t off, bytes = (count - 1) * (size_t)stride + (size_t)(to - from);
    uint8_t *dst = mgl_stream_alloc(ctx, bytes, &b, &off);
    if (!dst) return 0;
    memcpy(dst, from, bytes);
    for (int k = 0; k < nown; ++k)
        if (src[k]) {
            struct mgl_attrib *a = &attribs[own[k]];
            a->buffer = b;
            a->offset = off + (size_t)(src[k] - from);
            own[k] = COPIED;
        }
    return 1;
}

static void use_shadow(struct mgl_ctx *ctx)
{
    ctx->vao = &ctx->ffp->shadow;
    ctx->ffp->shadowed = 1;
    ctx->dirty |= MGL_DIRTY_VERTEX | MGL_DIRTY_PIPELINE;
}

int mgl_client_arrays(struct mgl_ctx *ctx, GLint lo, GLint hi)
{
    struct mgl_ffp *f = ctx->ffp;
    struct mgl_vao *v = ctx->vao;
    if (!f || f->shadowed || hi < lo) return 0;
    uint8_t own[MGL_ATTRIBS];
    int nown = 0, strided = 0;
    for (unsigned left = copied_arrays(ctx); left; left &= left - 1) {
        int k = __builtin_ctz(left);
        own[nown++] = (uint8_t)k;
        strided += v->attribs[k].stride != 0;
    }
    if (!nown) return 0;
    f->shadow = *v;
    f->shadow.others = NULL;
    f->shadow_saved = v;
    size_t count = (size_t)(hi - lo) + 1;
    for (int k = 0; k < nown; ++k) {
        if (own[k] == COPIED) continue;
        struct mgl_attrib *a = &f->shadow.attribs[own[k]];
        int size = mgl_attrib_bytes(a);
        int stride = a->stride ? a->stride : size;
        const uint8_t *src = element(a, lo);
        if (!src) {
            a->enabled = 0;
            continue;
        }
        struct mgl_buffer *b = NULL;
        size_t off = 0;
        if (mgl_attrib_turned(a)) {
            int n = a->size == GL_BGRA ? 4 : a->size;
            size_t there = count, all = count;
            if (a->buffer) {
                int instanced = a->divisor != 0;
                if (instanced) src = element(a, 0);
                size_t from = a->offset + (instanced ? 0 : (size_t)lo * (size_t)stride) + (size_t)size, end = (size_t)a->buffer->size;
                size_t held = from > end ? 0 : (end - from) / (size_t)stride + 1;
                if (instanced) all = MAX(held, 1);
                there = MIN(held, all);
            }
            float *dst = mgl_stream_alloc(ctx, all * (size_t)n * 4, &b, &off);
            if (!dst) return 0;
            for (size_t i = 0; i < there; ++i)
                for (int c = 0; c < n; ++c) dst[i * (size_t)n + (size_t)c] = component(src + i * (size_t)stride, a->type, a->normalized, c);
            memset(dst + there * (size_t)n, 0, (all - there) * (size_t)n * 4);
            a->type = GL_FLOAT;
            a->stride = 4 * n;
        } else if (stride % 4 == 0 && stride <= 64) {
            if (strided > 1 && size < stride && copy_structure(ctx, f->shadow.attribs, own + k, nown - k, size, stride, lo, count)) continue;
            size_t bytes = (count - 1) * (size_t)stride + (size_t)size;
            uint8_t *dst = mgl_stream_alloc(ctx, bytes, &b, &off);
            if (!dst) return 0;
            memcpy(dst, src, bytes);
            a->stride = stride;
        } else {
            int out = (size + 3) & ~3;
            uint8_t *dst = mgl_stream_alloc(ctx, count * (size_t)out, &b, &off);
            if (!dst) return 0;
            for (size_t i = 0; i < count; ++i) memcpy(dst + i * (size_t)out, src + i * (size_t)stride, (size_t)size);
            a->stride = out;
        }
        a->buffer = b;
        a->offset = off;
    }
    for (int k = 0; lo && k < MGL_ATTRIBS; ++k) {
        struct mgl_attrib *a = &f->shadow.attribs[k];
        if (a->enabled && a->buffer && a->buffer == v->attribs[k].buffer && !a->divisor)
            a->offset += (uintptr_t)lo * (uintptr_t)(a->stride ? a->stride : mgl_attrib_bytes(a));
    }
    use_shadow(ctx);
    return 1;
}

void mgl_client_arrays_done(struct mgl_ctx *ctx)
{
    struct mgl_ffp *f = ctx->ffp;
    if (!f || !f->shadowed) return;
    ctx->vao = f->shadow_saved;
    f->shadowed = 0;
    ctx->dirty |= MGL_DIRTY_VERTEX | MGL_DIRTY_PIPELINE;
}

/* draws that use few of the vertices between their lowest and highest index */

int mgl_scattered(struct mgl_ctx *ctx, int64_t lo, int64_t hi, GLsizei count)
{
    if (hi - lo < 4 * (int64_t)count + 64 || mgl_draw_counts(ctx)) return 0;
    for (int k = 0; k < MGL_ATTRIBS; ++k)
        if (ctx->vao->attribs[k].enabled && ctx->vao->attribs[k].divisor) return 0;
    return 1;
}

/* Lists the different vertices in picks and turns every index, except UINT32_MAX, into a place in that list. */
GLsizei mgl_pick_vertices(uint32_t *indices, GLsizei count, uint32_t *picks)
{
    unsigned size = 64;
    while (size < 2 * (unsigned)count) size *= 2;
    GLsizei n = 0, *table = calloc(size, sizeof(*table));
    for (GLsizei k = 0; k < count; ++k) {
        uint32_t index = indices[k];
        if (index == UINT32_MAX) continue;
        unsigned at = index * 0x9e3779b1u >> 7 & (size - 1);
        while (table[at] && picks[table[at] - 1] != index) at = (at + 1) & (size - 1);
        if (!table[at]) {
            picks[n] = index;
            table[at] = ++n;
        }
        indices[k] = (uint32_t)table[at] - 1;
    }
    free(table);
    return n;
}

static void copy_vertex(uint8_t *to, const uint8_t *from, int size)
{
    if (size == 4) memcpy(to, from, 4);
    else if (size == 8) memcpy(to, from, 8);
    else if (size == 12) memcpy(to, from, 12);
    else memcpy(to, from, (size_t)size);
}

/* The enabled arrays with only these vertices, whether they lie in buffers or not. */
int mgl_picked_arrays(struct mgl_ctx *ctx, GLint base, const uint32_t *picks, GLsizei count)
{
    struct mgl_ffp *f = ctx->ffp;
    if (!f || f->shadowed || count <= 0) return 0;
    mgl_arrays_readable(ctx);
    f->shadow = *ctx->vao;
    f->shadow.others = NULL;
    f->shadow_saved = ctx->vao;
    unsigned read = mgl_arrays_read(ctx);
    for (int k = 0; k < MGL_ATTRIBS; ++k) {
        struct mgl_attrib *a = &f->shadow.attribs[k];
        if (!a->enabled || !(read >> k & 1)) continue;
        int size = mgl_attrib_bytes(a), n = a->size == GL_BGRA ? 4 : a->size, turned = mgl_attrib_turned(a);
        size_t stride = (size_t)(a->stride ? a->stride : size), out = (size_t)((turned ? 4 * n : size) + 3) & ~(size_t)3, off;
        const uint8_t *from = element(a, 0);
        if (!from) {
            a->enabled = 0;
            continue;
        }
        struct mgl_buffer *b;
        uint8_t *to = mgl_stream_alloc(ctx, (size_t)count * out, &b, &off);
        if (!to) return 0;
        for (GLsizei i = 0; i < count; ++i) {
            size_t at = (size_t)((int64_t)picks[i] + base) * stride;
            uint8_t *dst = to + (size_t)i * out;
            if (a->buffer && a->offset + at + (size_t)size > (size_t)a->buffer->size) memset(dst, 0, out);
            else if (!turned) copy_vertex(dst, from + at, size);
            else for (int c = 0; c < n; ++c) ((float *)dst)[c] = component(from + at, a->type, a->normalized, c);
        }
        if (turned) a->type = GL_FLOAT;
        a->buffer = b;
        a->offset = off;
        a->stride = (GLsizei)out;
    }
    use_shadow(ctx);
    return 1;
}

/* draws in display lists */

static int keep_array(struct mgl_attrib *a, GLint lo, size_t count, const uint32_t *picks, uint8_t **data, size_t *used)
{
    if (!a->enabled) return 1;
    int size = mgl_attrib_bytes(a), n = a->size == GL_BGRA ? 4 : a->size, turned = mgl_attrib_turned(a);
    size_t stride = (size_t)(a->stride ? a->stride : size), out = (size_t)((turned ? 4 * n : size) + 3) & ~(size_t)3;
    const uint8_t *from = element(a, lo);
    size_t last = count - 1;
    for (size_t k = 0; picks && k < count; ++k) last = MAX(k ? last : 0, picks[k]);
    if (!from || (a->buffer && a->offset + ((size_t)lo + last) * stride + (size_t)size > (size_t)a->buffer->size)) {
        a->enabled = 0;
        return 1;
    }
    *data = realloc(*data, *used + count * out);
    if (!*data) return 0;
    for (size_t k = 0; k < count; ++k) {
        uint8_t *to = *data + *used + k * out;
        size_t at = (picks ? picks[k] : k) * stride;
        if (!turned) memcpy(to, from + at, (size_t)size);
        else for (int c = 0; c < n; ++c) ((float *)to)[c] = component(from + at, a->type, a->normalized, c);
    }
    if (turned) a->type = GL_FLOAT;
    a->offset = *used;
    a->stride = (GLsizei)out;
    *used += count * out;
    return 1;
}

static void keep_bytes(struct mgl_ctx *ctx, struct mgl_buffer *b, const void *bytes, size_t size)
{
    if (!size) return;
    b->mtl = [ctx->device newBufferWithBytes:bytes length:size options:MTLResourceStorageModeShared];
    b->data = b->mtl.contents;
    b->size = (GLsizeiptr)size;
}

struct mgl_kept_draw *mgl_keep_draw(struct mgl_ctx *ctx, GLint first, GLsizei count, GLenum type, const void *indices)
{
    struct mgl_kept_draw *d = calloc(1, sizeof(*d));
    d->vao = *ctx->vao;
    d->vao.elements = NULL;
    d->vao.others = NULL;
    d->edge_flags = ctx->ffp->edge_flags;
    d->count = count;
    GLint lo = first;
    uint32_t *picks = NULL;
    size_t n = (size_t)count;
    if (indices) {
        uint32_t *all = malloc(sizeof(uint32_t) * (size_t)count), least = UINT32_MAX, most = 0;
        for (GLsizei k = 0; k < count; ++k) {
            all[k] = fetch_index(indices, type, k);
            least = MIN(least, all[k]);
            most = MAX(most, all[k]);
        }
        for (GLsizei k = 0; k < count; ++k) all[k] -= least;
        n = (size_t)(most - least) + 1;
        if (!ctx->primitive_restart && mgl_scattered(ctx, least, most, count)) {
            picks = malloc(sizeof(uint32_t) * (size_t)count);
            n = (size_t)mgl_pick_vertices(all, count, picks);
        }
        keep_bytes(ctx, &d->indices, all, sizeof(uint32_t) * (size_t)count);
        free(all);
        lo = first + (GLint)least;
        d->indexed = 1;
        d->vao.elements = &d->indices;
    }
    uint8_t *data = NULL;
    size_t used = 0;
    d->nverts = (GLsizei)n;
    for (int k = 0; k < MGL_ATTRIBS; ++k) keep_array(&d->vao.attribs[k], lo, n, picks, &data, &used);
    keep_array(&d->edge_flags, lo, n, picks, &data, &used);
    free(picks);
    keep_bytes(ctx, &d->vertices, data, used);
    free(data);
    for (int k = 0; k < MGL_ATTRIBS; ++k) d->vao.attribs[k].buffer = &d->vertices;
    d->edge_flags.buffer = &d->vertices;
    return d;
}

void mgl_play_draw(struct mgl_ctx *ctx, struct mgl_kept_draw *d)
{
    struct mgl_vao *vao = ctx->vao;
    struct mgl_attrib edges = ctx->ffp->edge_flags;
    ctx->vao = &d->vao;
    ctx->ffp->edge_flags = d->edge_flags;
    ctx->dirty |= MGL_DIRTY_VERTEX | MGL_DIRTY_PIPELINE;
    if (d->indexed) mgl_glDrawElementsInstanced(d->mode, d->count, GL_UNSIGNED_INT, NULL, d->instances);
    else mgl_glDrawArraysInstanced(d->mode, 0, d->count, d->instances);
    ctx->vao = vao;
    ctx->ffp->edge_flags = edges;
    ctx->dirty |= MGL_DIRTY_VERTEX | MGL_DIRTY_PIPELINE;
}

void mgl_free_draw(struct mgl_kept_draw *d)
{
    if (mgl_current && mgl_current->exec) mgl_finish(mgl_current);
    [d->vertices.mtl release];
    [d->indices.mtl release];
    free(d);
}
