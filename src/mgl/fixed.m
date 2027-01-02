#define GL_DO_NOT_WARN_IF_MULTI_GL_VERSION_HEADERS_INCLUDED
#include "fixed.h"

#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* A program that multiplies its matrices itself and gives them to a shader has to get what glMultMatrix and ftransform() get. An Intel
   Mac rounds after every product. */
#pragma STDC FP_CONTRACT OFF

#define CTX                                                                                                            \
    struct mgl_ctx *ctx = mgl_current;                                                                                 \
    if (!ctx || !ctx->ffp) return
#define CTXV(v)                                                                                                        \
    struct mgl_ctx *ctx = mgl_current;                                                                                 \
    if (!ctx || !ctx->ffp) return v

/* matrices */

static void identity(float *m)
{
    memset(m, 0, sizeof(float) * 16);
    m[0] = m[5] = m[10] = m[15] = 1;
}

static int is_identity(const float *m)
{
    static const float id[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    return !memcmp(m, id, sizeof(id));
}

static void multiply(float *out, const float *a, const float *b)
{
    float r[16];
    for (int c = 0; c < 4; ++c)
        for (int row = 0; row < 4; ++row)
            r[c * 4 + row] = a[row] * b[c * 4] + a[4 + row] * b[c * 4 + 1] + a[8 + row] * b[c * 4 + 2] + a[12 + row] * b[c * 4 + 3];
    memcpy(out, r, sizeof(r));
}

static void transpose(float *out, const float *m)
{
    float r[16];
    for (int c = 0; c < 4; ++c)
        for (int row = 0; row < 4; ++row) r[c * 4 + row] = m[row * 4 + c];
    memcpy(out, r, sizeof(r));
}

static int invert(float *out, const float *m)
{
    double inv[16], det;
    inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    if (det == 0) {
        identity(out);
        return 0;
    }
    for (int k = 0; k < 16; ++k) out[k] = (float)(inv[k] / det);
    return 1;
}

/* The model view matrices of the other vertex units, then the matrices of programs. */
static int extra_matrix(GLenum mode)
{
    if (mode == GL_MODELVIEW1_ARB) return 0;
    if (mode == GL_MODELVIEW2_ARB || mode == GL_MODELVIEW3_ARB) return (int)(mode - GL_MODELVIEW2_ARB) + 1;
    if (mode >= GL_MATRIX0_ARB && mode < GL_MATRIX0_ARB + MGL_PROGRAM_MATRICES) return (int)(mode - GL_MATRIX0_ARB) + MGL_VERTEX_UNITS - 1;
    return -1;
}

static float *top(struct mgl_ctx *ctx)
{
    struct mgl_ffp *f = ctx->ffp;
    int extra;
    switch (f->s.matrix_mode) {
    case GL_MODELVIEW: return f->modelview[f->modelview_depth];
    case GL_PROJECTION: return f->projection[f->projection_depth];
    case GL_TEXTURE: {
        GLuint u = ctx->active_unit < MGL_FFP_UNITS ? ctx->active_unit : MGL_FFP_UNITS - 1;
        return f->texture[u][f->texture_depth[u]];
    }
    case GL_COLOR: return f->color_matrix[f->color_depth];
    default:
        extra = extra_matrix(f->s.matrix_mode);
        return f->extra[extra][f->extra_depth[extra]];
    }
}

static int *top_depth(struct mgl_ctx *ctx, int *limit)
{
    struct mgl_ffp *f = ctx->ffp;
    int extra;
    switch (f->s.matrix_mode) {
    case GL_MODELVIEW: *limit = MGL_DEPTH_MODELVIEW; return &f->modelview_depth;
    case GL_PROJECTION: *limit = MGL_DEPTH_PROJECTION; return &f->projection_depth;
    case GL_TEXTURE: *limit = MGL_DEPTH_TEXTURE; return &f->texture_depth[ctx->active_unit < MGL_FFP_UNITS ? ctx->active_unit : MGL_FFP_UNITS - 1];
    case GL_COLOR: *limit = MGL_DEPTH_COLOR; return &f->color_depth;
    default:
        extra = extra_matrix(f->s.matrix_mode);
        *limit = extra < MGL_VERTEX_UNITS - 1 ? MGL_DEPTH_MODELVIEW : MGL_DEPTH_PROGRAM;
        return &f->extra_depth[extra];
    }
}

static void matrix_changed(struct mgl_ctx *ctx)
{
    struct mgl_ffp *f = ctx->ffp;
    if (f->s.matrix_mode == GL_COLOR) {
        ctx->transfer_touched = 1;
        return;
    }
    f->mvp_valid = 0;
    ++f->matrix_serial;
    if (f->s.matrix_mode == GL_MODELVIEW) f->normal_valid = 0;
    if (f->s.matrix_mode == GL_TEXTURE) {
        GLuint u = ctx->active_unit < MGL_FFP_UNITS ? ctx->active_unit : MGL_FFP_UNITS - 1;
        unsigned bit = 1u << u;
        unsigned was = f->texture_identity & bit;
        if (is_identity(f->texture[u][f->texture_depth[u]])) f->texture_identity |= bit;
        else f->texture_identity &= ~bit;
        if (was != (f->texture_identity & bit)) f->key_valid = 0;
    }
}

/* Which matrices there are: no other context's are the same. */
uint64_t mgl_matrix_serial(const struct mgl_ctx *ctx) { return ctx->ffp ? ctx->ffp->matrix_serial : 1; }

const float *mgl_ffp_modelview(struct mgl_ctx *ctx)
{
    return ctx->ffp->modelview[ctx->ffp->modelview_depth];
}

static int record(struct mgl_ctx *ctx, int op, const float *args, int n)
{
    if (!ctx->listing) return 0;
    return mgl_list_record(ctx, op, args, n);
}

static void load(struct mgl_ctx *ctx, const float *m)
{
    if (record(ctx, MGL_OP_LOAD_MATRIX, m, 16)) return;
    memcpy(top(ctx), m, sizeof(float) * 16);
    matrix_changed(ctx);
}

static void mult(struct mgl_ctx *ctx, const float *m)
{
    if (record(ctx, MGL_OP_MULT_MATRIX, m, 16)) return;
    float *t = top(ctx);
    multiply(t, t, m);
    matrix_changed(ctx);
}

void mgl_glMatrixMode(GLenum mode)
{
    CTX;
    float a = (float)mode;
    if (record(ctx, MGL_OP_MATRIX_MODE, &a, 1)) return;
    if (mode != GL_MODELVIEW && mode != GL_PROJECTION && mode != GL_TEXTURE && mode != GL_COLOR && extra_matrix(mode) < 0) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    ctx->ffp->s.matrix_mode = mode;
}

void mgl_glLoadIdentity(void)
{
    CTX;
    float m[16];
    identity(m);
    load(ctx, m);
}

void mgl_glLoadMatrixf(const GLfloat *v)
{
    CTX;
    load(ctx, v);
}

void mgl_glLoadMatrixd(const GLdouble *v)
{
    CTX;
    float m[16];
    for (int k = 0; k < 16; ++k) m[k] = (float)v[k];
    load(ctx, m);
}

void mgl_glMultMatrixf(const GLfloat *v)
{
    CTX;
    mult(ctx, v);
}

void mgl_glMultMatrixd(const GLdouble *v)
{
    CTX;
    float m[16];
    for (int k = 0; k < 16; ++k) m[k] = (float)v[k];
    mult(ctx, m);
}

void mgl_glLoadTransposeMatrixf(const GLfloat *v)
{
    CTX;
    float m[16];
    transpose(m, v);
    load(ctx, m);
}

void mgl_glLoadTransposeMatrixd(const GLdouble *v)
{
    CTX;
    float m[16];
    for (int k = 0; k < 16; ++k) m[k] = (float)v[(k % 4) * 4 + k / 4];
    load(ctx, m);
}

void mgl_glMultTransposeMatrixf(const GLfloat *v)
{
    CTX;
    float m[16];
    transpose(m, v);
    mult(ctx, m);
}

void mgl_glMultTransposeMatrixd(const GLdouble *v)
{
    CTX;
    float m[16];
    for (int k = 0; k < 16; ++k) m[k] = (float)v[(k % 4) * 4 + k / 4];
    mult(ctx, m);
}

void mgl_glLoadTransposeMatrixfARB(const GLfloat *v) { mgl_glLoadTransposeMatrixf(v); }
void mgl_glLoadTransposeMatrixdARB(const GLdouble *v) { mgl_glLoadTransposeMatrixd(v); }
void mgl_glMultTransposeMatrixfARB(const GLfloat *v) { mgl_glMultTransposeMatrixf(v); }
void mgl_glMultTransposeMatrixdARB(const GLdouble *v) { mgl_glMultTransposeMatrixd(v); }

void mgl_glPushMatrix(void)
{
    CTX;
    if (record(ctx, MGL_OP_PUSH_MATRIX, NULL, 0)) return;
    int limit, *depth = top_depth(ctx, &limit);
    if (*depth + 1 >= limit) {
        mgl_error(ctx, GL_STACK_OVERFLOW);
        return;
    }
    const float *m = top(ctx);
    ++*depth;
    memcpy(top(ctx), m, sizeof(float) * 16);
}

void mgl_glPopMatrix(void)
{
    CTX;
    if (record(ctx, MGL_OP_POP_MATRIX, NULL, 0)) return;
    int limit, *depth = top_depth(ctx, &limit);
    if (*depth == 0) {
        mgl_error(ctx, GL_STACK_UNDERFLOW);
        return;
    }
    --*depth;
    matrix_changed(ctx);
}

void mgl_glOrtho(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f)
{
    CTX;
    if (l == r || b == t || n == f) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    float m[16];
    identity(m);
    m[0] = (float)(2 / (r - l));
    m[5] = (float)(2 / (t - b));
    m[10] = (float)(-2 / (f - n));
    m[12] = (float)(-(r + l) / (r - l));
    m[13] = (float)(-(t + b) / (t - b));
    m[14] = (float)(-(f + n) / (f - n));
    mult(ctx, m);
}

void mgl_glFrustum(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f)
{
    CTX;
    if (n <= 0 || f <= 0 || l == r || b == t || n == f) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    float m[16];
    memset(m, 0, sizeof(m));
    m[0] = (float)(2 * n / (r - l));
    m[5] = (float)(2 * n / (t - b));
    m[8] = (float)((r + l) / (r - l));
    m[9] = (float)((t + b) / (t - b));
    m[10] = (float)(-(f + n) / (f - n));
    m[11] = -1;
    m[14] = (float)(-2 * f * n / (f - n));
    mult(ctx, m);
}

static void translate(struct mgl_ctx *ctx, double x, double y, double z)
{
    float m[16];
    identity(m);
    m[12] = (float)x;
    m[13] = (float)y;
    m[14] = (float)z;
    mult(ctx, m);
}

static void scale(struct mgl_ctx *ctx, double x, double y, double z)
{
    float m[16];
    identity(m);
    m[0] = (float)x;
    m[5] = (float)y;
    m[10] = (float)z;
    mult(ctx, m);
}

static void rotate(struct mgl_ctx *ctx, float angle, float x, float y, float z)
{
    float len = sqrtf(x * x + y * y + z * z);
    float m[16];
    identity(m);
    if (len > 0) {
        x /= len;
        y /= len;
        z /= len;
        float a = angle * (float)M_PI / 180, c = cosf(a), s = sinf(a), d = 1 - c;
        m[0] = x * x * d + c;
        m[1] = y * x * d + z * s;
        m[2] = x * z * d - y * s;
        m[4] = x * y * d - z * s;
        m[5] = y * y * d + c;
        m[6] = y * z * d + x * s;
        m[8] = x * z * d + y * s;
        m[9] = y * z * d - x * s;
        m[10] = z * z * d + c;
    }
    mult(ctx, m);
}

void mgl_glTranslatef(GLfloat x, GLfloat y, GLfloat z) { CTX; translate(ctx, x, y, z); }
void mgl_glTranslated(GLdouble x, GLdouble y, GLdouble z) { CTX; translate(ctx, x, y, z); }
void mgl_glScalef(GLfloat x, GLfloat y, GLfloat z) { CTX; scale(ctx, x, y, z); }
void mgl_glScaled(GLdouble x, GLdouble y, GLdouble z) { CTX; scale(ctx, x, y, z); }
void mgl_glRotatef(GLfloat a, GLfloat x, GLfloat y, GLfloat z) { CTX; rotate(ctx, a, x, y, z); }
void mgl_glRotated(GLdouble a, GLdouble x, GLdouble y, GLdouble z) { CTX; rotate(ctx, (float)a, (float)x, (float)y, (float)z); }

/* defaults */

static void texenv_defaults(struct mgl_texenv *e)
{
    memset(e, 0, sizeof(*e));
    e->mode = GL_MODULATE;
    e->combine_rgb = e->combine_alpha = GL_MODULATE;
    e->src_rgb[0] = e->src_alpha[0] = GL_TEXTURE;
    e->src_rgb[1] = e->src_alpha[1] = GL_PREVIOUS;
    e->src_rgb[2] = e->src_alpha[2] = GL_CONSTANT;
    e->op_rgb[0] = e->op_rgb[1] = GL_SRC_COLOR;
    e->op_rgb[2] = GL_SRC_ALPHA;
    e->op_alpha[0] = e->op_alpha[1] = e->op_alpha[2] = GL_SRC_ALPHA;
    e->scale_rgb = e->scale_alpha = 1;
}

static void set4(GLfloat *d, GLfloat a, GLfloat b, GLfloat c, GLfloat e)
{
    d[0] = a;
    d[1] = b;
    d[2] = c;
    d[3] = e;
}

void mgl_ffp_create(struct mgl_ctx *ctx)
{
    struct mgl_ffp *f = calloc(1, sizeof(*f));
    ctx->ffp = f;
    struct mgl_fixed_state *s = &f->s;
    s->matrix_mode = GL_MODELVIEW;
    static uint64_t contexts;
    f->matrix_serial = __atomic_add_fetch(&contexts, 1, __ATOMIC_RELAXED) << 40;
    identity(f->modelview[0]);
    identity(f->projection[0]);
    identity(f->color_matrix[0]);
    for (int k = 0; k < MGL_EXTRA_MATRICES; ++k) identity(f->extra[k][0]);
    s->vertex_units = 1;
    for (int u = 0; u < MGL_FFP_UNITS; ++u) {
        identity(f->texture[u][0]);
        texenv_defaults(&s->env[u]);
        for (int c = 0; c < 4; ++c) s->gen[u][c].mode = GL_EYE_LINEAR;
        s->gen[u][0].object[0] = s->gen[u][0].eye[0] = 1;
        s->gen[u][1].object[1] = s->gen[u][1].eye[1] = 1;
    }
    f->texture_identity = 0xff;
    s->alpha_func = GL_ALWAYS;
    s->fog_mode = GL_EXP;
    s->fog_source = GL_FRAGMENT_DEPTH;
    s->fog_density = 1;
    s->fog_end = 1;
    for (int k = 0; k < 8; ++k) {
        struct mgl_light *l = &s->light[k];
        set4(l->ambient, 0, 0, 0, 1);
        if (k == 0) {
            set4(l->diffuse, 1, 1, 1, 1);
            set4(l->specular, 1, 1, 1, 1);
        } else {
            set4(l->diffuse, 0, 0, 0, 1);
            set4(l->specular, 0, 0, 0, 1);
        }
        set4(l->position, 0, 0, 1, 0);
        set4(l->spot_direction, 0, 0, -1, 0);
        l->spot_cutoff = 180;
        l->attenuation[0] = 1;
    }
    set4(s->model_ambient, 0.2f, 0.2f, 0.2f, 1);
    s->color_control = GL_SINGLE_COLOR;
    for (int k = 0; k < 2; ++k) {
        set4(s->material[k].ambient, 0.2f, 0.2f, 0.2f, 1);
        set4(s->material[k].diffuse, 0.8f, 0.8f, 0.8f, 1);
        set4(s->material[k].specular, 0, 0, 0, 1);
        set4(s->material[k].emission, 0, 0, 0, 1);
    }
    s->cm_face = GL_FRONT_AND_BACK;
    s->cm_mode = GL_AMBIENT_AND_DIFFUSE;
    s->shade_model = GL_SMOOTH;
    s->logic_op = GL_COPY;
    s->point_max = 64;
    s->point_fade = 1;
    s->point_atten[0] = 1;
    s->stipple_factor = 1;
    s->stipple_pattern = 0xffff;
    memset(s->stipple, 0xff, sizeof(s->stipple));
    set4(s->raster, 0, 0, 0, 1);
    set4(s->raster_color, 1, 1, 1, 1);
    s->index = 1;
    s->index_mask = ~0u;
    f->indices.type = GL_FLOAT;
    set4(s->raster_secondary, 0, 0, 0, 1);
    set4(s->raster_tex, 0, 0, 0, 1);
    s->raster_valid = 1;
    s->raster_index = s->index;
    s->zoom[0] = s->zoom[1] = 1;
    for (int k = 0; k < 9; ++k) s->hints[k] = GL_DONT_CARE;
    for (int k = 0; k < 3; ++k) s->grids[k] = (struct mgl_grid){1, 0, 1};
    for (int k = 0; k < 2; ++k) s->color_indexes[k][1] = s->color_indexes[k][2] = 1;
    s->point_origin = GL_UPPER_LEFT;
    ctx->depth_bounds[1] = 1;
    set4(s->color_scale, 1, 1, 1, 1);
    mgl_pixel_mode_defaults(&s->pixel);
    set4(ctx->current_attrib[MGL_ATTRIB_COLOR], 1, 1, 1, 1);
    set4(ctx->current_attrib[MGL_ATTRIB_NORMAL], 0, 0, 1, 1);
    set4(ctx->current_attrib[MGL_ATTRIB_SECONDARY_COLOR], 0, 0, 0, 1);
    set4(ctx->current_attrib[MGL_ATTRIB_EDGE_FLAG], 1, 0, 0, 1);
    f->edge_flags.size = 1;
    f->edge_flags.type = GL_UNSIGNED_BYTE;
}

void mgl_ffp_destroy(struct mgl_ctx *ctx)
{
    struct mgl_ffp *f = ctx->ffp;
    if (!f) return;
    for (int k = 0; k < f->attrib_depth; ++k) {
        free(f->attrib_stack[k]->textures);
        free(f->attrib_stack[k]);
    }
    for (int k = 0; k < f->client_depth; ++k) free(f->client_stack[k]);
    mgl_imm_end_direct(&f->imm);
    free(f->imm.verts);
    free(f->imm.idx);
    mgl_joined_free(f->joined);
    free(f->clip_space[0]);
    free(f->clip_space[1]);
    extern void mgl_ffp_release_programs(struct mgl_ctx *ctx);
    extern void mgl_lists_release(struct mgl_ctx *ctx);
    mgl_ffp_release_programs(ctx);
    mgl_lists_release(ctx);
    mgl_maps_release(ctx);
    mgl_imaging_release(ctx);
    if (ctx->pixels) mgl_texture_retire(ctx, ctx->pixels);
    ctx->pixels = NULL;
    free(f);
    ctx->ffp = NULL;
}

/* capabilities */

static unsigned texture_bit(GLenum cap)
{
    switch (cap) {
    case GL_TEXTURE_1D: return MGL_TEX_1D;
    case GL_TEXTURE_2D: return MGL_TEX_2D;
    case GL_TEXTURE_3D: return MGL_TEX_3D;
    case GL_TEXTURE_CUBE_MAP: return MGL_TEX_CUBE;
    case GL_TEXTURE_RECTANGLE_ARB: return MGL_TEX_RECT;
    default: return 0;
    }
}

#define GL_VERTEX_POINT_SIZE_APPLE 0x8A26
#define GL_CURRENT_POINT_SIZE_APPLE 0x8A27
#define GL_POINT_SIZE_ARRAY_APPLE 0x8B9C
#define GL_POINT_SIZE_ARRAY_TYPE_APPLE 0x898A
#define GL_POINT_SIZE_ARRAY_STRIDE_APPLE 0x898B
#define GL_POINT_SIZE_ARRAY_POINTER_APPLE 0x898C
#define GL_POINT_SIZE_ARRAY_BUFFER_BINDING_APPLE 0x8B9F

/* The attribute is also generic attribute 7, which starts at 0, so 1 comes in with the first use of point sizes. */
void mgl_point_size_attribute(struct mgl_ctx *ctx)
{
    if (ctx->ffp->point_size_known) return;
    ctx->ffp->point_size_known = 1;
    ctx->current_attrib[MGL_ATTRIB_POINT_SIZE][0] = 1;
    ctx->dirty |= MGL_DIRTY_CURRENT;
}

/* Weights are generic attribute 1, which starts differently. */
void mgl_weight_attribute(struct mgl_ctx *ctx)
{
    static const float first[4] = {1, 0, 0, 0};
    if (ctx->ffp->weight_known) return;
    ctx->ffp->weight_known = 1;
    memcpy(ctx->current_attrib[MGL_ATTRIB_WEIGHT], first, sizeof(first));
    ctx->dirty |= MGL_DIRTY_CURRENT;
}

static int *ffp_flag(struct mgl_ctx *ctx, GLenum cap)
{
    struct mgl_fixed_state *s = &ctx->ffp->s;
    switch (cap) {
    case GL_ALPHA_TEST: return &s->alpha_test;
    case GL_FOG: return &s->fog;
    case GL_LIGHTING: return &s->lighting;
    case GL_COLOR_MATERIAL: return &s->color_material;
    case GL_NORMALIZE: return &s->normalize;
    case GL_RESCALE_NORMAL: return &s->rescale_normal;
    case GL_COLOR_SUM: return &s->color_sum;
    case GL_POINT_SMOOTH: return &s->point_smooth;
    case GL_POINT_SPRITE: return &s->point_sprite;
    case GL_VERTEX_BLEND_ARB: return &s->vertex_blend;
    case GL_WEIGHT_SUM_UNITY_ARB: return &s->weight_unity;
    case GL_LINE_STIPPLE: return &s->line_stipple;
    case GL_POLYGON_STIPPLE: return &s->polygon_stipple;
    case GL_COLOR_LOGIC_OP: return &s->color_logic_op;
    case GL_INDEX_LOGIC_OP: return &s->index_logic_op;
    case 0x19262 /* GL_RASTER_POSITION_UNCLIPPED_IBM */: return &s->raster_unclipped;
    case GL_VERTEX_POINT_SIZE_APPLE: return &ctx->ffp->vertex_point_size;
    default: return NULL;
    }
}

static unsigned client_index(struct mgl_ctx *ctx, GLenum array)
{
    switch (array) {
    case GL_VERTEX_ARRAY: return MGL_ATTRIB_VERTEX;
    case GL_NORMAL_ARRAY: return MGL_ATTRIB_NORMAL;
    case GL_COLOR_ARRAY: return MGL_ATTRIB_COLOR;
    case GL_SECONDARY_COLOR_ARRAY: return MGL_ATTRIB_SECONDARY_COLOR;
    case GL_FOG_COORD_ARRAY: return MGL_ATTRIB_FOG_COORD;
    case GL_POINT_SIZE_ARRAY_APPLE: return MGL_ATTRIB_POINT_SIZE;
    case GL_WEIGHT_ARRAY_ARB: return MGL_ATTRIB_WEIGHT;
    case GL_TEXTURE_COORD_ARRAY: return MGL_ATTRIB_TEXCOORD0 + (ctx->ffp->client_unit & 7);
    default: return ~0u;
    }
}

static void set_material(struct mgl_material *m, GLenum pname, const GLfloat *v)
{
    switch (pname) {
    case GL_AMBIENT: memcpy(m->ambient, v, 16); break;
    case GL_DIFFUSE: memcpy(m->diffuse, v, 16); break;
    case GL_SPECULAR: memcpy(m->specular, v, 16); break;
    case GL_EMISSION: memcpy(m->emission, v, 16); break;
    case GL_AMBIENT_AND_DIFFUSE:
        memcpy(m->ambient, v, 16);
        memcpy(m->diffuse, v, 16);
        break;
    default: break;
    }
}

static void track_material(struct mgl_ctx *ctx)
{
    struct mgl_fixed_state *s = &ctx->ffp->s;
    if (!s->color_material) return;
    for (int k = 0; k < 2; ++k)
        if (s->cm_face != (k ? GL_FRONT : GL_BACK)) set_material(&s->material[k], s->cm_mode, ctx->current_attrib[MGL_ATTRIB_COLOR]);
}

int mgl_ffp_cap(struct mgl_ctx *ctx, GLenum cap, int on)
{
    struct mgl_ffp *f = ctx->ffp;
    struct mgl_fixed_state *s = &f->s;
    unsigned bit = texture_bit(cap);
    if (bit) {
        GLuint u = ctx->active_unit;
        if (u >= MGL_FFP_UNITS) return 1;
        unsigned old = s->tex_enabled[u];
        s->tex_enabled[u] = on ? old | bit : old & ~bit;
        if (old != s->tex_enabled[u]) f->key_valid = 0;
        return 1;
    }
    if (cap >= GL_LIGHT0 && cap < GL_LIGHT0 + 8) {
        unsigned old = s->lights;
        s->lights = on ? old | (1u << (cap - GL_LIGHT0)) : old & ~(1u << (cap - GL_LIGHT0));
        if (old != s->lights) f->key_valid = 0;
        return 1;
    }
    if (cap >= GL_CLIP_PLANE0 && cap < GL_CLIP_PLANE0 + 8) {
        unsigned old = s->clip_enabled;
        s->clip_enabled = on ? old | (1u << (cap - GL_CLIP_PLANE0)) : old & ~(1u << (cap - GL_CLIP_PLANE0));
        if (old != s->clip_enabled) f->key_valid = 0;
        return 1;
    }
    if (cap >= GL_TEXTURE_GEN_S && cap <= GL_TEXTURE_GEN_Q) {
        GLuint u = ctx->active_unit;
        if (u >= MGL_FFP_UNITS) return 1;
        unsigned old = s->gen_enabled[u], b = 1u << (cap - GL_TEXTURE_GEN_S);
        s->gen_enabled[u] = on ? old | b : old & ~b;
        if (old != s->gen_enabled[u]) f->key_valid = 0;
        return 1;
    }
    bit = mgl_map_bit(cap);
    if (bit) {
        s->maps = on ? s->maps | bit : s->maps & ~bit;
        return 1;
    }
    int *flag = ffp_flag(ctx, cap);
    if (flag) {
        if (*flag != on) {
            if (cap == GL_VERTEX_POINT_SIZE_APPLE) mgl_point_size_attribute(ctx);
            if (cap == GL_VERTEX_BLEND_ARB) mgl_weight_attribute(ctx);
            if (cap == GL_COLOR_MATERIAL) track_material(ctx);
            *flag = on;
            f->key_valid = 0;
            if (cap == GL_POLYGON_STIPPLE || cap == GL_COLOR_LOGIC_OP || cap == GL_POINT_SMOOTH || cap == GL_LIGHTING || cap == GL_POINT_SPRITE || cap == GL_LINE_STIPPLE) mgl_variants_changed(ctx);
        }
        return 1;
    }
    int *pixel = mgl_pixel_cap(ctx, cap);
    if (pixel) {
        *pixel = on;
        ctx->transfer_touched = 1;
        return 1;
    }
    return cap == GL_VERTEX_PROGRAM_TWO_SIDE;
}

int mgl_ffp_is_enabled(struct mgl_ctx *ctx, GLenum cap, GLboolean *out)
{
    struct mgl_ffp *f = ctx->ffp;
    struct mgl_fixed_state *s = &f->s;
    unsigned bit = texture_bit(cap);
    GLuint u = ctx->active_unit < MGL_FFP_UNITS ? ctx->active_unit : 0;
    if (bit) *out = (s->tex_enabled[u] & bit) != 0;
    else if (cap >= GL_LIGHT0 && cap < GL_LIGHT0 + 8) *out = (s->lights >> (cap - GL_LIGHT0)) & 1;
    else if (cap >= GL_CLIP_PLANE0 && cap < GL_CLIP_PLANE0 + 8) *out = (s->clip_enabled >> (cap - GL_CLIP_PLANE0)) & 1;
    else if (cap >= GL_TEXTURE_GEN_S && cap <= GL_TEXTURE_GEN_Q) *out = (s->gen_enabled[u] >> (cap - GL_TEXTURE_GEN_S)) & 1;
    else if (cap == GL_ELEMENT_ARRAY_APPLE) *out = f->elements_on != 0;
    else if (cap == GL_VERTEX_ARRAY_RANGE_APPLE) *out = f->range_on != 0;
    else if (cap == GL_EDGE_FLAG_ARRAY) *out = f->edge_flags.enabled != 0;
    else if (cap == GL_INDEX_ARRAY) *out = f->indices.enabled != 0;
    else if (mgl_map_bit(cap)) *out = (s->maps & mgl_map_bit(cap)) != 0;
    else if (ffp_flag(ctx, cap)) *out = *ffp_flag(ctx, cap) != 0;
    else if (mgl_pixel_cap(ctx, cap)) *out = *mgl_pixel_cap(ctx, cap) != 0;
    else {
        unsigned index = client_index(ctx, cap);
        if (index == ~0u) {
            if (mgl_ffp_cap(ctx, cap, 0)) {
                *out = GL_FALSE;
                return 1;
            }
            return 0;
        }
        *out = mgl_vao_kept(ctx->vao, index, 1)->enabled != 0;
    }
    return 1;
}

/* texture environment */

static struct mgl_texenv *env_of(struct mgl_ctx *ctx)
{
    GLuint u = ctx->active_unit < MGL_FFP_UNITS ? ctx->active_unit : MGL_FFP_UNITS - 1;
    return &ctx->ffp->s.env[u];
}

static int get_tex_env(struct mgl_ctx *ctx, GLenum target, GLenum pname, GLfloat *out);

static void tex_env(struct mgl_ctx *ctx, GLenum target, GLenum pname, const GLfloat *v)
{
    float args[6] = {(float)target, (float)pname, v[0], 0, 0, 0};
    if (pname == GL_TEXTURE_ENV_COLOR) memcpy(args + 2, v, sizeof(float) * 4);
    if (record(ctx, MGL_OP_TEX_ENV, args, 6)) return;
    struct mgl_texenv *e = env_of(ctx);
    GLenum value = (GLenum)v[0];
    GLfloat now[4];
    int n = get_tex_env(ctx, target, pname, now);
    if (n && !memcmp(now, v, sizeof(GLfloat) * (size_t)n)) return;
    mgl_imm_sync();
    if (target == GL_POINT_SPRITE) {
        if (pname == GL_COORD_REPLACE) e->coord_replace = v[0] != 0;
        ctx->ffp->key_valid = 0;
        return;
    }
    if (target == GL_TEXTURE_FILTER_CONTROL) {
        if (pname == GL_TEXTURE_LOD_BIAS && e->lod_bias != v[0]) {
            e->lod_bias = v[0];
            ctx->dirty |= MGL_DIRTY_TEXTURES;
        }
        return;
    }
    switch (pname) {
    case GL_TEXTURE_ENV_MODE: e->mode = value; break;
    case GL_TEXTURE_ENV_COLOR: memcpy(e->color, v, sizeof(e->color)); return;
    case GL_COMBINE_RGB: e->combine_rgb = value; break;
    case GL_COMBINE_ALPHA: e->combine_alpha = value; break;
    case GL_SOURCE0_RGB: case GL_SOURCE1_RGB: case GL_SOURCE2_RGB: e->src_rgb[pname - GL_SOURCE0_RGB] = value; break;
    case GL_SOURCE0_ALPHA: case GL_SOURCE1_ALPHA: case GL_SOURCE2_ALPHA: e->src_alpha[pname - GL_SOURCE0_ALPHA] = value; break;
    case GL_OPERAND0_RGB: case GL_OPERAND1_RGB: case GL_OPERAND2_RGB: e->op_rgb[pname - GL_OPERAND0_RGB] = value; break;
    case GL_OPERAND0_ALPHA: case GL_OPERAND1_ALPHA: case GL_OPERAND2_ALPHA: e->op_alpha[pname - GL_OPERAND0_ALPHA] = value; break;
    case GL_RGB_SCALE: e->scale_rgb = v[0]; break;
    case GL_ALPHA_SCALE: e->scale_alpha = v[0]; break;
    default: mgl_error(ctx, GL_INVALID_ENUM); return;
    }
    ctx->ffp->key_valid = 0;
}

void mgl_glTexEnvf(GLenum target, GLenum pname, GLfloat v) { CTX; tex_env(ctx, target, pname, &v); }
void mgl_glTexEnvi(GLenum target, GLenum pname, GLint v) { CTX; GLfloat f = (GLfloat)v; tex_env(ctx, target, pname, &f); }

void mgl_glTexEnvfv(GLenum target, GLenum pname, const GLfloat *v)
{
    CTX;
    tex_env(ctx, target, pname, v);
}

void mgl_glTexEnviv(GLenum target, GLenum pname, const GLint *v)
{
    CTX;
    GLfloat f[4] = {(GLfloat)v[0], 0, 0, 0};
    if (pname == GL_TEXTURE_ENV_COLOR)
        for (int k = 0; k < 4; ++k) f[k] = v[k] / 2147483647.0f;
    tex_env(ctx, target, pname, f);
}

static int get_tex_env(struct mgl_ctx *ctx, GLenum target, GLenum pname, GLfloat *out)
{
    struct mgl_texenv *e = env_of(ctx);
    if (target == GL_POINT_SPRITE) {
        out[0] = (GLfloat)e->coord_replace;
        return 1;
    }
    if (target == GL_TEXTURE_FILTER_CONTROL) {
        out[0] = e->lod_bias;
        return 1;
    }
    switch (pname) {
    case GL_TEXTURE_ENV_MODE: out[0] = (GLfloat)e->mode; return 1;
    case GL_TEXTURE_ENV_COLOR: memcpy(out, e->color, sizeof(e->color)); return 4;
    case GL_COMBINE_RGB: out[0] = (GLfloat)e->combine_rgb; return 1;
    case GL_COMBINE_ALPHA: out[0] = (GLfloat)e->combine_alpha; return 1;
    case GL_SOURCE0_RGB: case GL_SOURCE1_RGB: case GL_SOURCE2_RGB: out[0] = (GLfloat)e->src_rgb[pname - GL_SOURCE0_RGB]; return 1;
    case GL_SOURCE0_ALPHA: case GL_SOURCE1_ALPHA: case GL_SOURCE2_ALPHA: out[0] = (GLfloat)e->src_alpha[pname - GL_SOURCE0_ALPHA]; return 1;
    case GL_OPERAND0_RGB: case GL_OPERAND1_RGB: case GL_OPERAND2_RGB: out[0] = (GLfloat)e->op_rgb[pname - GL_OPERAND0_RGB]; return 1;
    case GL_OPERAND0_ALPHA: case GL_OPERAND1_ALPHA: case GL_OPERAND2_ALPHA: out[0] = (GLfloat)e->op_alpha[pname - GL_OPERAND0_ALPHA]; return 1;
    case GL_RGB_SCALE: out[0] = e->scale_rgb; return 1;
    case GL_ALPHA_SCALE: out[0] = e->scale_alpha; return 1;
    default: mgl_error(ctx, GL_INVALID_ENUM); return 0;
    }
}

void mgl_glGetTexEnvfv(GLenum target, GLenum pname, GLfloat *out)
{
    CTX;
    get_tex_env(ctx, target, pname, out);
}

void mgl_glGetTexEnviv(GLenum target, GLenum pname, GLint *out)
{
    CTX;
    GLfloat f[4];
    int n = get_tex_env(ctx, target, pname, f);
    for (int k = 0; k < n; ++k) out[k] = pname == GL_TEXTURE_ENV_COLOR ? (GLint)(f[k] * 2147483647.0) : (GLint)f[k];
}

/* texture coordinate generation */

static void plane_to_eye(struct mgl_ctx *ctx, const GLfloat *p, GLfloat *out)
{
    float inv[16];
    invert(inv, mgl_ffp_modelview(ctx));
    for (int c = 0; c < 4; ++c) out[c] = p[0] * inv[c * 4] + p[1] * inv[c * 4 + 1] + p[2] * inv[c * 4 + 2] + p[3] * inv[c * 4 + 3];
}

static void tex_gen(struct mgl_ctx *ctx, GLenum coord, GLenum pname, const GLfloat *v)
{
    MGL_LISTS_COPY(v, sizeof(GLfloat) * (pname == GL_TEXTURE_GEN_MODE ? 1 : 4), tex_gen(mgl_current, coord, pname, kept));
    if (coord < GL_S || coord > GL_Q) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    GLuint u = ctx->active_unit < MGL_FFP_UNITS ? ctx->active_unit : MGL_FFP_UNITS - 1;
    struct mgl_texgen *g = &ctx->ffp->s.gen[u][coord - GL_S];
    switch (pname) {
    case GL_TEXTURE_GEN_MODE: g->mode = (GLenum)v[0]; ctx->ffp->key_valid = 0; break;
    case GL_OBJECT_PLANE: memcpy(g->object, v, sizeof(g->object)); break;
    case GL_EYE_PLANE: plane_to_eye(ctx, v, g->eye); break;
    default: mgl_error(ctx, GL_INVALID_ENUM); break;
    }
}

void mgl_glTexGeni(GLenum coord, GLenum pname, GLint v) { CTX; GLfloat f = (GLfloat)v; tex_gen(ctx, coord, pname, &f); }
void mgl_glTexGenf(GLenum coord, GLenum pname, GLfloat v) { CTX; tex_gen(ctx, coord, pname, &v); }
void mgl_glTexGend(GLenum coord, GLenum pname, GLdouble v) { CTX; GLfloat f = (GLfloat)v; tex_gen(ctx, coord, pname, &f); }
void mgl_glTexGenfv(GLenum coord, GLenum pname, const GLfloat *v) { CTX; tex_gen(ctx, coord, pname, v); }

void mgl_glTexGeniv(GLenum coord, GLenum pname, const GLint *v)
{
    CTX;
    GLfloat f[4] = {(GLfloat)v[0], 0, 0, 0};
    if (pname != GL_TEXTURE_GEN_MODE)
        for (int k = 0; k < 4; ++k) f[k] = (GLfloat)v[k];
    tex_gen(ctx, coord, pname, f);
}

void mgl_glTexGendv(GLenum coord, GLenum pname, const GLdouble *v)
{
    CTX;
    GLfloat f[4] = {(GLfloat)v[0], 0, 0, 0};
    if (pname != GL_TEXTURE_GEN_MODE)
        for (int k = 0; k < 4; ++k) f[k] = (GLfloat)v[k];
    tex_gen(ctx, coord, pname, f);
}

void mgl_glGetTexGenfv(GLenum coord, GLenum pname, GLfloat *out)
{
    CTX;
    if (coord < GL_S || coord > GL_Q) return;
    struct mgl_texgen *g = &ctx->ffp->s.gen[ctx->active_unit & 7][coord - GL_S];
    if (pname == GL_TEXTURE_GEN_MODE) out[0] = (GLfloat)g->mode;
    else if (pname == GL_OBJECT_PLANE) memcpy(out, g->object, sizeof(g->object));
    else if (pname == GL_EYE_PLANE) memcpy(out, g->eye, sizeof(g->eye));
}

void mgl_glGetTexGendv(GLenum coord, GLenum pname, GLdouble *out)
{
    GLfloat f[4] = {0};
    mgl_glGetTexGenfv(coord, pname, f);
    for (int k = 0; k < (pname == GL_TEXTURE_GEN_MODE ? 1 : 4); ++k) out[k] = f[k];
}

void mgl_glGetTexGeniv(GLenum coord, GLenum pname, GLint *out)
{
    GLfloat f[4] = {0};
    mgl_glGetTexGenfv(coord, pname, f);
    out[0] = (GLint)f[0];
    if (pname != GL_TEXTURE_GEN_MODE)
        for (int k = 1; k < 4; ++k) out[k] = (GLint)f[k];
}

/* per-fragment and lighting state */

void mgl_glAlphaFunc(GLenum func, GLclampf ref)
{
    CTX;
    float args[2] = {(float)func, ref};
    if (record(ctx, MGL_OP_ALPHA_FUNC, args, 2)) return;
    struct mgl_fixed_state *s = &ctx->ffp->s;
    if (s->alpha_func != func) ctx->ffp->key_valid = 0;
    s->alpha_func = func;
    s->alpha_ref = ref < 0 ? 0 : ref > 1 ? 1 : ref;
}

void mgl_glShadeModel(GLenum mode)
{
    CTX;
    float a = (float)mode;
    if (record(ctx, MGL_OP_SHADE_MODEL, &a, 1)) return;
    int changed = ctx->ffp->s.shade_model != mode;
    ctx->ffp->s.shade_model = mode;
    if (changed) {
        ctx->ffp->key_valid = 0;
        mgl_variants_changed(ctx);
    }
}

int mgl_flat_shading(struct mgl_ctx *ctx)
{
    if (!ctx->ffp || ctx->ffp->s.shade_model != GL_FLAT) return 0;
    return ctx->provoking == GL_FIRST_VERTEX_CONVENTION ? 2 : 1;
}

int mgl_vertex_order(struct mgl_ctx *ctx)
{
    int flat = mgl_flat_shading(ctx);
    return !flat ? MGL_ORDER_ANY : flat == 2 ? MGL_ORDER_FIRST : ctx->share->last_vertex ? MGL_ORDER_LAST : MGL_ORDER_LAST_FIRST;
}

static void fog(struct mgl_ctx *ctx, GLenum pname, const GLfloat *v)
{
    MGL_LISTS_COPY(v, sizeof(GLfloat) * (pname == GL_FOG_COLOR ? 4 : 1), fog(mgl_current, pname, kept));
    struct mgl_fixed_state *s = &ctx->ffp->s;
    switch (pname) {
    case GL_FOG_MODE: s->fog_mode = (GLenum)v[0]; ctx->ffp->key_valid = 0; break;
    case GL_FOG_DENSITY: s->fog_density = v[0]; break;
    case GL_FOG_START: s->fog_start = v[0]; break;
    case GL_FOG_END: s->fog_end = v[0]; break;
    case GL_FOG_COLOR: memcpy(s->fog_color, v, sizeof(s->fog_color)); break;
    case GL_FOG_COORD_SRC: s->fog_source = (GLenum)v[0]; ctx->ffp->key_valid = 0; break;
    case GL_FOG_INDEX: s->fog_index = v[0]; return;
    case 0x855A /* GL_FOG_DISTANCE_MODE_NV */: break;
    default: mgl_error(ctx, GL_INVALID_ENUM); break;
    }
}

void mgl_glFogf(GLenum pname, GLfloat v) { CTX; fog(ctx, pname, &v); }
void mgl_glFogi(GLenum pname, GLint v) { CTX; GLfloat f = (GLfloat)v; fog(ctx, pname, &f); }
void mgl_glFogfv(GLenum pname, const GLfloat *v) { CTX; fog(ctx, pname, v); }

void mgl_glFogiv(GLenum pname, const GLint *v)
{
    CTX;
    GLfloat f[4] = {(GLfloat)v[0], 0, 0, 0};
    if (pname == GL_FOG_COLOR)
        for (int k = 0; k < 4; ++k) f[k] = v[k] / 2147483647.0f;
    fog(ctx, pname, f);
}

static int light_count(GLenum pname)
{
    switch (pname) {
    case GL_AMBIENT: case GL_DIFFUSE: case GL_SPECULAR: case GL_POSITION: return 4;
    case GL_SPOT_DIRECTION: return 3;
    default: return 1;
    }
}

static void light(struct mgl_ctx *ctx, GLenum which, GLenum pname, const GLfloat *v)
{
    MGL_LISTS_COPY(v, sizeof(GLfloat) * (size_t)light_count(pname), light(mgl_current, which, pname, kept));
    if (which < GL_LIGHT0 || which >= GL_LIGHT0 + 8) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    struct mgl_light *l = &ctx->ffp->s.light[which - GL_LIGHT0];
    const float *mv = mgl_ffp_modelview(ctx);
    switch (pname) {
    case GL_AMBIENT: memcpy(l->ambient, v, sizeof(l->ambient)); break;
    case GL_DIFFUSE: memcpy(l->diffuse, v, sizeof(l->diffuse)); break;
    case GL_SPECULAR: memcpy(l->specular, v, sizeof(l->specular)); break;
    case GL_POSITION:
        for (int r = 0; r < 4; ++r) l->position[r] = mv[r] * v[0] + mv[4 + r] * v[1] + mv[8 + r] * v[2] + mv[12 + r] * v[3];
        break;
    case GL_SPOT_DIRECTION:
        for (int r = 0; r < 3; ++r) l->spot_direction[r] = mv[r] * v[0] + mv[4 + r] * v[1] + mv[8 + r] * v[2];
        l->spot_direction[3] = 0;
        break;
    case GL_SPOT_EXPONENT: l->spot_exponent = v[0]; break;
    case GL_SPOT_CUTOFF: l->spot_cutoff = v[0]; break;
    case GL_CONSTANT_ATTENUATION: l->attenuation[0] = v[0]; break;
    case GL_LINEAR_ATTENUATION: l->attenuation[1] = v[0]; break;
    case GL_QUADRATIC_ATTENUATION: l->attenuation[2] = v[0]; break;
    default: mgl_error(ctx, GL_INVALID_ENUM); break;
    }
}

void mgl_glLightf(GLenum l, GLenum pname, GLfloat v) { CTX; light(ctx, l, pname, &v); }
void mgl_glLighti(GLenum l, GLenum pname, GLint v) { CTX; GLfloat f = (GLfloat)v; light(ctx, l, pname, &f); }
void mgl_glLightfv(GLenum l, GLenum pname, const GLfloat *v) { CTX; light(ctx, l, pname, v); }

void mgl_glLightiv(GLenum l, GLenum pname, const GLint *v)
{
    CTX;
    GLfloat f[4] = {0, 0, 0, 0};
    int n = light_count(pname);
    int color = pname == GL_AMBIENT || pname == GL_DIFFUSE || pname == GL_SPECULAR;
    for (int k = 0; k < n; ++k) f[k] = color ? v[k] / 2147483647.0f : (GLfloat)v[k];
    light(ctx, l, pname, f);
}

void mgl_glGetLightfv(GLenum which, GLenum pname, GLfloat *out)
{
    CTX;
    if (which < GL_LIGHT0 || which >= GL_LIGHT0 + 8) return;
    struct mgl_light *l = &ctx->ffp->s.light[which - GL_LIGHT0];
    switch (pname) {
    case GL_AMBIENT: memcpy(out, l->ambient, 16); break;
    case GL_DIFFUSE: memcpy(out, l->diffuse, 16); break;
    case GL_SPECULAR: memcpy(out, l->specular, 16); break;
    case GL_POSITION: memcpy(out, l->position, 16); break;
    case GL_SPOT_DIRECTION: memcpy(out, l->spot_direction, 12); break;
    case GL_SPOT_EXPONENT: out[0] = l->spot_exponent; break;
    case GL_SPOT_CUTOFF: out[0] = l->spot_cutoff; break;
    case GL_CONSTANT_ATTENUATION: out[0] = l->attenuation[0]; break;
    case GL_LINEAR_ATTENUATION: out[0] = l->attenuation[1]; break;
    case GL_QUADRATIC_ATTENUATION: out[0] = l->attenuation[2]; break;
    default: mgl_error(ctx, GL_INVALID_ENUM); break;
    }
}

void mgl_glGetLightiv(GLenum which, GLenum pname, GLint *out)
{
    GLfloat f[4] = {0};
    mgl_glGetLightfv(which, pname, f);
    int color = pname == GL_AMBIENT || pname == GL_DIFFUSE || pname == GL_SPECULAR;
    for (int k = 0; k < light_count(pname); ++k) out[k] = color ? (GLint)(f[k] * 2147483647.0) : (GLint)f[k];
}

static void light_model(struct mgl_ctx *ctx, GLenum pname, const GLfloat *v)
{
    MGL_LISTS_COPY(v, sizeof(GLfloat) * (pname == GL_LIGHT_MODEL_AMBIENT ? 4 : 1), light_model(mgl_current, pname, kept));
    struct mgl_fixed_state *s = &ctx->ffp->s;
    switch (pname) {
    case GL_LIGHT_MODEL_AMBIENT: memcpy(s->model_ambient, v, sizeof(s->model_ambient)); return;
    case GL_LIGHT_MODEL_TWO_SIDE: s->two_side = v[0] != 0; mgl_variants_changed(ctx); break;
    case GL_LIGHT_MODEL_LOCAL_VIEWER: s->local_viewer = v[0] != 0; break;
    case GL_LIGHT_MODEL_COLOR_CONTROL: s->color_control = (GLenum)v[0]; break;
    default: mgl_error(ctx, GL_INVALID_ENUM); return;
    }
    ctx->ffp->key_valid = 0;
}

void mgl_glLightModelf(GLenum pname, GLfloat v) { CTX; light_model(ctx, pname, &v); }
void mgl_glLightModeli(GLenum pname, GLint v) { CTX; GLfloat f = (GLfloat)v; light_model(ctx, pname, &f); }
void mgl_glLightModelfv(GLenum pname, const GLfloat *v) { CTX; light_model(ctx, pname, v); }

void mgl_glLightModeliv(GLenum pname, const GLint *v)
{
    CTX;
    GLfloat f[4] = {(GLfloat)v[0], 0, 0, 0};
    if (pname == GL_LIGHT_MODEL_AMBIENT)
        for (int k = 0; k < 4; ++k) f[k] = v[k] / 2147483647.0f;
    light_model(ctx, pname, f);
}

static void material(struct mgl_ctx *ctx, GLenum face, GLenum pname, const GLfloat *v)
{
    float args[6] = {(float)face, (float)pname, v[0], 0, 0, 0};
    if (pname != GL_SHININESS) memcpy(args + 2, v, sizeof(float) * (pname == GL_COLOR_INDEXES ? 3 : 4));
    if (record(ctx, MGL_OP_MATERIAL, args, 6)) return;
    for (int k = 0; k < 2; ++k) {
        if ((k == 0 && face == GL_BACK) || (k == 1 && face == GL_FRONT)) continue;
        struct mgl_material *m = &ctx->ffp->s.material[k];
        switch (pname) {
        case GL_AMBIENT: case GL_DIFFUSE: case GL_SPECULAR: case GL_EMISSION: case GL_AMBIENT_AND_DIFFUSE: set_material(m, pname, v); break;
        case GL_SHININESS: m->shininess = v[0]; break;
        case GL_COLOR_INDEXES: memcpy(ctx->ffp->s.color_indexes[k], v, 12); break;
        default: mgl_error(ctx, GL_INVALID_ENUM); return;
        }
    }
}

void mgl_glMaterialf(GLenum face, GLenum pname, GLfloat v) { CTX; material(ctx, face, pname, &v); }
void mgl_glMateriali(GLenum face, GLenum pname, GLint v) { CTX; GLfloat f = (GLfloat)v; material(ctx, face, pname, &f); }
void mgl_glMaterialfv(GLenum face, GLenum pname, const GLfloat *v) { CTX; material(ctx, face, pname, v); }

void mgl_glMaterialiv(GLenum face, GLenum pname, const GLint *v)
{
    CTX;
    GLfloat f[4] = {(GLfloat)v[0], 0, 0, 0};
    if (pname == GL_COLOR_INDEXES)
        for (int k = 1; k < 3; ++k) f[k] = (GLfloat)v[k];
    else if (pname != GL_SHININESS)
        for (int k = 0; k < 4; ++k) f[k] = v[k] / 2147483647.0f;
    material(ctx, face, pname, f);
}

void mgl_glGetMaterialfv(GLenum face, GLenum pname, GLfloat *out)
{
    CTX;
    struct mgl_material *m = &ctx->ffp->s.material[face == GL_BACK ? 1 : 0];
    track_material(ctx);
    switch (pname) {
    case GL_AMBIENT: memcpy(out, m->ambient, 16); break;
    case GL_DIFFUSE: memcpy(out, m->diffuse, 16); break;
    case GL_SPECULAR: memcpy(out, m->specular, 16); break;
    case GL_EMISSION: memcpy(out, m->emission, 16); break;
    case GL_SHININESS: out[0] = m->shininess; break;
    case GL_COLOR_INDEXES: memcpy(out, ctx->ffp->s.color_indexes[face == GL_BACK], 12); break;
    default: mgl_error(ctx, GL_INVALID_ENUM); break;
    }
}

void mgl_glGetMaterialiv(GLenum face, GLenum pname, GLint *out)
{
    GLfloat f[4] = {0};
    mgl_glGetMaterialfv(face, pname, f);
    int n = pname == GL_SHININESS ? 1 : pname == GL_COLOR_INDEXES ? 3 : 4;
    for (int k = 0; k < n; ++k) out[k] = n == 4 ? (GLint)(f[k] * 2147483647.0) : (GLint)f[k];
}

void mgl_glColorMaterial(GLenum face, GLenum mode)
{
    MGL_LISTS(mgl_glColorMaterial(face, mode));
    CTX;
    struct mgl_fixed_state *s = &ctx->ffp->s;
    if (s->cm_face != face || s->cm_mode != mode) {
        track_material(ctx);
        ctx->ffp->key_valid = 0;
    }
    s->cm_face = face;
    s->cm_mode = mode;
}

void mgl_glClipPlane(GLenum plane, const GLdouble *eq)
{
    CTX;
    MGL_LISTS_COPY(eq, sizeof(GLdouble) * 4, mgl_glClipPlane(plane, kept));
    if (plane < GL_CLIP_PLANE0 || plane >= GL_CLIP_PLANE0 + 8) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    GLfloat p[4] = {(GLfloat)eq[0], (GLfloat)eq[1], (GLfloat)eq[2], (GLfloat)eq[3]};
    plane_to_eye(ctx, p, ctx->ffp->s.clip[plane - GL_CLIP_PLANE0]);
}

void mgl_glGetClipPlane(GLenum plane, GLdouble *eq)
{
    CTX;
    if (plane < GL_CLIP_PLANE0 || plane >= GL_CLIP_PLANE0 + 8) return;
    for (int k = 0; k < 4; ++k) eq[k] = ctx->ffp->s.clip[plane - GL_CLIP_PLANE0][k];
}

static void point_parameter(struct mgl_ctx *ctx, GLenum pname, const GLfloat *v)
{
    MGL_LISTS_COPY(v, sizeof(GLfloat) * (pname == GL_POINT_DISTANCE_ATTENUATION ? 3 : 1), point_parameter(mgl_current, pname, kept));
    struct mgl_fixed_state *s = &ctx->ffp->s;
    switch (pname) {
    case GL_POINT_SIZE_MIN: s->point_min = v[0]; break;
    case GL_POINT_SIZE_MAX: s->point_max = v[0]; break;
    case GL_POINT_FADE_THRESHOLD_SIZE: s->point_fade = v[0]; break;
    case GL_POINT_DISTANCE_ATTENUATION: memcpy(s->point_atten, v, sizeof(s->point_atten)); ctx->ffp->key_valid = 0; break;
    case GL_POINT_SPRITE_COORD_ORIGIN:
        if (v[0] != GL_UPPER_LEFT && v[0] != GL_LOWER_LEFT) {
            mgl_error(ctx, GL_INVALID_VALUE);
            return;
        }
        s->point_origin = (GLenum)v[0];
        mgl_variants_changed(ctx);
        break;
    default: mgl_error(ctx, GL_INVALID_ENUM); break;
    }
}

void mgl_glPointParameterf(GLenum pname, GLfloat v) { CTX; point_parameter(ctx, pname, &v); }
void mgl_glPointParameterfv(GLenum pname, const GLfloat *v) { CTX; point_parameter(ctx, pname, v); }
void mgl_glPointParameteri(GLenum pname, GLint v) { CTX; GLfloat f = (GLfloat)v; point_parameter(ctx, pname, &f); }

void mgl_glPointParameteriv(GLenum pname, const GLint *v)
{
    CTX;
    GLfloat f[3] = {(GLfloat)v[0], 0, 0};
    if (pname == GL_POINT_DISTANCE_ATTENUATION) {
        f[1] = (GLfloat)v[1];
        f[2] = (GLfloat)v[2];
    }
    point_parameter(ctx, pname, f);
}

void mgl_glPointParameteriNV(GLenum pname, GLint v) { mgl_glPointParameteri(pname, v); }
void mgl_glPointParameterivNV(GLenum pname, const GLint *v) { mgl_glPointParameteriv(pname, v); }

void mgl_glPointParameterfARB(GLenum pname, GLfloat v) { mgl_glPointParameterf(pname, v); }
void mgl_glPointParameterfvARB(GLenum pname, const GLfloat *v) { mgl_glPointParameterfv(pname, v); }

void mgl_glLineStipple(GLint factor, GLushort pattern)
{
    MGL_LISTS(mgl_glLineStipple(factor, pattern));
    CTX;
    ctx->ffp->s.stipple_factor = factor < 1 ? 1 : factor > 256 ? 256 : factor;
    ctx->ffp->s.stipple_pattern = pattern;
}


void mgl_glPixelZoom(GLfloat x, GLfloat y)
{
    MGL_LISTS(mgl_glPixelZoom(x, y));
    CTX;
    ctx->ffp->s.zoom[0] = x;
    ctx->ffp->s.zoom[1] = y;
}

/* client arrays */

void mgl_glEnableClientState(GLenum array)
{
    CTX;
    unsigned index = client_index(ctx, array);
    if (array == GL_ELEMENT_ARRAY_APPLE) ctx->ffp->elements_on = 1;
    if (array == GL_EDGE_FLAG_ARRAY) ctx->ffp->edge_flags.enabled = 1;
    if (array == GL_INDEX_ARRAY) ctx->ffp->indices.enabled = 1;
    if (array == GL_VERTEX_ARRAY_RANGE_APPLE) ctx->ffp->range_on = 1;
    if (array == GL_INDEX_ARRAY || array == GL_EDGE_FLAG_ARRAY || array == GL_ELEMENT_ARRAY_APPLE || array == GL_VERTEX_ARRAY_RANGE_APPLE) return;
    if (index == ~0u) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (index == MGL_ATTRIB_WEIGHT) ctx->ffp->key_valid = 0;
    if (!mgl_vao_kept(ctx->vao, index, 1)->enabled) {
        mgl_vao_array(ctx->vao, index, 1)->enabled = 1;
        ctx->dirty |= MGL_DIRTY_VERTEX | MGL_DIRTY_PIPELINE;
    }
}

void mgl_glDisableClientState(GLenum array)
{
    CTX;
    unsigned index = client_index(ctx, array);
    if (array == GL_ELEMENT_ARRAY_APPLE) ctx->ffp->elements_on = 0;
    if (array == GL_EDGE_FLAG_ARRAY) ctx->ffp->edge_flags.enabled = 0;
    if (array == GL_INDEX_ARRAY) ctx->ffp->indices.enabled = 0;
    if (array == GL_VERTEX_ARRAY_RANGE_APPLE) ctx->ffp->range_on = 0;
    if (array == GL_INDEX_ARRAY || array == GL_EDGE_FLAG_ARRAY || array == GL_ELEMENT_ARRAY_APPLE || array == GL_VERTEX_ARRAY_RANGE_APPLE) return;
    if (index == ~0u) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (index == MGL_ATTRIB_WEIGHT) ctx->ffp->key_valid = 0;
    if (mgl_vao_kept(ctx->vao, index, 1)->enabled) {
        mgl_vao_array(ctx->vao, index, 1)->enabled = 0;
        ctx->dirty |= MGL_DIRTY_VERTEX | MGL_DIRTY_PIPELINE;
    }
}

void mgl_glClientActiveTexture(GLenum unit)
{
    CTX;
    if (unit < GL_TEXTURE0 || unit >= GL_TEXTURE0 + MGL_FFP_UNITS) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    ctx->ffp->client_unit = unit - GL_TEXTURE0;
}

void mgl_glClientActiveTextureARB(GLenum unit) { mgl_glClientActiveTexture(unit); }

static void pointer(struct mgl_ctx *ctx, unsigned index, GLint size, GLenum type, GLboolean normalized, GLsizei stride,
                    const GLvoid *data)
{
    if (stride < 0 || (size != GL_BGRA && (size < 1 || size > 4))) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    struct mgl_attrib *a = mgl_vao_array(ctx->vao, index, 1);
    a->buffer = ctx->array_buffer;
    a->size = size;
    a->type = type;
    a->normalized = normalized;
    a->integer = GL_FALSE;
    a->stride = stride;
    a->offset = (uintptr_t)data;
    a->divisor = 0;
    ctx->dirty |= MGL_DIRTY_VERTEX | MGL_DIRTY_PIPELINE;
}

static GLboolean color_normalized(GLenum type) { return type != GL_FLOAT && type != GL_DOUBLE; }

void mgl_glVertexPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *data)
{
    CTX;
    pointer(ctx, MGL_ATTRIB_VERTEX, size, type, GL_FALSE, stride, data);
}

