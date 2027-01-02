#define GL_DO_NOT_WARN_IF_MULTI_GL_VERSION_HEADERS_INCLUDED
#include "fixed.h"

#include <OpenGL/gl.h>
#include <stdlib.h>
#include <string.h>

#include "api.h"

/* Draws whose vertices lie in the program's own memory have to be copied when they are made. While nothing changes
   between them they are copied one behind the other and go to Metal as one draw, at the next call that is not such a draw.
   A draw that nothing is likely to follow is made at once: trust grows with every draw that did follow and shrinks with
   every batch that remained a single draw. */

enum { MOST_VERTICES = 2048, MOST_SCATTERED = 768, FLUSH_VERTICES = 65536, RESTART = -1, SMALL_DRAW = 128, WORTH = 4, MOST_TRUST = 16, REFUSALS = 16 };

struct group {
    const uint8_t *from;
    int stride, size, at;
};

struct mgl_joined {
    struct mgl_vao vao;
    const struct mgl_vao *source;
    struct mgl_buffer *buffer;
    size_t start, count, stride;
    struct group groups[MGL_ATTRIBS];
    int ngroups, nlocs, trust;
    int refusals; /* that many draws of more vertices than limit are not worth another look */
    size_t limit;
    uint8_t locs[MGL_ATTRIBS];
    size_t calls, pieces;
    MTLPrimitiveType prim;
    uint32_t *idx;
    size_t nidx, cap;
    float current[MGL_ATTRIBS + 1][4];
};

MTLPrimitiveType mgl_joined_primitive(GLenum mode, int order)
{
    return mode == GL_TRIANGLE_STRIP && order != MGL_ORDER_LAST_FIRST ? MTLPrimitiveTypeTriangleStrip : mgl_index_primitive(mode, order);
}

size_t mgl_joined_room(GLenum mode, GLsizei n)
{
    size_t list = mgl_index_capacity(mode, n);
    return list > (size_t)n + 1 ? list : (size_t)n + 1;
}

/* Strips stay strips, with a restart between two of them, unless flat shading needs another order. */
size_t mgl_emit_joined(GLenum mode, GLsizei n, GLenum type, const void *src, int64_t bias, int order, uint32_t *out, size_t before)
{
    if (order == MGL_ORDER_LAST_FIRST || (mode != GL_TRIANGLES && mode != GL_TRIANGLE_STRIP)) return mgl_emit_indices(mode, n, type, src, bias, order, out);
    if (n < 3) return 0;
    uint32_t *o = out, add = (uint32_t)bias;
    if (mode == GL_TRIANGLES) n -= n % 3;
    else if (before) *o++ = (uint32_t)RESTART;
    if (!src) for (GLsizei k = 0; k < n; ++k) o[k] = (uint32_t)k + add;
    else if (type == GL_UNSIGNED_SHORT) for (GLsizei k = 0; k < n; ++k) { uint16_t v; memcpy(&v, (const uint8_t *)src + 2 * (size_t)k, 2); o[k] = v + add; }
    else if (type == GL_UNSIGNED_INT) for (GLsizei k = 0; k < n; ++k) { uint32_t v; memcpy(&v, (const uint8_t *)src + 4 * (size_t)k, 4); o[k] = v + add; }
    else for (GLsizei k = 0; k < n; ++k) o[k] = ((const uint8_t *)src)[k] + add;
    return (size_t)(o - out) + (size_t)n;
}

