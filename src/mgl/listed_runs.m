#define GL_DO_NOT_WARN_IF_MULTI_GL_VERSION_HEADERS_INCLUDED
#include "fixed.h"

#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

/* Long runs of glBegin...glEnd or of small draws from arrays in a display list, kept as buffers from the list's second use on. */

enum { WORTH_KEEPING = 128, SMALL_DRAW = 4096 };
enum { UNBUILT, BUILDING, READY };

struct segment {
    MTLPrimitiveType prim;
    size_t offset, count;
};

struct run {
    size_t start, end, nverts, nidx, draws;
    unsigned set;
    _Atomic int state;
    int order;
    GLsizei stride;
    struct mgl_buffer vertices, indices;
    struct mgl_vao vao;
    struct segment *segments;
    size_t nsegments;
    float last[MGL_ATTRIBS + 1][4];
};

struct mgl_runs {
    size_t count;
    struct run *all;
};

static int is_geometry(int op) { return op == MGL_OP_BEGIN || op == MGL_OP_END || op == MGL_OP_VERTEX || op == MGL_OP_ATTRIB; }

/* Fills in the run that starts at a word; returns 0 for one that has to be played word by word. */
static int measure(const float *words, size_t count, struct run *r)
{
    int open = -1, fits = 1;
    unsigned before = 0;
    size_t i = r->start, first = 0;
    for (; i + 1 < count && is_geometry((int)words[i]); i += 2 + (size_t)words[i + 1]) {
        const float *a = words + i + 2;
        switch ((int)words[i]) {
        case MGL_OP_BEGIN:
            if (open >= 0 || a[0] > GL_POLYGON) fits = 0;
            open = (int)a[0];
            first = r->nverts;
            break;
        case MGL_OP_END:
            if (open < 0) fits = 0;
            else r->nidx += mgl_index_capacity((GLenum)open, (GLsizei)(r->nverts - first));
            open = -1;
            break;
        case MGL_OP_VERTEX:
            if (open < 0) fits = 0;
            if (!r->nverts++) before = r->set;
            break;
        default: r->set |= 1u << (int)a[0]; break;
        }
    }
    r->end = i;
    unsigned special = 1u << MGL_ATTRIB_VERTEX | 1u << MGL_ATTRIB_WEIGHT | 1u << MGL_ATTRIB_POINT_SIZE;
    return fits && open < 0 && r->nverts >= WORTH_KEEPING && r->nidx && r->set == before && !(r->set & special);
}

static int alike(const struct mgl_kept_draw *d, const struct mgl_kept_draw *e)
{
    for (int k = 0; k < MGL_ATTRIBS; ++k) {
        const struct mgl_attrib *a = &d->vao.attribs[k], *b = &e->vao.attribs[k];
        if (a->enabled != b->enabled) return 0;
        if (a->enabled && (a->size != b->size || a->type != b->type || a->normalized != b->normalized || a->integer != b->integer || a->divisor || b->divisor)) return 0;
    }
    return 1;
}

static int measure_draws(const float *words, size_t count, struct run *r)
{
    const struct mgl_kept_draw *first = mgl_listed_draw(words + r->start + 2);
    size_t i = r->start;
    for (; i + 1 < count && (int)words[i] == MGL_OP_DRAW; i += 2 + (size_t)words[i + 1]) {
        const struct mgl_kept_draw *d = mgl_listed_draw(words + i + 2);
        if (d->mode < GL_TRIANGLES || d->mode > GL_POLYGON || d->instances != 1 || !d->vertices.data || d->nverts > SMALL_DRAW || d->count > SMALL_DRAW || !alike(first, d)) break;
        ++r->draws;
        r->nverts += (size_t)d->nverts;
        r->nidx += mgl_joined_room(d->mode, d->count);
    }
    r->end = r->draws ? i : i + 2 + (size_t)words[i + 1];
    return r->draws > 1;
}