void mgl_glNormalPointer(GLenum type, GLsizei stride, const GLvoid *data)
{
    CTX;
    pointer(ctx, MGL_ATTRIB_NORMAL, 3, type, color_normalized(type), stride, data);
}

void mgl_glColorPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *data)
{
    CTX;
    pointer(ctx, MGL_ATTRIB_COLOR, size, type, color_normalized(type), stride, data);
}

void mgl_glSecondaryColorPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *data)
{
    CTX;
    pointer(ctx, MGL_ATTRIB_SECONDARY_COLOR, size, type, color_normalized(type), stride, data);
}

void mgl_glSecondaryColorPointerEXT(GLint size, GLenum type, GLsizei stride, const GLvoid *data)
{
    mgl_glSecondaryColorPointer(size, type, stride, data);
}

void mgl_glFogCoordPointer(GLenum type, GLsizei stride, const GLvoid *data)
{
    CTX;
    pointer(ctx, MGL_ATTRIB_FOG_COORD, 1, type, GL_FALSE, stride, data);
}

void mgl_glFogCoordPointerEXT(GLenum type, GLsizei stride, const GLvoid *data) { mgl_glFogCoordPointer(type, stride, data); }

void mgl_glPointSizePointerAPPLE(GLenum type, GLsizei stride, const GLvoid *data)
{
    CTX;
    pointer(ctx, MGL_ATTRIB_POINT_SIZE, 1, type, GL_FALSE, stride, data);
}

