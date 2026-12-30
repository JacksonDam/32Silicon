#define GL_DO_NOT_WARN_IF_MULTI_GL_VERSION_HEADERS_INCLUDED
#include "fixed.h"

#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "api.h"

struct mgl_list {
    float *words;
    size_t count, cap;
    _Atomic int uses;
    _Atomic(struct mgl_runs *) runs;
};

#define CTX                                                                                                            \
    struct mgl_ctx *ctx = mgl_current;                                                                                 \
    if (!ctx || !ctx->ffp) return
#define CTXV(v)                                                                                                        \
    struct mgl_ctx *ctx = mgl_current;                                                                                 \
    if (!ctx || !ctx->ffp) return v

int mgl_list_record(struct mgl_ctx *ctx, int op, const float *args, int nargs)
{
    struct mgl_ffp *f = ctx->ffp;
    struct mgl_list *l = f->compiling;
    if (!l) return 0;
    size_t need = l->count + 2 + (size_t)nargs;
    if (need > l->cap) {
        l->cap = need * 2 + 64;
        l->words = realloc(l->words, l->cap * sizeof(float));
    }
    l->words[l->count++] = (float)op;
    l->words[l->count++] = (float)nargs;
    for (int k = 0; k < nargs; ++k) l->words[l->count++] = args[k];
    return f->compile_mode == GL_COMPILE;
}

struct mgl_list *mgl_list_pause(struct mgl_ctx *ctx)
{
    struct mgl_list *list = ctx->ffp->compiling;
    ctx->ffp->compiling = NULL;
    ctx->listing = 0;
    ctx->detour &= ~(unsigned)MGL_DETOUR_LIST;
    return list;
}

void mgl_list_resume(struct mgl_ctx *ctx, struct mgl_list *list)
{
    ctx->ffp->compiling = list;
    ctx->listing = list != NULL;
    if (list) ctx->detour |= MGL_DETOUR_LIST;
}

/* Always returns 1: when the list is also to be executed, the call has been made. */
int mgl_list_call(struct mgl_ctx *ctx, void (^call)(void))
{
    void (^kept)(void) = Block_copy(call);
    float words[2];
    memcpy(words, &kept, sizeof(words));
    if (mgl_list_record(ctx, MGL_OP_CALL, words, 2)) return 1;
    struct mgl_list *list = mgl_list_pause(ctx);
    call();
    mgl_list_resume(ctx, list);
    return 1;
}

static void (^call_at(const float *words))(void)
{
    void (^call)(void);
    memcpy(&call, words, sizeof(call));
    return call;
}

struct mgl_kept_draw *mgl_listed_draw(const float *words)
{
    struct mgl_kept_draw *d;
    memcpy(&d, words, sizeof(d));
    return d;
}

void mgl_list_draw(struct mgl_ctx *ctx, GLenum mode, GLint first, GLsizei count, GLenum type, const void *indices, GLsizei instances)
{
    struct mgl_kept_draw *d = mgl_keep_draw(ctx, first, count, type, indices);
    d->mode = mode;
    d->instances = instances;
    float words[2];
    memcpy(words, &d, sizeof(words));
    if (mgl_list_record(ctx, MGL_OP_DRAW, words, 2)) return;
    struct mgl_list *list = mgl_list_pause(ctx);
    mgl_play_draw(ctx, d);
    mgl_list_resume(ctx, list);
}

static void free_list(struct mgl_list *l)
{
    if (!l) return;
    for (size_t i = 0; i + 1 < l->count; i += 2 + (size_t)l->words[i + 1])
        switch ((int)l->words[i]) {
        case MGL_OP_CALL: Block_release(call_at(l->words + i + 2)); break;
        case MGL_OP_DRAW: mgl_free_draw(mgl_listed_draw(l->words + i + 2)); break;
        default: break;
        }
    mgl_free_runs(l->runs);
    free(l->words);
    free(l);
}