struct mgl_runs *mgl_find_runs(const float *words, size_t count)
{
    struct mgl_runs *runs = calloc(1, sizeof(*runs));
    for (size_t i = 0; i + 1 < count;) {
        if (!is_geometry((int)words[i]) && (int)words[i] != MGL_OP_DRAW) {
            i += 2 + (size_t)words[i + 1];
            continue;
        }
        struct run r = {.start = i};
        int keep = (int)words[i] == MGL_OP_DRAW ? measure_draws(words, count, &r) : measure(words, count, &r);
        i = r.end;
        if (!keep) continue;
        struct run *all = realloc(runs->all, (runs->count + 1) * sizeof(r));
        if (!all) break;
        runs->all = all;
        memcpy(&all[runs->count++], &r, sizeof(r));
    }
    return runs;
}

static struct segment *segment_for(struct run *r, MTLPrimitiveType prim, size_t nidx)
{
    struct segment *s = r->nsegments ? &r->segments[r->nsegments - 1] : NULL;
    if (s && s->prim == prim) return s;
    r->segments = realloc(r->segments, (r->nsegments + 1) * sizeof(*s));
    s = &r->segments[r->nsegments++];
    *s = (struct segment){prim, nidx * sizeof(uint32_t), 0};
    return s;
}

static void fill_draws(const float *words, struct run *r, int order, uint8_t *to, uint32_t *idx)
{
    size_t nverts = 0, nidx = 0, stride = (size_t)r->stride;
    for (size_t i = r->start; i < r->end; i += 2 + (size_t)words[i + 1]) {
        const struct mgl_kept_draw *d = mgl_listed_draw(words + i + 2);
        for (int k = 0; k < MGL_ATTRIBS; ++k) {
            const struct mgl_attrib *a = &d->vao.attribs[k];
            if (!a->enabled) continue;
            const uint8_t *from = d->vertices.data + a->offset;
            uint8_t *out = to + nverts * stride + r->vao.attribs[k].offset;
            for (GLsizei n = 0; n < d->nverts; ++n) memcpy(out + (size_t)n * stride, from + (size_t)(n * a->stride), (size_t)a->stride);
        }
        struct segment *s = segment_for(r, mgl_joined_primitive(d->mode, order), nidx);
        size_t n = mgl_emit_joined(d->mode, d->count, GL_UNSIGNED_INT, d->indexed ? d->indices.data : NULL, (int64_t)nverts, order, idx + nidx, s->count);
        s->count += n;
        nidx += n;
        nverts += (size_t)d->nverts;
    }
}

static int build(struct mgl_ctx *ctx, const float *words, struct run *r, int order)
{
    uint8_t locs[MGL_ATTRIBS];
    size_t nlocs = 0;
    locs[nlocs++] = MGL_ATTRIB_VERTEX;
    for (int loc = 0; loc < MGL_ATTRIBS; ++loc)
        if (r->set & (1u << loc)) locs[nlocs++] = (uint8_t)loc;
    if (r->draws) {
        r->vao = mgl_listed_draw(words + r->start + 2)->vao;
        r->vao.elements = NULL;
        r->stride = 0;
        for (int k = 0; k < MGL_ATTRIBS; ++k)
            if (r->vao.attribs[k].enabled) {
                r->vao.attribs[k].offset = (uintptr_t)r->stride;
                r->stride += r->vao.attribs[k].stride;
            }
        for (int k = 0; k < MGL_ATTRIBS; ++k) {
            r->vao.attribs[k].buffer = &r->vertices;
            r->vao.attribs[k].stride = r->stride;
        }
    } else {
        r->stride = (GLsizei)(nlocs * 4 * sizeof(float));
    }
    size_t stride = nlocs * 4, nverts = 0, nidx = 0, first = 0;
    id<MTLBuffer> vertices = [ctx->device newBufferWithLength:r->nverts * (size_t)r->stride options:MTLResourceStorageModeShared];
    id<MTLBuffer> indices = [ctx->device newBufferWithLength:r->nidx * sizeof(uint32_t) options:MTLResourceStorageModeShared];
    if (!vertices || !indices) {
        [vertices release];
        [indices release];
        return 0;
    }
    float *to = vertices.contents;
    uint32_t *idx = indices.contents;
    GLenum mode = 0;
    if (r->draws) fill_draws(words, r, order, vertices.contents, idx);
    for (size_t i = r->draws ? r->end : r->start; i < r->end; i += 2 + (size_t)words[i + 1]) {
        const float *a = words + i + 2;
        switch ((int)words[i]) {
        case MGL_OP_BEGIN:
            mode = (GLenum)a[0];
            first = nverts;
            break;
        case MGL_OP_END: {
            size_t n = mgl_emit_indices(mode, (GLsizei)(nverts - first), 0, NULL, (int64_t)first, order, idx + nidx);
            if (!n) break;
            segment_for(r, mgl_index_primitive(mode, order), nidx)->count += n;
            nidx += n;
            break;
        }
        case MGL_OP_VERTEX:
            memcpy(to, a, 16);
            for (size_t k = 1; k < nlocs; ++k) memcpy(to + 4 * k, r->last[locs[k]], 16);
            to += stride;
            ++nverts;
            break;
        default: memcpy(r->last[(int)a[0]], a + 1, 16); break;
        }
    }
    r->vertices.mtl = vertices;
    r->vertices.data = vertices.contents;
    r->vertices.size = (GLsizeiptr)vertices.length;
    r->indices.mtl = indices;
    r->indices.data = indices.contents;
    r->indices.size = (GLsizeiptr)indices.length;
    for (size_t k = 0; k < nlocs && !r->draws; ++k) {
        struct mgl_attrib *a = &r->vao.attribs[locs[k]];
        a->enabled = 1;
        a->buffer = &r->vertices;
        a->size = 4;
        a->type = GL_FLOAT;
        a->stride = r->stride;
        a->offset = k * 16;
    }
    r->order = order;
    return 1;
}