void mgl_glWeightPointerARB(GLint size, GLenum type, GLsizei stride, const GLvoid *data)
{
    CTX;
    switch (type) {
    case GL_BYTE: case GL_UNSIGNED_BYTE: case GL_SHORT: case GL_UNSIGNED_SHORT: case GL_INT: case GL_UNSIGNED_INT: case GL_FLOAT: case GL_DOUBLE: break;
    default: mgl_error(ctx, GL_INVALID_ENUM); return;
    }
    if (size == GL_BGRA) size = 0;
    pointer(ctx, MGL_ATTRIB_WEIGHT, size, type, color_normalized(type), stride, data);
    ctx->ffp->key_valid = 0;
}

void mgl_glVertexBlendARB(GLint count)
{
    CTX;
    MGL_LISTED(ctx, mgl_glVertexBlendARB(count));
    if (ctx->ffp->imm.active || count < 1 || count > MGL_VERTEX_UNITS) {
        mgl_error(ctx, ctx->ffp->imm.active ? GL_INVALID_OPERATION : GL_INVALID_VALUE);
        return;
    }
    ctx->ffp->s.vertex_units = count;
    ctx->ffp->key_valid = 0;
}

void mgl_glTexCoordPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *data)
{
    CTX;
    pointer(ctx, MGL_ATTRIB_TEXCOORD0 + (ctx->ffp->client_unit & 7), size, type, GL_FALSE, stride, data);
}

