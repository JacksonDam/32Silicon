#define GL_DO_NOT_WARN_IF_MULTI_GL_VERSION_HEADERS_INCLUDED
#include "fixed.h"

#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Selection and feedback: every primitive is transformed, clipped and culled here, and nothing is drawn. */

#define CTX                                                                                                            \
    struct mgl_ctx *ctx = mgl_current;                                                                                 \
    if (!ctx || !ctx->ffp) return

enum {
    LAYOUT = 1 | 1 << MGL_ATTRIB_NORMAL | 1 << MGL_ATTRIB_COLOR | 1 << MGL_ATTRIB_SECONDARY_COLOR | 1 << MGL_ATTRIB_TEXCOORD0 |
             1 << MGL_ATTRIB_EDGE_FLAG,
};

struct corner {
    struct mgl_shaded v;
    float edge;
    int added;
};

/* vertex processing */

static void transform(const float *m, const float *v, float *out)
{
    float r[4];
    for (int k = 0; k < 4; ++k) r[k] = m[k] * v[0] + m[4 + k] * v[1] + m[8 + k] * v[2] + m[12 + k] * v[3];
    memcpy(out, r, sizeof(r));
}

static float dot3(const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

static void normalize3(float *v)
{
    float n = sqrtf(dot3(v, v));
    if (n > 0)
        for (int k = 0; k < 3; ++k) v[k] /= n;
}

static void clamp4(float *v)
{
    for (int k = 0; k < 4; ++k) v[k] = v[k] > 0 ? v[k] < 1 ? v[k] : 1 : 0;
}

void mgl_shade_setup(struct mgl_ctx *ctx, struct mgl_shading *g)
{
    float n[16];
    mgl_legacy_value(ctx, MGL_B_MODELVIEW, 0, g->modelview);
    mgl_legacy_value(ctx, MGL_B_PROJECTION, 0, g->projection);
    mgl_legacy_value(ctx, MGL_B_MVP, 0, g->mvp);
    mgl_legacy_value(ctx, MGL_B_TEXTURE, 0, g->texture);
    mgl_legacy_value(ctx, MGL_B_NORMAL, 0, n);
    memcpy(g->normal, n, sizeof(g->normal));
    for (int u = 0; ctx->ffp->s.vertex_blend && u < MGL_VERTEX_UNITS - 1; ++u) {
        mgl_legacy_value(ctx, MGL_B_BLEND, u, g->blend[u]);
        mgl_legacy_value(ctx, MGL_B_BLEND_INVERSE_TRANSPOSE, u, g->blend_normal[u]);
    }
}

static void light(const struct mgl_fixed_state *s, const float *eye, const float *n, const float *color, int back, float *primary,
                  float *secondary)
{
    struct mgl_material m = s->material[back];
    if (s->color_material && s->cm_face != (back ? GL_FRONT : GL_BACK)) {
        if (s->cm_mode == GL_AMBIENT || s->cm_mode == GL_AMBIENT_AND_DIFFUSE) memcpy(m.ambient, color, 16);
        if (s->cm_mode == GL_DIFFUSE || s->cm_mode == GL_AMBIENT_AND_DIFFUSE) memcpy(m.diffuse, color, 16);
        if (s->cm_mode == GL_SPECULAR) memcpy(m.specular, color, 16);
        if (s->cm_mode == GL_EMISSION) memcpy(m.emission, color, 16);
    }
    float sum[3], shine[3] = {0, 0, 0};
    for (int k = 0; k < 3; ++k) sum[k] = m.emission[k] + m.ambient[k] * s->model_ambient[k];
    for (int i = 0; i < 8; ++i) {
        if (!(s->lights >> i & 1)) continue;
        const struct mgl_light *l = &s->light[i];
        float to[3], att = 1;
        for (int k = 0; k < 3; ++k) to[k] = l->position[3] != 0 ? l->position[k] / l->position[3] - eye[k] / eye[3] : l->position[k];
        float d = sqrtf(dot3(to, to));
        normalize3(to);
        if (l->position[3] != 0) att = 1 / (l->attenuation[0] + l->attenuation[1] * d + l->attenuation[2] * d * d);
        if (l->spot_cutoff != 180) {
            float dir[3] = {l->spot_direction[0], l->spot_direction[1], l->spot_direction[2]};
            normalize3(dir);
            float c = -dot3(to, dir);
            if (c < cosf(l->spot_cutoff * (float)M_PI / 180)) att = 0;
            else att *= powf(c > 0 ? c : 0, l->spot_exponent);
        }
        float view[3] = {0, 0, 1};
        if (s->local_viewer) {
            for (int k = 0; k < 3; ++k) view[k] = -eye[k] / eye[3];
            normalize3(view);
        }
        float half[3] = {to[0] + view[0], to[1] + view[1], to[2] + view[2]};
        normalize3(half);
        float nl = dot3(n, to), nh = dot3(n, half);
        float spec = nl > 0 ? nh > 0 ? powf(nh, m.shininess) : m.shininess == 0 : 0;
        for (int k = 0; k < 3; ++k) {
            sum[k] += att * (m.ambient[k] * l->ambient[k] + (nl > 0 ? nl : 0) * m.diffuse[k] * l->diffuse[k]);
            shine[k] += att * spec * m.specular[k] * l->specular[k];
        }
    }
    int separate = s->color_control == GL_SEPARATE_SPECULAR_COLOR;
    for (int k = 0; k < 3; ++k) {
        primary[k] = separate ? sum[k] : sum[k] + shine[k];
        secondary[k] = separate ? shine[k] : 0;
    }
    primary[3] = m.diffuse[3];
    secondary[3] = 1;
}

static void generate(const struct mgl_fixed_state *s, const float *raw, const float *eye, const float *n, float *tc)
{
    float u[3] = {eye[0], eye[1], eye[2]}, r[3], m;
    normalize3(u);
    for (int k = 0; k < 3; ++k) r[k] = u[k] - 2 * dot3(n, u) * n[k];
    m = 2 * sqrtf(r[0] * r[0] + r[1] * r[1] + (r[2] + 1) * (r[2] + 1));
    for (int c = 0; c < 4; ++c) {
        if (!(s->gen_enabled[0] >> c & 1)) continue;
        const struct mgl_texgen *g = &s->gen[0][c];
        switch (g->mode) {
        case GL_OBJECT_LINEAR: tc[c] = dot3(g->object, raw) + g->object[3] * raw[3]; break;
        case GL_EYE_LINEAR: tc[c] = dot3(g->eye, eye) + g->eye[3] * eye[3]; break;
        case GL_SPHERE_MAP: tc[c] = c < 2 ? r[c] / m + 0.5f : 0; break;
        case GL_REFLECTION_MAP: tc[c] = c < 3 ? r[c] : 0; break;
        case GL_NORMAL_MAP: tc[c] = c < 3 ? n[c] : 0; break;
        default: break;
        }
    }
}

static void blend_eye(const struct mgl_fixed_state *s, const struct mgl_shading *g, const float raw[][4], float *w, float *eye)
{
    float left = 1;
    for (int u = 0; u < s->vertex_units; ++u) {
        float part[4];
        w[u] = s->weight_unity && u == s->vertex_units - 1 ? left : raw[MGL_ATTRIB_WEIGHT][u];
        left -= w[u];
        transform(u ? g->blend[u - 1] : g->modelview, raw[MGL_ATTRIB_VERTEX], part);
        for (int k = 0; k < 4; ++k) eye[k] += w[u] * part[k];
    }
}

void mgl_shade(struct mgl_ctx *ctx, const struct mgl_shading *g, const float raw[][4], int colors, struct mgl_shaded *o)
{
    const struct mgl_fixed_state *s = &ctx->ffp->s;
    const float *v = raw[MGL_ATTRIB_VERTEX];
    memset(o, 0, sizeof(*o));
    float w[MGL_VERTEX_UNITS];
    if (s->vertex_blend) {
        blend_eye(s, g, raw, w, o->eye);
        transform(g->projection, o->eye, o->clip);
    } else {
        transform(g->mvp, v, o->clip);
        transform(g->modelview, v, o->eye);
    }
    for (int k = 0; k < 8; ++k)
        if (s->clip_enabled >> k & 1) o->distance[k] = dot3(s->clip[k], o->eye) + s->clip[k][3] * o->eye[3];
    if (!colors) return;
    float n[3];
    for (int k = 0; k < 3; ++k)
        n[k] = g->normal[k] * raw[MGL_ATTRIB_NORMAL][0] + g->normal[3 + k] * raw[MGL_ATTRIB_NORMAL][1] + g->normal[6 + k] * raw[MGL_ATTRIB_NORMAL][2];
    if (s->vertex_blend) {
        const float *in = raw[MGL_ATTRIB_NORMAL];
        for (int k = 0; k < 3; ++k) {
            n[k] *= w[0];
            for (int u = 1; u < s->vertex_units; ++u) {
                const float *m = g->blend_normal[u - 1];
                n[k] += w[u] * (m[k] * in[0] + m[4 + k] * in[1] + m[8 + k] * in[2]);
            }
        }
    }
    if (s->normalize) {
        normalize3(n);
    } else if (s->rescale_normal) {
        const float *m = g->normal;
        float length = sqrtf(m[2] * m[2] + m[5] * m[5] + m[8] * m[8]);
        for (int k = 0; k < 3 && length > 0; ++k) n[k] /= length;
    }
    if (s->lighting) {
        float back[3] = {-n[0], -n[1], -n[2]};
        light(s, o->eye, n, raw[MGL_ATTRIB_COLOR], 0, o->color[0], o->secondary[0]);
        if (s->two_side) light(s, o->eye, back, raw[MGL_ATTRIB_COLOR], 1, o->color[1], o->secondary[1]);
    } else {
        memcpy(o->color[0], raw[MGL_ATTRIB_COLOR], 16);
        memcpy(o->secondary[0], raw[MGL_ATTRIB_SECONDARY_COLOR], 16);
    }
    if (!s->lighting || !s->two_side) {
        memcpy(o->color[1], o->color[0], 16);
        memcpy(o->secondary[1], o->secondary[0], 16);
    }
    if (ctx->clamp_vertex_color)
        for (int k = 0; k < 2; ++k) {
            clamp4(o->color[k]);
            clamp4(o->secondary[k]);
        }
    float tc[4];
    memcpy(tc, raw[MGL_ATTRIB_TEXCOORD0], sizeof(tc));
    if (s->gen_enabled[0]) generate(s, v, o->eye, n, tc);
    transform(g->texture, tc, o->tex);
}

/* the same from a vertex program */

static void copy4(float *to, const float *from, int at, float w)
{
    const float none[4] = {0, 0, 0, w};
    memcpy(to, at < 0 ? none : from + 4 * at, 16);
}

static void from_program(struct mgl_ctx *ctx, const struct mgl_capture *c, const float *from, size_t n, struct mgl_shaded *out, size_t stride)
{
    int position = mgl_capture_find(c, "gl_Position", -1), front = mgl_capture_find(c, "mgl_FrontColor", -1);
    int back = mgl_capture_find(c, "mgl_BackColor", -1), second = mgl_capture_find(c, "mgl_FrontSecondaryColor", -1), tex = mgl_capture_find(c, "mgl_TexCoord", 0);
    int distance[8];
    for (int k = 0; k < 8; ++k) distance[k] = mgl_capture_find(c, "gl_ClipDistance", k);
    for (size_t i = 0; i < n; ++i, from += 4 * c->count) {
        struct mgl_shaded *o = (struct mgl_shaded *)((char *)out + i * stride);
        memset(o, 0, sizeof(*o));
        copy4(o->clip, from, position, 1);
        copy4(o->color[0], from, front, 1);
        copy4(o->color[1], from, back < 0 || !ctx->vertex_two_side ? front : back, 1);
        copy4(o->secondary[0], from, second, 1);
        copy4(o->tex, from, tex, 1);
        for (int k = 0; k < 8; ++k)
            if (distance[k] >= 0) o->distance[k] = from[4 * distance[k]];
        if (!ctx->clamp_vertex_color) continue;
        clamp4(o->color[0]);
        clamp4(o->color[1]);
        clamp4(o->secondary[0]);
    }
}

static int run_program(struct mgl_ctx *ctx, struct mgl_program *p, GLint first, GLsizei count, GLsizei instances, struct mgl_shaded *out, size_t stride)
{
    float *from = p ? mgl_capture_vertices(ctx, p, first, count, instances) : NULL;
    if (!from) return 0;
    from_program(ctx, p->capture, from, (size_t)count * (size_t)instances, out, stride);
    free(from);
    return 1;
}

int mgl_shade_program(struct mgl_ctx *ctx, const float raw[][4], struct mgl_shaded *out)
{
    struct mgl_program *p;
    if (!mgl_vertex_program(ctx, &p)) return 0;
    struct mgl_vao none, *vao = ctx->vao;
    float keep[4], distance = out->eye[2];
    memset(&none, 0, sizeof(none));
    memcpy(keep, ctx->current_attrib[MGL_ATTRIB_VERTEX], sizeof(keep));
    memcpy(ctx->current_attrib[MGL_ATTRIB_VERTEX], raw[MGL_ATTRIB_VERTEX], sizeof(keep));
    ctx->vao = &none;
    int ok = run_program(ctx, p, 0, 1, 1, out, sizeof(*out));
    ctx->vao = vao;
    memcpy(ctx->current_attrib[MGL_ATTRIB_VERTEX], keep, sizeof(keep));
    out->eye[2] = distance;
    return ok;
}

/* what goes back to the program */

static void put(struct mgl_feedback *b, float v)
{
    if (b->used < b->size) b->values[b->used] = v;
    if (b->used <= b->size) ++b->used;
}

static void window(struct mgl_ctx *ctx, const float *clip, float *w)
{
    float inv = clip[3] != 0 ? 1 / clip[3] : 0;
    w[0] = ctx->viewport[0] + (clip[0] * inv + 1) * ctx->viewport[2] / 2;
    w[1] = ctx->viewport[1] + (clip[1] * inv + 1) * ctx->viewport[3] / 2;
    double z = (clip[2] * inv + 1) / 2;
    if (ctx->depth_clamp) z = z < 0 ? 0 : z > 1 ? 1 : z;
    w[2] = (float)(ctx->depth_range[0] + z * (ctx->depth_range[1] - ctx->depth_range[0]));
}

static void put_vertex(struct mgl_feedback *b, const float *w, float clip_w, const float *color, const float *tex)
{
    for (int k = 0; k < (b->type == GL_2D ? 2 : 3); ++k) put(b, w[k]);
    if (b->type == GL_4D_COLOR_TEXTURE) put(b, clip_w);
    if (b->type == GL_2D || b->type == GL_3D) return;
    for (int k = 0; k < 4; ++k) put(b, color[k]);
    if (b->type == GL_3D_COLOR) return;
    for (int k = 0; k < 4; ++k) put(b, tex[k]);
}

static void put_corner(struct mgl_ctx *ctx, const struct corner *c, int back)
{
    float w[3];
    window(ctx, c->v.clip, w);
    put_vertex(&ctx->ffp->feedback, w, c->v.clip[3], c->v.color[back], c->v.tex);
}

static void hit(struct mgl_ctx *ctx, float z)
{
    struct mgl_select *s = &ctx->ffp->select;
    if (!s->hit) {
        s->hit = 1;
        s->near = s->far = z;
        return;
    }
    if (z < s->near) s->near = z;
    if (z > s->far) s->far = z;
}

static void hit_corner(struct mgl_ctx *ctx, const struct corner *c)
{
    float w[3];
    window(ctx, c->v.clip, w);
    hit(ctx, w[2]);
}

static void store(struct mgl_select *s, GLuint v)
{
    if (s->used < s->size) s->values[s->used++] = v;
    else s->overflow = 1;
}

static void record_hit(struct mgl_select *s)
{
    if (!s->hit) return;
    s->hit = 0;
    store(s, (GLuint)s->depth);
    store(s, (GLuint)(s->near * 4294967295.0));
    store(s, (GLuint)(s->far * 4294967295.0));
    for (int k = 0; k < s->depth; ++k) store(s, s->names[k]);
    ++s->hits;
}

/* clipping */

enum { TOP, NEAR, FAR, BOTTOM, RIGHT, LEFT, SIDES, PLANES = SIDES + 8 };

static float side(const struct mgl_shaded *v, int plane)
{
    const float *c = v->clip;
    switch (plane) {
    case LEFT: return c[3] + c[0];
    case RIGHT: return c[3] - c[0];
    case BOTTOM: return c[3] + c[1];
    case TOP: return c[3] - c[1];
    case NEAR: return c[3] + c[2];
    case FAR: return c[3] - c[2];
    default: return v->distance[plane - SIDES];
    }
}

static int skipped(struct mgl_ctx *ctx, int plane) { return ctx->depth_clamp && (plane == NEAR || plane == FAR); }

static void cut(struct mgl_shaded *out, const struct mgl_shaded *a, const struct mgl_shaded *b, int plane, float t)
{
    static const signed char axis[SIDES] = {[LEFT] = 0, [RIGHT] = 0, [BOTTOM] = 1, [TOP] = 1, [NEAR] = 2, [FAR] = 2};
    const float *p = (const float *)a, *q = (const float *)b;
    float *r = (float *)out;
    for (size_t k = 0; k < sizeof(*out) / sizeof(float); ++k) r[k] = p[k] + (q[k] - p[k]) * t;
    if (plane < SIDES) out->clip[axis[plane]] = plane == LEFT || plane == BOTTOM || plane == NEAR ? -out->clip[3] : out->clip[3];
}

static int clip_line(struct mgl_ctx *ctx, struct corner *a, struct corner *b)
{
    for (int p = 0; p < PLANES; ++p) {
        if (skipped(ctx, p)) continue;
        float da = side(&a->v, p), db = side(&b->v, p);
        if (da < 0 && db < 0) return 0;
        if (da >= 0 && db >= 0) continue;
        struct mgl_shaded v;
        cut(&v, &a->v, &b->v, p, da / (da - db));
        if (da < 0) a->v = v;
        else b->v = v;
    }
    return 1;
}

static struct corner *room(struct mgl_ctx *ctx, int which, int n)
{
    struct mgl_ffp *f = ctx->ffp;
    if (n > f->clip_room[which]) {
        f->clip_room[which] = n + 16;
        f->clip_space[which] = realloc(f->clip_space[which], sizeof(struct corner) * (size_t)f->clip_room[which]);
    }
    return f->clip_space[which];
}

static struct corner *clip_polygon(struct mgl_ctx *ctx, const struct corner *corners, int *size)
{
    int n = *size, now = 0;
    struct corner *in = memcpy(room(ctx, 0, n), corners, sizeof(*in) * (size_t)n);
    for (int p = 0; p < PLANES && n; ++p) {
        if (skipped(ctx, p)) continue;
        int count = 0, outside = 0;
        for (int k = 0; k < n; ++k) outside |= side(&in[k].v, p) < 0;
        if (!outside) continue;
        struct corner *out = room(ctx, !now, 2 * n);
        for (int k = 0; k < n; ++k) {
            const struct corner *a = &in[k], *b = &in[(k + 1) % n];
            float da = side(&a->v, p), db = side(&b->v, p);
            if (da >= 0) out[count++] = *a;
            if ((da >= 0) == (db >= 0)) continue;
            struct corner *c = &out[count++];
            cut(&c->v, &a->v, &b->v, p, da / (da - db));
            c->edge = da >= 0 ? 0 : a->edge;
            c->added = 1;
        }
        now = !now;
        in = out;
        n = count;
    }
    *size = n;
    return in;
}

/* primitives */

static void point(struct mgl_ctx *ctx, const struct corner *c, int back)
{
    for (int p = 0; p < PLANES; ++p)
        if (!skipped(ctx, p) && side(&c->v, p) < 0) return;
    if (ctx->render_mode == GL_SELECT) {
        hit_corner(ctx, c);
        return;
    }
    put(&ctx->ffp->feedback, GL_POINT_TOKEN);
    put_corner(ctx, c, back);
}

static void line(struct mgl_ctx *ctx, const struct corner *from, const struct corner *to, int *reset, int back)
{
    struct corner a = *from, b = *to;
    if (!clip_line(ctx, &a, &b)) return;
    if (ctx->render_mode == GL_SELECT) {
        hit_corner(ctx, &a);
        hit_corner(ctx, &b);
        return;
    }
    put(&ctx->ffp->feedback, *reset ? GL_LINE_RESET_TOKEN : GL_LINE_TOKEN);
    *reset = 0;
    put_corner(ctx, &a, back);
    put_corner(ctx, &b, back);
}

static void polygon(struct mgl_ctx *ctx, const struct corner *whole, int n)
{
    const struct corner *corners = clip_polygon(ctx, whole, &n);
    double area = 0;
    for (int k = 0; k < n; ++k) {
        float a[3], b[3];
        window(ctx, corners[k].v.clip, a);
        window(ctx, corners[(k + 1) % n].v.clip, b);
        area += (double)a[0] * b[1] - (double)b[0] * a[1];
    }
    int back = !(ctx->front_face == GL_CCW ? area > 0 : area < 0);
    int culled = ctx->cull && (ctx->cull_face == GL_FRONT_AND_BACK || back == (ctx->cull_face == GL_BACK));
    if (!n || culled) return;
    GLenum mode = back ? ctx->polygon_mode_back : ctx->polygon_mode;
    int reset = 1;
    if (mode == GL_POINT) {
        for (int k = 0; k < n; ++k)
            if (!corners[k].added && corners[k].edge != 0) point(ctx, &corners[k], back);
    } else if (mode == GL_LINE) {
        for (int k = 0; k < n; ++k)
            if (corners[k].edge != 0) line(ctx, &corners[k], &corners[(k + 1) % n], &reset, back);
    } else if (ctx->render_mode == GL_SELECT) {
        for (int k = 0; k < n; ++k) hit_corner(ctx, &corners[k]);
    } else {
        put(&ctx->ffp->feedback, GL_POLYGON_TOKEN);
        put(&ctx->ffp->feedback, (float)n);
        for (int k = 0; k < n; ++k) put_corner(ctx, &corners[k], back);
    }
}

static void face(struct mgl_ctx *ctx, const struct corner *v, int n, const int *order, int edges)
{
    struct corner c[4];
    for (int k = 0; k < n; ++k) {
        c[k] = v[order[k]];
        if (!edges) c[k].edge = 1;
    }
    polygon(ctx, c, n);
}

static void assemble(struct mgl_ctx *ctx, GLenum mode, struct corner *v, int n)
{
    int reset = 1;
    switch (mode) {
    case GL_POINTS:
        for (int i = 0; i < n; ++i) point(ctx, &v[i], 0);
        break;
    case GL_LINES:
        for (int i = 0; i + 1 < n; i += 2) {
            reset = 1;
            line(ctx, &v[i], &v[i + 1], &reset, 0);
        }
        break;
    case GL_LINE_STRIP: case GL_LINE_LOOP:
        for (int i = 0; i + 1 < n; ++i) line(ctx, &v[i], &v[i + 1], &reset, 0);
        if (mode == GL_LINE_LOOP && n > 0) line(ctx, &v[n - 1], &v[0], &reset, 0);
        break;
    case GL_TRIANGLES:
        for (int i = 0; i + 2 < n; i += 3) face(ctx, v, 3, (int[]){i + 2, i, i + 1}, 1);
        break;
    case GL_TRIANGLE_STRIP:
        for (int i = 0; i + 2 < n; ++i) face(ctx, v, 3, (int[]){i + 2, i + (i & 1), i + !(i & 1)}, 0);
        break;
    case GL_TRIANGLE_FAN:
        for (int i = 0; i + 2 < n; ++i) face(ctx, v, 3, (int[]){i + 2, 0, i + 1}, 0);
        break;
    case GL_QUADS:
        for (int i = 0; i + 3 < n; i += 4) face(ctx, v, 4, (int[]){i + 3, i, i + 1, i + 2}, 1);
        break;
    case GL_QUAD_STRIP:
        for (int i = 0; i + 3 < n; i += 2) face(ctx, v, 4, (int[]){i + 3, i + 2, i, i + 1}, 0);
        break;
    case GL_POLYGON:
        if (n > 2) polygon(ctx, v, n);
        break;
    default:
        break;
    }
}

/* drawing calls */

static int colors_needed(struct mgl_ctx *ctx)
{
    return ctx->render_mode == GL_FEEDBACK && ctx->ffp->feedback.type != GL_2D && ctx->ffp->feedback.type != GL_3D;
}

void mgl_feedback_immediate(struct mgl_ctx *ctx)
{
    struct mgl_imm *im = &ctx->ffp->imm;
    int n = (int)(im->nverts - im->begin_vertex);
    const float *from = im->verts + im->begin_vertex * (size_t)im->stride;
    im->nverts = im->begin_vertex;
    if (n <= 0) return;
    struct corner *v = calloc((size_t)n, sizeof(*v));
    struct mgl_shading g;
    float raw[MGL_ATTRIBS + 1][4];
    int colors = colors_needed(ctx), ok = 1;
    struct mgl_program *p;
    int programmed = mgl_vertex_program(ctx, &p);
    if (programmed) {
        struct mgl_vao *vao = ctx->vao, *mine = mgl_imm_vao(ctx, from, (size_t)n);
        if (mine) ctx->vao = mine;
        ok = mine && run_program(ctx, p, 0, n, 1, &v[0].v, sizeof(*v));
        ctx->vao = vao;
        ctx->dirty |= MGL_DIRTY_VERTEX | MGL_DIRTY_PIPELINE;
    }
    mgl_shade_setup(ctx, &g);
    for (int k = 0; k < n; ++k, from += im->stride) {
        for (int j = 0; j < im->nlocs; ++j) memcpy(raw[im->locs[j]], from + 4 * j, 16);
        if (!programmed) mgl_shade(ctx, &g, raw, colors, &v[k].v);
        v[k].edge = raw[MGL_ATTRIB_EDGE_FLAG][0];
    }
    if (ok) assemble(ctx, im->mode, v, n);
    free(v);
}

void mgl_arrays_readable(struct mgl_ctx *ctx)
{
    for (int k = 0; k < MGL_ATTRIBS; ++k) {
        struct mgl_buffer *b = ctx->vao->attribs[k].enabled ? ctx->vao->attribs[k].buffer : NULL;
        if (b) mgl_buffer_readable(ctx, b);
    }
}

uint32_t mgl_index_at(const void *from, GLenum type, GLsizei k)
{
    const uint8_t *src = from;
    uint32_t wide;
    uint16_t narrow;
    if (type == GL_UNSIGNED_INT) {
        memcpy(&wide, src + 4 * (size_t)k, 4);
        return wide;
    }
    if (type == GL_UNSIGNED_SHORT) {
        memcpy(&narrow, src + 2 * (size_t)k, 2);
        return narrow;
    }
    return src[k];
}

/* Turns the indices in at into places among the vertices it returns, of which there are *each for an instance. */
static struct corner *program_vertices(struct mgl_ctx *ctx, struct mgl_program *p, GLint first, uint32_t *at, GLsizei n, GLsizei instances, GLsizei *each)
{
    uint32_t least = UINT32_MAX, most = 0;
    for (GLsizei k = 0; k < n; ++k) {
        if (at[k] == UINT32_MAX) continue;
        least = MIN(least, at[k]);
        most = MAX(most, at[k]);
    }
    if (most < least) return NULL;
    GLint lo = (GLint)least + first;
    GLsizei count = (GLsizei)(most - least) + 1;
    uint32_t *picks = mgl_scattered(ctx, least, most, n) ? malloc(sizeof(uint32_t) * (size_t)n) : NULL;
    int shadow;
    if (picks) {
        count = mgl_pick_vertices(at, n, picks);
        shadow = mgl_picked_arrays(ctx, first, picks, count);
        free(picks);
    } else {
        for (GLsizei k = 0; k < n; ++k)
            if (at[k] != UINT32_MAX) at[k] -= least;
        shadow = mgl_client_arrays(ctx, lo, lo + count - 1);
    }
    *each = count;
    struct corner *v = calloc((size_t)count * (size_t)instances, sizeof(*v));
    if (!run_program(ctx, p, shadow ? 0 : lo, count, instances, &v[0].v, sizeof(*v))) {
        free(v);
        v = NULL;
    }
    if (shadow) mgl_client_arrays_done(ctx);
    return v;
}

/* the arrays that mgl_shade reads for what goes back */
static unsigned shaded_arrays(struct mgl_ctx *ctx, int colors)
{
    const struct mgl_fixed_state *s = &ctx->ffp->s;
    unsigned arrays = 1u << MGL_ATTRIB_VERTEX | (unsigned)(s->vertex_blend != 0) << MGL_ATTRIB_WEIGHT;
    if (!colors) return arrays;
    int coords = ctx->ffp->feedback.type != GL_3D_COLOR, normals = s->lighting;
    for (int c = 0; coords && c < 4; ++c)
        if (s->gen_enabled[0] >> c & 1) normals |= s->gen[0][c].mode != GL_OBJECT_LINEAR && s->gen[0][c].mode != GL_EYE_LINEAR;
    if (!s->lighting || s->color_material) arrays |= 1u << MGL_ATTRIB_COLOR;
    if (normals) arrays |= 1u << MGL_ATTRIB_NORMAL;
    if (coords && s->gen_enabled[0] != 15) arrays |= 1u << MGL_ATTRIB_TEXCOORD0;
    return arrays;
}

void mgl_feedback_draw(struct mgl_ctx *ctx, GLenum mode, GLint first, GLsizei count, GLenum type, const void *indices, GLsizei instances)
{
    struct mgl_program *p;
    struct corner *made = NULL;
    uint32_t *at = NULL;
    GLsizei each = 0;
    if (mgl_vertex_program(ctx, &p)) {
        at = malloc(sizeof(uint32_t) * (size_t)count);
        for (GLsizei k = 0; k < count; ++k) {
            at[k] = indices ? mgl_index_at(indices, type, k) : (uint32_t)k;
            if (indices && ctx->primitive_restart && at[k] == ctx->primitive_restart_index) at[k] = UINT32_MAX;
        }
        made = program_vertices(ctx, p, first, at, count, instances, &each);
        if (!made) {
            free(at);
            return;
        }
    } else if (!ctx->vao->attribs[MGL_ATTRIB_VERTEX].enabled) {
        return;
    }
    mgl_arrays_readable(ctx);
    struct corner *v = calloc((size_t)count, sizeof(*v));
    struct mgl_shading g;
    float raw[MGL_ATTRIBS + 1][4];
    int colors = colors_needed(ctx);
    unsigned arrays = made ? 0 : shaded_arrays(ctx, colors);
    if (ctx->polygon_mode != GL_FILL || ctx->polygon_mode_back != GL_FILL) arrays |= mgl_edge_array(mode);
    memcpy(raw, ctx->current_attrib, sizeof(raw));
    mgl_shade_setup(ctx, &g);
    for (GLsizei i = 0; i < instances; ++i) {
        int n = 0;
        for (GLsizei k = 0; k < count; ++k) {
            uint32_t index = indices ? mgl_index_at(indices, type, k) : (uint32_t)k;
            if (indices && ctx->primitive_restart && index == ctx->primitive_restart_index) {
                assemble(ctx, mode, v, n);
                n = 0;
                continue;
            }
            mgl_fetch_vertex(ctx, arrays, (GLint)index + first, raw);
            if (made) v[n].v = made[(size_t)i * (size_t)each + at[k]].v;
            else mgl_shade(ctx, &g, raw, colors, &v[n].v);
            v[n].added = 0;
            v[n++].edge = raw[MGL_ATTRIB_EDGE_FLAG][0];
        }
        assemble(ctx, mode, v, n);
    }
    free(v);
    free(at);
    free(made);
}

void mgl_feedback_raster(struct mgl_ctx *ctx)
{
    if (ctx->render_mode == GL_SELECT && ctx->ffp->s.raster_valid) hit(ctx, ctx->ffp->s.raster[2]);
}

void mgl_feedback_pixels(struct mgl_ctx *ctx, GLenum token)
{
    const struct mgl_fixed_state *s = &ctx->ffp->s;
    if (ctx->render_mode != GL_FEEDBACK || !s->raster_valid) return;
    put(&ctx->ffp->feedback, (float)token);
    put_vertex(&ctx->ffp->feedback, s->raster, s->raster[3], s->raster_color, s->raster_tex);
}

/* entry points */

static int outside_begin(struct mgl_ctx *ctx)
{
    if (!ctx->ffp->imm.active) return 1;
    mgl_error(ctx, GL_INVALID_OPERATION);
    return 0;
}

GLint mgl_glRenderMode(GLenum mode)
{
    struct mgl_ctx *ctx = mgl_current;
    if (!ctx || !ctx->ffp || !outside_begin(ctx)) return 0;
    struct mgl_select *s = &ctx->ffp->select;
    struct mgl_feedback *b = &ctx->ffp->feedback;
    if (mode != GL_RENDER && mode != GL_SELECT && mode != GL_FEEDBACK) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return 0;
    }
    if ((mode == GL_SELECT && !s->set) || (mode == GL_FEEDBACK && !b->set)) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return 0;
    }
    GLint result = 0;
    if (ctx->render_mode == GL_SELECT) {
        record_hit(s);
        result = s->overflow ? -1 : s->hits;
    } else if (ctx->render_mode == GL_FEEDBACK) {
        result = b->used > b->size ? -1 : b->used;
    }
    s->used = s->hits = s->hit = s->overflow = b->used = 0;
    if (mode == GL_SELECT) s->depth = 0;
    ctx->render_mode = mode == GL_RENDER ? 0 : mode;
    ctx->detour = (ctx->detour & ~(unsigned)MGL_DETOUR_MODE) | (ctx->render_mode ? MGL_DETOUR_MODE : 0);
    ctx->begin_layout = mode == GL_RENDER ? 1 : LAYOUT;
    if (mode == GL_RENDER) mgl_variants_changed(ctx);
    return result;
}