/* Finds out how the arrays lie in memory; those of one structure stay together. */
static int lay_out(struct mgl_ctx *ctx, struct mgl_joined *j)
{
    struct mgl_program *p = mgl_draw_counts(ctx) ? NULL : mgl_vertex_stage(ctx);
    if (!p) return 0;
    int of[MGL_ATTRIBS];
    j->ngroups = 0;
    while (j->nlocs) j->vao.attribs[j->locs[--j->nlocs]].enabled = 0;
    for (int k = 0; k < p->sl.nattributes; ++k) {
        int loc = p->sl.attributes[k].location;
        if (loc < 0 || loc >= MGL_ATTRIBS) continue;
        const struct mgl_attrib *a = &ctx->vao->attribs[loc];
        if (!a->enabled) continue;
        if (a->buffer || !a->offset || mgl_attrib_turned(a) || a->divisor) return 0;
        const uint8_t *from = (const uint8_t *)a->offset;
        int size = mgl_attrib_bytes(a), stride = a->stride ? a->stride : size, g = 0;
        for (; g < j->ngroups; ++g) {
            struct group *o = &j->groups[g];
            const uint8_t *lo = MIN(o->from, from), *hi = MAX(o->from + o->size, from + size);
            if (o->stride != stride || stride % 4 || (from - o->from) % 4 || hi - lo > stride) continue;
            o->from = lo;
            o->size = (int)(hi - lo);
            break;
        }
        if (g == j->ngroups) j->groups[j->ngroups++] = (struct group){from, stride, size, 0};
        of[loc] = g;
        j->vao.attribs[loc] = *a;
        j->locs[j->nlocs++] = (uint8_t)loc;
    }
    if (!j->ngroups) return 0;
    size_t record = 0;
    for (int g = 0; g < j->ngroups; ++g) {
        j->groups[g].at = (int)record;
        record += (size_t)(j->groups[g].size + 3) & ~(size_t)3;
    }
    struct group *one = &j->groups[0];
    if (j->ngroups == 1 && one->stride % 4 == 0 && one->stride > one->size && one->stride <= 64) record = (size_t)one->stride;
    j->stride = record;
    for (int k = 0; k < j->nlocs; ++k) {
        struct mgl_attrib *a = &j->vao.attribs[j->locs[k]];
        const struct group *g = &j->groups[of[j->locs[k]]];
        a->offset = (uintptr_t)(g->at + ((const uint8_t *)a->offset - g->from));
        a->stride = (GLsizei)record;
    }
    return 1;
}

struct strand {
    const uint8_t *from;
    size_t step, at;
};

/* Writes vertex after vertex, because the stream buffer is slow when the same place is written again later. Every strand
   takes 16 bytes and the next one covers what was too much. */
static inline __attribute__((always_inline)) void weave(uint8_t *to, size_t stride, const struct strand *in, int nstrands, size_t n)
{
    struct strand s[2 * MGL_ATTRIBS];
    for (int i = 0; i < nstrands; ++i) s[i] = in[i];
    for (; n; --n, to += stride)
        for (int i = 0; i < nstrands; ++i) {
            memcpy(to + s[i].at, s[i].from, 16);
            s[i].from += s[i].step;
        }
}

#define EACH(bytes)                                                                                                    \
    if (at) for (size_t k = 0; k < n; ++k) memcpy(to + k * stride, from + at[k] * step, bytes);                          \
    else for (size_t k = 0; k < n; ++k) memcpy(to + k * stride, from + k * step, bytes)

/* Copies n vertices from the first one on, or those that at names. */
static void copy_vertices(const struct mgl_joined *j, uint8_t *to, size_t first, const uint32_t *at, size_t n)
{
    const struct group *one = &j->groups[0];
    size_t stride = j->stride;
    if (j->ngroups == 1 && (size_t)one->stride == stride && !at) {
        memcpy(to, one->from + first * stride, (n - 1) * stride + (size_t)one->size);
        return;
    }
    struct strand strands[2 * MGL_ATTRIBS];
    int nstrands = 0, narrow = at != NULL;
    for (int i = 0; i < j->ngroups && !narrow; ++i) {
        const struct group *g = &j->groups[i];
        narrow = g->stride < 4 || g->size > 32;
        for (int k = 0; k < g->size && !narrow; k += 16) strands[nstrands++] = (struct strand){g->from + first * (size_t)g->stride + k, (size_t)g->stride, (size_t)(g->at + k)};
    }
    if (!narrow && n > 4) {
        size_t most = n - 4;
        switch (nstrands) {
        case 2: weave(to, stride, strands, 2, most); break;
        case 3: weave(to, stride, strands, 3, most); break;
        case 4: weave(to, stride, strands, 4, most); break;
        default: weave(to, stride, strands, nstrands, most); break;
        }
        to += most * stride;
        first += most;
        n = 4;
    }
    for (int i = 0; i < j->ngroups; ++i) {
        const struct group *g = &j->groups[i];
        size_t step = (size_t)g->stride, size = (size_t)g->size;
        const uint8_t *from = g->from + first * step;
        switch (size) {
        case 4: EACH(4); break;
        case 8: EACH(8); break;
        case 12: EACH(12); break;
        case 16: EACH(16); break;
        default:
            if (size > 16 && size <= 32) {
                size_t rest = size - 16;
                EACH(16);
                to += rest, from += rest;
                EACH(16);
                to -= rest;
            } else {
                EACH(size);
            }
            break;
        }
        to += (size + 3) & ~(size_t)3;
    }
}