void mgl_glEdgeFlagPointer(GLsizei stride, const GLvoid *data)
{
    CTX;
    if (stride < 0) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    struct mgl_attrib *a = &ctx->ffp->edge_flags;
    a->buffer = ctx->array_buffer;
    a->stride = stride;
    a->offset = (uintptr_t)data;
}

void mgl_glIndexPointer(GLenum type, GLsizei stride, const GLvoid *data)
{
    CTX;
    int size = type == GL_UNSIGNED_BYTE ? 1 : type == GL_SHORT ? 2 : type == GL_INT || type == GL_FLOAT ? 4 : type == GL_DOUBLE ? 8 : 0;
    if (!size || stride < 0) {
        mgl_error(ctx, size ? GL_INVALID_VALUE : GL_INVALID_ENUM);
        return;
    }
    struct mgl_attrib *a = &ctx->ffp->indices;
    a->buffer = ctx->array_buffer;
    a->type = type;
    a->stride = stride ? stride : size;
    a->offset = (uintptr_t)data;
}

/* Color indices: no buffer holds any, so their state is all there is. */

void mgl_glIndexf(GLfloat v)
{
    CTX;
    MGL_LISTED(ctx, mgl_glIndexf(v));
    ctx->ffp->s.index = v;
}

void mgl_glIndexd(GLdouble v) { mgl_glIndexf((GLfloat)v); }
void mgl_glIndexi(GLint v) { mgl_glIndexf((GLfloat)v); }
void mgl_glIndexs(GLshort v) { mgl_glIndexf(v); }
void mgl_glIndexub(GLubyte v) { mgl_glIndexf(v); }
void mgl_glIndexfv(const GLfloat *v) { mgl_glIndexf(*v); }
void mgl_glIndexdv(const GLdouble *v) { mgl_glIndexf((GLfloat)*v); }
void mgl_glIndexiv(const GLint *v) { mgl_glIndexf((GLfloat)*v); }
void mgl_glIndexsv(const GLshort *v) { mgl_glIndexf(*v); }
void mgl_glIndexubv(const GLubyte *v) { mgl_glIndexf(*v); }

void mgl_glClearIndex(GLfloat v)
{
    CTX;
    MGL_LISTED(ctx, mgl_glClearIndex(v));
    if (ctx->ffp->imm.active) mgl_error(ctx, GL_INVALID_OPERATION);
    else ctx->ffp->s.clear_index = v;
}

void mgl_glIndexMask(GLuint mask)
{
    CTX;
    MGL_LISTED(ctx, mgl_glIndexMask(mask));
    if (ctx->ffp->imm.active) mgl_error(ctx, GL_INVALID_OPERATION);
    else ctx->ffp->s.index_mask = mask;
}

void mgl_glInterleavedArrays(GLenum format, GLsizei stride, const GLvoid *data)
{
    CTX;
    int tc = 0, cs = 0, ns = 0, vs = 0, csize = 0;
    GLenum ctype = GL_FLOAT;
    switch (format) {
    case GL_V2F: vs = 2; break;
    case GL_V3F: vs = 3; break;
    case GL_C4UB_V2F: cs = 4; csize = 4; ctype = GL_UNSIGNED_BYTE; vs = 2; break;
    case GL_C4UB_V3F: cs = 4; csize = 4; ctype = GL_UNSIGNED_BYTE; vs = 3; break;
    case GL_C3F_V3F: cs = 3; csize = 12; vs = 3; break;
    case GL_N3F_V3F: ns = 1; vs = 3; break;
    case GL_C4F_N3F_V3F: cs = 4; csize = 16; ns = 1; vs = 3; break;
    case GL_T2F_V3F: tc = 2; vs = 3; break;
    case GL_T4F_V4F: tc = 4; vs = 4; break;
    case GL_T2F_C4UB_V3F: tc = 2; cs = 4; csize = 4; ctype = GL_UNSIGNED_BYTE; vs = 3; break;
    case GL_T2F_C3F_V3F: tc = 2; cs = 3; csize = 12; vs = 3; break;
    case GL_T2F_N3F_V3F: tc = 2; ns = 1; vs = 3; break;
    case GL_T2F_C4F_N3F_V3F: tc = 2; cs = 4; csize = 16; ns = 1; vs = 3; break;
    case GL_T4F_C4F_N3F_V4F: tc = 4; cs = 4; csize = 16; ns = 1; vs = 4; break;
    default: mgl_error(ctx, GL_INVALID_ENUM); return;
    }
    int pc = tc * 4, pn = pc + csize, pv = pn + (ns ? 12 : 0);
    int size = pv + vs * 4;
    if (!stride) stride = size;
    const uint8_t *base = data;
    unsigned unit = MGL_ATTRIB_TEXCOORD0 + (ctx->ffp->client_unit & 7);
    struct mgl_vao *v = ctx->vao;
    mgl_vao_array(v, unit, 1)->enabled = tc != 0;
    mgl_vao_array(v, MGL_ATTRIB_COLOR, 1)->enabled = cs != 0;
    mgl_vao_array(v, MGL_ATTRIB_NORMAL, 1)->enabled = ns != 0;
    mgl_vao_array(v, MGL_ATTRIB_VERTEX, 1)->enabled = 1;
    mgl_vao_array(v, MGL_ATTRIB_SECONDARY_COLOR, 1)->enabled = 0;
    mgl_vao_array(v, MGL_ATTRIB_FOG_COORD, 1)->enabled = 0;
    for (unsigned k = MGL_ATTRIB_TEXCOORD0; k < MGL_ATTRIB_TEXCOORD0 + MGL_FFP_UNITS; ++k)
        if (k != unit) mgl_vao_array(v, k, 1)->enabled = 0;
    if (tc) pointer(ctx, unit, tc, GL_FLOAT, GL_FALSE, stride, base);
    if (cs) pointer(ctx, MGL_ATTRIB_COLOR, cs, ctype, ctype != GL_FLOAT, stride, base + pc);
    if (ns) pointer(ctx, MGL_ATTRIB_NORMAL, 3, GL_FLOAT, GL_FALSE, stride, base + pn);
    pointer(ctx, MGL_ATTRIB_VERTEX, vs, GL_FLOAT, GL_FALSE, stride, base + pv);
}

/* The arrays are read in place, so a range needs nothing. */
void mgl_glVertexArrayRangeAPPLE(GLsizei length, const GLvoid *pointer)
{
    CTX;
    if (length < 0) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    ctx->ffp->range_length = length;
    ctx->ffp->range = pointer;
}

void mgl_glFlushVertexArrayRangeAPPLE(GLsizei length, const GLvoid *pointer)
{
    CTX;
    (void)pointer;
    if (length < 0) mgl_error(ctx, GL_INVALID_VALUE);
}

void mgl_glVertexArrayParameteriAPPLE(GLenum pname, GLint value)
{
    CTX;
    if (pname != 0x851F /* GL_VERTEX_ARRAY_STORAGE_HINT_APPLE */ || (value != 0x85BD && value != 0x85BE && value != 0x85BF)) mgl_error(ctx, GL_INVALID_ENUM);
    else ctx->ffp->range_hint = (GLenum)value;
}

void mgl_glLockArraysEXT(GLint first, GLsizei count)
{
    (void)first;
    (void)count;
}

void mgl_glUnlockArraysEXT(void) {}