void mgl_glSelectBuffer(GLsizei size, GLuint *buffer)
{
    CTX;
    struct mgl_select *s = &ctx->ffp->select;
    if (!outside_begin(ctx)) return;
    if (size < 0 || ctx->render_mode == GL_SELECT) {
        mgl_error(ctx, size < 0 ? GL_INVALID_VALUE : GL_INVALID_OPERATION);
        return;
    }
    s->values = buffer;
    s->size = size;
    s->set = 1;
}

void mgl_glFeedbackBuffer(GLsizei size, GLenum type, GLfloat *buffer)
{
    CTX;
    struct mgl_feedback *b = &ctx->ffp->feedback;
    if (!outside_begin(ctx)) return;
    if (size < 0 || ctx->render_mode == GL_FEEDBACK) {
        mgl_error(ctx, size < 0 ? GL_INVALID_VALUE : GL_INVALID_OPERATION);
        return;
    }
    if (type < GL_2D || type > GL_4D_COLOR_TEXTURE) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    b->values = buffer;
    b->size = size;
    b->type = type;
    b->set = 1;
}

void mgl_select_name(struct mgl_ctx *ctx, int op, GLuint name)
{
    if (mgl_list_compiling(ctx)) {
        const float a[2] = {(float)(name >> 16), (float)(name & 0xffff)};
        if (mgl_list_record(ctx, op, a, 2)) return;
    }
    if (!outside_begin(ctx) || ctx->render_mode != GL_SELECT) return;
    struct mgl_select *s = &ctx->ffp->select;
    if ((op == MGL_OP_LOAD_NAME || op == MGL_OP_POP_NAME) && !s->depth) {
        mgl_error(ctx, op == MGL_OP_LOAD_NAME ? GL_INVALID_OPERATION : GL_STACK_UNDERFLOW);
        return;
    }
    if (op == MGL_OP_PUSH_NAME && s->depth == MGL_DEPTH_NAMES) {
        mgl_error(ctx, GL_STACK_OVERFLOW);
        return;
    }
    record_hit(s);
    if (op == MGL_OP_INIT_NAMES) s->depth = 0;
    else if (op == MGL_OP_LOAD_NAME) s->names[s->depth - 1] = name;
    else if (op == MGL_OP_PUSH_NAME) s->names[s->depth++] = name;
    else --s->depth;
}

void mgl_glInitNames(void) { CTX; mgl_select_name(ctx, MGL_OP_INIT_NAMES, 0); }
void mgl_glLoadName(GLuint name) { CTX; mgl_select_name(ctx, MGL_OP_LOAD_NAME, name); }
void mgl_glPushName(GLuint name) { CTX; mgl_select_name(ctx, MGL_OP_PUSH_NAME, name); }
void mgl_glPopName(void) { CTX; mgl_select_name(ctx, MGL_OP_POP_NAME, 0); }

void mgl_glPassThrough(GLfloat token)
{
    CTX;
    if (mgl_list_record(ctx, MGL_OP_PASS_THROUGH, &token, 1)) return;
    if (!outside_begin(ctx) || ctx->render_mode != GL_FEEDBACK) return;
    put(&ctx->ffp->feedback, GL_PASS_THROUGH_TOKEN);
    put(&ctx->ffp->feedback, token);
}
