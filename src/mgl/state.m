#include "fixed.h"

#include <OpenGL/OpenGL.h>
#include <math.h>
#include <stdarg.h>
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

struct limit {
    GLenum pname;
    int count;
    GLint64 value[16];
    GLfloat fvalue[16];
};

struct profile_info {
    int captured;
    char *strings[4];
    char **extensions;
    int nextensions;
    struct limit *limits;
    int nlimits;
};

static struct profile_info profiles[2];
static pthread_mutex_t capture_lock = PTHREAD_MUTEX_INITIALIZER;

static const GLenum limit_names[] = {
    GL_MAX_TEXTURE_SIZE, GL_MAX_3D_TEXTURE_SIZE, GL_MAX_CUBE_MAP_TEXTURE_SIZE, GL_MAX_ARRAY_TEXTURE_LAYERS,
    GL_MAX_RENDERBUFFER_SIZE, GL_MAX_VIEWPORT_DIMS, GL_MAX_DRAW_BUFFERS, GL_MAX_COLOR_ATTACHMENTS, GL_MAX_SAMPLES,
    GL_MAX_COLOR_TEXTURE_SAMPLES, GL_MAX_DEPTH_TEXTURE_SAMPLES, GL_MAX_INTEGER_SAMPLES, GL_MAX_VERTEX_ATTRIBS,
    GL_MAX_TEXTURE_IMAGE_UNITS, GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS, GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS,
    GL_MAX_GEOMETRY_TEXTURE_IMAGE_UNITS, GL_MAX_VERTEX_UNIFORM_COMPONENTS, GL_MAX_FRAGMENT_UNIFORM_COMPONENTS,
    GL_MAX_GEOMETRY_UNIFORM_COMPONENTS, GL_MAX_UNIFORM_BLOCK_SIZE, GL_MAX_UNIFORM_BUFFER_BINDINGS,
    GL_MAX_VERTEX_UNIFORM_BLOCKS, GL_MAX_FRAGMENT_UNIFORM_BLOCKS, GL_MAX_GEOMETRY_UNIFORM_BLOCKS,
    GL_MAX_COMBINED_UNIFORM_BLOCKS, GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, GL_MAX_VARYING_COMPONENTS,
    GL_MAX_VERTEX_OUTPUT_COMPONENTS, GL_MAX_FRAGMENT_INPUT_COMPONENTS, GL_MAX_GEOMETRY_INPUT_COMPONENTS,
    GL_MAX_GEOMETRY_OUTPUT_COMPONENTS, GL_MAX_ELEMENTS_VERTICES, GL_MAX_ELEMENTS_INDICES, GL_MAX_TEXTURE_LOD_BIAS,
    GL_MAX_TEXTURE_BUFFER_SIZE, GL_MAX_RECTANGLE_TEXTURE_SIZE, GL_MAX_SAMPLE_MASK_WORDS, GL_MAX_CLIP_DISTANCES,
    GL_NUM_COMPRESSED_TEXTURE_FORMATS, GL_SUBPIXEL_BITS, GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, GL_ALIASED_LINE_WIDTH_RANGE,
    GL_SMOOTH_LINE_WIDTH_RANGE, GL_POINT_SIZE_RANGE, GL_MAX_DUAL_SOURCE_DRAW_BUFFERS, GL_MAX_SERVER_WAIT_TIMEOUT,
    GL_MAJOR_VERSION, GL_MINOR_VERSION, GL_CONTEXT_PROFILE_MASK, GL_MAX_COMBINED_VERTEX_UNIFORM_COMPONENTS,
    GL_MAX_COMBINED_FRAGMENT_UNIFORM_COMPONENTS, GL_MAX_VARYING_FLOATS, GL_MAX_VARYING_VECTORS,
    GL_MAX_VERTEX_UNIFORM_VECTORS, GL_MAX_FRAGMENT_UNIFORM_VECTORS, GL_MAX_PROGRAM_TEXEL_OFFSET,
    GL_MIN_PROGRAM_TEXEL_OFFSET, GL_MAX_TRANSFORM_FEEDBACK_SEPARATE_COMPONENTS,
    GL_MAX_TRANSFORM_FEEDBACK_INTERLEAVED_COMPONENTS, GL_MAX_TRANSFORM_FEEDBACK_SEPARATE_ATTRIBS,
    GL_MAX_GEOMETRY_OUTPUT_VERTICES, GL_MAX_GEOMETRY_TOTAL_OUTPUT_COMPONENTS, GL_POINT_SIZE_GRANULARITY,
    GL_LINE_WIDTH_GRANULARITY, GL_SMOOTH_LINE_WIDTH_GRANULARITY, GL_MAX_VIEWPORTS, GL_VIEWPORT_SUBPIXEL_BITS,
    GL_COMPRESSED_TEXTURE_FORMATS, GL_IMPLEMENTATION_COLOR_READ_FORMAT,
    GL_IMPLEMENTATION_COLOR_READ_TYPE, 0x8B4B /* GL_MAX_VERTEX_VARYING_COMPONENTS_EXT */,
    0x84E8 /* GL_MAX_RENDERBUFFER_SIZE_EXT alias */, 0x0D33 /* GL_MAX_TEXTURE_SIZE alias */,
    0x8872 /* GL_MAX_TEXTURE_IMAGE_UNITS */, 0x84E2 /* GL_MAX_TEXTURE_UNITS */, 0x8871 /* GL_MAX_TEXTURE_COORDS */,
    0x0D32 /* GL_MAX_CLIP_PLANES */, 0x0D31 /* GL_MAX_LIGHTS */, 0x0D36 /* GL_MAX_MODELVIEW_STACK_DEPTH */,
    0x8B49 /* GL_MAX_FRAGMENT_UNIFORM_COMPONENTS */, 0x8B4A /* GL_MAX_VERTEX_UNIFORM_COMPONENTS */,
    0x0D50, 0x0D52, 0x0D53, 0x0D54, 0x0D55, 0x0D56, 0x0D57, /* SUBPIXEL/RED/GREEN/BLUE/ALPHA/DEPTH/STENCIL bits */
    0x846D, 0x8A10, 0x86A4, 0x862E, 0x854D, 0x8520, 0x8504, 0x8505, 0x80B3, 0x6091, 0x0D30, 0x0B31, 0x0D37, 0x0D34,
    0x8B4D, 0x8B4C, 0x8869, 0x8DFB, 0x8DFC, 0x8DFD,
    0x8E7D, 0x8E7E, 0x8E7F, 0x8E80, 0x8E81, 0x8E82, 0x8E83, 0x8E84, 0x8E85, 0x8E86, 0x8E89, 0x8E8A, 0x8E1E, 0x8E1F,
    0x886C, 0x886D, /* tessellation */
    0x8E5A, 0x8E5B, 0x8E5C, 0x8E5D, 0x8E5E, 0x8E5F, 0x8E70, 0x8E71, 0x8E72, 0x8DE7, 0x8DE8, /* the rest of OpenGL 4 */
};

/* Metal has no geometry stage. */
static int offered(const char *extension)
{
    return extension && strcmp(extension, "GL_EXT_geometry_shader4") && strcmp(extension, "GL_ARB_geometry_shader4");
}