void *mgl_ffp_pointer(GLenum pname)
{
    struct mgl_ctx *ctx = mgl_current;
    if (!ctx || !ctx->ffp) return NULL;
    unsigned index;
    switch (pname) {
    case GL_SELECTION_BUFFER_POINTER: return ctx->ffp->select.values;
    case GL_FEEDBACK_BUFFER_POINTER: return ctx->ffp->feedback.values;
    case GL_EDGE_FLAG_ARRAY_POINTER: return (void *)ctx->ffp->edge_flags.offset;
    case GL_INDEX_ARRAY_POINTER: return (void *)ctx->ffp->indices.offset;
    case GL_VERTEX_ARRAY_RANGE_POINTER_APPLE: return (void *)ctx->ffp->range;
    case GL_VERTEX_ARRAY_POINTER: index = MGL_ATTRIB_VERTEX; break;
    case GL_NORMAL_ARRAY_POINTER: index = MGL_ATTRIB_NORMAL; break;
    case GL_COLOR_ARRAY_POINTER: index = MGL_ATTRIB_COLOR; break;
    case GL_SECONDARY_COLOR_ARRAY_POINTER: index = MGL_ATTRIB_SECONDARY_COLOR; break;
    case GL_FOG_COORD_ARRAY_POINTER: index = MGL_ATTRIB_FOG_COORD; break;
    case GL_POINT_SIZE_ARRAY_POINTER_APPLE: index = MGL_ATTRIB_POINT_SIZE; break;
    case GL_WEIGHT_ARRAY_POINTER_ARB: index = MGL_ATTRIB_WEIGHT; break;
    case GL_TEXTURE_COORD_ARRAY_POINTER: index = MGL_ATTRIB_TEXCOORD0 + (ctx->ffp->client_unit & 7); break;
    default: return NULL;
    }
    return (void *)mgl_vao_kept(ctx->vao, index, 1)->offset;
}

int mgl_ffp_pointer_is_offset(GLenum pname)
{
    struct mgl_ctx *ctx = mgl_current;
    if (!ctx || !ctx->ffp) return 0;
    unsigned index;
    switch (pname) {
    case GL_EDGE_FLAG_ARRAY_POINTER: return ctx->ffp->edge_flags.buffer != NULL;
    case GL_INDEX_ARRAY_POINTER: return ctx->ffp->indices.buffer != NULL;
    case GL_VERTEX_ARRAY_POINTER: index = MGL_ATTRIB_VERTEX; break;
    case GL_NORMAL_ARRAY_POINTER: index = MGL_ATTRIB_NORMAL; break;
    case GL_COLOR_ARRAY_POINTER: index = MGL_ATTRIB_COLOR; break;
    case GL_SECONDARY_COLOR_ARRAY_POINTER: index = MGL_ATTRIB_SECONDARY_COLOR; break;
    case GL_FOG_COORD_ARRAY_POINTER: index = MGL_ATTRIB_FOG_COORD; break;
    case GL_POINT_SIZE_ARRAY_POINTER_APPLE: index = MGL_ATTRIB_POINT_SIZE; break;
    case GL_WEIGHT_ARRAY_POINTER_ARB: index = MGL_ATTRIB_WEIGHT; break;
    case GL_TEXTURE_COORD_ARRAY_POINTER: index = MGL_ATTRIB_TEXCOORD0 + (ctx->ffp->client_unit & 7); break;
    default: return 0;
    }
    return mgl_vao_kept(ctx->vao, index, 1)->buffer != NULL;
}

/* attribute stacks */

static void save_frame(struct mgl_ctx *ctx, struct mgl_attrib_frame *a)
{
    a->fixed = ctx->ffp->s;
    memcpy(a->current, ctx->current_attrib, sizeof(a->current));
    memcpy(a->viewport, ctx->viewport, sizeof(a->viewport));
    memcpy(a->scissor, ctx->scissor, sizeof(a->scissor));
    memcpy(a->depth_range, ctx->depth_range, sizeof(a->depth_range));
    a->clear_depth = ctx->clear_depth;
    a->scissor_test = ctx->scissor_test;
    a->cull = ctx->cull;
    a->depth_test = ctx->depth_test;
    a->stencil_test = ctx->stencil_test;
    a->polygon_offset_fill = ctx->polygon_offset_fill;
    a->polygon_offset_line = ctx->polygon_offset_line;
    a->multisample = ctx->multisample;
    a->dither = ctx->dither;
    a->line_smooth = ctx->line_smooth;
    a->polygon_smooth = ctx->polygon_smooth;
    a->sample_alpha = ctx->sample_alpha;
    a->sample_alpha_one = ctx->sample_alpha_one;
    a->sample_coverage = ctx->sample_coverage;
    a->coverage_value = ctx->coverage_value;
    a->coverage_invert = ctx->coverage_invert;
    a->stencil_two_side = ctx->stencil_two_side;
    a->polygon_offset_point = ctx->polygon_offset_point;
    a->depth_clamp = ctx->depth_clamp;
    a->depth_bounds_test = ctx->depth_bounds_test;
    memcpy(a->depth_bounds, ctx->depth_bounds, sizeof(a->depth_bounds));
    a->vertex_two_side = ctx->vertex_two_side;
    memcpy(a->arb_enabled, ctx->arb_enabled, sizeof(a->arb_enabled));
    a->stencil_back = ctx->stencil_back;
    a->active_stencil_face = ctx->active_stencil_face;
    a->vertex_point_size = ctx->ffp->vertex_point_size;
    memcpy(a->clear_integer, ctx->clear_integer, sizeof(a->clear_integer));
    a->clear_is_integer = ctx->clear_is_integer;
    a->program_point_size = ctx->program_point_size;
    a->framebuffer_srgb = ctx->framebuffer_srgb;
    a->cull_face = ctx->cull_face;
    a->front_face = ctx->front_face;
    a->polygon_mode = ctx->polygon_mode;
    a->polygon_mode_back = ctx->polygon_mode_back;
    a->depth_func = ctx->depth_func;
    a->depth_mask = ctx->depth_mask;
    a->polygon_factor = ctx->polygon_factor;
    a->polygon_units = ctx->polygon_units;
    a->line_width = ctx->line_width;
    a->point_size = ctx->point_size;
    memcpy(a->clear_color, ctx->clear_color, sizeof(a->clear_color));
    memcpy(a->clear_accum, ctx->accum.clear, sizeof(a->clear_accum));
    memcpy(a->blend_color, ctx->blend_color, sizeof(a->blend_color));
    memcpy(a->blend, ctx->blend, sizeof(a->blend));
    memcpy(a->stencil, ctx->stencil, sizeof(a->stencil));
    a->clear_stencil = ctx->clear_stencil;
    a->active_unit = ctx->active_unit;
    memcpy(a->units, ctx->units, sizeof(a->units));
    memcpy(a->draw_buffers, ctx->draw_fb->draw_buffers, sizeof(a->draw_buffers));
    a->read_buffer = ctx->read_fb->read_buffer;
}

static void keep_textures(struct mgl_ctx *ctx, struct mgl_attrib_frame *a)
{
    struct mgl_texture *kept[(MGL_UNITS + 1) * 8];
    int n = 0;
    for (int t = 0; t < 8; ++t)
        if (ctx->unnamed[t]) kept[n++] = ctx->unnamed[t];
    for (int u = 0; u < MGL_UNITS; ++u)
        for (int t = 0; t < 8; ++t)
            if (ctx->units[u][t] && ctx->units[u][t]->name) kept[n++] = ctx->units[u][t];
    a->textures = malloc(sizeof(*a->textures) * (size_t)(n + 1));
    a->ntextures = n;
    for (int k = 0; k < n; ++k)
        a->textures[k] = (struct mgl_kept_texture){kept[k], kept[k]->sampler, kept[k]->base_level, kept[k]->max_level, kept[k]->generate_mipmap,
                                                   kept[k]->priority, kept[k]->depth_mode};
}

void mgl_glPushAttrib(GLbitfield mask)
{
    MGL_LISTS(mgl_glPushAttrib(mask));
    CTX;
    struct mgl_ffp *f = ctx->ffp;
    if (f->attrib_depth >= MGL_DEPTH_ATTRIB) {
        mgl_error(ctx, GL_STACK_OVERFLOW);
        return;
    }
    struct mgl_attrib_frame *a = malloc(sizeof(*a));
    a->mask = mask;
    a->list_base = f->list_base;
    save_frame(ctx, a);
    a->textures = NULL;
    a->ntextures = 0;
    if (mask & GL_TEXTURE_BIT) keep_textures(ctx, a);
    f->attrib_stack[f->attrib_depth++] = a;
}

static int texture_alive(struct mgl_ctx *ctx, struct mgl_texture *t)
{
    if (!t || !t->name) return 1;
    pthread_mutex_lock(&ctx->share->lock);
    int alive = mgl_names_get(&ctx->share->textures, t->name) == t;
    pthread_mutex_unlock(&ctx->share->lock);
    return alive;
}

static void restore_textures(struct mgl_ctx *ctx, const struct mgl_attrib_frame *a)
{
    for (int k = 0; k < a->ntextures; ++k) {
        const struct mgl_kept_texture *o = &a->textures[k];
        struct mgl_texture *t = o->texture;
        if (!texture_alive(ctx, t)) continue;
        t->generate_mipmap = o->generate_mipmap;
        t->priority = o->priority;
        if (memcmp(&t->sampler, &o->sampler, sizeof(t->sampler))) {
            t->sampler = o->sampler;
            [t->sampler_state release];
            t->sampler_state = nil;
        }
        if (t->base_level == o->base_level && t->max_level == o->max_level && t->depth_mode == o->depth_mode) continue;
        t->base_level = o->base_level;
        t->max_level = o->max_level;
        t->depth_mode = o->depth_mode;
        [t->view release];
        [t->undecoded release];
        t->view = t->undecoded = nil;
    }
}

static void restore_enables(struct mgl_ctx *ctx, const struct mgl_attrib_frame *a)
{
    struct mgl_fixed_state *s = &ctx->ffp->s;
    const struct mgl_fixed_state *o = &a->fixed;
    s->alpha_test = o->alpha_test;
    s->fog = o->fog;
    s->lighting = o->lighting;
    s->lights = o->lights;
    s->color_material = o->color_material;
    s->normalize = o->normalize;
    s->rescale_normal = o->rescale_normal;
    s->color_sum = o->color_sum;
    s->clip_enabled = o->clip_enabled;
    s->point_smooth = o->point_smooth;
    s->point_sprite = o->point_sprite;
    s->line_stipple = o->line_stipple;
    s->polygon_stipple = o->polygon_stipple;
    s->color_logic_op = o->color_logic_op;
    s->maps = o->maps;
    s->vertex_blend = o->vertex_blend;
    s->weight_unity = o->weight_unity;
    memcpy(s->attrib_maps, o->attrib_maps, sizeof(s->attrib_maps));
    memcpy(s->pixel.enabled, o->pixel.enabled, sizeof(s->pixel.enabled));
    memcpy(s->tex_enabled, o->tex_enabled, sizeof(s->tex_enabled));
    memcpy(s->gen_enabled, o->gen_enabled, sizeof(s->gen_enabled));
    ctx->scissor_test = a->scissor_test;
    ctx->cull = a->cull;
    ctx->depth_test = a->depth_test;
    ctx->stencil_test = a->stencil_test;
    ctx->polygon_offset_fill = a->polygon_offset_fill;
    ctx->polygon_offset_line = a->polygon_offset_line;
    ctx->multisample = a->multisample;
    ctx->dither = a->dither;
    ctx->line_smooth = a->line_smooth;
    ctx->polygon_smooth = a->polygon_smooth;
    ctx->sample_alpha = a->sample_alpha;
    ctx->sample_alpha_one = a->sample_alpha_one;
    ctx->sample_coverage = a->sample_coverage;
    ctx->stencil_two_side = a->stencil_two_side;
    ctx->stencil_back = a->stencil_back;
    ctx->ffp->vertex_point_size = a->vertex_point_size;
    ctx->polygon_offset_point = a->polygon_offset_point;
    ctx->depth_clamp = a->depth_clamp;
    ctx->depth_bounds_test = a->depth_bounds_test;
    ctx->vertex_two_side = a->vertex_two_side;
    ctx->program_point_size = a->program_point_size;
    if (ctx->framebuffer_srgb != a->framebuffer_srgb) ctx->pass_dirty = 1;
    ctx->framebuffer_srgb = a->framebuffer_srgb;
    if (memcmp(ctx->arb_enabled, a->arb_enabled, sizeof(ctx->arb_enabled))) {
        memcpy(ctx->arb_enabled, a->arb_enabled, sizeof(ctx->arb_enabled));
        mgl_arb_enable_changed(ctx);
    }
    s->index_logic_op = o->index_logic_op;
    s->raster_unclipped = o->raster_unclipped;
    for (int k = 0; k < MGL_DRAW_BUFFERS; ++k) ctx->blend[k].enabled = a->blend[k].enabled;
}

void mgl_glPopAttrib(void)
{
    MGL_LISTS(mgl_glPopAttrib());
    CTX;
    struct mgl_ffp *f = ctx->ffp;
    if (!f->attrib_depth) {
        mgl_error(ctx, GL_STACK_UNDERFLOW);
        return;
    }
    struct mgl_attrib_frame *a = f->attrib_stack[--f->attrib_depth];
    GLbitfield m = a->mask;
    struct mgl_fixed_state *s = &f->s;
    const struct mgl_fixed_state *o = &a->fixed;
    if (m & GL_ENABLE_BIT) restore_enables(ctx, a);
    if (m & GL_CURRENT_BIT) {
        memcpy(ctx->current_attrib[MGL_ATTRIB_COLOR], a->current[MGL_ATTRIB_COLOR], 16);
        memcpy(ctx->current_attrib[MGL_ATTRIB_NORMAL], a->current[MGL_ATTRIB_NORMAL], 16);
        memcpy(ctx->current_attrib[MGL_ATTRIB_SECONDARY_COLOR], a->current[MGL_ATTRIB_SECONDARY_COLOR], 16);
        memcpy(ctx->current_attrib[MGL_ATTRIB_FOG_COORD], a->current[MGL_ATTRIB_FOG_COORD], 16);
        memcpy(ctx->current_attrib[MGL_ATTRIB_TEXCOORD0], a->current[MGL_ATTRIB_TEXCOORD0], 16 * MGL_FFP_UNITS);
        memcpy(ctx->current_attrib[MGL_ATTRIB_EDGE_FLAG], a->current[MGL_ATTRIB_EDGE_FLAG], 16);
        if (f->point_size_known) ctx->current_attrib[MGL_ATTRIB_POINT_SIZE][0] = a->current[MGL_ATTRIB_POINT_SIZE][0];
        memcpy(s->raster, o->raster, sizeof(s->raster));
        memcpy(s->raster_color, o->raster_color, sizeof(s->raster_color));
        memcpy(s->raster_secondary, o->raster_secondary, sizeof(s->raster_secondary));
        s->raster_distance = o->raster_distance;
        memcpy(s->raster_tex, o->raster_tex, sizeof(s->raster_tex));
        s->raster_valid = o->raster_valid;
        s->index = o->index;
        s->raster_index = o->raster_index;
    }
    if (m & GL_POINT_BIT) {
        s->point_smooth = o->point_smooth;
        s->point_sprite = o->point_sprite;
        ctx->point_size = a->point_size;
        ctx->ffp->vertex_point_size = a->vertex_point_size;
        for (int u = 0; u < MGL_FFP_UNITS; ++u) s->env[u].coord_replace = o->env[u].coord_replace;
        s->point_min = o->point_min;
        s->point_max = o->point_max;
        s->point_fade = o->point_fade;
        s->point_origin = o->point_origin;
        memcpy(s->point_atten, o->point_atten, sizeof(s->point_atten));
    }
    if (m & GL_LINE_BIT) {
        ctx->line_smooth = a->line_smooth;
        ctx->line_width = a->line_width;
        s->line_stipple = o->line_stipple;
        s->stipple_factor = o->stipple_factor;
        s->stipple_pattern = o->stipple_pattern;
    }
    if (m & GL_POLYGON_BIT) {
        ctx->cull = a->cull;
        ctx->cull_face = a->cull_face;
        ctx->front_face = a->front_face;
        ctx->polygon_mode = a->polygon_mode;
        ctx->polygon_mode_back = a->polygon_mode_back;
        ctx->polygon_smooth = a->polygon_smooth;
        ctx->polygon_offset_fill = a->polygon_offset_fill;
        ctx->polygon_offset_line = a->polygon_offset_line;
        ctx->polygon_offset_point = a->polygon_offset_point;
        ctx->polygon_factor = a->polygon_factor;
        ctx->polygon_units = a->polygon_units;
        s->polygon_stipple = o->polygon_stipple;
    }
    if (m & GL_ACCUM_BUFFER_BIT) memcpy(ctx->accum.clear, a->clear_accum, sizeof(ctx->accum.clear));
    if (m & GL_POLYGON_STIPPLE_BIT) memcpy(s->stipple, o->stipple, sizeof(s->stipple));
    if (m & GL_PIXEL_MODE_BIT) {
        memcpy(s->zoom, o->zoom, sizeof(s->zoom));
        memcpy(s->color_scale, o->color_scale, sizeof(s->color_scale));
        memcpy(s->color_bias, o->color_bias, sizeof(s->color_bias));
        s->pixel = o->pixel;
        ctx->read_fb->read_buffer = a->read_buffer;
    }
    if (m & GL_LIGHTING_BIT) {
        s->color_material = o->color_material;
        s->cm_face = o->cm_face;
        s->cm_mode = o->cm_mode;
        memcpy(s->material, o->material, sizeof(s->material));
        memcpy(s->color_indexes, o->color_indexes, sizeof(s->color_indexes));
        memcpy(s->model_ambient, o->model_ambient, sizeof(s->model_ambient));
        s->two_side = o->two_side;
        s->local_viewer = o->local_viewer;
        s->color_control = o->color_control;
        s->lighting = o->lighting;
        s->lights = o->lights;
        memcpy(s->light, o->light, sizeof(s->light));
        s->shade_model = o->shade_model;
    }
    if (m & GL_FOG_BIT) {
        s->fog = o->fog;
        memcpy(s->fog_color, o->fog_color, sizeof(s->fog_color));
        s->fog_density = o->fog_density;
        s->fog_start = o->fog_start;
        s->fog_end = o->fog_end;
        s->fog_mode = o->fog_mode;
        s->fog_source = o->fog_source;
        s->fog_index = o->fog_index;
    }
    if (m & GL_DEPTH_BUFFER_BIT) {
        ctx->depth_test = a->depth_test;
        ctx->depth_func = a->depth_func;
        ctx->clear_depth = a->clear_depth;
        ctx->depth_mask = a->depth_mask;
        ctx->depth_bounds_test = a->depth_bounds_test;
        memcpy(ctx->depth_bounds, a->depth_bounds, sizeof(ctx->depth_bounds));
    }
    if (m & GL_STENCIL_BUFFER_BIT) {
        ctx->stencil_test = a->stencil_test;
        memcpy(ctx->stencil, a->stencil, sizeof(ctx->stencil));
        ctx->clear_stencil = a->clear_stencil;
        ctx->stencil_two_side = a->stencil_two_side;
        ctx->stencil_back = a->stencil_back;
        ctx->active_stencil_face = a->active_stencil_face;
    }
    if (m & GL_VIEWPORT_BIT) {
        memcpy(ctx->viewport, a->viewport, sizeof(ctx->viewport));
        memcpy(ctx->depth_range, a->depth_range, sizeof(ctx->depth_range));
    }
    if (m & GL_TRANSFORM_BIT) {
        s->matrix_mode = o->matrix_mode;
        memcpy(s->clip, o->clip, sizeof(s->clip));
        s->clip_enabled = o->clip_enabled;
        s->normalize = o->normalize;
        s->rescale_normal = o->rescale_normal;
        s->vertex_blend = o->vertex_blend;
        s->weight_unity = o->weight_unity;
        s->vertex_units = o->vertex_units;
        s->raster_unclipped = o->raster_unclipped;
        ctx->depth_clamp = a->depth_clamp;
    }
    if (m & GL_COLOR_BUFFER_BIT) {
        s->clear_index = o->clear_index;
        s->index_mask = o->index_mask;
        s->alpha_test = o->alpha_test;
        s->alpha_func = o->alpha_func;
        s->alpha_ref = o->alpha_ref;
        memcpy(ctx->blend, a->blend, sizeof(ctx->blend));
        memcpy(ctx->blend_color, a->blend_color, sizeof(ctx->blend_color));
        ctx->dither = a->dither;
        s->color_logic_op = o->color_logic_op;
        s->index_logic_op = o->index_logic_op;
        s->logic_op = o->logic_op;
        memcpy(ctx->clear_color, a->clear_color, sizeof(ctx->clear_color));
        memcpy(ctx->clear_integer, a->clear_integer, sizeof(ctx->clear_integer));
        ctx->clear_is_integer = a->clear_is_integer;
        if (ctx->framebuffer_srgb != a->framebuffer_srgb) ctx->pass_dirty = 1;
        ctx->framebuffer_srgb = a->framebuffer_srgb;
        if (memcmp(ctx->draw_fb->draw_buffers, a->draw_buffers, sizeof(a->draw_buffers))) {
            memcpy(ctx->draw_fb->draw_buffers, a->draw_buffers, sizeof(a->draw_buffers));
            ctx->pass_dirty = 1;
        }
    }
    if (m & GL_HINT_BIT) memcpy(s->hints, o->hints, sizeof(s->hints));
    if (m & GL_SCISSOR_BIT) {
        ctx->scissor_test = a->scissor_test;
        memcpy(ctx->scissor, a->scissor, sizeof(ctx->scissor));
    }
    if (m & GL_MULTISAMPLE_BIT) {
        ctx->multisample = a->multisample;
        ctx->sample_alpha = a->sample_alpha;
        ctx->sample_alpha_one = a->sample_alpha_one;
        ctx->sample_coverage = a->sample_coverage;
        ctx->coverage_value = a->coverage_value;
        ctx->coverage_invert = a->coverage_invert;
    }
    if (m & GL_TEXTURE_BIT) {
        ctx->active_unit = a->active_unit;
        restore_textures(ctx, a);
        for (int u = 0; u < MGL_UNITS; ++u)
            for (int t = 0; t < 8; ++t)
                if (!a->units[u][t] || a->units[u][t] == ctx->unnamed[t]) ctx->units[u][t] = ctx->unnamed[t];
                else if (texture_alive(ctx, a->units[u][t])) ctx->units[u][t] = a->units[u][t];
        memcpy(s->env, o->env, sizeof(s->env));
        memcpy(s->gen, o->gen, sizeof(s->gen));
        memcpy(s->tex_enabled, o->tex_enabled, sizeof(s->tex_enabled));
        memcpy(s->gen_enabled, o->gen_enabled, sizeof(s->gen_enabled));
    }
    if (m & GL_EVAL_BIT) {
        s->maps = o->maps;
        memcpy(s->attrib_maps, o->attrib_maps, sizeof(s->attrib_maps));
        memcpy(s->grids, o->grids, sizeof(s->grids));
    }
    if (m & GL_LIST_BIT) f->list_base = a->list_base;
    free(a->textures);
    free(a);
    f->key_valid = 0;
    ctx->dirty = MGL_DIRTY_ALL;
    mgl_variants_changed(ctx);
}

