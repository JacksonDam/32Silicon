#include "mgl.h"
#include "legacy.h"
#include "api.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CTX                                                                                                            \
    struct mgl_ctx *ctx = mgl_current;                                                                                 \
    if (!ctx) return
#define CTXV(v)                                                                                                        \
    struct mgl_ctx *ctx = mgl_current;                                                                                 \
    if (!ctx) return v

enum {
    VERTEX_PROGRAM = 0x8620,
    FRAGMENT_PROGRAM = 0x8804,
    FORMAT_ASCII = 0x8875,
    PROGRAM_LENGTH = 0x8627,
    PROGRAM_STRING = 0x8628,
    PROGRAM_BINDING = 0x8677,
    PROGRAM_FORMAT = 0x8876,
    UNDER_NATIVE_LIMITS = 0x88B6,
    NLIMITS = 26,
};

extern void glGetProgramivARB(GLenum target, GLenum pname, GLint *params);

static const GLenum limit_names[NLIMITS] = {
    0x88A1, 0x88A3, 0x88A5, 0x88A7, 0x88A9, 0x88AB, 0x88AD, 0x88AF, 0x88B1, 0x88B3, 0x88B4, 0x88B5, 0x880B,
    0x880C, 0x880D, 0x880E, 0x880F, 0x8810, 0x88F4, 0x88F5, 0x88F6, 0x88F7, 0x88F8, 0x862E, 0x862F, 0,
};
static GLint limits[MGL_STAGES][NLIMITS];

struct mgl_arb_program {
    uint32_t name;
    int stage;
    char *source;
    GLsizei length;
    char *glsl;
    struct mgl_arb_info info;
    GLfloat (*local)[4];
    int nlocal;
    unsigned local_serial, serial;
};

struct arb_combo {
    struct mgl_arb_program *stage[MGL_STAGES];
    unsigned serial[MGL_STAGES];
    struct mgl_program *program;
    unsigned env_seen[MGL_STAGES], local_seen[MGL_STAGES];
    int env_uniform[MGL_STAGES], local_uniform[MGL_STAGES], compare_uniform;
};

struct mgl_arb {
    struct mgl_arb_program *bound[MGL_STAGES];
    struct mgl_arb_program defaults[MGL_STAGES];
    GLfloat env[MGL_STAGES][MGL_ARB_PARAMS][4];
    unsigned env_serial[MGL_STAGES];
    GLint error_position;
    char *error;
    struct arb_combo *combos;
    int ncombos, cap;
    int *slots; /* where each pair is in combos, plus one; 0 is an empty slot */
    unsigned nslots;
    int slots_stale;
    struct arb_combo *current;
    int changed;
};

static int stage_of(GLenum target)
{
    return target == VERTEX_PROGRAM ? MGL_VERTEX : target == FRAGMENT_PROGRAM ? MGL_FRAGMENT : -1;
}

static struct mgl_arb *arb_of(struct mgl_ctx *ctx)
{
    if (!ctx->arb) {
        ctx->arb = calloc(1, sizeof(*ctx->arb));
        ctx->arb->error_position = -1;
        for (int s = 0; s < MGL_STAGES; ++s) {
            ctx->arb->defaults[s].stage = s;
            ctx->arb->bound[s] = &ctx->arb->defaults[s];
        }
        ctx->arb->changed = 1;
    }
    return ctx->arb;
}

void mgl_arb_capture_limits(void)
{
    static int captured;
    if (captured) return;
    captured = 1;
    for (int s = 0; s < MGL_STAGES; ++s)
        for (int k = 0; k < NLIMITS && limit_names[k]; ++k) {
            GLint v = 0;
            glGetProgramivARB(s == MGL_VERTEX ? VERTEX_PROGRAM : FRAGMENT_PROGRAM, limit_names[k], &v);
            limits[s][k] = glGetError() == GL_NO_ERROR ? v : 0;
        }
}

GLint mgl_arb_error_position(struct mgl_ctx *ctx) { return ctx->arb ? ctx->arb->error_position : -1; }
const char *mgl_arb_error_string(struct mgl_ctx *ctx) { return ctx->arb && ctx->arb->error ? ctx->arb->error : ""; }