/* Contexts that share objects share their lists. */
static struct mgl_list *list_named(struct mgl_ctx *ctx, GLuint name)
{
    pthread_mutex_lock(&ctx->share->lock);
    struct mgl_list *l = mgl_names_get(&ctx->share->lists, name);
    pthread_mutex_unlock(&ctx->share->lock);
    return l;
}

static struct mgl_list *replace_list(struct mgl_ctx *ctx, GLuint name, struct mgl_list *l)
{
    pthread_mutex_lock(&ctx->share->lock);
    struct mgl_list *old = l ? mgl_names_get(&ctx->share->lists, name) : mgl_names_remove(&ctx->share->lists, name);
    if (l) mgl_names_put(&ctx->share->lists, name, l);
    if (l && name >= ctx->share->lists_end) ctx->share->lists_end = name + 1;
    pthread_mutex_unlock(&ctx->share->lock);
    return old;
}

void mgl_lists_release(struct mgl_ctx *ctx)
{
    free_list(mgl_list_pause(ctx));
}

void mgl_share_lists_release(struct mgl_share *share)
{
    struct mgl_names *all = &share->lists;
    for (uint32_t k = 0; k < all->capacity; ++k)
        if (all->keys[k]) free_list(all->values[k]);
    free(all->keys);
    free(all->values);
    memset(all, 0, sizeof(*all));
}

GLuint mgl_glGenLists(GLsizei range)
{
    CTXV(0);
    if (range <= 0) return 0;
    struct mgl_names *all = &ctx->share->lists;
    pthread_mutex_lock(&ctx->share->lock);
    /* no name below all->next is free, and none from lists_end on is taken */
    GLuint base = all->next ? all->next : 1, end = ctx->share->lists_end;
    while (mgl_names_get(all, base)) ++base;
    all->next = base;
    for (GLsizei k = 1; k < range; ++k)
        if (mgl_names_get(all, base + (GLuint)k)) {
            if (end > base && end + (GLuint)range > end) {
                base = end;
                break;
            }
            base += (GLuint)k + 1;
            k = -1;
        }
    if (base == all->next) all->next = base + (GLuint)range;
    if (base + (GLuint)range > end) ctx->share->lists_end = base + (GLuint)range;
    for (GLsizei k = 0; k < range; ++k) mgl_names_put(all, base + (GLuint)k, calloc(1, sizeof(struct mgl_list)));
    pthread_mutex_unlock(&ctx->share->lock);
    return base;
}

void mgl_glNewList(GLuint list, GLenum mode)
{
    mgl_lost("glNewList");
    CTX;
    struct mgl_ffp *f = ctx->ffp;
    if (!list) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (f->compiling) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    static int noted;
    if (!noted++) mgl_log("display lists are in use");
    mgl_list_resume(ctx, calloc(1, sizeof(struct mgl_list)));
    f->compiling_name = list;
    f->compile_mode = mode;
}

void mgl_glEndList(void)
{
    CTX;
    struct mgl_ffp *f = ctx->ffp;
    if (!f->compiling) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    free_list(replace_list(ctx, f->compiling_name, mgl_list_pause(ctx)));
    f->compiling_name = 0;
}

static int inside_begin(struct mgl_ctx *ctx) { return ctx->ffp->imm.active; }