/* CGLCopyContext. Texture names mean the same only in contexts that share them. */
void s32_mgl_copy_state(void *source, void *target, unsigned mask)
{
    struct mgl_ctx *from = source, *to = target, *current = mgl_current;
    if (!from || !to || from == to || !from->ffp || !to->ffp) return;
    mgl_w_drain(from);
    mgl_w_drain(to);
    mgl_imm_sync();
    mgl_current = from;
    struct mgl_list *compiling = mgl_list_pause(from);
    int depth = from->ffp->attrib_depth;
    mgl_glPushAttrib(from->share == to->share ? mask : mask & ~(GLbitfield)GL_TEXTURE_BIT);
    mgl_list_resume(from, compiling);
    if (from->ffp->attrib_depth > depth) {
        struct mgl_attrib_frame *a = from->ffp->attrib_stack[--from->ffp->attrib_depth];
        mgl_current = to;
        compiling = mgl_list_pause(to);
        if (to->ffp->attrib_depth < MGL_DEPTH_ATTRIB) {
            to->ffp->attrib_stack[to->ffp->attrib_depth++] = a;
            mgl_glPopAttrib();
        } else {
            free(a);
        }
        mgl_list_resume(to, compiling);
    }
    mgl_current = current;
}

/* A deleted buffer leaves the edge flags, the color indices and what glPushClientAttrib kept. */
void mgl_forget_buffer(struct mgl_ffp *f, const struct mgl_buffer *b)
{
    if (f->edge_flags.buffer == b) f->edge_flags.buffer = NULL;
    if (f->indices.buffer == b) f->indices.buffer = NULL;
    for (int i = 0; i < f->client_depth; ++i) {
        struct mgl_client_frame *c = f->client_stack[i];
        for (int k = 0; k < MGL_ATTRIBS; ++k) {
            if (c->attribs[k].buffer == b) c->attribs[k].buffer = NULL;
            if (c->both && c->others[k].buffer == b) c->others[k].buffer = NULL;
        }
        if (c->edge_flags.buffer == b) c->edge_flags.buffer = NULL;
        if (c->indices.buffer == b) c->indices.buffer = NULL;
        if (c->array_buffer == b) c->array_buffer = NULL;
    }
}

void mgl_glPushClientAttrib(GLbitfield mask)
{
    CTX;
    struct mgl_ffp *f = ctx->ffp;
    if (f->client_depth >= MGL_DEPTH_ATTRIB) {
        mgl_error(ctx, GL_STACK_OVERFLOW);
        return;
    }
    struct mgl_client_frame *c = malloc(sizeof(*c));
    c->mask = mask;
    memcpy(c->attribs, ctx->vao->attribs, sizeof(c->attribs));
    c->fixed = ctx->vao->fixed;
    c->used = ctx->vao->used;
    c->both = ctx->vao->others != NULL;
    if (c->both) memcpy(c->others, ctx->vao->others, sizeof(c->others));
    c->edge_flags = f->edge_flags;
    c->indices = f->indices;
    c->client_unit = f->client_unit;
    c->array_buffer = ctx->array_buffer;
    c->pack_alignment = ctx->pack_alignment;
    c->unpack_alignment = ctx->unpack_alignment;
    c->unpack_row_length = ctx->unpack_row_length;
    c->unpack_image_height = ctx->unpack_image_height;
    c->unpack_skip_rows = ctx->unpack_skip_rows;
    c->unpack_skip_pixels = ctx->unpack_skip_pixels;
    c->unpack_skip_images = ctx->unpack_skip_images;
    c->pack_row_length = ctx->pack_row_length;
    c->pack_skip_rows = ctx->pack_skip_rows;
    c->pack_skip_pixels = ctx->pack_skip_pixels;
    c->pack_image_height = ctx->pack_image_height;
    c->pack_skip_images = ctx->pack_skip_images;
    c->pack_swap = ctx->pack_swap;
    c->unpack_swap = ctx->unpack_swap;
    c->pack_lsb = ctx->pack_lsb;
    c->unpack_lsb = ctx->unpack_lsb;
    c->unpack_client_storage = ctx->unpack_client_storage;
    f->client_stack[f->client_depth++] = c;
}

void mgl_glPopClientAttrib(void)
{
    CTX;
    struct mgl_ffp *f = ctx->ffp;
    if (!f->client_depth) {
        mgl_error(ctx, GL_STACK_UNDERFLOW);
        return;
    }
    struct mgl_client_frame *c = f->client_stack[--f->client_depth];
    if (c->mask & GL_CLIENT_VERTEX_ARRAY_BIT) {
        struct mgl_vao *v = ctx->vao;
        memcpy(v->attribs, c->attribs, sizeof(c->attribs));
        v->fixed = c->fixed;
        v->used = c->used;
        if (c->both && !v->others) v->others = malloc(sizeof(c->others));
        if (c->both) memcpy(v->others, c->others, sizeof(c->others));
        else if (v->others) memset(v->others, 0, sizeof(c->others));
        f->edge_flags = c->edge_flags;
        f->indices = c->indices;
        f->client_unit = c->client_unit;
        ctx->array_buffer = c->array_buffer;
        ctx->sh_client_unit = c->client_unit;
        ctx->dirty |= MGL_DIRTY_VERTEX | MGL_DIRTY_PIPELINE;
        mgl_w_note_arrays(ctx);
    }
    if (c->mask & GL_CLIENT_PIXEL_STORE_BIT) {
        ctx->pack_alignment = c->pack_alignment;
        ctx->unpack_alignment = c->unpack_alignment;
        ctx->unpack_row_length = c->unpack_row_length;
        ctx->unpack_image_height = c->unpack_image_height;
        ctx->unpack_skip_rows = c->unpack_skip_rows;
        ctx->unpack_skip_pixels = c->unpack_skip_pixels;
        ctx->unpack_skip_images = c->unpack_skip_images;
        ctx->pack_row_length = c->pack_row_length;
        ctx->pack_skip_rows = c->pack_skip_rows;
        ctx->pack_skip_pixels = c->pack_skip_pixels;
        ctx->pack_image_height = c->pack_image_height;
        ctx->pack_skip_images = c->pack_skip_images;
        ctx->pack_swap = c->pack_swap;
        ctx->unpack_swap = c->unpack_swap;
        ctx->pack_lsb = c->pack_lsb;
        ctx->unpack_lsb = c->unpack_lsb;
        ctx->unpack_client_storage = c->unpack_client_storage;
    }
    free(c);
}

/* queries */

static int put(GLdouble *f, int *count, int n, const GLfloat *v)
{
    for (int k = 0; k < n; ++k) f[k] = v[k];
    *count = n;
    return 1;
}

static int put1(GLdouble *f, int *count, double v)
{
    f[0] = v;
    *count = 1;
    return 1;
}

static int array_query(struct mgl_ctx *ctx, GLenum pname, GLdouble *f, int *count, int *is_int)
{
    static const struct {
        GLenum size, type, stride, binding;
        unsigned index;
    } arrays[] = {
        {GL_VERTEX_ARRAY_SIZE, GL_VERTEX_ARRAY_TYPE, GL_VERTEX_ARRAY_STRIDE, GL_VERTEX_ARRAY_BUFFER_BINDING, MGL_ATTRIB_VERTEX},
        {0, GL_NORMAL_ARRAY_TYPE, GL_NORMAL_ARRAY_STRIDE, GL_NORMAL_ARRAY_BUFFER_BINDING, MGL_ATTRIB_NORMAL},
        {GL_COLOR_ARRAY_SIZE, GL_COLOR_ARRAY_TYPE, GL_COLOR_ARRAY_STRIDE, GL_COLOR_ARRAY_BUFFER_BINDING, MGL_ATTRIB_COLOR},
        {GL_SECONDARY_COLOR_ARRAY_SIZE, GL_SECONDARY_COLOR_ARRAY_TYPE, GL_SECONDARY_COLOR_ARRAY_STRIDE,
         GL_SECONDARY_COLOR_ARRAY_BUFFER_BINDING, MGL_ATTRIB_SECONDARY_COLOR},
        {0, GL_FOG_COORD_ARRAY_TYPE, GL_FOG_COORD_ARRAY_STRIDE, GL_FOG_COORD_ARRAY_BUFFER_BINDING, MGL_ATTRIB_FOG_COORD},
        {GL_WEIGHT_ARRAY_SIZE_ARB, GL_WEIGHT_ARRAY_TYPE_ARB, GL_WEIGHT_ARRAY_STRIDE_ARB, GL_WEIGHT_ARRAY_BUFFER_BINDING, MGL_ATTRIB_WEIGHT},
        {0, GL_POINT_SIZE_ARRAY_TYPE_APPLE, GL_POINT_SIZE_ARRAY_STRIDE_APPLE, GL_POINT_SIZE_ARRAY_BUFFER_BINDING_APPLE, MGL_ATTRIB_POINT_SIZE},
        {GL_TEXTURE_COORD_ARRAY_SIZE, GL_TEXTURE_COORD_ARRAY_TYPE, GL_TEXTURE_COORD_ARRAY_STRIDE,
         GL_TEXTURE_COORD_ARRAY_BUFFER_BINDING, MGL_ATTRIB_TEXCOORD0},
    };
    for (size_t k = 0; k < sizeof(arrays) / sizeof(arrays[0]); ++k) {
        unsigned index = arrays[k].index;
        if (index == MGL_ATTRIB_TEXCOORD0) index += ctx->ffp->client_unit & 7;
        const struct mgl_attrib *a = mgl_vao_kept(ctx->vao, index, 1);
        int own = index == MGL_ATTRIB_POINT_SIZE ? 4 : index == MGL_ATTRIB_WEIGHT ? mgl_attrib_bytes(a) : 0;
        *is_int = 1;
        if (pname == arrays[k].size && pname) return put1(f, count, a->size ? a->size : index == MGL_ATTRIB_WEIGHT ? 1 : 4);
        if (pname == arrays[k].type) return put1(f, count, a->type ? a->type : GL_FLOAT);
        if (pname == arrays[k].stride) return put1(f, count, a->stride || !own ? a->stride : own);
        if (pname == arrays[k].binding) return put1(f, count, a->buffer ? a->buffer->name : 0);
    }
    return 0;
}