void mgl_capture_limits(int core)
{
    pthread_mutex_lock(&capture_lock);
    struct profile_info *p = &profiles[core ? 1 : 0];
    if (p->captured) {
        pthread_mutex_unlock(&capture_lock);
        return;
    }
    const GLenum strings[4] = {GL_VENDOR, GL_RENDERER, GL_VERSION, GL_SHADING_LANGUAGE_VERSION};
    for (int k = 0; k < 4; ++k) {
        const char *s = (const char *)glGetString(strings[k]);
        p->strings[k] = strdup(s ? s : "");
    }
    GLint n = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &n);
    if (glGetError() == GL_NO_ERROR && n > 0) {
        p->extensions = calloc((size_t)n, sizeof(char *));
        for (GLint k = 0; k < n; ++k) {
            const char *e = (const char *)glGetStringi(GL_EXTENSIONS, (GLuint)k);
            if (offered(e)) p->extensions[p->nextensions++] = strdup(e);
        }
    } else {
        const char *all = (const char *)glGetString(GL_EXTENSIONS);
        if (all) {
            char *copy = strdup(all);
            int cap = 64;
            p->extensions = calloc((size_t)cap, sizeof(char *));
            for (char *tok = strtok(copy, " "); tok; tok = strtok(NULL, " ")) {
                if (!offered(tok)) continue;
                if (p->nextensions == cap) p->extensions = realloc(p->extensions, sizeof(char *) * (size_t)(cap *= 2));
                p->extensions[p->nextensions++] = strdup(tok);
            }
            free(copy);
        }
    }
    glGetError();
    if (!core) mgl_arb_capture_limits();
    size_t count = sizeof(limit_names) / sizeof(limit_names[0]);
    p->limits = calloc(count, sizeof(struct limit));
    for (size_t k = 0; k < count; ++k) {
        GLint64 v[32] = {0};
        GLfloat f[32] = {0};
        glGetInteger64v(limit_names[k], v);
        if (glGetError() != GL_NO_ERROR) continue;
        glGetFloatv(limit_names[k], f);
        glGetError();
        struct limit *l = &p->limits[p->nlimits++];
        l->pname = limit_names[k];
        l->count = 1;
        if (l->pname == GL_MAX_VIEWPORT_DIMS || l->pname == GL_ALIASED_LINE_WIDTH_RANGE ||
            l->pname == GL_SMOOTH_LINE_WIDTH_RANGE || l->pname == GL_POINT_SIZE_RANGE || l->pname == 0x846D ||
            l->pname == 0x8A10)
            l->count = 2;
        if (l->pname == GL_COMPRESSED_TEXTURE_FORMATS) {
            GLint formats = 0;
            glGetIntegerv(GL_NUM_COMPRESSED_TEXTURE_FORMATS, &formats);
            l->count = formats < 0 ? 0 : formats > 16 ? 16 : formats;
        }
        for (int j = 0; j < 16; ++j) {
            l->value[j] = v[j];
            l->fvalue[j] = f[j];
        }
    }
    p->captured = 1;
    pthread_mutex_unlock(&capture_lock);
}

static struct profile_info *profile(struct mgl_ctx *ctx)
{
    struct profile_info *p = &profiles[ctx->core ? 1 : 0];
    return p->captured ? p : &profiles[ctx->core ? 0 : 1];
}

static const struct limit *find_limit(struct mgl_ctx *ctx, GLenum pname)
{
    struct profile_info *p = profile(ctx);
    for (int k = 0; k < p->nlimits; ++k)
        if (p->limits[k].pname == pname) return &p->limits[k];
    return NULL;
}

const GLubyte *mgl_glGetString(GLenum name)
{
    CTXV(NULL);
    struct profile_info *p = profile(ctx);
    static char *joined[2];
    switch (name) {
    case GL_VENDOR: return (const GLubyte *)p->strings[0];
    case GL_RENDERER: return (const GLubyte *)p->strings[1];
    case GL_VERSION: return (const GLubyte *)p->strings[2];
    case GL_SHADING_LANGUAGE_VERSION: return (const GLubyte *)p->strings[3];
    case 0x8874: return (const GLubyte *)mgl_arb_error_string(ctx);
    case GL_EXTENSIONS: {
        if (ctx->core) {
            mgl_error(ctx, GL_INVALID_ENUM);
            return NULL;
        }
        int which = ctx->core ? 1 : 0;
        if (!joined[which]) {
            size_t size = 1;
            for (int k = 0; k < p->nextensions; ++k) size += strlen(p->extensions[k]) + 1;
            char *s = calloc(1, size);
            for (int k = 0; k < p->nextensions; ++k) {
                strcat(s, p->extensions[k]);
                strcat(s, " ");
            }
            joined[which] = s;
        }
        return (const GLubyte *)joined[which];
    }
    default:
        mgl_error(ctx, GL_INVALID_ENUM);
        return NULL;
    }
}

const GLubyte *mgl_glGetStringi(GLenum name, GLuint index)
{
    CTXV(NULL);
    struct profile_info *p = profile(ctx);
    if (name != GL_EXTENSIONS || index >= (GLuint)p->nextensions) {
        mgl_error(ctx, name != GL_EXTENSIONS ? GL_INVALID_ENUM : GL_INVALID_VALUE);
        return NULL;
    }
    return (const GLubyte *)p->extensions[index];
}

GLenum mgl_glGetError(void)
{
    CTXV(GL_NO_ERROR);
    GLenum e = ctx->error;
    ctx->error = GL_NO_ERROR;
    return e;
}

static int *flag(struct mgl_ctx *ctx, GLenum cap, unsigned *dirty)
{
    *dirty = 0;
    switch (cap) {
    case GL_SCISSOR_TEST: *dirty = MGL_DIRTY_SCISSOR; return &ctx->scissor_test;
    case GL_CULL_FACE: *dirty = MGL_DIRTY_RASTER; return &ctx->cull;
    case GL_DEPTH_TEST: *dirty = MGL_DIRTY_DEPTH; return &ctx->depth_test;
    case GL_STENCIL_TEST: *dirty = MGL_DIRTY_DEPTH; return &ctx->stencil_test;
    case GL_POLYGON_OFFSET_FILL: *dirty = MGL_DIRTY_RASTER; return &ctx->polygon_offset_fill;
    case GL_POLYGON_OFFSET_LINE: *dirty = MGL_DIRTY_RASTER; return &ctx->polygon_offset_line;
    case GL_POLYGON_OFFSET_POINT: *dirty = MGL_DIRTY_RASTER; return &ctx->polygon_offset_point;
    case 0x8890: return ctx->ffp ? &ctx->depth_bounds_test : NULL;
    case GL_SAMPLE_ALPHA_TO_COVERAGE: *dirty = MGL_DIRTY_PIPELINE; return &ctx->sample_alpha;
    case GL_MULTISAMPLE: *dirty = MGL_DIRTY_PIPELINE; return &ctx->multisample;
    case GL_DEPTH_CLAMP: *dirty = MGL_DIRTY_RASTER; return &ctx->depth_clamp;
    case GL_RASTERIZER_DISCARD: return &ctx->rasterizer_discard;
    case GL_FRAMEBUFFER_SRGB: *dirty = MGL_DIRTY_PIPELINE; return &ctx->framebuffer_srgb;
    case GL_PRIMITIVE_RESTART: return &ctx->primitive_restart;
    case GL_COLOR_LOGIC_OP: return ctx->ffp ? NULL : &ctx->logic_on;
    case GL_DITHER: return &ctx->dither;
    case GL_SAMPLE_MASK: *dirty = MGL_DIRTY_PIPELINE; return &ctx->sample_mask_on;
    case GL_PROGRAM_POINT_SIZE: return &ctx->program_point_size;
    case GL_LINE_SMOOTH: return &ctx->line_smooth;
    case GL_POLYGON_SMOOTH: return &ctx->polygon_smooth;
    case 0x8620: *dirty = MGL_DIRTY_PIPELINE; return &ctx->arb_enabled[MGL_VERTEX];
    case 0x8804: *dirty = MGL_DIRTY_PIPELINE; return &ctx->arb_enabled[MGL_FRAGMENT];
    case 0x8643: return &ctx->vertex_two_side;
    case GL_SAMPLE_COVERAGE: *dirty = MGL_DIRTY_PIPELINE; return &ctx->sample_coverage;
    case GL_SAMPLE_ALPHA_TO_ONE: *dirty = MGL_DIRTY_PIPELINE; return &ctx->sample_alpha_one;
    case 0x8910 /* GL_STENCIL_TEST_TWO_SIDE_EXT */: *dirty = MGL_DIRTY_DEPTH | MGL_DIRTY_STENCIL_REF; return &ctx->stencil_two_side;
    default: return NULL;
    }
}

GLboolean mgl_glIsEnabled(GLenum cap);