static void forget_combos(struct mgl_ctx *ctx, struct mgl_arb_program *gone)
{
    struct mgl_arb *a = ctx->arb;
    if (!a) return;
    for (int k = 0; k < a->ncombos;) {
        struct arb_combo *c = &a->combos[k];
        if (gone && c->stage[0] != gone && c->stage[1] != gone) {
            ++k;
            continue;
        }
        if (c->program) mgl_program_release(ctx, c->program);
        a->combos[k] = a->combos[--a->ncombos];
        a->slots_stale = 1;
    }
    a->current = NULL;
    a->changed = 1;
}

void mgl_arb_release(struct mgl_ctx *ctx)
{
    if (!ctx->arb) return;
    forget_combos(ctx, NULL);
    for (int s = 0; s < MGL_STAGES; ++s) {
        free(ctx->arb->defaults[s].source);
        free(ctx->arb->defaults[s].glsl);
        free(ctx->arb->defaults[s].local);
    }
    free(ctx->arb->combos);
    free(ctx->arb->slots);
    free(ctx->arb->error);
    free(ctx->arb);
    ctx->arb = NULL;
}

static struct mgl_arb_program *program_named(struct mgl_ctx *ctx, GLuint name)
{
    pthread_mutex_lock(&ctx->share->lock);
    struct mgl_arb_program *p = mgl_names_get(&ctx->share->arb_programs, name);
    pthread_mutex_unlock(&ctx->share->lock);
    return p;
}

void mgl_glGenProgramsARB(GLsizei n, GLuint *names)
{
    CTX;
    if (n < 0) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    pthread_mutex_lock(&ctx->share->lock);
    for (GLsizei k = 0; k < n; ++k) names[k] = mgl_names_gen(&ctx->share->arb_programs);
    pthread_mutex_unlock(&ctx->share->lock);
}

void mgl_glBindProgramARB(GLenum target, GLuint name)
{
    MGL_LISTS(mgl_glBindProgramARB(target, name));
    CTX;
    int s = stage_of(target);
    if (s < 0) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    struct mgl_arb *a = arb_of(ctx);
    struct mgl_arb_program *p = &a->defaults[s];
    if (name) {
        pthread_mutex_lock(&ctx->share->lock);
        p = mgl_names_get(&ctx->share->arb_programs, name);
        if (!p) {
            p = calloc(1, sizeof(*p));
            p->name = name;
            p->stage = s;
            mgl_names_put(&ctx->share->arb_programs, name, p);
        }
        pthread_mutex_unlock(&ctx->share->lock);
        if (p->stage != s) {
            mgl_error(ctx, GL_INVALID_OPERATION);
            return;
        }
    }
    if (a->bound[s] == p) return;
    a->bound[s] = p;
    a->changed = 1;
    if (ctx->arb_enabled[s]) ctx->dirty |= MGL_DIRTY_PIPELINE | MGL_DIRTY_UNIFORMS | MGL_DIRTY_TEXTURES | MGL_DIRTY_VERTEX;
}

void mgl_glDeleteProgramsARB(GLsizei n, const GLuint *names)
{
    CTX;
    struct mgl_arb *a = arb_of(ctx);
    for (GLsizei k = 0; k < n; ++k) {
        if (!names[k]) continue;
        pthread_mutex_lock(&ctx->share->lock);
        struct mgl_arb_program *p = mgl_names_remove(&ctx->share->arb_programs, names[k]);
        pthread_mutex_unlock(&ctx->share->lock);
        if (!p) continue;
        for (int s = 0; s < MGL_STAGES; ++s)
            if (a->bound[s] == p) a->bound[s] = &a->defaults[s];
        forget_combos(ctx, p);
        free(p->source);
        free(p->glsl);
        free(p->local);
        free(p);
    }
    ctx->dirty |= MGL_DIRTY_PIPELINE | MGL_DIRTY_UNIFORMS | MGL_DIRTY_TEXTURES | MGL_DIRTY_VERTEX;
}