void mgl_joined_flush(struct mgl_ctx *ctx)
{
    struct mgl_joined *j = ctx->ffp->joined;
    struct mgl_buffer *ib;
    size_t offset;
    if (j->calls > 1) j->trust = (int)MIN(j->trust + WORTH * (int64_t)(j->calls - 1), MOST_TRUST);
    else if (j->pieces == 1 && j->trust) --j->trust;
    uint32_t *idx = j->nidx ? mgl_stream_alloc(ctx, j->nidx * sizeof(uint32_t), &ib, &offset) : NULL;
    if (!idx) return;
    memcpy(idx, j->idx, j->nidx * sizeof(uint32_t));
    float now[MGL_ATTRIBS + 1][4];
    int touched = ctx->dirty & MGL_DIRTY_CURRENT;
    if (touched) {
        memcpy(now, ctx->current_attrib, sizeof(now));
        memcpy(ctx->current_attrib, j->current, sizeof(now));
    }
    struct mgl_vao *vao = ctx->vao;
    ctx->vao = &j->vao;
    ctx->dirty |= MGL_DIRTY_VERTEX | MGL_DIRTY_PIPELINE | MGL_DIRTY_CURRENT;
    mgl_draw_indexed(ctx, j->prim, ib, offset, j->nidx);
    ctx->vao = vao;
    ctx->dirty |= MGL_DIRTY_VERTEX | MGL_DIRTY_PIPELINE | MGL_DIRTY_CURRENT;
    if (touched) memcpy(ctx->current_attrib, now, sizeof(now));
}

/* Up to how many vertices it costs less to put a draw to the others than to make it; separate arrays have to be woven into one. */
static size_t most_vertices(const struct mgl_joined *j) { return j->ngroups > 1 ? MOST_SCATTERED / (size_t)j->ngroups : MOST_VERTICES; }

static int continues(const struct mgl_ctx *ctx, const struct mgl_joined *j, MTLPrimitiveType prim)
{
    return j->prim == prim && j->source == ctx->vao && !(ctx->dirty & MGL_DIRTY_CURRENT);
}

/* Makes room for n more vertices and their indices behind what is waiting, or behind nothing once that is drawn. */
static uint8_t *room(struct mgl_ctx *ctx, struct mgl_joined *j, size_t n, size_t pieces, size_t indices, MTLPrimitiveType prim)
{
    uint8_t *to = NULL;
    size_t calls = 0;
    if (ctx->imm_pending == MGL_PENDING_JOINED) {
        if (continues(ctx, j, prim) && j->count + n <= FLUSH_VERTICES) {
            if (n > pieces * most_vertices(j)) return NULL;
            to = mgl_stream_extend(ctx, j->buffer, j->start + j->count * j->stride, n * j->stride);
        }
        if (!to) mgl_imm_flush(ctx);
    } else if (ctx->imm_pending == MGL_PENDING_ALONE) {
        calls += (size_t)continues(ctx, j, prim);
        ctx->imm_pending = 0;
    } else if (ctx->imm_pending) {
        mgl_imm_flush(ctx);
    }
    if (!to) {
        j->limit = lay_out(ctx, j) ? most_vertices(j) : 0;
        if (n > pieces * j->limit) {
            j->refusals = REFUSALS;
            return NULL;
        }
        j->refusals = 0;
        to = mgl_stream_alloc(ctx, n * j->stride, &j->buffer, &j->start);
        if (!to) return NULL;
        for (int k = 0; k < j->nlocs; ++k) {
            j->vao.attribs[j->locs[k]].buffer = j->buffer;
            j->vao.attribs[j->locs[k]].offset += j->start;
        }
        memcpy(j->current, ctx->current_attrib, sizeof(j->current));
        ctx->dirty &= ~(unsigned)MGL_DIRTY_CURRENT;
        j->count = j->nidx = j->pieces = 0;
        j->calls = calls;
        j->prim = prim;
        j->source = ctx->vao;
        ctx->imm_pending = MGL_PENDING_JOINED;
    }
    ++j->calls;
    j->pieces += pieces;
    if (j->nidx + indices > j->cap) {
        j->cap = (j->nidx + indices) * 2 + 1024;
        j->idx = realloc(j->idx, j->cap * sizeof(uint32_t));
    }
    return to;
}