static void set_cap(GLenum cap, GLuint index, int indexed, int on)
{
    CTX;
    if (!indexed && mgl_list_compiling(ctx)) {
        float a = (float)cap;
        if (mgl_list_record(ctx, on ? MGL_OP_ENABLE : MGL_OP_DISABLE, &a, 1)) return;
    }
    if (indexed) MGL_LISTS(set_cap(cap, index, 1, on));
    if (ctx->imm_pending && (indexed || !mgl_glIsEnabled(cap) != !on)) mgl_imm_sync();
    if (cap == GL_BLEND) {
        if (indexed) {
            if (index >= MGL_DRAW_BUFFERS) {
                mgl_error(ctx, GL_INVALID_VALUE);
                return;
            }
            ctx->blend[index].enabled = on;
        } else {
            for (int k = 0; k < MGL_DRAW_BUFFERS; ++k) ctx->blend[k].enabled = on;
        }
        ctx->dirty |= MGL_DIRTY_PIPELINE;
        return;
    }
    if (indexed && index && index < 16 && cap == GL_SCISSOR_TEST) return;
    unsigned dirty;
    int *f = flag(ctx, cap, &dirty);
    if (!f && ctx->ffp && mgl_ffp_cap(ctx, cap, on)) return;
    if (!f) {
        if (cap == GL_TEXTURE_CUBE_MAP_SEAMLESS || cap == GL_CLIP_DISTANCE0 || (cap > GL_CLIP_DISTANCE0 && cap <= GL_CLIP_DISTANCE0 + 7))
            return;
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (*f != on) {
        *f = on;
        ctx->dirty |= dirty;
        if (cap == GL_FRAMEBUFFER_SRGB) ctx->pass_dirty = 1;
        if (f == &ctx->stencil_two_side) ctx->stencil_back = on ? 2 : 1;
        if (cap == 0x8620 || cap == 0x8804) mgl_arb_enable_changed(ctx);
        if (cap == 0x8643 || cap == GL_COLOR_LOGIC_OP || cap == GL_LINE_SMOOTH) mgl_variants_changed(ctx);
    }
}

void mgl_glEnable(GLenum cap) { set_cap(cap, 0, 0, 1); }
void mgl_glDisable(GLenum cap) { set_cap(cap, 0, 0, 0); }
void mgl_glEnablei(GLenum cap, GLuint index) { set_cap(cap, index, 1, 1); }
void mgl_glDisablei(GLenum cap, GLuint index) { set_cap(cap, index, 1, 0); }
void mgl_glEnableIndexedEXT(GLenum cap, GLuint index) { set_cap(cap, index, 1, 1); }
void mgl_glDisableIndexedEXT(GLenum cap, GLuint index) { set_cap(cap, index, 1, 0); }

GLboolean mgl_glIsEnabled(GLenum cap)
{
    CTXV(GL_FALSE);
    if (cap == GL_BLEND) return (GLboolean)ctx->blend[0].enabled;
    unsigned dirty;
    int *f = flag(ctx, cap, &dirty);
    GLboolean legacy;
    if (!f && ctx->ffp && mgl_ffp_is_enabled(ctx, cap, &legacy)) return legacy;
    if (!f) {
        if (cap != GL_TEXTURE_CUBE_MAP_SEAMLESS && (cap < GL_CLIP_DISTANCE0 || cap > GL_CLIP_DISTANCE0 + 7)) mgl_error(ctx, GL_INVALID_ENUM);
        return GL_FALSE;
    }
    return (GLboolean)(*f != 0);
}

GLboolean mgl_glIsEnabledi(GLenum cap, GLuint index)
{
    CTXV(GL_FALSE);
    if (cap == GL_BLEND && index < MGL_DRAW_BUFFERS) return (GLboolean)ctx->blend[index].enabled;
    return mgl_glIsEnabled(cap);
}

GLboolean mgl_glIsEnabledIndexedEXT(GLenum cap, GLuint index)
{
    CTXV(GL_FALSE);
    if (cap == GL_BLEND && index < MGL_DRAW_BUFFERS) return (GLboolean)ctx->blend[index].enabled;
    mgl_error(ctx, cap == GL_BLEND ? GL_INVALID_VALUE : GL_INVALID_ENUM);
    return GL_FALSE;
}

void mgl_glViewport(GLint x, GLint y, GLsizei w, GLsizei h)
{
    MGL_LISTS(mgl_glViewport(x, y, w, h));
    CTX;
    if (w < 0 || h < 0) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (ctx->full_view) mgl_fill_view(ctx);
    ctx->viewport[0] = x;
    ctx->viewport[1] = y;
    ctx->viewport[2] = w;
    ctx->viewport[3] = h;
    ctx->dirty |= MGL_DIRTY_VIEWPORT;
}

void mgl_glDepthRange(GLclampd n, GLclampd f)
{
    MGL_LISTS(mgl_glDepthRange(n, f));
    CTX;
    ctx->depth_range[0] = n < 0 ? 0 : n > 1 ? 1 : n;
    ctx->depth_range[1] = f < 0 ? 0 : f > 1 ? 1 : f;
    ctx->dirty |= MGL_DIRTY_VIEWPORT;
}

void mgl_glDepthBoundsEXT(GLclampd least, GLclampd most)
{
    MGL_LISTS(mgl_glDepthBoundsEXT(least, most));
    CTX;
    if (least > most) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    ctx->depth_bounds[0] = least < 0 ? 0 : least > 1 ? 1 : least;
    ctx->depth_bounds[1] = most < 0 ? 0 : most > 1 ? 1 : most;
}

void mgl_glDepthRangef(GLclampf n, GLclampf f) { mgl_glDepthRange(n, f); }

void mgl_glScissor(GLint x, GLint y, GLsizei w, GLsizei h)
{
    MGL_LISTS(mgl_glScissor(x, y, w, h));
    CTX;
    if (w < 0 || h < 0) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (ctx->full_view) mgl_fill_view(ctx);
    ctx->scissor[0] = x;
    ctx->scissor[1] = y;
    ctx->scissor[2] = w;
    ctx->scissor[3] = h;
    ctx->dirty |= MGL_DIRTY_SCISSOR;
}

/* Only a geometry shader can choose another viewport than the first, and Metal has none. */
static int first_viewport(GLuint index, GLsizei count)
{
    if (index < 16 && count >= 0 && index + (GLuint)count <= 16) return index == 0 && count > 0;
    CTXV(0);
    mgl_error(ctx, GL_INVALID_VALUE);
    return 0;
}

void mgl_glViewportIndexedf(GLuint index, GLfloat x, GLfloat y, GLfloat w, GLfloat h)
{
    if (first_viewport(index, 1)) mgl_glViewport((GLint)lroundf(x), (GLint)lroundf(y), (GLsizei)lroundf(w), (GLsizei)lroundf(h));
}
void mgl_glViewportArrayv(GLuint first, GLsizei count, const GLfloat *v)
{
    if (first_viewport(first, count)) mgl_glViewportIndexedf(0, v[0], v[1], v[2], v[3]);
}
void mgl_glViewportIndexedfv(GLuint index, const GLfloat *v) { mgl_glViewportArrayv(index, 1, v); }

void mgl_glScissorIndexed(GLuint index, GLint x, GLint y, GLsizei w, GLsizei h)
{
    if (first_viewport(index, 1)) mgl_glScissor(x, y, w, h);
}
void mgl_glScissorArrayv(GLuint first, GLsizei count, const GLint *v)
{
    if (first_viewport(first, count)) mgl_glScissor(v[0], v[1], v[2], v[3]);
}
void mgl_glScissorIndexedv(GLuint index, const GLint *v) { mgl_glScissorArrayv(index, 1, v); }

void mgl_glDepthRangeIndexed(GLuint index, GLclampd n, GLclampd f)
{
    if (first_viewport(index, 1)) mgl_glDepthRange(n, f);
}
void mgl_glDepthRangeArrayv(GLuint first, GLsizei count, const GLclampd *v)
{
    if (first_viewport(first, count)) mgl_glDepthRange(v[0], v[1]);
}

void mgl_glCullFace(GLenum mode)
{
    MGL_LISTS(mgl_glCullFace(mode));
    CTX;
    ctx->cull_face = mode;
    ctx->dirty |= MGL_DIRTY_RASTER;
}

void mgl_glFrontFace(GLenum mode)
{
    MGL_LISTS(mgl_glFrontFace(mode));
    CTX;
    ctx->front_face = mode;
    ctx->dirty |= MGL_DIRTY_RASTER;
}

void mgl_glPolygonMode(GLenum face, GLenum mode)
{
    MGL_LISTS(mgl_glPolygonMode(face, mode));
    CTX;
    if (face != GL_BACK) ctx->polygon_mode = mode;
    if (face != GL_FRONT) ctx->polygon_mode_back = mode;
    ctx->dirty |= MGL_DIRTY_RASTER;
    if (ctx->ffp) mgl_variants_changed(ctx);
}

void mgl_glPolygonOffset(GLfloat factor, GLfloat units)
{
    MGL_LISTS(mgl_glPolygonOffset(factor, units));
    CTX;
    ctx->polygon_factor = factor;
    ctx->polygon_units = units;
    ctx->dirty |= MGL_DIRTY_RASTER;
}

void mgl_glLineWidth(GLfloat w)
{
    CTX;
    if (mgl_list_compiling(ctx) && mgl_list_record(ctx, MGL_OP_LINE_WIDTH, &w, 1)) return;
    if (w <= 0) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    int changed = (w >= 1.5f) != (ctx->line_width >= 1.5f);
    ctx->line_width = w;
    if (changed) mgl_variants_changed(ctx);
}

void mgl_glPointSize(GLfloat s)
{
    CTX;
    if (mgl_list_compiling(ctx) && mgl_list_record(ctx, MGL_OP_POINT_SIZE, &s, 1)) return;
    if (s <= 0) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    ctx->point_size = s;
    if (ctx->points_variant) ctx->dirty |= MGL_DIRTY_PIPELINE;
}

void mgl_glProvokingVertex(GLenum mode)
{
    MGL_LISTS(mgl_glProvokingVertex(mode));
    CTX;
    ctx->provoking = mode;
    ctx->dirty |= MGL_DIRTY_RASTER;
}

void mgl_glProvokingVertexEXT(GLenum mode) { mgl_glProvokingVertex(mode); }

void mgl_glTextureBarrierNV(void)
{
    CTX;
    ctx->texture_barrier = 1;
}

void mgl_glSampleMaski(GLuint index, GLbitfield mask)
{
    CTX;
    if (index == 0) ctx->sample_mask = mask;
    ctx->dirty |= MGL_DIRTY_PIPELINE;
}

void mgl_glSampleCoverage(GLclampf value, GLboolean invert)
{
    CTX;
    const float a[2] = {value, invert};
    if (mgl_list_compiling(ctx) && mgl_list_record(ctx, MGL_OP_SAMPLE_COVERAGE, a, 2)) return;
    ctx->coverage_value = value > 0 ? value < 1 ? value : 1 : 0;
    ctx->coverage_invert = invert != 0;
    ctx->dirty |= MGL_DIRTY_PIPELINE;
}

void mgl_glLogicOp(GLenum op)
{
    MGL_LISTS(mgl_glLogicOp(op));
    CTX;
    if (op < GL_CLEAR || op > GL_SET) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    ctx->logic_op = op;
    if (ctx->ffp) ctx->ffp->s.logic_op = op;
    if (ctx->logic_on) mgl_variants_changed(ctx);
}

void mgl_glHint(GLenum target, GLenum mode)
{
    MGL_LISTS(mgl_glHint(target, mode));
    CTX;
    void mgl_ffp_hint(struct mgl_ctx *ctx, GLenum target, GLenum mode);
    mgl_ffp_hint(ctx, target, mode);
}

void mgl_glDepthFunc(GLenum func)
{
    MGL_LISTS(mgl_glDepthFunc(func));
    CTX;
    ctx->depth_func = func;
    ctx->dirty |= MGL_DIRTY_DEPTH;
}

void mgl_glDepthMask(GLboolean flag)
{
    CTX;
    float a = flag;
    if (mgl_list_compiling(ctx) && mgl_list_record(ctx, MGL_OP_DEPTH_MASK, &a, 1)) return;
    ctx->depth_mask = flag;
    ctx->dirty |= MGL_DIRTY_DEPTH;
}

enum { ACTIVE_FACE = 0 };

/* The states a call changes: 0 is the front, 1 the back and 2 the back of EXT_stencil_two_side. */
static unsigned stencil_faces(struct mgl_ctx *ctx, GLenum face)
{
    if (face == ACTIVE_FACE) return ctx->active_stencil_face == GL_BACK ? 4 : 3;
    return face == GL_FRONT ? 1 : face == GL_BACK ? 2 : 3;
}

void mgl_glActiveStencilFaceEXT(GLenum face)
{
    CTX;
    if (face != GL_FRONT && face != GL_BACK) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    const float a = (float)face;
    if (mgl_list_compiling(ctx) && mgl_list_record(ctx, MGL_OP_STENCIL_FACE, &a, 1)) return;
    ctx->active_stencil_face = face;
}

static void stencil_func(GLenum face, GLenum func, GLint ref, GLuint mask)
{
    CTX;
    MGL_LISTS(stencil_func(face, func, ref, mask));
    unsigned faces = stencil_faces(ctx, face);
    for (int k = 0; k < 3; ++k) {
        if (!(faces >> k & 1)) continue;
        ctx->stencil[k].func = func;
        ctx->stencil[k].ref = ref;
        ctx->stencil[k].mask = mask;
    }
    ctx->dirty |= MGL_DIRTY_DEPTH | MGL_DIRTY_STENCIL_REF;
}

void mgl_glStencilFunc(GLenum func, GLint ref, GLuint mask) { stencil_func(ACTIVE_FACE, func, ref, mask); }
void mgl_glStencilFuncSeparate(GLenum face, GLenum func, GLint ref, GLuint mask) { stencil_func(face, func, ref, mask); }
void mgl_glStencilFuncSeparateATI(GLenum front, GLenum back, GLint ref, GLuint mask)
{
    stencil_func(GL_FRONT, front, ref, mask);
    stencil_func(GL_BACK, back, ref, mask);
}

static void stencil_op(GLenum face, GLenum fail, GLenum zfail, GLenum zpass)
{
    CTX;
    MGL_LISTS(stencil_op(face, fail, zfail, zpass));
    unsigned faces = stencil_faces(ctx, face);
    for (int k = 0; k < 3; ++k) {
        if (!(faces >> k & 1)) continue;
        ctx->stencil[k].fail = fail;
        ctx->stencil[k].zfail = zfail;
        ctx->stencil[k].zpass = zpass;
    }
    ctx->dirty |= MGL_DIRTY_DEPTH;
}

void mgl_glStencilOp(GLenum fail, GLenum zfail, GLenum zpass) { stencil_op(ACTIVE_FACE, fail, zfail, zpass); }
void mgl_glStencilOpSeparate(GLenum face, GLenum fail, GLenum zfail, GLenum zpass) { stencil_op(face, fail, zfail, zpass); }
void mgl_glStencilOpSeparateATI(GLenum face, GLenum fail, GLenum zfail, GLenum zpass) { stencil_op(face, fail, zfail, zpass); }

static void stencil_mask(GLenum face, GLuint mask)
{
    CTX;
    MGL_LISTS(stencil_mask(face, mask));
    unsigned faces = stencil_faces(ctx, face);
    for (int k = 0; k < 3; ++k)
        if (faces >> k & 1) ctx->stencil[k].writemask = mask;
    ctx->dirty |= MGL_DIRTY_DEPTH;
}

void mgl_glStencilMask(GLuint mask) { stencil_mask(ACTIVE_FACE, mask); }
void mgl_glStencilMaskSeparate(GLenum face, GLuint mask) { stencil_mask(face, mask); }

void mgl_glBlendColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a)
{
    MGL_LISTS(mgl_glBlendColor(r, g, b, a));
    CTX;
    ctx->blend_color[0] = r;
    ctx->blend_color[1] = g;
    ctx->blend_color[2] = b;
    ctx->blend_color[3] = a;
    ctx->dirty |= MGL_DIRTY_BLEND_COLOR;
}