GLboolean mgl_glIsProgramARB(GLuint name)
{
    CTXV(GL_FALSE);
    return (GLboolean)(name && program_named(ctx, name) != NULL);
}

static void set_error(struct mgl_arb *a, GLint position, const char *text)
{
    a->error_position = position;
    free(a->error);
    a->error = text ? strdup(text) : NULL;
}

void mgl_glProgramStringARB(GLenum target, GLenum format, GLsizei length, const GLvoid *string)
{
    CTX;
    int s = stage_of(target);
    if (s < 0 || format != FORMAT_ASCII) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (length < 0 || !string) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    struct mgl_arb *a = arb_of(ctx);
    struct mgl_arb_program *p = a->bound[s];
    char *error = NULL;
    struct mgl_arb_info info;
    mgl_dump_source(s == MGL_VERTEX ? "arbvp" : "arbfp", p->name, "arb", string, (size_t)length);
    const char *kind = s == MGL_VERTEX ? "vertex" : "fragment";
    int work = mgl_work_begin("the check of ARB %s program %u, %d bytes", kind, p->name, (int)length);
    char *glsl = mgl_arb_translate(s, string, (size_t)length, &info, &error);
    mgl_work_end(work, MGL_WORK_SHADER);
    if (!glsl) {
        set_error(a, info.error_position >= 0 ? info.error_position : 0, error);
        mgl_refused(error, NULL, "ARB %s program %u did not load", kind, p->name);
        free(error);
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    set_error(a, -1, NULL);
    free(p->source);
    free(p->glsl);
    p->source = malloc((size_t)length + 1);
    memcpy(p->source, string, (size_t)length);
    p->source[length] = 0;
    p->length = length;
    p->glsl = glsl;
    p->info = info;
    p->serial = mgl_next_program_serial();
    forget_combos(ctx, p);
    ctx->dirty |= MGL_DIRTY_PIPELINE | MGL_DIRTY_UNIFORMS | MGL_DIRTY_TEXTURES | MGL_DIRTY_VERTEX;
}

void mgl_glGetProgramStringARB(GLenum target, GLenum pname, GLvoid *out)
{
    CTX;
    int s = stage_of(target);
    if (s < 0 || pname != PROGRAM_STRING) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    struct mgl_arb_program *p = arb_of(ctx)->bound[s];
    if (p->source) memcpy(out, p->source, (size_t)p->length);
}

void mgl_glGetProgramivARB(GLenum target, GLenum pname, GLint *out)
{
    CTX;
    int s = stage_of(target);
    if (s < 0) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    struct mgl_arb_program *p = arb_of(ctx)->bound[s];
    for (int k = 0; k < NLIMITS && limit_names[k]; ++k)
        if (limit_names[k] == pname) {
            *out = limits[s][k];
            return;
        }
    const struct mgl_arb_info *i = &p->info;
    switch (pname) {
    case PROGRAM_LENGTH: *out = p->source ? p->length : 0; break;
    case PROGRAM_FORMAT: *out = FORMAT_ASCII; break;
    case PROGRAM_BINDING: *out = (GLint)p->name; break;
    case UNDER_NATIVE_LIMITS: *out = p->glsl != NULL; break;
    case 0x88A0: case 0x88A2: *out = i->instructions; break;
    case 0x88A4: case 0x88A6: *out = i->temporaries; break;
    case 0x88A8: case 0x88AA: *out = i->parameters; break;
    case 0x88AC: case 0x88AE: *out = i->attributes; break;
    case 0x88B0: case 0x88B2: *out = i->address_registers; break;
    case 0x8805: case 0x8808: *out = i->instructions - i->tex_instructions; break;
    case 0x8806: case 0x8809: *out = i->tex_instructions; break;
    case 0x8807: case 0x880A: *out = i->tex_instructions ? 1 : 0; break;
    default: mgl_error(ctx, GL_INVALID_ENUM); break;
    }
}

/* Puts n vectors in place and says whether any of them is new: games send most of them unchanged for every draw. */
static int store(GLfloat (*dst)[4], const GLfloat *v, GLsizei n)
{
    int changed = 0;
    for (GLsizei k = 0; k < n; ++k) {
        uint32_t from[4], old[4];
        memcpy(from, v + 4 * k, 16);
        memcpy(old, dst[k], 16);
        if (!((from[0] ^ old[0]) | (from[1] ^ old[1]) | (from[2] ^ old[2]) | (from[3] ^ old[3]))) continue;
        for (int c = 0; c < 4; ++c)
            if ((from[c] & 0x7f800000u) == 0x7f800000u) from[c] = 0;
        memcpy(dst[k], from, 16);
        changed = 1;
    }
    return changed;
}

static GLuint limit(int stage, int local)
{
    GLint v = limits[stage][local ? 10 : 11];
    return v > 0 && v <= MGL_ARB_PARAMS ? (GLuint)v : MGL_ARB_PARAMS;
}

static void env_params(GLenum target, GLuint index, GLsizei count, const GLfloat *v)
{
    CTX;
    MGL_LISTS_COPY(v, sizeof(GLfloat) * 4 * (size_t)MAX(count, 0), env_params(target, index, count, kept));
    int s = stage_of(target);
    if (s < 0) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (count < 0 || index + (GLuint)count > limit(s, 0)) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    struct mgl_arb *a = arb_of(ctx);
    if (store(a->env[s] + index, v, count)) ++a->env_serial[s];
}

static void local_params(GLenum target, GLuint index, GLsizei count, const GLfloat *v)
{
    CTX;
    MGL_LISTS_COPY(v, sizeof(GLfloat) * 4 * (size_t)MAX(count, 0), local_params(target, index, count, kept));
    int s = stage_of(target);
    if (s < 0) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (count < 0 || index + (GLuint)count > limit(s, 1)) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    struct mgl_arb_program *p = arb_of(ctx)->bound[s];
    int need = (int)index + count;
    if (need > p->nlocal) {
        int size = p->nlocal ? p->nlocal : 16;
        while (size < need) size *= 2;
        p->local = realloc(p->local, sizeof(*p->local) * (size_t)size);
        memset(p->local + p->nlocal, 0, sizeof(*p->local) * (size_t)(size - p->nlocal));
        p->nlocal = size;
    }
    if (store(p->local + index, v, count)) ++p->local_serial;
}

void mgl_glProgramEnvParameter4fARB(GLenum t, GLuint i, GLfloat x, GLfloat y, GLfloat z, GLfloat w)
{
    GLfloat v[4] = {x, y, z, w};
    env_params(t, i, 1, v);
}
void mgl_glProgramEnvParameter4fvARB(GLenum t, GLuint i, const GLfloat *v) { env_params(t, i, 1, v); }
void mgl_glProgramEnvParameter4dARB(GLenum t, GLuint i, GLdouble x, GLdouble y, GLdouble z, GLdouble w)
{
    GLfloat v[4] = {(GLfloat)x, (GLfloat)y, (GLfloat)z, (GLfloat)w};
    env_params(t, i, 1, v);
}
void mgl_glProgramEnvParameter4dvARB(GLenum t, GLuint i, const GLdouble *d)
{
    GLfloat v[4] = {(GLfloat)d[0], (GLfloat)d[1], (GLfloat)d[2], (GLfloat)d[3]};
    env_params(t, i, 1, v);
}
void mgl_glProgramEnvParameters4fvEXT(GLenum t, GLuint i, GLsizei n, const GLfloat *v) { env_params(t, i, n, v); }

void mgl_glProgramLocalParameter4fARB(GLenum t, GLuint i, GLfloat x, GLfloat y, GLfloat z, GLfloat w)
{
    GLfloat v[4] = {x, y, z, w};
    local_params(t, i, 1, v);
}
void mgl_glProgramLocalParameter4fvARB(GLenum t, GLuint i, const GLfloat *v) { local_params(t, i, 1, v); }
void mgl_glProgramLocalParameter4dARB(GLenum t, GLuint i, GLdouble x, GLdouble y, GLdouble z, GLdouble w)
{
    GLfloat v[4] = {(GLfloat)x, (GLfloat)y, (GLfloat)z, (GLfloat)w};
    local_params(t, i, 1, v);
}
void mgl_glProgramLocalParameter4dvARB(GLenum t, GLuint i, const GLdouble *d)
{
    GLfloat v[4] = {(GLfloat)d[0], (GLfloat)d[1], (GLfloat)d[2], (GLfloat)d[3]};
    local_params(t, i, 1, v);
}
void mgl_glProgramLocalParameters4fvEXT(GLenum t, GLuint i, GLsizei n, const GLfloat *v) { local_params(t, i, n, v); }

void mgl_glGetProgramEnvParameterfvARB(GLenum target, GLuint index, GLfloat *out)
{
    CTX;
    int s = stage_of(target);
    if (s < 0 || index >= limit(s, 0)) {
        mgl_error(ctx, s < 0 ? GL_INVALID_ENUM : GL_INVALID_VALUE);
        return;
    }
    memcpy(out, arb_of(ctx)->env[s][index], sizeof(GLfloat) * 4);
}

void mgl_glGetProgramEnvParameterdvARB(GLenum target, GLuint index, GLdouble *out)
{
    GLfloat v[4] = {0, 0, 0, 0};
    mgl_glGetProgramEnvParameterfvARB(target, index, v);
    for (int k = 0; k < 4; ++k) out[k] = v[k];
}

void mgl_glGetProgramLocalParameterfvARB(GLenum target, GLuint index, GLfloat *out)
{
    CTX;
    int s = stage_of(target);
    if (s < 0 || index >= limit(s, 1)) {
        mgl_error(ctx, s < 0 ? GL_INVALID_ENUM : GL_INVALID_VALUE);
        return;
    }
    struct mgl_arb_program *p = arb_of(ctx)->bound[s];
    if ((int)index < p->nlocal) memcpy(out, p->local[index], sizeof(GLfloat) * 4);
    else memset(out, 0, sizeof(GLfloat) * 4);
}

void mgl_glGetProgramLocalParameterdvARB(GLenum target, GLuint index, GLdouble *out)
{
    GLfloat v[4] = {0, 0, 0, 0};
    mgl_glGetProgramLocalParameterfvARB(target, index, v);
    for (int k = 0; k < 4; ++k) out[k] = v[k];
}

static struct mgl_program *build(struct mgl_ctx *ctx, struct arb_combo *c)
{
    const char *glsl[MGL_STAGES] = {NULL, NULL};
    for (int s = 0; s < MGL_STAGES; ++s)
        if (c->stage[s]) glsl[s] = c->stage[s]->glsl;
    struct mgl_program *p = calloc(1, sizeof(*p));
    if (c->stage[MGL_VERTEX] && c->stage[MGL_FRAGMENT])
        snprintf(p->title, sizeof(p->title), "ARB programs %u and %u", c->stage[MGL_VERTEX]->name, c->stage[MGL_FRAGMENT]->name);
    else
        snprintf(p->title, sizeof(p->title), "ARB %s program %u", c->stage[MGL_VERTEX] ? "vertex" : "fragment",
                 c->stage[c->stage[MGL_VERTEX] ? MGL_VERTEX : MGL_FRAGMENT]->name);
    int work = mgl_work_begin("the translation of %s", p->title);
    int linked = mgl_program_link_sources(ctx, p, glsl[MGL_VERTEX], glsl[MGL_FRAGMENT]);
    mgl_work_end(work, MGL_WORK_PROGRAM);
    if (!linked) {
        mgl_refused(p->log, NULL, "%s did not link", p->title);
        for (int s = 0; s < MGL_STAGES; ++s) mgl_dump_failed(glsl[s], "glsl", p->log);
        mgl_program_release(ctx, p);
        return NULL;
    }
    if (c->stage[MGL_VERTEX] && c->stage[MGL_VERTEX]->glsl) p->clip_from = c->stage[MGL_VERTEX]->info.position_invariant ? MGL_CLIP_EYE : MGL_CLIP_NONE;
    for (int k = 0; k < p->nsampled; ++k) {
        struct mgl_sl_uniform *u = &p->sl.uniforms[p->sampled[k]];
        if (!strncmp(u->name, "mgl_Texture", 11)) p->sampler_units[u->slot] = atoi(u->name + 11);
        else if (!strncmp(u->name, "mgl_Shadow", 10)) p->sampler_units[u->slot] = atoi(u->name + 10);
    }
    c->env_uniform[MGL_VERTEX] = mgl_program_uniform(p, "mgl_VertexEnv");
    c->local_uniform[MGL_VERTEX] = mgl_program_uniform(p, "mgl_VertexLocal");
    c->env_uniform[MGL_FRAGMENT] = mgl_program_uniform(p, "mgl_FragmentEnv");
    c->local_uniform[MGL_FRAGMENT] = mgl_program_uniform(p, "mgl_FragmentLocal");
    c->compare_uniform = mgl_program_uniform(p, "mgl_ShadowCompare");
    for (int s = 0; s < MGL_STAGES; ++s) c->env_seen[s] = c->local_seen[s] = ~0u;
    return p;
}

static void put_vectors(struct mgl_program *p, int uniform, int stage, const GLfloat (*v)[4], int count)
{
    if (uniform < 0) return;
    struct mgl_sl_uniform *u = &p->sl.uniforms[uniform];
    if (u->offset[stage] < 0 || !p->defaults[stage]) return;
    int stride = u->stride ? u->stride : 16;
    uint8_t *dst = p->defaults[stage] + u->offset[stage];
    int n = count < u->array ? count : u->array;
    if (stride == 16 && n > 0) memcpy(dst, v, (size_t)n * 16);
    else
        for (int k = 0; k < n; ++k) memcpy(dst + k * stride, v[k], 16);
    p->defaults_dirty[stage] = 1;
}

static void upload(struct mgl_ctx *ctx, struct arb_combo *c)
{
    struct mgl_arb *a = ctx->arb;
    struct mgl_program *p = c->program;
    int changed = 0;
    for (int s = 0; s < MGL_STAGES; ++s) {
        struct mgl_arb_program *ap = c->stage[s];
        if (!ap) continue;
        if (c->env_uniform[s] >= 0 && c->env_seen[s] != a->env_serial[s]) {
            put_vectors(p, c->env_uniform[s], s, (const GLfloat(*)[4])a->env[s], MGL_ARB_PARAMS);
            c->env_seen[s] = a->env_serial[s];
            changed = 1;
        }
        if (c->local_uniform[s] >= 0 && c->local_seen[s] != ap->local_serial) {
            put_vectors(p, c->local_uniform[s], s, (const GLfloat(*)[4])ap->local, ap->nlocal);
            c->local_seen[s] = ap->local_serial;
            changed = 1;
        }
    }
    if (c->compare_uniform >= 0 && c->stage[MGL_FRAGMENT]) {
        struct mgl_sl_uniform *u = &p->sl.uniforms[c->compare_uniform];
        unsigned units = c->stage[MGL_FRAGMENT]->info.shadow_units;
        int stride = u->stride ? u->stride : 16;
        for (int unit = 0; unit < 16 && unit < u->array; ++unit) {
            if (!(units & (1u << unit)) || u->offset[MGL_FRAGMENT] < 0) continue;
            int slot = c->stage[MGL_FRAGMENT]->info.texture_targets[unit] == GL_TEXTURE_RECTANGLE ? 4
                     : c->stage[MGL_FRAGMENT]->info.texture_targets[unit] == GL_TEXTURE_1D ? 0 : 1;
            struct mgl_texture *t = ctx->units[unit][slot];
            float on = t && mgl_format_is_depth(t->format) && t->sampler.compare_mode == GL_COMPARE_REF_TO_TEXTURE;
            float *dst = (float *)(p->defaults[MGL_FRAGMENT] + u->offset[MGL_FRAGMENT] + unit * stride);
            if (*dst != on) {
                *dst = on;
                p->defaults_dirty[MGL_FRAGMENT] = 1;
                changed = 1;
            }
        }
    }
    if (changed) ctx->dirty |= MGL_DIRTY_UNIFORMS;
}

static unsigned combo_slot(const struct mgl_arb *a, const struct mgl_arb_program *vp, const struct mgl_arb_program *fp)
{
    uint64_t h = ((uintptr_t)vp >> 4) * 0x9e3779b97f4a7c15ull ^ ((uintptr_t)fp >> 4) * 0xc2b2ae3d27d4eb4full;
    return (unsigned)(h >> 32) & (a->nslots - 1);
}

static void put_slot(struct mgl_arb *a, int k)
{
    unsigned at = combo_slot(a, a->combos[k].stage[MGL_VERTEX], a->combos[k].stage[MGL_FRAGMENT]);
    while (a->slots[at]) at = (at + 1) & (a->nslots - 1);
    a->slots[at] = k + 1;
}

/* Keeps at least half of the slots empty. */
static void fill_slots(struct mgl_arb *a)
{
    unsigned n = a->nslots ? a->nslots : 64;
    while (n < 2 * (unsigned)a->ncombos + 2) n *= 2;
    free(a->slots);
    a->slots = calloc(n, sizeof(*a->slots));
    a->nslots = n;
    for (int k = 0; k < a->ncombos; ++k) put_slot(a, k);
    a->slots_stale = 0;
}

/* Games draw with thousands of pairs and change the pair hundreds of times a frame. */
static struct arb_combo *combo_for(struct mgl_ctx *ctx, struct mgl_arb_program *vp, struct mgl_arb_program *fp)
{
    struct mgl_arb *a = ctx->arb;
    if (a->slots_stale || 2 * (unsigned)a->ncombos + 2 > a->nslots) fill_slots(a);
    for (unsigned at = combo_slot(a, vp, fp); a->slots[at]; at = (at + 1) & (a->nslots - 1)) {
        struct arb_combo *c = &a->combos[a->slots[at] - 1];
        if (c->stage[MGL_VERTEX] == vp && c->stage[MGL_FRAGMENT] == fp && (!vp || c->serial[MGL_VERTEX] == vp->serial) &&
            (!fp || c->serial[MGL_FRAGMENT] == fp->serial))
            return c->program ? c : NULL;
    }
    if (a->ncombos == a->cap) {
        ptrdiff_t current = a->current ? a->current - a->combos : -1;
        a->cap = a->cap ? a->cap * 2 : 16;
        a->combos = realloc(a->combos, sizeof(*a->combos) * (size_t)a->cap);
        a->current = current < 0 ? NULL : &a->combos[current];
    }
    struct arb_combo *c = &a->combos[a->ncombos++];
    memset(c, 0, sizeof(*c));
    c->stage[MGL_VERTEX] = vp;
    c->stage[MGL_FRAGMENT] = fp;
    c->serial[MGL_VERTEX] = vp ? vp->serial : 0;
    c->serial[MGL_FRAGMENT] = fp ? fp->serial : 0;
    put_slot(a, a->ncombos - 1);
    c->program = build(ctx, c);
    return c->program ? c : NULL;
}

struct mgl_program *mgl_arb_stage_program(struct mgl_ctx *ctx, int stage)
{
    if (!ctx->arb_enabled[stage]) return NULL;
    struct mgl_arb *a = arb_of(ctx);
    struct mgl_arb_program *ap = a->bound[stage];
    if (!ap || !ap->glsl) return NULL;
    struct arb_combo *c = combo_for(ctx, stage == MGL_VERTEX ? ap : NULL, stage == MGL_FRAGMENT ? ap : NULL);
    if (!c) return NULL;
    upload(ctx, c);
    return c->program;
}

__attribute__((weak)) struct mgl_program *mgl_ffp_program(struct mgl_ctx *ctx)
{
    (void)ctx;
    return NULL;
}

__attribute__((weak)) char *mgl_ffp_stage_source(struct mgl_ctx *ctx, int stage, const char *other)
{
    (void)ctx;
    const char *o = other ? other : "";
    char *out = malloc(1024);
    if (stage == MGL_VERTEX) {
        int color = strstr(o, "gl_Color") || strstr(o, "mgl_FrontColor");
        int second = strstr(o, "gl_SecondaryColor") || strstr(o, "mgl_FrontSecondaryColor");
        int tex = strstr(o, "gl_TexCoord") || strstr(o, "mgl_TexCoord");
        snprintf(out, 1024,
                 "#version 120\nvoid main()\n{\n    gl_Position = ftransform();\n%s%s%s}\n",
                 color ? "    gl_FrontColor = gl_Color;\n" : "", second ? "    gl_FrontSecondaryColor = gl_SecondaryColor;\n" : "",
                 tex ? "    gl_TexCoord[0] = gl_TextureMatrix[0] * gl_MultiTexCoord0;\n"
                       "    gl_TexCoord[1] = gl_TextureMatrix[1] * gl_MultiTexCoord1;\n" : "");
    } else {
        int color = strstr(o, "gl_FrontColor") || strstr(o, "mgl_FrontColor");
        snprintf(out, 1024, "#version 120\nvoid main()\n{\n    gl_FragColor = %s;\n}\n", color ? "gl_Color" : "vec4(1.0)");
    }
    return out;
}

struct mgl_program *mgl_draw_program(struct mgl_ctx *ctx)
{
    if (ctx->program) return ctx->program;
    if (!ctx->arb_enabled[MGL_VERTEX] && !ctx->arb_enabled[MGL_FRAGMENT]) return mgl_ffp_program(ctx);
    struct mgl_arb *a = arb_of(ctx);
    struct arb_combo *c = a->current;
    if (a->changed || !c) {
        struct mgl_arb_program *vp = ctx->arb_enabled[MGL_VERTEX] ? a->bound[MGL_VERTEX] : NULL;
        struct mgl_arb_program *fp = ctx->arb_enabled[MGL_FRAGMENT] ? a->bound[MGL_FRAGMENT] : NULL;
        if ((vp && !vp->glsl) || (fp && !fp->glsl)) {
            mgl_error(ctx, GL_INVALID_OPERATION);
            return NULL;
        }
        c = combo_for(ctx, vp, fp);
        if (c != a->current) ctx->dirty |= MGL_DIRTY_PIPELINE | MGL_DIRTY_UNIFORMS | MGL_DIRTY_TEXTURES | MGL_DIRTY_VERTEX;
        a->current = c;
        a->changed = 0;
        if (!c) return NULL;
    }
    upload(ctx, c);
    return c->program;
}

void mgl_arb_enable_changed(struct mgl_ctx *ctx)
{
    arb_of(ctx)->changed = 1;
    ctx->dirty |= MGL_DIRTY_PIPELINE | MGL_DIRTY_UNIFORMS | MGL_DIRTY_TEXTURES | MGL_DIRTY_VERTEX;
}

void mgl_arb_debug(struct mgl_ctx *ctx, unsigned names[2], const char *dir)
{
    if (ctx->program || !ctx->arb || (!ctx->arb_enabled[MGL_VERTEX] && !ctx->arb_enabled[MGL_FRAGMENT])) return;
    for (int s = 0; s < MGL_STAGES; ++s) {
        struct mgl_arb_program *p = ctx->arb_enabled[s] ? ctx->arb->bound[s] : NULL;
        if (!p) continue;
        names[s] = p->name;
        char path[1024];
        snprintf(path, sizeof(path), "%s/arb-%s-%u-%u.txt", dir, s == MGL_VERTEX ? "vp" : "fp", p->name, p->serial);
        FILE *f = fopen(path, "wx");
        if (!f) continue;
        fprintf(f, "%s\n----\n%s\n", p->source ? p->source : "", p->glsl ? p->glsl : "");
        fclose(f);
    }
}

int mgl_alpha_test_on(struct mgl_ctx *ctx)
{
    float v[16];
    mgl_legacy_value(ctx, MGL_B_ALPHA_REF, 0, v);
    return v[2] != 0 && (GLenum)v[1] != GL_ALWAYS;
}