/* Whether a draw should be made at once because others have not followed such draws lately and none has followed the last one. */
static int stands_alone(struct mgl_ctx *ctx, struct mgl_joined *j, GLenum mode, size_t n)
{
    MTLPrimitiveType prim = mgl_joined_primitive(mode, mgl_vertex_order(ctx));
    if (ctx->imm_pending == MGL_PENDING_JOINED) return 0;
    if (j->refusals && n > j->limit) --j->refusals;
    else if (j->trust || (ctx->imm_pending == MGL_PENDING_ALONE && continues(ctx, j, prim))) return 0;
    j->prim = prim;
    j->source = ctx->vao;
    return 1;
}

static struct mgl_joined *joinable(struct mgl_ctx *ctx, GLenum mode)
{
    if (__builtin_expect(ctx->vao->others != NULL, 0)) mgl_vao_choose(ctx);
    struct mgl_ffp *f = ctx->ffp;
    const struct mgl_attrib *position = &ctx->vao->attribs[MGL_ATTRIB_VERTEX];
    if (!f || (position->enabled && position->buffer)) return NULL;
    if (f->shadowed || mode < GL_TRIANGLES || mode > GL_POLYGON || mgl_polygon_detour(ctx)) return NULL;
    if (!f->joined) f->joined = calloc(1, sizeof(*f->joined));
    return f->joined;
}

int mgl_join_arrays(struct mgl_ctx *ctx, GLenum mode, const GLint *first, const GLsizei *count, GLsizei draws)
{
    struct mgl_joined *j = joinable(ctx, mode);
    if (!j) return MGL_JOIN_REFUSED;
    size_t vertices = 0, indices = 0, pieces = 0;
    for (GLsizei k = 0; k < draws; ++k) {
        if (count[k] <= 0) continue;
        if (first[k] < 0) return MGL_JOIN_REFUSED;
        ++pieces;
        vertices += (size_t)count[k];
        indices += mgl_joined_room(mode, count[k]);
    }
    if (!vertices) return MGL_JOINED;
    if (vertices > FLUSH_VERTICES || vertices > pieces * MOST_VERTICES) return MGL_JOIN_REFUSED;
    if (pieces == 1 && stands_alone(ctx, j, mode, vertices)) return MGL_JOIN_NEXT;
    int order = mgl_vertex_order(ctx);
    uint8_t *to = room(ctx, j, vertices, pieces, indices, mgl_joined_primitive(mode, order));
    if (!to) return MGL_JOIN_REFUSED;
    for (GLsizei k = 0; k < draws;) {
        if (count[k] <= 0) {
            ++k;
            continue;
        }
        GLint start = first[k];
        size_t n = 0;
        do {
            j->nidx += mgl_emit_joined(mode, count[k], 0, NULL, (int64_t)(j->count + n), order, j->idx + j->nidx, j->nidx);
            n += (size_t)count[k++];
        } while (k < draws && count[k] > 0 && first[k] == start + (GLint)n);
        copy_vertices(j, to, (size_t)start, NULL, n);
        to += n * j->stride;
        j->count += n;
    }
    return MGL_JOINED;
}

static void widen(const void *src, GLenum type, size_t n, uint32_t *out)
{
    if (type == GL_UNSIGNED_INT) memcpy(out, src, n * 4);
    else if (type == GL_UNSIGNED_SHORT) for (size_t k = 0; k < n; ++k) { uint16_t v; memcpy(&v, (const uint8_t *)src + 2 * k, 2); out[k] = v; }
    else for (size_t k = 0; k < n; ++k) out[k] = ((const uint8_t *)src)[k];
}

/* Few vertices from all over a long array are copied one by one even for a single draw. */
int mgl_join_elements(struct mgl_ctx *ctx, GLenum mode, GLsizei count, GLenum type, const void *src, GLint *range)
{
    if (count <= 0 || count > MOST_VERTICES || ctx->vao->elements || ctx->primitive_restart) return MGL_JOIN_REFUSED;
    struct mgl_joined *j = joinable(ctx, mode);
    if (!j) return MGL_JOIN_REFUSED;
    mgl_index_range(src, type, count, &range[0], &range[1]);
    GLint lo = range[0], hi = range[1];
    if (hi < lo || lo < 0) return MGL_JOIN_REFUSED;
    size_t across = (size_t)(hi - lo) + 1, most = mgl_joined_room(mode, count);
    int pick = across > 2 * (size_t)count, far = across > 4 * (size_t)count + 256;
    size_t n = pick ? (size_t)count : across;
    if (!far && stands_alone(ctx, j, mode, n)) return MGL_JOIN_NEXT;
    int order = mgl_vertex_order(ctx);
    uint8_t *to = room(ctx, j, n, far ? n : 1, most + (size_t)count, mgl_joined_primitive(mode, order));
    if (!to) return MGL_JOIN_REFUSED;
    uint32_t *at = pick ? j->idx + j->nidx + most : NULL;
    if (pick) widen(src, type, n, at);
    copy_vertices(j, to, pick ? 0 : (size_t)lo, at, n);
    j->nidx += mgl_emit_joined(mode, count, type, pick ? NULL : src, (int64_t)j->count - (pick ? 0 : lo), order, j->idx + j->nidx, j->nidx);
    j->count += n;
    return MGL_JOINED;
}