static void blend_eq(int index, GLenum rgb, GLenum alpha)
{
    CTX;
    for (int k = 0; k < MGL_DRAW_BUFFERS; ++k) {
        if (index >= 0 && k != index) continue;
        ctx->blend[k].eq_rgb = rgb;
        ctx->blend[k].eq_alpha = alpha;
    }
    ctx->dirty |= MGL_DIRTY_PIPELINE;
}

static void blend_func(int index, GLenum sr, GLenum dr, GLenum sa, GLenum da)
{
    CTX;
    for (int k = 0; k < MGL_DRAW_BUFFERS; ++k) {
        if (index >= 0 && k != index) continue;
        ctx->blend[k].src_rgb = sr;
        ctx->blend[k].dst_rgb = dr;
        ctx->blend[k].src_alpha = sa;
        ctx->blend[k].dst_alpha = da;
    }
    ctx->dirty |= MGL_DIRTY_PIPELINE;
}

void mgl_glBlendEquation(GLenum mode) { MGL_LISTS(mgl_glBlendEquation(mode)); blend_eq(-1, mode, mode); }
void mgl_glBlendEquationSeparate(GLenum rgb, GLenum alpha) { MGL_LISTS(mgl_glBlendEquationSeparate(rgb, alpha)); blend_eq(-1, rgb, alpha); }
void mgl_glBlendEquationSeparateEXT(GLenum rgb, GLenum alpha) { MGL_LISTS(mgl_glBlendEquationSeparateEXT(rgb, alpha)); blend_eq(-1, rgb, alpha); }
void mgl_glBlendEquationi(GLuint buf, GLenum mode) { blend_eq((int)buf, mode, mode); }
void mgl_glBlendEquationSeparatei(GLuint buf, GLenum rgb, GLenum alpha) { blend_eq((int)buf, rgb, alpha); }
void mgl_glBlendFunc(GLenum s, GLenum d)
{
    struct mgl_ctx *ctx = mgl_current;
    float a[2] = {(float)s, (float)d};
    if (ctx && mgl_list_compiling(ctx) && mgl_list_record(ctx, MGL_OP_BLEND_FUNC, a, 2)) return;
    if (ctx && ctx->imm_pending)
        for (int k = 0; k < MGL_DRAW_BUFFERS; ++k)
            if (ctx->blend[k].src_rgb != s || ctx->blend[k].dst_rgb != d || ctx->blend[k].src_alpha != s || ctx->blend[k].dst_alpha != d) {
                mgl_imm_sync();
                break;
            }
    blend_func(-1, s, d, s, d);
}
void mgl_glBlendFuncSeparate(GLenum sr, GLenum dr, GLenum sa, GLenum da) { MGL_LISTS(mgl_glBlendFuncSeparate(sr, dr, sa, da)); blend_func(-1, sr, dr, sa, da); }
void mgl_glBlendFuncSeparateEXT(GLenum sr, GLenum dr, GLenum sa, GLenum da) { MGL_LISTS(mgl_glBlendFuncSeparateEXT(sr, dr, sa, da)); blend_func(-1, sr, dr, sa, da); }
void mgl_glBlendFunci(GLuint buf, GLenum s, GLenum d) { blend_func((int)buf, s, d, s, d); }
void mgl_glBlendFuncSeparatei(GLuint buf, GLenum sr, GLenum dr, GLenum sa, GLenum da) { blend_func((int)buf, sr, dr, sa, da); }