int mgl_ffp_get(struct mgl_ctx *ctx, GLenum pname, GLdouble *f, int *count, int *is_int)
{
    struct mgl_ffp *ff = ctx->ffp;
    if (!ff) return 0;
    struct mgl_fixed_state *s = &ff->s;
    GLuint u = ctx->active_unit < MGL_FFP_UNITS ? ctx->active_unit : 0;
    GLboolean on;
    *is_int = 0;
    switch (pname) {
    case GL_MODELVIEW_MATRIX: return put(f, count, 16, ff->modelview[ff->modelview_depth]);
    case GL_PROJECTION_MATRIX: return put(f, count, 16, ff->projection[ff->projection_depth]);
    case GL_TEXTURE_MATRIX: return put(f, count, 16, ff->texture[u][ff->texture_depth[u]]);
    case GL_TRANSPOSE_MODELVIEW_MATRIX: case GL_TRANSPOSE_PROJECTION_MATRIX: case GL_TRANSPOSE_TEXTURE_MATRIX: {
        float m[16];
        const float *src = pname == GL_TRANSPOSE_MODELVIEW_MATRIX ? ff->modelview[ff->modelview_depth]
                           : pname == GL_TRANSPOSE_PROJECTION_MATRIX ? ff->projection[ff->projection_depth]
                                                                     : ff->texture[u][ff->texture_depth[u]];
        transpose(m, src);
        return put(f, count, 16, m);
    }
    case GL_MODELVIEW1_ARB: case GL_MODELVIEW2_ARB: case GL_MODELVIEW3_ARB: {
        int extra = extra_matrix(pname);
        return put(f, count, 16, ff->extra[extra][ff->extra_depth[extra]]);
    }
    case GL_MAX_PROGRAM_MATRICES_ARB: return put1(f, count, MGL_PROGRAM_MATRICES);
    case GL_CURRENT_MATRIX_ARB: return put(f, count, 16, top(ctx));
    case GL_TRANSPOSE_CURRENT_MATRIX_ARB: {
        float t[16];
        transpose(t, top(ctx));
        return put(f, count, 16, t);
    }
    case GL_CURRENT_MATRIX_STACK_DEPTH_ARB: return put1(f, count, *top_depth(ctx, &(int){0}) + 1);
    case GL_CURRENT_WEIGHT_ARB: {
        static const GLfloat first[4] = {1, 0, 0, 0};
        return put(f, count, MGL_VERTEX_UNITS, ff->weight_known ? ctx->current_attrib[MGL_ATTRIB_WEIGHT] : first);
    }
    case GL_COLOR_MATRIX: case GL_TRANSPOSE_COLOR_MATRIX: {
        float m[16];
        if (pname == GL_COLOR_MATRIX) return put(f, count, 16, ff->color_matrix[ff->color_depth]);
        transpose(m, ff->color_matrix[ff->color_depth]);
        return put(f, count, 16, m);
    }
    default: break;
    }
    *is_int = 1;
    switch (pname) {
    case GL_MATRIX_MODE: return put1(f, count, s->matrix_mode);
    case GL_VERTEX_ARRAY_RANGE_LENGTH_APPLE: return put1(f, count, ff->range_length);
    case 0x851F: return put1(f, count, ff->range_hint ? ff->range_hint : 0x85BE);
    case GL_INDEX_WRITEMASK: return put1(f, count, (GLint)s->index_mask);
    case GL_EDGE_FLAG_ARRAY_STRIDE: return put1(f, count, ff->edge_flags.stride);
    case GL_EDGE_FLAG_ARRAY_BUFFER_BINDING: return put1(f, count, ff->edge_flags.buffer ? ff->edge_flags.buffer->name : 0);
    case GL_INDEX_ARRAY_TYPE: return put1(f, count, ff->indices.type);
    case GL_INDEX_ARRAY_STRIDE: return put1(f, count, ff->indices.stride);
    case GL_INDEX_ARRAY_BUFFER_BINDING: return put1(f, count, ff->indices.buffer ? ff->indices.buffer->name : 0);
    case GL_MAX_VERTEX_UNITS_ARB: return put1(f, count, MGL_VERTEX_UNITS);
    case GL_ACTIVE_VERTEX_UNITS_ARB: return put1(f, count, s->vertex_units);
    case GL_MODELVIEW_STACK_DEPTH: return put1(f, count, ff->modelview_depth + 1);
    case GL_PROJECTION_STACK_DEPTH: return put1(f, count, ff->projection_depth + 1);
    case GL_TEXTURE_STACK_DEPTH: return put1(f, count, ff->texture_depth[u] + 1);
    case GL_COLOR_MATRIX_STACK_DEPTH: return put1(f, count, ff->color_depth + 1);
    case GL_MAX_COLOR_MATRIX_STACK_DEPTH: return put1(f, count, MGL_DEPTH_COLOR);
    case GL_MAX_MODELVIEW_STACK_DEPTH: return put1(f, count, MGL_DEPTH_MODELVIEW);
    case GL_MAX_PROJECTION_STACK_DEPTH: return put1(f, count, MGL_DEPTH_PROJECTION);
    case GL_MAX_TEXTURE_STACK_DEPTH: return put1(f, count, MGL_DEPTH_TEXTURE);
    case GL_MAX_ATTRIB_STACK_DEPTH: case GL_MAX_CLIENT_ATTRIB_STACK_DEPTH: return put1(f, count, MGL_DEPTH_ATTRIB);
    case GL_ATTRIB_STACK_DEPTH: return put1(f, count, ff->attrib_depth);
    case GL_CLIENT_ATTRIB_STACK_DEPTH: return put1(f, count, ff->client_depth);
    case GL_MAX_TEXTURE_UNITS: case GL_MAX_TEXTURE_COORDS: case GL_MAX_LIGHTS: return put1(f, count, 8);
    case GL_MAX_CLIP_PLANES: return put1(f, count, 6);
    case GL_MAX_LIST_NESTING: return put1(f, count, 64);
    case GL_MAX_NAME_STACK_DEPTH: return put1(f, count, MGL_DEPTH_NAMES);
    case GL_NAME_STACK_DEPTH: return put1(f, count, ff->select.depth);
    case GL_SELECTION_BUFFER_SIZE: return put1(f, count, ff->select.size);
    case GL_FEEDBACK_BUFFER_SIZE: return put1(f, count, ff->feedback.size);
    case GL_FEEDBACK_BUFFER_TYPE: return put1(f, count, ff->feedback.type);
    case GL_MAX_EVAL_ORDER: return put1(f, count, 10);
    case GL_MAX_PIXEL_MAP_TABLE: return put1(f, count, 256);
    case GL_CLIENT_ACTIVE_TEXTURE: return put1(f, count, GL_TEXTURE0 + ff->client_unit);
    case GL_ALPHA_TEST_FUNC: return put1(f, count, s->alpha_func);
    case GL_SHADE_MODEL: return put1(f, count, s->shade_model);
    case GL_FOG_MODE: return put1(f, count, s->fog_mode);
    case GL_FOG_COORD_SRC: return put1(f, count, s->fog_source);
    case GL_COLOR_MATERIAL_FACE: return put1(f, count, s->cm_face);
    case GL_COLOR_MATERIAL_PARAMETER: return put1(f, count, s->cm_mode);
    case GL_LIGHT_MODEL_COLOR_CONTROL: return put1(f, count, s->color_control);
    case GL_LOGIC_OP_MODE: return put1(f, count, s->logic_op);
    case GL_LINE_STIPPLE_PATTERN: return put1(f, count, s->stipple_pattern);
    case GL_LINE_STIPPLE_REPEAT: return put1(f, count, s->stipple_factor);
    case GL_LIST_BASE: return put1(f, count, ff->list_base);
    case GL_LIST_INDEX: return put1(f, count, ff->compiling ? ff->compiling_name : 0);
    case GL_LIST_MODE: return put1(f, count, ff->compiling ? ff->compile_mode : 0);
    case GL_RED_BITS: case GL_GREEN_BITS: case GL_BLUE_BITS: case GL_ALPHA_BITS: return put1(f, count, 8);
    case GL_DEPTH_BITS: return put1(f, count, ctx->fb0_has_depth ? 24 : 0);
    case GL_STENCIL_BITS: return put1(f, count, ctx->fb0_has_stencil ? 8 : 0);
    case GL_ACCUM_RED_BITS: case GL_ACCUM_GREEN_BITS: case GL_ACCUM_BLUE_BITS: case GL_ACCUM_ALPHA_BITS:
        return put1(f, count, ctx->draw_fb->name ? 0 : ctx->accum.bits);
    case GL_ACCUM_CLEAR_VALUE: return put(f, count, 4, ctx->accum.clear);
    case GL_INDEX_BITS: case GL_AUX_BUFFERS:
        return put1(f, count, 0);
    case GL_RENDER_MODE: return put1(f, count, ctx->render_mode ? ctx->render_mode : GL_RENDER);
    case GL_PERSPECTIVE_CORRECTION_HINT: return put1(f, count, s->hints[0]);
    case GL_POINT_SMOOTH_HINT: return put1(f, count, s->hints[1]);
    case GL_LINE_SMOOTH_HINT: return put1(f, count, s->hints[2]);
    case GL_POLYGON_SMOOTH_HINT: return put1(f, count, s->hints[3]);
    case GL_FOG_HINT: return put1(f, count, s->hints[4]);
    case GL_GENERATE_MIPMAP_HINT: return put1(f, count, s->hints[5]);
    case GL_TEXTURE_COMPRESSION_HINT: return put1(f, count, s->hints[6]);
    case GL_FRAGMENT_SHADER_DERIVATIVE_HINT: return put1(f, count, s->hints[7]);
    case 0x85B1 /* GL_TRANSFORM_HINT_APPLE */: return put1(f, count, s->hints[8]);
    case GL_BLEND_SRC: return put1(f, count, ctx->blend[0].src_rgb);
    case GL_BLEND_DST: return put1(f, count, ctx->blend[0].dst_rgb);
    case GL_POINT_SPRITE_COORD_ORIGIN: return put1(f, count, s->point_origin);
    case GL_MAP1_GRID_SEGMENTS: return put1(f, count, s->grids[0].segments);
    case GL_MAP2_GRID_SEGMENTS: f[1] = s->grids[2].segments; put1(f, count, s->grids[1].segments); *count = 2; return 1;
    default: break;
    }
    if (array_query(ctx, pname, f, count, is_int)) return 1;
    *is_int = 2;
    switch (pname) {
    case GL_RGBA_MODE: return put1(f, count, 1);
    case GL_INDEX_MODE: case GL_STEREO: return put1(f, count, 0);
    case GL_EDGE_FLAG: return put1(f, count, ctx->current_attrib[MGL_ATTRIB_EDGE_FLAG][0]);
    case GL_CURRENT_RASTER_POSITION_VALID: return put1(f, count, s->raster_valid);
    case GL_LIGHT_MODEL_TWO_SIDE: return put1(f, count, s->two_side);
    case GL_LIGHT_MODEL_LOCAL_VIEWER: return put1(f, count, s->local_viewer);
    default: break;
    }
    if (mgl_ffp_is_enabled(ctx, pname, &on)) return put1(f, count, on);
    *is_int = 3;
    switch (pname) {
    case GL_CURRENT_COLOR: return put(f, count, 4, ctx->current_attrib[MGL_ATTRIB_COLOR]);
    case GL_CURRENT_SECONDARY_COLOR: return put(f, count, 4, ctx->current_attrib[MGL_ATTRIB_SECONDARY_COLOR]);
    case GL_CURRENT_NORMAL: return put(f, count, 3, ctx->current_attrib[MGL_ATTRIB_NORMAL]);
    case GL_FOG_COLOR: return put(f, count, 4, s->fog_color);
    case GL_LIGHT_MODEL_AMBIENT: return put(f, count, 4, s->model_ambient);
    case GL_CURRENT_RASTER_COLOR: return put(f, count, 4, s->raster_color);
    case GL_CURRENT_RASTER_SECONDARY_COLOR: return put(f, count, 4, s->raster_secondary);
    default: break;
    }
    *is_int = 0;
    switch (pname) {
    case GL_CURRENT_TEXTURE_COORDS: return put(f, count, 4, ctx->current_attrib[MGL_ATTRIB_TEXCOORD0 + u]);
    case GL_CURRENT_FOG_COORD: return put(f, count, 1, ctx->current_attrib[MGL_ATTRIB_FOG_COORD]);
    case GL_CURRENT_RASTER_POSITION: return put(f, count, 4, s->raster);
    case GL_CURRENT_RASTER_TEXTURE_COORDS: return put(f, count, 4, s->raster_tex);
    case GL_CURRENT_POINT_SIZE_APPLE: return put1(f, count, ff->point_size_known ? ctx->current_attrib[MGL_ATTRIB_POINT_SIZE][0] : 1);
    case GL_CURRENT_RASTER_DISTANCE: return put1(f, count, s->raster_distance);
    case GL_ALPHA_TEST_REF: return put1(f, count, s->alpha_ref);
    case GL_FOG_DENSITY: return put1(f, count, s->fog_density);
    case GL_FOG_START: return put1(f, count, s->fog_start);
    case GL_FOG_INDEX: return put1(f, count, s->fog_index);
    case 0x8891 /* GL_DEPTH_BOUNDS_EXT */: memcpy(f, ctx->depth_bounds, sizeof(ctx->depth_bounds)); *count = 2; return 1;
    case GL_MAP1_GRID_DOMAIN: return put(f, count, 2, (GLfloat[]){s->grids[0].from, s->grids[0].to});
    case GL_MAP2_GRID_DOMAIN: return put(f, count, 4, (GLfloat[]){s->grids[1].from, s->grids[1].to, s->grids[2].from, s->grids[2].to});
    case GL_FOG_END: return put1(f, count, s->fog_end);
    case GL_POINT_SIZE_MIN: return put1(f, count, s->point_min);
    case GL_POINT_SIZE_MAX: return put1(f, count, s->point_max);
    case GL_POINT_FADE_THRESHOLD_SIZE: return put1(f, count, s->point_fade);
    case GL_POINT_DISTANCE_ATTENUATION: return put(f, count, 3, s->point_atten);
    case GL_CURRENT_INDEX: return put1(f, count, s->index);
    case GL_CURRENT_RASTER_INDEX: return put1(f, count, s->raster_index);
    case GL_INDEX_CLEAR_VALUE: return put1(f, count, s->clear_index);
    case GL_ZOOM_X: return put1(f, count, s->zoom[0]);
    case GL_ZOOM_Y: return put1(f, count, s->zoom[1]);
    case GL_RED_SCALE: return put1(f, count, s->color_scale[0]);
    case GL_GREEN_SCALE: return put1(f, count, s->color_scale[1]);
    case GL_BLUE_SCALE: return put1(f, count, s->color_scale[2]);
    case GL_ALPHA_SCALE: return put1(f, count, s->color_scale[3]);
    case GL_RED_BIAS: return put1(f, count, s->color_bias[0]);
    case GL_GREEN_BIAS: return put1(f, count, s->color_bias[1]);
    case GL_BLUE_BIAS: return put1(f, count, s->color_bias[2]);
    case GL_ALPHA_BIAS: return put1(f, count, s->color_bias[3]);
    default: *count = 1; return mgl_imaging_get(ctx, pname, f);
    }
}

void mgl_ffp_hint(struct mgl_ctx *ctx, GLenum target, GLenum mode)
{
    if (!ctx->ffp) return;
    int k = target == GL_PERSPECTIVE_CORRECTION_HINT ? 0 : target == GL_POINT_SMOOTH_HINT ? 1 : target == GL_LINE_SMOOTH_HINT ? 2
            : target == GL_POLYGON_SMOOTH_HINT ? 3 : target == GL_FOG_HINT ? 4 : target == GL_GENERATE_MIPMAP_HINT ? 5
            : target == GL_TEXTURE_COMPRESSION_HINT ? 6 : target == GL_FRAGMENT_SHADER_DERIVATIVE_HINT ? 7 : target == 0x85B1 ? 8 : -1;
    if (k >= 0) ctx->ffp->s.hints[k] = mode;
}

/* raster position */

static void raster_pos(struct mgl_ctx *ctx, float x, float y, float z, float w)
{
    struct mgl_fixed_state *s = &ctx->ffp->s;
    struct mgl_shading g;
    struct mgl_shaded v;
    float raw[MGL_ATTRIBS + 1][4];
    memcpy(raw, ctx->current_attrib, sizeof(raw));
    set4(raw[MGL_ATTRIB_VERTEX], x, y, z, w);
    mgl_shade_setup(ctx, &g);
    mgl_shade(ctx, &g, raw, 1, &v);
    mgl_shade_program(ctx, raw, &v);
    const float *c = v.clip;
    int clipped = 0;
    for (int k = 0; k < 8; ++k) clipped |= v.distance[k] < 0;
    if (s->raster_unclipped ? c[3] == 0 : clipped || c[3] == 0 || c[0] < -c[3] || c[0] > c[3] || c[1] < -c[3] || c[1] > c[3] || c[2] < -c[3] || c[2] > c[3]) {
        s->raster_valid = 0;
        return;
    }
    s->raster[0] = ctx->viewport[0] + (c[0] / c[3] + 1) * ctx->viewport[2] / 2;
    s->raster[1] = ctx->viewport[1] + (c[1] / c[3] + 1) * ctx->viewport[3] / 2;
    s->raster[2] = (float)(ctx->depth_range[0] + (c[2] / c[3] + 1) / 2 * (ctx->depth_range[1] - ctx->depth_range[0]));
    s->raster[3] = c[3];
    memcpy(s->raster_color, v.color[0], sizeof(s->raster_color));
    memcpy(s->raster_secondary, v.secondary[0], sizeof(s->raster_secondary));
    memcpy(s->raster_tex, v.tex, sizeof(s->raster_tex));
    s->raster_distance = v.eye[2];
    s->raster_valid = 1;
    s->raster_index = s->index;
}

static void window_pos(struct mgl_ctx *ctx, float x, float y, float z, float w)
{
    (void)w;
    struct mgl_fixed_state *s = &ctx->ffp->s;
    s->raster[0] = x;
    s->raster[1] = y;
    z = z < 0 ? 0 : z > 1 ? 1 : z;
    s->raster[2] = (float)(ctx->depth_range[0] + z * (ctx->depth_range[1] - ctx->depth_range[0]));
    s->raster[3] = 1;
    memcpy(s->raster_color, ctx->current_attrib[MGL_ATTRIB_COLOR], sizeof(s->raster_color));
    memcpy(s->raster_secondary, ctx->current_attrib[MGL_ATTRIB_SECONDARY_COLOR], sizeof(s->raster_secondary));
    memcpy(s->raster_tex, ctx->current_attrib[MGL_ATTRIB_TEXCOORD0], sizeof(s->raster_tex));
    s->raster_valid = 1;
    s->raster_index = s->index;
}

void mgl_raster(struct mgl_ctx *ctx, int window, float x, float y, float z, float w)
{
    const float a[5] = {(float)window, x, y, z, w};
    if (mgl_list_record(ctx, MGL_OP_RASTER, a, 5)) return;
    if (window) window_pos(ctx, x, y, z, w);
    else raster_pos(ctx, x, y, z, w);
    if (ctx->render_mode) mgl_feedback_raster(ctx);
}

#define RASTER(x, y, z, w)                                                                                             \
    do {                                                                                                               \
        struct mgl_ctx *ctx = mgl_current;                                                                             \
        if (ctx && ctx->ffp) mgl_raster(ctx, 0, x, y, z, w);                                                            \
    } while (0)
#define WINDOW(x, y, z, w)                                                                                             \
    do {                                                                                                               \
        struct mgl_ctx *ctx = mgl_current;                                                                             \
        if (ctx && ctx->ffp) mgl_raster(ctx, 1, x, y, z, w);                                                           \
    } while (0)