void mgl_joined_free(struct mgl_joined *j)
{
    if (!j) return;
    free(j->idx);
    free(j);
}

/* Many short draws from buffers: only their indices are gathered. */
static uint32_t *gather(struct mgl_ctx *ctx, GLenum mode, const GLsizei *count, GLsizei draws)
{
    if (__builtin_expect(ctx->vao->others != NULL, 0)) mgl_vao_choose(ctx);
    if (draws < 2 || mode < GL_TRIANGLES || mode > GL_POLYGON || mgl_polygon_detour(ctx) || ctx->primitive_restart || mgl_draw_counts(ctx) || mgl_client_arrays_needed(ctx)) return NULL;
    size_t vertices = 0, indices = 0;
    for (GLsizei k = 0; k < draws; ++k)
        if (count[k] > 0) vertices += (size_t)count[k], indices += mgl_joined_room(mode, count[k]);
    if (!vertices || vertices > FLUSH_VERTICES || vertices / (size_t)draws >= SMALL_DRAW) return NULL;
    return malloc(indices * sizeof(uint32_t));
}

static void draw_gathered(struct mgl_ctx *ctx, GLenum mode, uint32_t *idx, size_t n)
{
    struct mgl_buffer *ib;
    size_t offset;
    uint32_t *to = n ? mgl_stream_alloc(ctx, n * sizeof(uint32_t), &ib, &offset) : NULL;
    if (to) {
        memcpy(to, idx, n * sizeof(uint32_t));
        mgl_draw_indexed(ctx, mgl_joined_primitive(mode, mgl_vertex_order(ctx)), ib, offset, n);
    }
    free(idx);
}

void mgl_glMultiDrawArrays(GLenum mode, const GLint *first, const GLsizei *count, GLsizei draws)
{
    struct mgl_ctx *ctx = mgl_current;
    if (!ctx || draws <= 0) return;
    if (draws > 1 && mgl_join_arrays(ctx, mode, first, count, draws) == MGL_JOINED) return;
    uint32_t *idx = gather(ctx, mode, count, draws);
    if (idx) {
        size_t n = 0;
        int order = mgl_vertex_order(ctx);
        mgl_imm_sync();
        for (GLsizei k = 0; k < draws; ++k)
            if (count[k] > 0) n += mgl_emit_joined(mode, count[k], 0, NULL, first[k], order, idx + n, n);
        draw_gathered(ctx, mode, idx, n);
        return;
    }
    for (GLsizei k = 0; k < draws; ++k)
        if (count[k] > 0) mgl_glDrawArrays(mode, first[k], count[k]);
}

void mgl_multi_draw_elements(GLenum mode, const GLsizei *count, GLenum type, const void *const *indices, GLsizei draws)
{
    struct mgl_ctx *ctx = mgl_current;
    if (!ctx || draws <= 0) return;
    struct mgl_buffer *eb = ctx->vao->elements;
    int here = !eb || (eb->data && !eb->readbacks && !mgl_gpu_writing(ctx, eb));
    for (GLsizei k = 0; here && eb && k < draws; ++k) here = count[k] <= mgl_indices_left(eb, (uintptr_t)indices[k], type);
    uint32_t *idx = here ? gather(ctx, mode, count, draws) : NULL;
    if (idx) {
        size_t n = 0;
        int order = mgl_vertex_order(ctx);
        mgl_imm_sync();
        for (GLsizei k = 0; k < draws; ++k) {
            const uint8_t *src = eb ? eb->data + (uintptr_t)indices[k] : indices[k];
            if (count[k] > 0 && src) n += mgl_emit_joined(mode, count[k], type, src, 0, order, idx + n, n);
        }
        draw_gathered(ctx, mode, idx, n);
        return;
    }
    for (GLsizei k = 0; k < draws; ++k)
        if (count[k] > 0) mgl_glDrawElements(mode, count[k], type, indices[k]);
}