void mgl_glColorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a)
{
    CTX;
    float args[4] = {r, g, b, a};
    if (mgl_list_compiling(ctx) && mgl_list_record(ctx, MGL_OP_COLOR_MASK, args, 4)) return;
    uint8_t m = (uint8_t)((r ? 1 : 0) | (g ? 2 : 0) | (b ? 4 : 0) | (a ? 8 : 0));
    for (int k = 0; k < MGL_DRAW_BUFFERS; ++k) ctx->blend[k].mask = m;
    ctx->dirty |= MGL_DIRTY_PIPELINE;
}

void mgl_glColorMaski(GLuint index, GLboolean r, GLboolean g, GLboolean b, GLboolean a)
{
    MGL_LISTS(mgl_glColorMaski(index, r, g, b, a));
    CTX;
    if (index >= MGL_DRAW_BUFFERS) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    ctx->blend[index].mask = (uint8_t)((r ? 1 : 0) | (g ? 2 : 0) | (b ? 4 : 0) | (a ? 8 : 0));
    ctx->dirty |= MGL_DIRTY_PIPELINE;
}

void mgl_glColorMaskIndexedEXT(GLuint index, GLboolean r, GLboolean g, GLboolean b, GLboolean a)
{
    mgl_glColorMaski(index, r, g, b, a);
}

void mgl_glClearColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a)
{
    MGL_LISTS(mgl_glClearColor(r, g, b, a));
    CTX;
    ctx->clear_color[0] = r;
    ctx->clear_color[1] = g;
    ctx->clear_color[2] = b;
    ctx->clear_color[3] = a;
    ctx->clear_is_integer = 0;
}

void mgl_glClearColorIiEXT(GLint r, GLint g, GLint b, GLint a)
{
    CTX;
    const GLint v[4] = {r, g, b, a};
    float words[4];
    memcpy(words, v, sizeof(words));
    if (mgl_list_compiling(ctx) && mgl_list_record(ctx, MGL_OP_CLEAR_INTEGER, words, 4)) return;
    memcpy(ctx->clear_integer, v, sizeof(v));
    ctx->clear_is_integer = 1;
}

void mgl_glClearColorIuiEXT(GLuint r, GLuint g, GLuint b, GLuint a) { mgl_glClearColorIiEXT((GLint)r, (GLint)g, (GLint)b, (GLint)a); }

void mgl_glClearDepth(GLclampd d)
{
    MGL_LISTS(mgl_glClearDepth(d));
    CTX;
    ctx->clear_depth = d < 0 ? 0 : d > 1 ? 1 : d;
}

void mgl_glClearDepthf(GLclampf d) { mgl_glClearDepth(d); }

void mgl_glClearStencil(GLint s)
{
    MGL_LISTS(mgl_glClearStencil(s));
    CTX;
    ctx->clear_stencil = s;
}

void mgl_glPixelStorei(GLenum pname, GLint param)
{
    CTX;
    switch (pname) {
    case GL_PACK_ALIGNMENT: ctx->pack_alignment = param; break;
    case GL_UNPACK_ALIGNMENT: ctx->unpack_alignment = param; break;
    case GL_UNPACK_ROW_LENGTH: ctx->unpack_row_length = param; break;
    case GL_UNPACK_IMAGE_HEIGHT: ctx->unpack_image_height = param; break;
    case GL_UNPACK_SKIP_ROWS: ctx->unpack_skip_rows = param; break;
    case GL_UNPACK_SKIP_PIXELS: ctx->unpack_skip_pixels = param; break;
    case GL_UNPACK_SKIP_IMAGES: ctx->unpack_skip_images = param; break;
    case GL_PACK_ROW_LENGTH: ctx->pack_row_length = param; break;
    case GL_PACK_SKIP_ROWS: ctx->pack_skip_rows = param; break;
    case GL_PACK_SKIP_PIXELS: ctx->pack_skip_pixels = param; break;
    case GL_PACK_IMAGE_HEIGHT: ctx->pack_image_height = param; break;
    case GL_PACK_SKIP_IMAGES: ctx->pack_skip_images = param; break;
    case GL_PACK_LSB_FIRST: ctx->pack_lsb = param != 0; break;
    case GL_UNPACK_LSB_FIRST: ctx->unpack_lsb = param != 0; break;
    case GL_UNPACK_CLIENT_STORAGE_APPLE: ctx->unpack_client_storage = param != 0; break;
    case GL_PACK_SWAP_BYTES:
        ctx->pack_swap = param != 0;
        ctx->transfer_touched |= param != 0;
        break;
    case GL_UNPACK_SWAP_BYTES: ctx->unpack_swap = param != 0; break;
    default: break;
    }
}

void mgl_glPixelStoref(GLenum pname, GLfloat param) { mgl_glPixelStorei(pname, (GLint)param); }

void mgl_glPrimitiveRestartIndex(GLuint index)
{
    CTX;
    ctx->primitive_restart_index = index;
}

void mgl_glClampColor(GLenum target, GLenum clamp)
{
    MGL_LISTS(mgl_glClampColor(target, clamp));
    CTX;
    if (target < 0x891A /* GL_CLAMP_VERTEX_COLOR */ || target > 0x891C || (clamp != GL_TRUE && clamp != GL_FALSE && clamp != GL_FIXED_ONLY)) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (target == 0x891A) ctx->clamp_vertex_color = clamp != GL_FALSE;
    ctx->clamp_color[target - 0x891A] = clamp;
}

void mgl_glClampColorARB(GLenum target, GLenum clamp) { mgl_glClampColor(target, clamp); }

void s32_gl_flushed(void);

void mgl_glFlush(void)
{
    CTX;
    if (ctx->load.pending && !ctx->pass_open) mgl_ensure_pass(ctx);
    mgl_flush(ctx);
    s32_gl_flushed();
}

void mgl_glFinish(void)
{
    CTX;
    mgl_finish(ctx);
    s32_gl_flushed();
}

enum { V_INT, V_FLOAT, V_BOOL };

struct value {
    int kind, count;
    GLint64 i[16];
    GLdouble f[16];
};