static int reads_integers(struct mgl_ctx *ctx, unsigned set)
{
    struct mgl_program *p = mgl_draw_program(ctx);
    for (int k = 0; p && k < p->sl.nattributes; ++k) {
        __auto_type a = &p->sl.attributes[k];
        if ((a->kind == GL_INT || a->kind == GL_UNSIGNED_INT) && a->location >= 0 && a->location < MGL_ATTRIBS && (set & (1u << a->location))) return 1;
    }
    return 0;
}

/* Draws the run that starts at word i and returns the word after it, or 0 when the words have to be played. */
size_t mgl_play_run(struct mgl_ctx *ctx, const float *words, struct mgl_runs *runs, size_t *next, size_t i)
{
    while (*next < runs->count && runs->all[*next].start < i) ++*next;
    if (*next >= runs->count || runs->all[*next].start != i) return 0;
    struct run *r = &runs->all[*next];
    if (r->draws ? ctx->ffp->imm.active || ctx->primitive_restart || mgl_polygon_detour(ctx) || mgl_draw_counts(ctx) : ctx->ffp->imm.active || ctx->render_mode ||
        (ctx->detour & (MGL_DETOUR_MODE | MGL_DETOUR_TRANSFORM | MGL_DETOUR_SKIP | MGL_DETOUR_LINES)) || reads_integers(ctx, r->set))
        return 0;
    int order = mgl_vertex_order(ctx), was = UNBUILT;
    if (atomic_load_explicit(&r->state, memory_order_acquire) != READY) {
        if (!atomic_compare_exchange_strong(&r->state, &was, BUILDING) || !build(ctx, words, r, order)) return 0;
        atomic_store_explicit(&r->state, READY, memory_order_release);
    }
    if (r->order != order) return 0;
    mgl_imm_sync();
    struct mgl_vao *vao = ctx->vao;
    ctx->vao = &r->vao;
    ctx->dirty |= MGL_DIRTY_VERTEX | MGL_DIRTY_PIPELINE;
    for (size_t k = 0; k < r->nsegments; ++k) mgl_draw_indexed(ctx, r->segments[k].prim, &r->indices, r->segments[k].offset, r->segments[k].count);
    ctx->vao = vao;
    ctx->dirty |= MGL_DIRTY_VERTEX | MGL_DIRTY_PIPELINE;
    for (int loc = 0; loc <= MGL_ATTRIBS; ++loc)
        if (r->set & (1u << loc)) memcpy(ctx->current_attrib[loc], r->last[loc], 16);
    if (r->set) ctx->dirty |= MGL_DIRTY_CURRENT;
    return r->end;
}

void mgl_free_runs(struct mgl_runs *runs)
{
    if (!runs) return;
    for (size_t k = 0; k < runs->count; ++k) {
        [runs->all[k].vertices.mtl release];
        [runs->all[k].indices.mtl release];
        free(runs->all[k].segments);
    }
    free(runs->all);
    free(runs);
}