static void execute(struct mgl_ctx *ctx, struct mgl_list *l)
{
    struct mgl_ffp *f = ctx->ffp;
    if (!l || f->list_depth >= 64) return;
    ++f->list_depth;
    struct mgl_list *compiling = mgl_list_pause(ctx);
    if (l->uses < 2 && atomic_fetch_add(&l->uses, 1) == 1) l->runs = mgl_find_runs(l->words, l->count);
    struct mgl_runs *runs = l->runs;
    size_t next = 0;
    for (size_t i = 0; i + 1 < l->count;) {
        size_t after = runs ? mgl_play_run(ctx, l->words, runs, &next, i) : 0;
        if (after) {
            i = after;
            continue;
        }
        int op = (int)l->words[i];
        int n = (int)l->words[i + 1];
        const float *a = l->words + i + 2;
        i += 2 + (size_t)n;
        if (op != MGL_OP_VERTEX && op != MGL_OP_ATTRIB && op != MGL_OP_BEGIN && op != MGL_OP_END && op != MGL_OP_GENERIC &&
            !inside_begin(ctx))
            mgl_imm_sync();
        switch (op) {
        case MGL_OP_BEGIN: mgl_glBegin((GLenum)a[0]); break;
        case MGL_OP_END: mgl_glEnd(); break;
        case MGL_OP_VERTEX: mgl_glVertex4f(a[0], a[1], a[2], a[3]); break;
        case MGL_OP_ATTRIB: {
            int loc = (int)a[0];
            float *c = ctx->current_attrib[loc];
            c[0] = a[1];
            c[1] = a[2];
            c[2] = a[3];
            c[3] = a[4];
            ctx->dirty |= MGL_DIRTY_CURRENT;
            break;
        }
        case MGL_OP_BIND_TEXTURE: mgl_glBindTexture((GLenum)a[0], (GLuint)a[1]); break;
        case MGL_OP_ENABLE: mgl_glEnable((GLenum)a[0]); break;
        case MGL_OP_DISABLE: mgl_glDisable((GLenum)a[0]); break;
        case MGL_OP_MATRIX_MODE: mgl_glMatrixMode((GLenum)a[0]); break;
        case MGL_OP_LOAD_IDENTITY: mgl_glLoadIdentity(); break;
        case MGL_OP_LOAD_MATRIX: mgl_glLoadMatrixf(a); break;
        case MGL_OP_MULT_MATRIX: mgl_glMultMatrixf(a); break;
        case MGL_OP_PUSH_MATRIX: mgl_glPushMatrix(); break;
        case MGL_OP_POP_MATRIX: mgl_glPopMatrix(); break;
        case MGL_OP_TEX_ENV:
            if ((GLenum)a[1] == GL_TEXTURE_ENV_COLOR) mgl_glTexEnvfv((GLenum)a[0], (GLenum)a[1], a + 2);
            else mgl_glTexEnvf((GLenum)a[0], (GLenum)a[1], a[2]);
            break;
        case MGL_OP_BLEND_FUNC: mgl_glBlendFunc((GLenum)a[0], (GLenum)a[1]); break;
        case MGL_OP_CALL_LIST: execute(ctx, list_named(ctx, (GLuint)a[0])); break;
        case MGL_OP_MATERIAL:
            if ((GLenum)a[1] == GL_SHININESS) mgl_glMaterialf((GLenum)a[0], (GLenum)a[1], a[2]);
            else mgl_glMaterialfv((GLenum)a[0], (GLenum)a[1], a + 2);
            break;
        case MGL_OP_COLOR_MASK: mgl_glColorMask(a[0] != 0, a[1] != 0, a[2] != 0, a[3] != 0); break;
        case MGL_OP_DEPTH_MASK: mgl_glDepthMask(a[0] != 0); break;
        case MGL_OP_SHADE_MODEL: mgl_glShadeModel((GLenum)a[0]); break;
        case MGL_OP_ALPHA_FUNC: mgl_glAlphaFunc((GLenum)a[0], a[1]); break;
        case MGL_OP_LINE_WIDTH: mgl_glLineWidth(a[0]); break;
        case MGL_OP_POINT_SIZE: mgl_glPointSize(a[0]); break;
        case MGL_OP_RASTER: mgl_raster(ctx, a[0] != 0, a[1], a[2], a[3], a[4]); break;
        case MGL_OP_BITMAP: mgl_list_bitmap(ctx, a); break;
        case MGL_OP_INIT_NAMES:
        case MGL_OP_LOAD_NAME:
        case MGL_OP_PUSH_NAME:
        case MGL_OP_POP_NAME: mgl_select_name(ctx, op, (GLuint)a[0] << 16 | (GLuint)a[1]); break;
        case MGL_OP_PASS_THROUGH: mgl_glPassThrough(a[0]); break;
        case MGL_OP_SAMPLE_COVERAGE: mgl_glSampleCoverage(a[0], a[1] != 0); break;
        case MGL_OP_STENCIL_FACE: mgl_glActiveStencilFaceEXT((GLenum)a[0]); break;
        case MGL_OP_CALL: call_at(a)(); break;
        case MGL_OP_DRAW: mgl_play_draw(ctx, mgl_listed_draw(a)); break;
        case MGL_OP_GENERIC: mgl_glVertexAttrib4f((GLuint)a[0], a[1], a[2], a[3], a[4]); break;
        case MGL_OP_POLYGON_STIPPLE: mgl_polygon_stipple(ctx, a); break;
        case MGL_OP_CLEAR_INTEGER: {
            GLint v[4];
            memcpy(v, a, sizeof(v));
            mgl_glClearColorIiEXT(v[0], v[1], v[2], v[3]);
            break;
        }
        default: break;
        }
    }
    mgl_list_resume(ctx, compiling);
    --f->list_depth;
}