static void put_i(struct value *v, int n, ...)
{
    va_list ap;
    va_start(ap, n);
    v->kind = V_INT;
    v->count = n;
    for (int k = 0; k < n; ++k) {
        v->i[k] = va_arg(ap, GLint64);
        v->f[k] = (GLdouble)v->i[k];
    }
    va_end(ap);
}

static void put_f(struct value *v, int n, const GLdouble *f)
{
    v->kind = V_FLOAT;
    v->count = n;
    for (int k = 0; k < n; ++k) {
        v->f[k] = f[k];
        v->i[k] = (GLint64)(f[k] < 0 ? f[k] - 0.5 : f[k] + 0.5);
    }
}

static GLint64 name_of_buffer(struct mgl_buffer *b) { return b ? b->name : 0; }
static GLint64 name_of_texture(struct mgl_texture *t) { return t ? t->name : 0; }

static int unit_slot(GLenum binding)
{
    switch (binding) {
    case GL_TEXTURE_BINDING_1D: return 0;
    case GL_TEXTURE_BINDING_2D: return 1;
    case GL_TEXTURE_BINDING_3D: return 2;
    case GL_TEXTURE_BINDING_CUBE_MAP: return 3;
    case GL_TEXTURE_BINDING_RECTANGLE: return 4;
    case GL_TEXTURE_BINDING_2D_ARRAY: return 5;
    case GL_TEXTURE_BINDING_BUFFER: return 6;
    case GL_TEXTURE_BINDING_2D_MULTISAMPLE: return 7;
    default: return -1;
    }
}

/* what stays the same here: hints, conveniences of one card maker, buffers past the last one */
static const struct {
    GLenum name;
    int count, value[4];
} legacy_values[] = {
    {0x808C /* GL_EDGE_FLAG_ARRAY_STRIDE */, 1, {0}}, {0x80F0 /* GL_CLIP_VOLUME_CLIPPING_HINT_EXT */, 1, {GL_DONT_CARE}},
    {0x81A8 /* GL_ARRAY_ELEMENT_LOCK_FIRST_EXT */, 1, {0}}, {0x81A9, 1, {0}}, {0x8534 /* GL_MULTISAMPLE_FILTER_HINT_NV */, 1, {GL_DONT_CARE}},
    {0x855A /* GL_FOG_DISTANCE_MODE_NV */, 1, {0x855C}}, {0x85B0 /* GL_LIGHT_MODEL_SPECULAR_VECTOR_APPLE */, 1, {0}},
    {0x8820 /* GL_RGBA_FLOAT_MODE_ARB */, 1, {0}}, {0x882D /* GL_DRAW_BUFFER8 */, 1, {0}}, {0x882E, 1, {0}}, {0x882F, 1, {0}}, {0x8830, 1, {0}},
    {0x8831, 1, {0}}, {0x8832, 1, {0}}, {0x8833, 1, {0}}, {0x8834, 1, {0}}, {0x8863 /* GL_POINT_SPRITE_R_MODE_NV */, 1, {0}},
    {0x889B /* GL_EDGE_FLAG_ARRAY_BUFFER_BINDING */, 1, {0}}, {0x8A0D /* GL_ELEMENT_ARRAY_TYPE_APPLE */, 1, {GL_UNSIGNED_INT}},
    {0x8A0F /* GL_COLOR_FLOAT_APPLE */, 1, {0}}, {0x8A14 /* GL_AUX_DEPTH_STENCIL_APPLE */, 1, {0}}, {0x8C1C, 1, {0}},
    {0x8C3C /* GL_RGBA_SIGNED_COMPONENTS_EXT */, 4, {0}}, {0x8DBA /* GL_FRAMEBUFFER_SRGB_CAPABLE_EXT */, 1, {0}},
    {0x8E4C /* GL_QUADS_FOLLOW_PROVOKING_VERTEX_CONVENTION_EXT */, 1, {0}},
};