void mgl_glRasterPos2s(GLshort x, GLshort y) { RASTER((float)x, (float)y, 0, 1); }
void mgl_glRasterPos2sv(const GLshort *v) { RASTER((float)v[0], (float)v[1], 0, 1); }
void mgl_glRasterPos2i(GLint x, GLint y) { RASTER((float)x, (float)y, 0, 1); }
void mgl_glRasterPos2iv(const GLint *v) { RASTER((float)v[0], (float)v[1], 0, 1); }
void mgl_glRasterPos2f(GLfloat x, GLfloat y) { RASTER((float)x, (float)y, 0, 1); }
void mgl_glRasterPos2fv(const GLfloat *v) { RASTER((float)v[0], (float)v[1], 0, 1); }
void mgl_glRasterPos2d(GLdouble x, GLdouble y) { RASTER((float)x, (float)y, 0, 1); }
void mgl_glRasterPos2dv(const GLdouble *v) { RASTER((float)v[0], (float)v[1], 0, 1); }
void mgl_glRasterPos3s(GLshort x, GLshort y, GLshort z) { RASTER((float)x, (float)y, (float)z, 1); }
void mgl_glRasterPos3sv(const GLshort *v) { RASTER((float)v[0], (float)v[1], (float)v[2], 1); }
void mgl_glRasterPos3i(GLint x, GLint y, GLint z) { RASTER((float)x, (float)y, (float)z, 1); }
void mgl_glRasterPos3iv(const GLint *v) { RASTER((float)v[0], (float)v[1], (float)v[2], 1); }
void mgl_glRasterPos3f(GLfloat x, GLfloat y, GLfloat z) { RASTER((float)x, (float)y, (float)z, 1); }
void mgl_glRasterPos3fv(const GLfloat *v) { RASTER((float)v[0], (float)v[1], (float)v[2], 1); }
void mgl_glRasterPos3d(GLdouble x, GLdouble y, GLdouble z) { RASTER((float)x, (float)y, (float)z, 1); }
void mgl_glRasterPos3dv(const GLdouble *v) { RASTER((float)v[0], (float)v[1], (float)v[2], 1); }
void mgl_glRasterPos4s(GLshort x, GLshort y, GLshort z, GLshort w) { RASTER((float)x, (float)y, (float)z, (float)w); }
void mgl_glRasterPos4sv(const GLshort *v) { RASTER((float)v[0], (float)v[1], (float)v[2], (float)v[3]); }
void mgl_glRasterPos4i(GLint x, GLint y, GLint z, GLint w) { RASTER((float)x, (float)y, (float)z, (float)w); }
void mgl_glRasterPos4iv(const GLint *v) { RASTER((float)v[0], (float)v[1], (float)v[2], (float)v[3]); }
void mgl_glRasterPos4f(GLfloat x, GLfloat y, GLfloat z, GLfloat w) { RASTER((float)x, (float)y, (float)z, (float)w); }
void mgl_glRasterPos4fv(const GLfloat *v) { RASTER((float)v[0], (float)v[1], (float)v[2], (float)v[3]); }
void mgl_glRasterPos4d(GLdouble x, GLdouble y, GLdouble z, GLdouble w) { RASTER((float)x, (float)y, (float)z, (float)w); }
void mgl_glRasterPos4dv(const GLdouble *v) { RASTER((float)v[0], (float)v[1], (float)v[2], (float)v[3]); }
void mgl_glWindowPos2s(GLshort x, GLshort y) { WINDOW((float)x, (float)y, 0, 1); }
void mgl_glWindowPos2sv(const GLshort *v) { WINDOW((float)v[0], (float)v[1], 0, 1); }
void mgl_glWindowPos2i(GLint x, GLint y) { WINDOW((float)x, (float)y, 0, 1); }
void mgl_glWindowPos2iv(const GLint *v) { WINDOW((float)v[0], (float)v[1], 0, 1); }
void mgl_glWindowPos2f(GLfloat x, GLfloat y) { WINDOW((float)x, (float)y, 0, 1); }
void mgl_glWindowPos2fv(const GLfloat *v) { WINDOW((float)v[0], (float)v[1], 0, 1); }
void mgl_glWindowPos2d(GLdouble x, GLdouble y) { WINDOW((float)x, (float)y, 0, 1); }
void mgl_glWindowPos2dv(const GLdouble *v) { WINDOW((float)v[0], (float)v[1], 0, 1); }
void mgl_glWindowPos3s(GLshort x, GLshort y, GLshort z) { WINDOW((float)x, (float)y, (float)z, 1); }
void mgl_glWindowPos3sv(const GLshort *v) { WINDOW((float)v[0], (float)v[1], (float)v[2], 1); }
void mgl_glWindowPos3i(GLint x, GLint y, GLint z) { WINDOW((float)x, (float)y, (float)z, 1); }
void mgl_glWindowPos3iv(const GLint *v) { WINDOW((float)v[0], (float)v[1], (float)v[2], 1); }
void mgl_glWindowPos3f(GLfloat x, GLfloat y, GLfloat z) { WINDOW((float)x, (float)y, (float)z, 1); }
void mgl_glWindowPos3fv(const GLfloat *v) { WINDOW((float)v[0], (float)v[1], (float)v[2], 1); }
void mgl_glWindowPos3d(GLdouble x, GLdouble y, GLdouble z) { WINDOW((float)x, (float)y, (float)z, 1); }
void mgl_glWindowPos3dv(const GLdouble *v) { WINDOW((float)v[0], (float)v[1], (float)v[2], 1); }
void mgl_glWindowPos2sARB(GLshort x, GLshort y) { mgl_glWindowPos2s(x, y); }
void mgl_glWindowPos2svARB(const GLshort *v) { mgl_glWindowPos2sv(v); }
void mgl_glWindowPos2iARB(GLint x, GLint y) { mgl_glWindowPos2i(x, y); }
void mgl_glWindowPos2ivARB(const GLint *v) { mgl_glWindowPos2iv(v); }
void mgl_glWindowPos2fARB(GLfloat x, GLfloat y) { mgl_glWindowPos2f(x, y); }
void mgl_glWindowPos2fvARB(const GLfloat *v) { mgl_glWindowPos2fv(v); }
void mgl_glWindowPos2dARB(GLdouble x, GLdouble y) { mgl_glWindowPos2d(x, y); }
void mgl_glWindowPos2dvARB(const GLdouble *v) { mgl_glWindowPos2dv(v); }
void mgl_glWindowPos3sARB(GLshort x, GLshort y, GLshort z) { mgl_glWindowPos3s(x, y, z); }
void mgl_glWindowPos3svARB(const GLshort *v) { mgl_glWindowPos3sv(v); }
void mgl_glWindowPos3iARB(GLint x, GLint y, GLint z) { mgl_glWindowPos3i(x, y, z); }
void mgl_glWindowPos3ivARB(const GLint *v) { mgl_glWindowPos3iv(v); }
void mgl_glWindowPos3fARB(GLfloat x, GLfloat y, GLfloat z) { mgl_glWindowPos3f(x, y, z); }
void mgl_glWindowPos3fvARB(const GLfloat *v) { mgl_glWindowPos3fv(v); }
void mgl_glWindowPos3dARB(GLdouble x, GLdouble y, GLdouble z) { mgl_glWindowPos3d(x, y, z); }
void mgl_glWindowPos3dvARB(const GLdouble *v) { mgl_glWindowPos3dv(v); }

/* the values legacy shaders read */

static const float *mvp(struct mgl_ffp *f)
{
    if (!f->mvp_valid) {
        multiply(f->mvp, f->projection[f->projection_depth], f->modelview[f->modelview_depth]);
        f->mvp_valid = 1;
    }
    return f->mvp;
}

const float *mgl_mvp(struct mgl_ctx *ctx) { return mvp(ctx->ffp); }

static const float *normal_matrix(struct mgl_ffp *f)
{
    if (!f->normal_valid) {
        const float *m = f->modelview[f->modelview_depth];
        double a = m[0], b = m[4], c = m[8], d = m[1], e = m[5], g = m[9], h = m[2], i = m[6], j = m[10];
        double det = a * (e * j - g * i) - b * (d * j - g * h) + c * (d * i - e * h);
        double inv = det != 0 ? 1 / det : 0;
        double r[3][3] = {{(e * j - g * i) * inv, (c * i - b * j) * inv, (b * g - c * e) * inv},
                          {(g * h - d * j) * inv, (a * j - c * h) * inv, (c * d - a * g) * inv},
                          {(d * i - e * h) * inv, (b * h - a * i) * inv, (a * e - b * d) * inv}};
        for (int col = 0; col < 3; ++col)
            for (int row = 0; row < 3; ++row) f->normal[col * 3 + row] = (float)r[col][row];
        f->normal_valid = 1;
    }
    return f->normal;
}

static void matrix_value(struct mgl_ffp *f, int base, int index, float *out)
{
    const float *m;
    switch (base) {
    case MGL_B_MODELVIEW: m = f->modelview[f->modelview_depth]; break;
    case MGL_B_PROJECTION: m = f->projection[f->projection_depth]; break;
    case MGL_B_MVP: m = mvp(f); break;
    default: {
        int u = index >= 0 && index < MGL_FFP_UNITS ? index : 0;
        m = f->texture[u][f->texture_depth[u]];
        break;
    }
    }
    memcpy(out, m, sizeof(float) * 16);
}

/* Where in the fixed state the value of a built-in is, or -1 if it has to be computed. */
int mgl_legacy_source(int which, int index)
{
#define AT(field) (int)__builtin_offsetof(struct mgl_fixed_state, field)
    int light = index >= 0 && index < 8 ? index : 0, face = index == 1;
    switch (which) {
    case MGL_B_FOG_COLOR: return AT(fog_color);
    case MGL_B_LIGHT_MODEL_AMBIENT: return AT(model_ambient);
    case MGL_B_LIGHT_AMBIENT: return AT(light[light].ambient);
    case MGL_B_LIGHT_DIFFUSE: return AT(light[light].diffuse);
    case MGL_B_LIGHT_SPECULAR: return AT(light[light].specular);
    case MGL_B_LIGHT_POSITION: return AT(light[light].position);
    case MGL_B_LIGHT_SPOT_DIRECTION: return AT(light[light].spot_direction);
    case MGL_B_MATERIAL_AMBIENT: return AT(material[face].ambient);
    case MGL_B_MATERIAL_DIFFUSE: return AT(material[face].diffuse);
    case MGL_B_MATERIAL_SPECULAR: return AT(material[face].specular);
    case MGL_B_MATERIAL_EMISSION: return AT(material[face].emission);
    case MGL_B_TEXENV_COLOR: return AT(env[index >= 0 && index < MGL_FFP_UNITS ? index : 0].color);
    case MGL_B_CLIP_PLANE: return AT(clip[light]);
    case MGL_B_EYE_PLANE_S: case MGL_B_EYE_PLANE_T: case MGL_B_EYE_PLANE_R: case MGL_B_EYE_PLANE_Q:
        return AT(gen[light][which - MGL_B_EYE_PLANE_S].eye);
    case MGL_B_OBJECT_PLANE_S: case MGL_B_OBJECT_PLANE_T: case MGL_B_OBJECT_PLANE_R: case MGL_B_OBJECT_PLANE_Q:
        return AT(gen[light][which - MGL_B_OBJECT_PLANE_S].object);
    default: return -1;
    }
#undef AT
}

int mgl_legacy_value(struct mgl_ctx *ctx, enum mgl_builtin which, int index, float out[16])
{
    struct mgl_ffp *f = ctx->ffp;
    memset(out, 0, sizeof(float) * 16);
    if (!f) {
        if (which == MGL_B_NORMAL) {
            out[0] = out[4] = out[8] = 1;
            return 9;
        }
        if (which <= MGL_B_TEXTURE_INVERSE_TRANSPOSE) {
            out[0] = out[5] = out[10] = out[15] = 1;
            return 16;
        }
        return 4;
    }
    struct mgl_fixed_state *s = &f->s;
    int light = index >= 0 && index < 8 ? index : 0;
    int face = index == 1 ? 1 : 0;
    switch (which) {
    case MGL_B_MODELVIEW: case MGL_B_PROJECTION: case MGL_B_MVP: case MGL_B_TEXTURE:
        matrix_value(f, which, index, out);
        return 16;
    case MGL_B_NORMAL:
        memcpy(out, normal_matrix(f), sizeof(float) * 9);
        return 9;
    case MGL_B_BLEND: case MGL_B_BLEND_INVERSE_TRANSPOSE: case MGL_B_PROGRAM_MATRIX: case MGL_B_PROGRAM_MATRIX_INVERSE_TRANSPOSE: {
        int program = which == MGL_B_PROGRAM_MATRIX || which == MGL_B_PROGRAM_MATRIX_INVERSE_TRANSPOSE;
        int extra = index > 0 && index < (program ? MGL_PROGRAM_MATRICES : MGL_VERTEX_UNITS - 1) ? index : 0;
        if (program) extra += MGL_VERTEX_UNITS - 1;
        const float *m = f->extra[extra][f->extra_depth[extra]];
        float inverse[16];
        if (which == MGL_B_BLEND || which == MGL_B_PROGRAM_MATRIX) {
            memcpy(out, m, sizeof(inverse));
        } else {
            invert(inverse, m);
            transpose(out, inverse);
        }
        return 16;
    }
    case MGL_B_MODELVIEW_INVERSE: case MGL_B_PROJECTION_INVERSE: case MGL_B_MVP_INVERSE: case MGL_B_TEXTURE_INVERSE: {
        float m[16];
        matrix_value(f, which - MGL_B_MODELVIEW_INVERSE, index, m);
        invert(out, m);
        return 16;
    }
    case MGL_B_MODELVIEW_TRANSPOSE: case MGL_B_PROJECTION_TRANSPOSE: case MGL_B_MVP_TRANSPOSE: case MGL_B_TEXTURE_TRANSPOSE: {
        float m[16];
        matrix_value(f, which - MGL_B_MODELVIEW_TRANSPOSE, index, m);
        transpose(out, m);
        return 16;
    }
    case MGL_B_MODELVIEW_INVERSE_TRANSPOSE: case MGL_B_PROJECTION_INVERSE_TRANSPOSE: case MGL_B_MVP_INVERSE_TRANSPOSE:
    case MGL_B_TEXTURE_INVERSE_TRANSPOSE: {
        float m[16], i[16];
        matrix_value(f, which - MGL_B_MODELVIEW_INVERSE_TRANSPOSE, index, m);
        invert(i, m);
        transpose(out, i);
        return 16;
    }
    case MGL_B_FOG_COLOR: memcpy(out, s->fog_color, 16); return 4;
    case MGL_B_FOG_PARAMS:
        out[0] = s->fog_density;
        out[1] = s->fog_start;
        out[2] = s->fog_end;
        out[3] = s->fog_end != s->fog_start ? 1 / (s->fog_end - s->fog_start) : 0;
        return 4;
    case MGL_B_LIGHT_MODEL_AMBIENT: memcpy(out, s->model_ambient, 16); return 4;
    case MGL_B_LIGHT_AMBIENT: memcpy(out, s->light[light].ambient, 16); return 4;
    case MGL_B_LIGHT_DIFFUSE: memcpy(out, s->light[light].diffuse, 16); return 4;
    case MGL_B_LIGHT_SPECULAR: memcpy(out, s->light[light].specular, 16); return 4;
    case MGL_B_LIGHT_POSITION: memcpy(out, s->light[light].position, 16); return 4;
    case MGL_B_LIGHT_HALF_VECTOR: {
        const float *p = s->light[light].position;
        float l[3] = {p[0], p[1], p[2]}, n = sqrtf(l[0] * l[0] + l[1] * l[1] + l[2] * l[2]);
        if (n > 0)
            for (int k = 0; k < 3; ++k) l[k] /= n;
        l[2] += 1;
        n = sqrtf(l[0] * l[0] + l[1] * l[1] + l[2] * l[2]);
        for (int k = 0; k < 3; ++k) out[k] = n > 0 ? l[k] / n : 0;
        return 4;
    }
    case MGL_B_LIGHT_SPOT_DIRECTION: memcpy(out, s->light[light].spot_direction, 16); return 4;
    case MGL_B_LIGHT_SPOT:
        out[0] = s->light[light].spot_exponent;
        out[1] = s->light[light].spot_cutoff;
        out[2] = cosf(s->light[light].spot_cutoff * (float)M_PI / 180);
        return 4;
    case MGL_B_LIGHT_ATTENUATION: memcpy(out, s->light[light].attenuation, 12); return 4;
    case MGL_B_MATERIAL_AMBIENT: memcpy(out, s->material[face].ambient, 16); return 4;
    case MGL_B_MATERIAL_DIFFUSE: memcpy(out, s->material[face].diffuse, 16); return 4;
    case MGL_B_MATERIAL_SPECULAR: memcpy(out, s->material[face].specular, 16); return 4;
    case MGL_B_MATERIAL_EMISSION: memcpy(out, s->material[face].emission, 16); return 4;
    case MGL_B_MATERIAL_SHININESS: out[0] = s->material[face].shininess; return 4;
    case MGL_B_TEXENV_COLOR: memcpy(out, s->env[index >= 0 && index < MGL_FFP_UNITS ? index : 0].color, 16); return 4;
    case MGL_B_CLIP_PLANE: memcpy(out, s->clip[light], 16); return 4;
    case MGL_B_CLIP_ENABLED: out[0] = (float)(s->clip_enabled >> light & 1); return 4;
    case MGL_B_POINT:
        out[0] = ctx->point_size;
        out[1] = s->point_min;
        out[2] = s->point_max;
        out[3] = s->point_fade;
        return 4;
    case MGL_B_POINT_ATTENUATION: memcpy(out, s->point_atten, 12); return 4;
    case MGL_B_EYE_PLANE_S: case MGL_B_EYE_PLANE_T: case MGL_B_EYE_PLANE_R: case MGL_B_EYE_PLANE_Q:
        memcpy(out, s->gen[light][which - MGL_B_EYE_PLANE_S].eye, 16);
        return 4;
    case MGL_B_OBJECT_PLANE_S: case MGL_B_OBJECT_PLANE_T: case MGL_B_OBJECT_PLANE_R: case MGL_B_OBJECT_PLANE_Q:
        memcpy(out, s->gen[light][which - MGL_B_OBJECT_PLANE_S].object, 16);
        return 4;
    case MGL_B_ALPHA_REF:
        out[0] = s->alpha_ref;
        out[1] = (float)s->alpha_func;
        out[2] = (float)s->alpha_test;
        return 4;
    case MGL_B_DEPTH_RANGE:
        out[0] = (float)ctx->depth_range[0];
        out[1] = (float)ctx->depth_range[1];
        out[2] = out[1] - out[0];
        return 4;
    case MGL_B_COLOR_CLAMP:
        out[0] = (float)ctx->clamp_vertex_color;
        return 4;
    default:
        return 4;
    }
}