void mgl_glCallList(GLuint list)
{
    CTX;
    float a = (float)list;
    if (ctx->ffp->compiling && mgl_list_record(ctx, MGL_OP_CALL_LIST, &a, 1)) return;
    execute(ctx, list_named(ctx, list));
}

void mgl_glCallLists(GLsizei n, GLenum type, const GLvoid *lists)
{
    CTX;
    size_t size = type == GL_BYTE || type == GL_UNSIGNED_BYTE ? 1 : type == GL_SHORT || type == GL_UNSIGNED_SHORT || type == GL_2_BYTES ? 2 : type == GL_3_BYTES ? 3 : 4;
    if (n > 0) MGL_LISTS_COPY(lists, size * (size_t)n, mgl_glCallLists(n, type, kept));
    const uint8_t *p = lists;
    for (GLsizei k = 0; k < n; ++k) {
        GLuint name;
        switch (type) {
        case GL_BYTE: name = (GLuint)(GLint)((const GLbyte *)p)[k]; break;
        case GL_UNSIGNED_BYTE: name = p[k]; break;
        case GL_SHORT: { int16_t v; memcpy(&v, p + 2 * k, 2); name = (GLuint)(GLint)v; break; }
        case GL_UNSIGNED_SHORT: { uint16_t v; memcpy(&v, p + 2 * k, 2); name = v; break; }
        case GL_INT: case GL_UNSIGNED_INT: { uint32_t v; memcpy(&v, p + 4 * k, 4); name = v; break; }
        case GL_FLOAT: { float v; memcpy(&v, p + 4 * k, 4); name = (GLuint)v; break; }
        case GL_2_BYTES: name = (GLuint)p[2 * k] << 8 | p[2 * k + 1]; break;
        case GL_3_BYTES: name = (GLuint)p[3 * k] << 16 | (GLuint)p[3 * k + 1] << 8 | p[3 * k + 2]; break;
        case GL_4_BYTES: name = (GLuint)p[4 * k] << 24 | (GLuint)p[4 * k + 1] << 16 | (GLuint)p[4 * k + 2] << 8 | p[4 * k + 3]; break;
        default: mgl_error(ctx, GL_INVALID_ENUM); return;
        }
        mgl_glCallList(name + ctx->ffp->list_base);
    }
}

void mgl_glListBase(GLuint base)
{
    CTX;
    MGL_LISTS(mgl_glListBase(base));
    ctx->ffp->list_base = base;
}

void mgl_glDeleteLists(GLuint list, GLsizei range)
{
    CTX;
    for (GLsizei k = 0; k < range; ++k) free_list(replace_list(ctx, list + (GLuint)k, NULL));
}

GLboolean mgl_glIsList(GLuint list)
{
    CTXV(GL_FALSE);
    return list_named(ctx, list) != NULL;
}