static int query(struct mgl_ctx *ctx, GLenum pname, GLuint index, int indexed, struct value *v)
{
    memset(v, 0, sizeof(*v));
    GLint recorded = 0;
    if (mgl_transform_get(ctx, pname, index, indexed, &recorded)) {
        put_i(v, 1, (GLint64)recorded);
        return 1;
    }
    if (indexed && ctx->ffp && (pname == GL_UNIFORM_BUFFER_BINDING || pname == GL_UNIFORM_BUFFER_START || pname == GL_UNIFORM_BUFFER_SIZE))
        return 0;
    if (indexed) {
        switch (pname) {
        case GL_UNIFORM_BUFFER_BINDING:
            if (index >= MGL_UNIFORM_BINDINGS) return 0;
            put_i(v, 1, name_of_buffer(ctx->ubo[index].buffer));
            return 1;
        case GL_UNIFORM_BUFFER_START:
            if (index >= MGL_UNIFORM_BINDINGS) return 0;
            put_i(v, 1, (GLint64)ctx->ubo[index].offset);
            return 1;
        case GL_UNIFORM_BUFFER_SIZE:
            if (index >= MGL_UNIFORM_BINDINGS) return 0;
            put_i(v, 1, (GLint64)ctx->ubo[index].size);
            return 1;
        case GL_VIEWPORT:
        case GL_SCISSOR_BOX:
        case GL_DEPTH_RANGE:
            return index < 16 && query(ctx, pname, 0, 0, v);
        case GL_BLEND:
            if (index >= MGL_DRAW_BUFFERS) return 0;
            put_i(v, 1, (GLint64)ctx->blend[index].enabled);
            v->kind = V_BOOL;
            return 1;
        case GL_COLOR_WRITEMASK: {
            if (index >= MGL_DRAW_BUFFERS) return 0;
            uint8_t m = ctx->blend[index].mask;
            put_i(v, 4, (GLint64)(m & 1), (GLint64)((m >> 1) & 1), (GLint64)((m >> 2) & 1), (GLint64)((m >> 3) & 1));
            v->kind = V_BOOL;
            return 1;
        }
        default:
            return 0;
        }
    }
    int slot = unit_slot(pname);
    if (slot >= 0) {
        put_i(v, 1, name_of_texture(ctx->units[ctx->active_unit][slot]));
        return 1;
    }
    if (pname >= GL_DRAW_BUFFER0 && pname < GL_DRAW_BUFFER0 + MGL_DRAW_BUFFERS) {
        put_i(v, 1, (GLint64)ctx->draw_fb->draw_buffers[pname - GL_DRAW_BUFFER0]);
        return 1;
    }
    unsigned dirty;
    int *f = flag(ctx, pname, &dirty);
    if (f) {
        put_i(v, 1, (GLint64)*f);
        v->kind = V_BOOL;
        return 1;
    }
    GLdouble d[4];
    switch (pname) {
    case GL_VIEWPORT:
        if (ctx->full_view) mgl_fill_view(ctx);
        put_i(v, 4, (GLint64)ctx->viewport[0], (GLint64)ctx->viewport[1], (GLint64)ctx->viewport[2], (GLint64)ctx->viewport[3]);
        return 1;
    case GL_SCISSOR_BOX:
        if (ctx->full_view) mgl_fill_view(ctx);
        put_i(v, 4, (GLint64)ctx->scissor[0], (GLint64)ctx->scissor[1], (GLint64)ctx->scissor[2], (GLint64)ctx->scissor[3]);
        return 1;
    case GL_DEPTH_RANGE:
        put_f(v, 2, ctx->depth_range);
        return 1;
    case GL_DRAW_FRAMEBUFFER_BINDING: put_i(v, 1, (GLint64)ctx->draw_fb->name); return 1;
    case GL_SAMPLES:
    case GL_SAMPLE_BUFFERS: {
        int samples = mgl_draw_sample_buffers(ctx);
        put_i(v, 1, samples < 2 ? 0 : pname == GL_SAMPLES ? samples : 1);
        return 1;
    }
    case 0x891A: case 0x891B: case 0x891C: put_i(v, 1, ctx->clamp_color[pname - 0x891A]); return 1;
    case 0x0C00 /* GL_AUX_BUFFERS */: put_i(v, 1, ctx->aux_buffers); return 1;
    case GL_READ_FRAMEBUFFER_BINDING: put_i(v, 1, (GLint64)ctx->read_fb->name); return 1;
    case GL_RENDERBUFFER_BINDING: put_i(v, 1, name_of_texture(ctx->renderbuffer)); return 1;
    case GL_ARRAY_BUFFER_BINDING: put_i(v, 1, name_of_buffer(ctx->array_buffer)); return 1;
    case GL_ELEMENT_ARRAY_BUFFER_BINDING: put_i(v, 1, name_of_buffer(ctx->vao->elements)); return 1;
    case GL_UNIFORM_BUFFER_BINDING: put_i(v, 1, name_of_buffer(ctx->uniform_buffer)); return 1;
    case GL_UNIFORM_BUFFER_BINDING_EXT: put_i(v, 1, name_of_buffer(ctx->bindable_buffer)); return 1;
    case GL_MAX_VERTEX_BINDABLE_UNIFORMS_EXT: put_i(v, 1, (GLint64)MGL_VERTEX_BINDABLE); return 1;
    case GL_MAX_FRAGMENT_BINDABLE_UNIFORMS_EXT: put_i(v, 1, (GLint64)MGL_FRAGMENT_BINDABLE); return 1;
    case GL_MAX_GEOMETRY_BINDABLE_UNIFORMS_EXT: put_i(v, 1, (GLint64)0); return 1;
    case GL_MAX_BINDABLE_UNIFORM_SIZE_EXT: put_i(v, 1, (GLint64)MGL_BINDABLE_SIZE); return 1;
    case GL_PIXEL_PACK_BUFFER_BINDING: put_i(v, 1, name_of_buffer(ctx->pack_buffer)); return 1;
    case GL_PIXEL_UNPACK_BUFFER_BINDING: put_i(v, 1, name_of_buffer(ctx->unpack_buffer)); return 1;
    case GL_COPY_READ_BUFFER: put_i(v, 1, name_of_buffer(ctx->copy_read)); return 1;
    case GL_COPY_WRITE_BUFFER: put_i(v, 1, name_of_buffer(ctx->copy_write)); return 1;
    case GL_VERTEX_ARRAY_BINDING: put_i(v, 1, (GLint64)ctx->vao->name); return 1;
    case GL_CURRENT_PROGRAM: put_i(v, 1, (GLint64)(ctx->program ? ctx->program->name : 0)); return 1;
    case GL_ACTIVE_TEXTURE: put_i(v, 1, (GLint64)(GL_TEXTURE0 + ctx->active_unit)); return 1;
    case GL_SAMPLER_BINDING:
        put_i(v, 1, (GLint64)(ctx->unit_samplers[ctx->active_unit] ? ctx->unit_samplers[ctx->active_unit]->name : 0));
        return 1;
    case GL_DEPTH_FUNC: put_i(v, 1, (GLint64)ctx->depth_func); return 1;
    case GL_DEPTH_WRITEMASK: put_i(v, 1, (GLint64)ctx->depth_mask); v->kind = V_BOOL; return 1;
    case GL_COLOR_WRITEMASK: return query(ctx, pname, 0, 1, v);
    case GL_BLEND: put_i(v, 1, (GLint64)ctx->blend[0].enabled); v->kind = V_BOOL; return 1;
    case GL_BLEND_SRC_RGB: put_i(v, 1, (GLint64)ctx->blend[0].src_rgb); return 1;
    case GL_BLEND_DST_RGB: put_i(v, 1, (GLint64)ctx->blend[0].dst_rgb); return 1;
    case GL_BLEND_SRC_ALPHA: put_i(v, 1, (GLint64)ctx->blend[0].src_alpha); return 1;
    case GL_BLEND_DST_ALPHA: put_i(v, 1, (GLint64)ctx->blend[0].dst_alpha); return 1;
    case GL_BLEND_EQUATION_RGB: put_i(v, 1, (GLint64)ctx->blend[0].eq_rgb); return 1;
    case GL_BLEND_EQUATION_ALPHA: put_i(v, 1, (GLint64)ctx->blend[0].eq_alpha); return 1;
    case GL_BLEND_COLOR:
        for (int k = 0; k < 4; ++k) d[k] = ctx->blend_color[k];
        put_f(v, 4, d);
        return 1;
    case GL_CULL_FACE_MODE: put_i(v, 1, (GLint64)ctx->cull_face); return 1;
    case GL_FRONT_FACE: put_i(v, 1, (GLint64)ctx->front_face); return 1;
    case GL_POLYGON_MODE: put_i(v, 2, (GLint64)ctx->polygon_mode, (GLint64)ctx->polygon_mode_back); return 1;
    case GL_POLYGON_OFFSET_FACTOR: d[0] = ctx->polygon_factor; put_f(v, 1, d); return 1;
    case GL_POLYGON_OFFSET_UNITS: d[0] = ctx->polygon_units; put_f(v, 1, d); return 1;
    case GL_LINE_WIDTH: d[0] = ctx->line_width; put_f(v, 1, d); return 1;
    case GL_POINT_SIZE: d[0] = ctx->point_size; put_f(v, 1, d); return 1;
    case GL_STENCIL_FUNC: put_i(v, 1, (GLint64)ctx->stencil[ctx->active_stencil_face == GL_BACK ? 2 : 0].func); return 1;
    case GL_STENCIL_REF: put_i(v, 1, (GLint64)ctx->stencil[ctx->active_stencil_face == GL_BACK ? 2 : 0].ref); return 1;
    case GL_STENCIL_VALUE_MASK: put_i(v, 1, (GLint64)ctx->stencil[ctx->active_stencil_face == GL_BACK ? 2 : 0].mask); return 1;
    case GL_STENCIL_WRITEMASK: put_i(v, 1, (GLint64)ctx->stencil[ctx->active_stencil_face == GL_BACK ? 2 : 0].writemask); return 1;
    case GL_STENCIL_FAIL: put_i(v, 1, (GLint64)ctx->stencil[ctx->active_stencil_face == GL_BACK ? 2 : 0].fail); return 1;
    case GL_STENCIL_PASS_DEPTH_FAIL: put_i(v, 1, (GLint64)ctx->stencil[ctx->active_stencil_face == GL_BACK ? 2 : 0].zfail); return 1;
    case GL_STENCIL_PASS_DEPTH_PASS: put_i(v, 1, (GLint64)ctx->stencil[ctx->active_stencil_face == GL_BACK ? 2 : 0].zpass); return 1;
    case 0x8911 /* GL_ACTIVE_STENCIL_FACE_EXT */: put_i(v, 1, (GLint64)ctx->active_stencil_face); return 1;
    case GL_SAMPLE_COVERAGE_VALUE: d[0] = ctx->coverage_value; put_f(v, 1, d); return 1;
    case 0x8D9E /* GL_RGBA_INTEGER_MODE_EXT */: {
        struct mgl_attachment *a = ctx->draw_fb->name ? mgl_fb_color(ctx, ctx->draw_fb, ctx->draw_fb->draw_buffers[0]) : NULL;
        put_i(v, 1, (GLint64)(a && a->texture && mgl_metal_integer(a->texture->format)));
        return 1;
    }
    case GL_SAMPLE_COVERAGE_INVERT: put_i(v, 1, (GLint64)ctx->coverage_invert); return 1;
    case GL_STENCIL_BACK_FUNC: put_i(v, 1, (GLint64)ctx->stencil[1].func); return 1;
    case GL_STENCIL_BACK_REF: put_i(v, 1, (GLint64)ctx->stencil[1].ref); return 1;
    case GL_STENCIL_BACK_VALUE_MASK: put_i(v, 1, (GLint64)ctx->stencil[1].mask); return 1;
    case GL_STENCIL_BACK_WRITEMASK: put_i(v, 1, (GLint64)ctx->stencil[1].writemask); return 1;
    case GL_STENCIL_BACK_FAIL: put_i(v, 1, (GLint64)ctx->stencil[1].fail); return 1;
    case GL_STENCIL_BACK_PASS_DEPTH_FAIL: put_i(v, 1, (GLint64)ctx->stencil[1].zfail); return 1;
    case GL_STENCIL_BACK_PASS_DEPTH_PASS: put_i(v, 1, (GLint64)ctx->stencil[1].zpass); return 1;
    case GL_COLOR_CLEAR_VALUE:
        for (int k = 0; k < 4; ++k) d[k] = ctx->clear_color[k];
        put_f(v, 4, d);
        return 1;
    case GL_DEPTH_CLEAR_VALUE: put_f(v, 1, &ctx->clear_depth); return 1;
    case GL_STENCIL_CLEAR_VALUE: put_i(v, 1, (GLint64)ctx->clear_stencil); return 1;
    case GL_PACK_ALIGNMENT: put_i(v, 1, (GLint64)ctx->pack_alignment); return 1;
    case GL_UNPACK_SKIP_IMAGES: put_i(v, 1, (GLint64)ctx->unpack_skip_images); return 1;
    case GL_PACK_SKIP_ROWS: put_i(v, 1, (GLint64)ctx->pack_skip_rows); return 1;
    case GL_PACK_SKIP_PIXELS: put_i(v, 1, (GLint64)ctx->pack_skip_pixels); return 1;
    case GL_PACK_IMAGE_HEIGHT: put_i(v, 1, (GLint64)ctx->pack_image_height); return 1;
    case GL_PACK_SKIP_IMAGES: put_i(v, 1, (GLint64)ctx->pack_skip_images); return 1;
    case GL_PACK_LSB_FIRST: put_i(v, 1, ctx->pack_lsb); return 1;
    case GL_UNPACK_LSB_FIRST: put_i(v, 1, ctx->unpack_lsb); return 1;
    case GL_UNPACK_CLIENT_STORAGE_APPLE: put_i(v, 1, ctx->unpack_client_storage); return 1;
    case GL_PACK_SWAP_BYTES: put_i(v, 1, ctx->pack_swap); return 1;
    case GL_UNPACK_SWAP_BYTES: put_i(v, 1, ctx->unpack_swap); return 1;
    case GL_UNPACK_ALIGNMENT: put_i(v, 1, (GLint64)ctx->unpack_alignment); return 1;
    case GL_UNPACK_ROW_LENGTH: put_i(v, 1, (GLint64)ctx->unpack_row_length); return 1;
    case GL_UNPACK_IMAGE_HEIGHT: put_i(v, 1, (GLint64)ctx->unpack_image_height); return 1;
    case GL_UNPACK_SKIP_ROWS: put_i(v, 1, (GLint64)ctx->unpack_skip_rows); return 1;
    case GL_UNPACK_SKIP_PIXELS: put_i(v, 1, (GLint64)ctx->unpack_skip_pixels); return 1;
    case GL_PACK_ROW_LENGTH: put_i(v, 1, (GLint64)ctx->pack_row_length); return 1;
    case GL_DRAW_BUFFER: put_i(v, 1, (GLint64)ctx->draw_fb->draw_buffers[0]); return 1;
    case GL_READ_BUFFER: put_i(v, 1, (GLint64)ctx->read_fb->read_buffer); return 1;
    case GL_LOGIC_OP_MODE: put_i(v, 1, (GLint64)(ctx->ffp ? ctx->ffp->s.logic_op : ctx->logic_op ? ctx->logic_op : GL_COPY)); return 1;
    case GL_PRIMITIVE_RESTART_INDEX: put_i(v, 1, (GLint64)ctx->primitive_restart_index); return 1;
    case GL_PROVOKING_VERTEX: put_i(v, 1, (GLint64)ctx->provoking); return 1;
    case GL_NUM_EXTENSIONS: put_i(v, 1, (GLint64)profile(ctx)->nextensions); return 1;
    case GL_DOUBLEBUFFER: put_i(v, 1, (GLint64)!ctx->single_buffered); v->kind = V_BOOL; return 1;
    case GL_TEXTURE_BUFFER: put_i(v, 1, name_of_buffer(ctx->texture_buffer)); return 1;
    case 0x864B: put_i(v, 1, (GLint64)mgl_arb_error_position(ctx)); return 1;
    default:
        break;
    }
    if (ctx->ffp) {
        int count = 0, is_int = 0;
        GLdouble values[16];
        if (mgl_ffp_get(ctx, pname, values, &count, &is_int)) {
            v->count = count;
            v->kind = is_int == 2 ? V_BOOL : is_int == 1 ? V_INT : V_FLOAT;
            for (int k = 0; k < count; ++k) {
                v->f[k] = values[k];
                v->i[k] = (GLint64)(values[k] < 0 ? values[k] - 0.5 : values[k] + 0.5);
            }
            return 1;
        }
    }
    const struct limit *l = find_limit(ctx, pname);
    if (l) {
        v->kind = V_INT;
        v->count = l->count;
        for (int k = 0; k < l->count; ++k) {
            v->i[k] = l->value[k];
            v->f[k] = l->fvalue[k];
        }
        if (pname == GL_ALIASED_LINE_WIDTH_RANGE || pname == GL_SMOOTH_LINE_WIDTH_RANGE || pname == GL_POINT_SIZE_RANGE || pname == 0x846D ||
            pname == GL_MAX_TEXTURE_LOD_BIAS || pname == GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT ||
            pname == GL_POINT_SIZE_GRANULARITY || pname == GL_LINE_WIDTH_GRANULARITY)
            v->kind = V_FLOAT;
        return 1;
    }
    for (int k = 0; ctx->ffp && k < (int)(sizeof(legacy_values) / sizeof(legacy_values[0])); ++k)
        if (legacy_values[k].name == pname) {
            put_i(v, legacy_values[k].count, 0);
            for (int j = 0; j < v->count; ++j) v->i[j] = legacy_values[k].value[j], v->f[j] = legacy_values[k].value[j];
            return 1;
        }
    static GLenum warned[64];
    static int nwarned;
    int seen = 0;
    for (int k = 0; k < nwarned; ++k) seen |= warned[k] == pname;
    if (!seen && nwarned < 64) {
        warned[nwarned++] = pname;
        mgl_log("glGet of unknown 0x%04x", pname);
    }
    return 0;
}

static void get_into(GLenum pname, GLuint index, int indexed, int kind, void *out)
{
    CTX;
    struct value v;
    if (!query(ctx, pname, index, indexed, &v)) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    for (int k = 0; k < v.count; ++k) {
        switch (kind) {
        case 0: ((GLint *)out)[k] = v.kind == V_FLOAT && (pname == GL_DEPTH_RANGE || pname == GL_DEPTH_CLEAR_VALUE || pname == GL_COLOR_CLEAR_VALUE || pname == GL_BLEND_COLOR ||
                                                     pname == 0x0B00 || pname == 0x8459 || pname == 0x0B02 || pname == 0x0B66 || pname == 0x0B53 || pname == 0x0B04)
                                         ? (GLint)(v.f[k] * 2147483647.0)
                                         : (GLint)v.i[k];
            break;
        case 1: ((GLfloat *)out)[k] = (GLfloat)v.f[k]; break;
        case 2: ((GLboolean *)out)[k] = v.kind == V_FLOAT ? v.f[k] != 0 : v.i[k] != 0; break;
        case 3: ((GLdouble *)out)[k] = v.f[k]; break;
        case 4: ((GLint64 *)out)[k] = v.i[k]; break;
        }
    }
}

void mgl_glGetIntegerv(GLenum pname, GLint *out) { get_into(pname, 0, 0, 0, out); }
void mgl_glGetFloatv(GLenum pname, GLfloat *out) { get_into(pname, 0, 0, 1, out); }
void mgl_glGetBooleanv(GLenum pname, GLboolean *out) { get_into(pname, 0, 0, 2, out); }
void mgl_glGetDoublev(GLenum pname, GLdouble *out) { get_into(pname, 0, 0, 3, out); }
void mgl_glGetInteger64v(GLenum pname, GLint64 *out) { get_into(pname, 0, 0, 4, out); }
void mgl_glGetIntegeri_v(GLenum pname, GLuint index, GLint *out) { get_into(pname, index, 1, 0, out); }
void mgl_glGetIntegerIndexedvEXT(GLenum pname, GLuint index, GLint *out) { get_into(pname, index, 1, 0, out); }
void mgl_glGetFloati_v(GLenum pname, GLuint index, GLfloat *out) { get_into(pname, index, 1, 1, out); }
void mgl_glGetDoublei_v(GLenum pname, GLuint index, GLdouble *out) { get_into(pname, index, 1, 3, out); }
void mgl_glGetInteger64i_v(GLenum pname, GLuint index, GLint64 *out) { get_into(pname, index, 1, 4, out); }
void mgl_glGetBooleani_v(GLenum pname, GLuint index, GLboolean *out) { get_into(pname, index, 1, 2, out); }
void mgl_glGetBooleanIndexedvEXT(GLenum pname, GLuint index, GLboolean *out) { get_into(pname, index, 1, 2, out); }

void mgl_glFlushRenderAPPLE(void) { mgl_glFlush(); }
void mgl_glFinishRenderAPPLE(void) { mgl_glFinish(); }
