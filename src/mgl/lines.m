#define GL_DO_NOT_WARN_IF_MULTI_GL_VERSION_HEADERS_INCLUDED
#include "fixed.h"

#include <OpenGL/gl.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Lines that Metal cannot draw: wide, dashed or smooth ones, and the outlines and corners of polygons. The vertices go to the program's
   own vertex function by way of a buffer; it runs for both ends of a line and makes a rectangle around them. */

struct mgl_lines {
    id<MTLFunction> function;
    int nlocs;
    uint8_t locs[MGL_ATTRIBS];
};

struct segment {
    uint32_t a, b, color, kind;
    float phase;
    uint32_t polygon[3];
};

enum { SEGMENT_POINT = 1, SEGMENT_POLYGON = 2, NO_VERTEX = -1 };

struct line_state {
    float half_view[2], half_width, beyond;
    uint32_t perpendicular, cull, ccw, clamp, instance;
    float early;
    uint32_t unused[2];
};

struct dashes {
    uint32_t pattern;
    float factor;
    uint32_t smooth;
    float half_width;
};

struct mesh {
    float *data;
    float (*at)[2];
    uint8_t *edge, *placed;
    int n, count, stride;
    struct segment *segments;
    int nsegments, cap;
    int perpendicular;
};

static NSString *replaced(NSString *s, NSString *pattern, NSString *with)
{
    NSRegularExpression *e = [NSRegularExpression regularExpressionWithPattern:pattern options:NSRegularExpressionAnchorsMatchLines error:NULL];
    return [e stringByReplacingMatchesInString:s options:0 range:NSMakeRange(0, s.length) withTemplate:with];
}

static NSArray<NSString *> *split_parameters(NSString *s)
{
    NSMutableArray *parts = [NSMutableArray array];
    int depth = 0;
    NSUInteger from = 0;
    for (NSUInteger k = 0; k <= s.length; ++k) {
        unichar c = k < s.length ? [s characterAtIndex:k] : ',';
        if (c == '<' || c == '(' || c == '[') ++depth;
        else if (c == '>' || c == ')' || c == ']') --depth;
        else if (c == ',' && (k == s.length || !depth)) {
            NSString *part = [[s substringWithRange:NSMakeRange(from, k - from)] stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet];
            if (part.length) [parts addObject:part];
            from = k + 1;
        }
    }
    return parts;
}

static NSString *structure(NSString *s, const char *name)
{
    NSString *head = [NSString stringWithFormat:@"struct %s\n{\n", name];
    NSRange at = [s rangeOfString:head];
    if (at.location == NSNotFound) return @"";
    NSUInteger from = NSMaxRange(at);
    NSRange end = [s rangeOfString:@"\n};" options:0 range:NSMakeRange(from, s.length - from)];
    return end.location == NSNotFound ? @"" : [s substringWithRange:NSMakeRange(from, end.location - from)];
}

static NSString *fetching(struct mgl_lines *l, NSString *source)
{
    NSMutableString *f = [NSMutableString string];
    NSRegularExpression *field = [NSRegularExpression regularExpressionWithPattern:@"(float|int|uint)([234]?) (\\w+) \\[\\[attribute\\((\\d+)\\)\\]\\];"
                                                                           options:0 error:NULL];
    NSString *members = structure(source, "main0_in");
    for (NSTextCheckingResult *r in [field matchesInString:members options:0 range:NSMakeRange(0, members.length)]) {
        NSString *type = [members substringWithRange:[r rangeAtIndex:1]], *size = [members substringWithRange:[r rangeAtIndex:2]];
        const char *parts = size.length ? (size.intValue == 2 ? ".xy" : size.intValue == 3 ? ".xyz" : "") : ".x";
        int loc = [members substringWithRange:[r rangeAtIndex:4]].intValue;
        if (loc >= MGL_ATTRIBS || l->nlocs == MGL_ATTRIBS) return nil;
        l->locs[l->nlocs++] = (uint8_t)loc;
        [f appendFormat:@" v.%@ = as_type<%@4>(float4(d[%d]))%s;", [members substringWithRange:[r rangeAtIndex:3]], type, l->nlocs, parts];
    }
    return [NSString stringWithFormat:@"static inline main0_in mgl_fetch(const device packed_float4 *d)\n{\n    main0_in v;\n   %@\n    return v;\n}\n\n", f];
}

/* Statements that move the values of o towards those of p by t. */
static NSString *mixing(NSString *members, NSString *position)
{
    NSMutableString *m = [NSMutableString string];
    NSRegularExpression *field = [NSRegularExpression regularExpressionWithPattern:@"float[234]? (\\w+) \\[\\[[^\\]]*\\]\\](?: \\[(\\d+)\\])?;" options:0 error:NULL];
    for (NSTextCheckingResult *r in [field matchesInString:members options:0 range:NSMakeRange(0, members.length)]) {
        NSString *name = [members substringWithRange:[r rangeAtIndex:1]];
        if ([name isEqualToString:position]) continue;
        NSRange count = [r rangeAtIndex:2];
        if (count.location == NSNotFound) [m appendFormat:@"        o.%@ = mix(o.%@, p.%@, t);\n", name, name, name];
        else [m appendFormat:@"        for (int k = 0; k < %@; ++k) o.%@[k] = mix(o.%@[k], p.%@[k], t);\n", [members substringWithRange:count], name, name, name];
    }
    return m;
}

static NSString *coloring(NSString *members)
{
    static const char *const names[] = {"mgl_FrontColor", "mgl_FrontSecondaryColor", "mgl_BackColor", "mgl_BackSecondaryColor"};
    NSMutableString *m = [NSMutableString string];
    for (int k = 0; k < 4; ++k)
        if ([members containsString:[NSString stringWithFormat:@" %s [[", names[k]]]) [m appendFormat:@" o.%s = c.%s;", names[k], names[k]];
    return m;
}

static NSString *line_source(struct mgl_lines *l, const char *msl)
{
    NSString *s = @(msl), *outputs = structure(s, "main0_out");
    NSRange start = [s rangeOfString:@"vertex main0_out main0("];
    if (start.location == NSNotFound) return nil;
    NSRange line = [s lineRangeForRange:start];
    NSString *signature = [[s substringWithRange:line] stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
    NSUInteger open = [signature rangeOfString:@"("].location + 1;
    NSArray<NSString *> *parameters = split_parameters([signature substringWithRange:NSMakeRange(open, signature.length - 1 - open)]);
    NSMutableArray<NSString *> *inner = [NSMutableArray array], *outer = [NSMutableArray array], *arguments = [NSMutableArray array];
    for (NSString *p in parameters) {
        NSRange mark = [p rangeOfString:@" [["];
        if (mark.location == NSNotFound) return nil;
        NSString *plain = [p substringToIndex:mark.location], *kind = [p substringFromIndex:mark.location];
        NSString *name = [plain substringFromIndex:[plain rangeOfString:@" " options:NSBackwardsSearch].location + 1];
        while ([name hasPrefix:@"&"] || [name hasPrefix:@"*"]) name = [name substringFromIndex:1];
        [inner addObject:plain];
        if ([kind containsString:@"stage_in"]) [arguments addObject:@"mgl_fetch(d)"];
        else if ([kind containsString:@"vertex_id"]) [arguments addObject:@"as_type<uint>(d[0][0])"];
        else if ([kind containsString:@"instance_id"]) [arguments addObject:@"mgl_state.instance"];
        else if ([kind containsString:@"base_"]) [arguments addObject:@"0u"];
        else {
            [arguments addObject:name];
            [outer addObject:p];
        }
    }
    NSRange place = [outputs rangeOfString:@"float4 \\w+ \\[\\[position" options:NSRegularExpressionSearch];
    if (place.location == NSNotFound) return nil;
    NSString *position = [[[outputs substringWithRange:place] componentsSeparatedByString:@" "] objectAtIndex:1];
    NSString *fetch = [s containsString:@"struct main0_in\n{"] ? fetching(l, s) : @"";
    if (!fetch) return nil;
    NSString *before = [s substringToIndex:line.location], *body = [s substringFromIndex:NSMaxRange(line)];
    before = replaced(before, @" \\[\\[attribute\\(\\d+\\)\\]\\];", @";");
    before = [before stringByReplacingOccurrencesOfString:@"struct main0_out\n{\n"
                                               withString:@"struct main0_out\n{\n    float mgl_along [[user(mgl_along)]];\n    float mgl_across [[user(mgl_across)]];\n"
                                                          @"    float mgl_phase [[user(mgl_phase)]];\n"];
    [outer addObject:@"const device packed_float4 *mgl_data [[buffer(30)]]"];
    [outer addObject:@"const device mgl_segment *mgl_segments [[buffer(29)]]"];
    [outer addObject:@"constant mgl_line_state &mgl_state [[buffer(28)]]"];
    [outer addObject:@"uint mgl_corner [[vertex_id]]"];
    [outer addObject:@"uint mgl_index [[instance_id]]"];
    NSMutableString *out = [NSMutableString stringWithString:before];
    [out appendString:fetch];
    [out appendFormat:@"static inline main0_out mgl_run(%@)\n%@\n", [inner componentsJoinedByString:@", "], body];
    [out appendString:@"struct mgl_segment { uint a, b, color, kind; float phase; uint p0, p1, p2; };\n"
                      @"struct mgl_line_state { float2 half_view; float half_width, beyond; uint perpendicular, cull, ccw, clamp, instance; float early; };\n\n"];
    [out appendFormat:@"vertex main0_out main0(%@)\n{\n", [outer componentsJoinedByString:@", "]];
    NSString *run = [NSString stringWithFormat:@"mgl_run(%@)", [arguments componentsJoinedByString:@", "]];
    [out appendFormat:@"    mgl_segment s = mgl_segments[mgl_index];\n"
                      @"    main0_out o, p;\n"
                      @"    bool at_b = mgl_corner != 1u && mgl_corner < 4u, plus = mgl_corner < 2u || mgl_corner == 4u, point = (s.kind & 1u) != 0u;\n"
                      @"    { const device packed_float4 *d = mgl_data + (at_b ? s.b : s.a) * %du; o = %@; }\n"
                      @"    p = o;\n"
                      @"    if (!point) { const device packed_float4 *d = mgl_data + (at_b ? s.a : s.b) * %du; p = %@; }\n",
                      l->nlocs + 1, run, l->nlocs + 1, run];
    [out appendFormat:@"    main0_out gone = o;\n    gone.%@ = float4(0.0, 0.0, -1.0, 1.0);\n", position];
    [out appendFormat:@"    if ((s.kind & 2u) != 0u) {\n        float3x3 m;\n"
                      @"        { const device packed_float4 *d = mgl_data + s.p0 * %du; m[0] = %@.%@.xyw; }\n"
                      @"        { const device packed_float4 *d = mgl_data + s.p1 * %du; m[1] = %@.%@.xyw; }\n"
                      @"        { const device packed_float4 *d = mgl_data + s.p2 * %du; m[2] = %@.%@.xyw; }\n"
                      @"        bool front = (determinant(m) < 0.0) == (mgl_state.ccw != 0u);\n"
                      @"        if ((mgl_state.cull & (front ? 1u : 2u)) != 0u) return gone;\n"
                      @"        if (!front) plus = !plus;\n    }\n",
                      l->nlocs + 1, run, position, l->nlocs + 1, run, position, l->nlocs + 1, run, position];
    NSString *colors = coloring(outputs);
    if (colors.length)
        [out appendFormat:@"    if (s.color != ~0u) { const device packed_float4 *d = mgl_data + s.color * %du; main0_out c = %@;%@ }\n", l->nlocs + 1, run, colors];
    [out appendFormat:@"    float4 from = o.%@, to = p.%@;\n"
                      @"    float near = mgl_state.clamp != 0u ? from.w - 1e-6 : min(from.z, from.w - 1e-6), far = mgl_state.clamp != 0u ? to.w - 1e-6 : min(to.z, to.w - 1e-6);\n"
                      @"    if (near < 0.0 && far < 0.0) return gone;\n"
                      @"    float4 end = far < 0.0 ? mix(to, from, far / (far - near)) : to;\n"
                      @"    if (near < 0.0) {\n        float t = near / (near - far);\n        from = mix(from, to, t);\n%@    }\n"
                      @"    float2 here = from.xy / from.w * mgl_state.half_view, d = (end.xy / end.w * mgl_state.half_view - here) * (at_b ? -1.0 : 1.0);\n"
                      @"    float size = length(d), run = mgl_state.perpendicular != 0u ? size : max(abs(d.x), abs(d.y));\n"
                      @"    float2 along = size > 0.0 ? d / size : float2(1.0, 0.0), n = float2(-along.y, along.x);\n"
                      @"    float reach = point ? mgl_state.half_width : 0.0, wide = mgl_state.half_width + mgl_state.beyond;\n"
                      @"    if (!point && !(size > 0.0)) return gone;\n"
                      @"    if (point) along = float2(1.0, 0.0), n = float2(0.0, 1.0), run = 0.0, wide = reach;\n"
                      @"    else if (mgl_state.perpendicular == 0u) n = abs(d.x) >= abs(d.y) ? float2(0.0, sign(d.x)) : float2(-sign(d.y), 0.0);\n"
                      @"    float2 shift = along * ((at_b ? reach : -reach) - mgl_state.early) + n * (plus ? wide : -wide);\n"
                      @"    o.%@ = float4(from.xy + shift / mgl_state.half_view * from.w, from.zw);\n"
                      @"    o.mgl_along = point ? 0.5 : (at_b ? run + reach : -reach) - mgl_state.early;\n    o.mgl_across = point ? 0.0 : plus ? wide : -wide;\n"
                      @"    o.mgl_phase = s.phase;\n    return o;\n}\n",
                      position, position, mixing(outputs, position), position];
    return out;
}

const struct mgl_lines *mgl_program_lines(struct mgl_ctx *ctx, struct mgl_program *p)
{
    int form = mgl_clip_form(ctx, p);
    struct mgl_lines **made = form ? &p->clipped[form - 1].lines : &p->lines, *l = *made;
    if (l) return l->function ? l : NULL;
    l = *made = calloc(1, sizeof(*l));
    if (!p->sl.msl[MGL_VERTEX]) return NULL;
    @autoreleasepool {
        NSString *source = line_source(l, mgl_vertex_text(ctx, p));
        if (source) l->function = mgl_compile_msl(ctx, source.UTF8String);
        if (!l->function) mgl_log("%s cannot draw wide or dashed lines:\n%s", p->title, source ? source.UTF8String : p->sl.msl[MGL_VERTEX]);
    }
    return l->function ? l : NULL;
}

id<MTLFunction> mgl_program_line_function(struct mgl_ctx *ctx, struct mgl_program *p)
{
    const struct mgl_lines *l = mgl_program_lines(ctx, p);
    return l ? l->function : nil;
}

void mgl_lines_free(struct mgl_lines *l)
{
    if (!l) return;
    [l->function release];
    free(l);
}

/* the vertices */

static void add_vertex(struct mesh *m, const struct mgl_lines *l, uint32_t index, float raw[][4], const float *matrix, const GLint *view)
{
    float *to = m->data + (size_t)m->n * (size_t)m->stride;
    memset(to, 0, 16);
    memcpy(to, &index, 4);
    for (int k = 0; k < l->nlocs; ++k) memcpy(to + 4 + 4 * k, raw[l->locs[k]], 16);
    m->edge[m->n] = raw[MGL_ATTRIB_EDGE_FLAG][0] != 0;
    m->placed[m->n] = 0;
    if (matrix) {
        const float *v = raw[MGL_ATTRIB_VERTEX];
        float c[4];
        for (int k = 0; k < 4; ++k) c[k] = matrix[k] * v[0] + matrix[4 + k] * v[1] + matrix[8 + k] * v[2] + matrix[12 + k] * v[3];
        if (c[3] > 0) {
            m->at[m->n][0] = c[0] / c[3] * (float)view[2] * 0.5f;
            m->at[m->n][1] = c[1] / c[3] * (float)view[3] * 0.5f;
            m->placed[m->n] = 1;
        }
    }
    ++m->n;
}

static struct segment *add_segment(struct mesh *m, int a, int b, int color, unsigned kind)
{
    if (m->nsegments == m->cap) {
        m->cap = m->cap ? 2 * m->cap : 64;
        m->segments = realloc(m->segments, (size_t)m->cap * sizeof(*m->segments));
    }
    struct segment *s = &m->segments[m->nsegments++];
    memset(s, 0, sizeof(*s));
    s->a = (uint32_t)a;
    s->b = (uint32_t)b;
    s->color = (uint32_t)color;
    s->kind = kind;
    return s;
}

static float advance(const struct mesh *m, int a, int b)
{
    if (!m->placed[a] || !m->placed[b]) return 0;
    float x = fabsf(m->at[a][0] - m->at[b][0]), y = fabsf(m->at[a][1] - m->at[b][1]);
    return m->perpendicular ? hypotf(x, y) : fmaxf(x, y);
}

static void polygon(struct mesh *m, GLenum mode, const int *v, int n, int color, int flags)
{
    float phase = 0;
    for (int i = 0; i < n; ++i) {
        int k = (i + n - 1) % n, a = v[k], b = v[(k + 1) % n];
        int shown = !flags || m->edge[a];
        if (shown) {
            struct segment *s = add_segment(m, a, mode == GL_POINT ? a : b, color, SEGMENT_POLYGON | (mode == GL_POINT ? SEGMENT_POINT : 0));
            s->phase = phase;
            for (int c = 0; c < 3; ++c) s->polygon[c] = (uint32_t)v[c];
        }
        phase += advance(m, a, b);
    }
}

/* The segments of the vertices from "from" on, which make up one run of a mode. */
static void assemble(struct mesh *m, GLenum mode, int from, GLenum outline, int flat)
{
    int n = m->n - from;
    float phase = 0;
#define COLOR(last, first) (flat ? from + (flat == 1 ? (last) : (first)) : NO_VERTEX)
    switch (mode) {
    case GL_LINES:
        for (int k = 0; k + 1 < n; k += 2) add_segment(m, from + k, from + k + 1, COLOR(k + 1, k), 0);
        break;
    case GL_LINE_STRIP: case GL_LINE_LOOP:
        for (int k = 0; k + 1 < n || (mode == GL_LINE_LOOP && k + 1 == n && n > 1); ++k) {
            int a = from + k, b = from + (k + 1) % n;
            add_segment(m, a, b, flat ? (flat == 1 ? b : a) : NO_VERTEX, 0)->phase = phase;
            phase += advance(m, a, b);
        }
        break;
    case GL_TRIANGLES:
        for (int k = from; k + 2 < m->n; k += 3) polygon(m, outline, (int[]){k, k + 1, k + 2}, 3, COLOR(k + 2 - from, k - from), 1);
        break;
    case GL_TRIANGLE_STRIP:
        for (int k = 0; k + 2 < n; ++k) polygon(m, outline, (int[]){from + k + (k & 1), from + k + !(k & 1), from + k + 2}, 3, COLOR(k + 2, k), 0);
        break;
    case GL_TRIANGLE_FAN:
        for (int k = 0; k + 2 < n; ++k) polygon(m, outline, (int[]){from, from + k + 1, from + k + 2}, 3, COLOR(k + 2, k + 1), 0);
        break;
    case GL_QUADS:
        for (int k = 0; k + 3 < n; k += 4) polygon(m, outline, (int[]){from + k, from + k + 1, from + k + 2, from + k + 3}, 4, COLOR(k + 3, k), 1);
        break;
    case GL_QUAD_STRIP:
        for (int k = 0; k + 3 < n; k += 2) polygon(m, outline, (int[]){from + k, from + k + 1, from + k + 3, from + k + 2}, 4, COLOR(k + 3, k), 0);
        break;
    case GL_POLYGON: {
        if (n < 3) break;
        int *v = malloc((size_t)n * sizeof(int));
        for (int k = 0; k < n; ++k) v[k] = from + k;
        polygon(m, outline, v, n, COLOR(0, 0), 1);
        free(v);
        break;
    }
    default:
        break;
    }
#undef COLOR
}

/* drawing */

static int dashed_or_smooth(struct mgl_ctx *ctx) { return ctx->ffp->s.line_stipple || ctx->line_smooth; }

/* Metal draws the edges of triangles itself when they are plain. */
static int metal_can(struct mgl_ctx *ctx, GLenum mode, GLenum outline)
{
    if (outline == GL_FILL) return 1;
    return outline == GL_LINE && (mode == GL_TRIANGLES || mode == GL_TRIANGLE_STRIP || mode == GL_TRIANGLE_FAN) && ctx->line_width < 1.5f &&
           !dashed_or_smooth(ctx) && !ctx->ffp->edge_flags.enabled;
}

static void draw_mesh(struct mgl_ctx *ctx, struct mesh *m, GLenum mode, GLenum outline, GLsizei instances)
{
    if (!m->nsegments) return;
    const struct mgl_fixed_state *s = &ctx->ffp->s;
    int point = outline == GL_POINT, smooth = !m->perpendicular && ctx->line_smooth && !point;
    float width = point ? fmaxf(ctx->point_size, 1) : smooth ? ctx->line_width : m->perpendicular ? fmaxf(ctx->line_width, 1) : fmaxf(roundf(ctx->line_width), 1);
    struct line_state state = {
        .half_view = {(float)ctx->viewport[2] * 0.5f, (float)ctx->viewport[3] * 0.5f}, .half_width = width * 0.5f, .beyond = smooth ? 0.5f : 0,
        .perpendicular = (uint32_t)m->perpendicular, .ccw = ctx->front_face == GL_CCW, .clamp = (uint32_t)(ctx->depth_clamp != 0), .early = width < 1.5f && !smooth && !m->perpendicular && !point ? 1.0f / 64 : 0,
        .cull = !ctx->cull ? 0 : ctx->cull_face == GL_FRONT ? 1 : ctx->cull_face == GL_BACK ? 2 : 3,
    };
    struct dashes dashes = {s->line_stipple && !point ? s->stipple_pattern : 0xffff, (float)(s->stipple_factor > 0 ? s->stipple_factor : 1), (uint32_t)smooth, width * 0.5f};
    struct mgl_buffer *data, *segments;
    size_t data_at, segments_at, size = (size_t)m->n * (size_t)m->stride * sizeof(float), more = (size_t)m->nsegments * sizeof(struct segment);
    void *to = mgl_stream_alloc(ctx, size, &data, &data_at);
    if (!to) return;
    memcpy(to, m->data, size);
    to = mgl_stream_alloc(ctx, more, &segments, &segments_at);
    if (!to) return;
    memcpy(to, m->segments, more);
    static struct mgl_vao none;
    struct mgl_vao *vao = ctx->vao;
    ctx->vao = &none;
    ctx->lines_variant = 1 + (dashes.pattern != 0xffff || smooth);
    ctx->points_variant = 2;
    ctx->dirty |= MGL_DIRTY_PIPELINE | MGL_DIRTY_VERTEX;
    mgl_fragment_draw(ctx, mode < GL_TRIANGLES ? MGL_KIND_LINE : MGL_KIND_POLYGON);
    ctx->shape = MGL_SHAPES;
    if (mgl_draw_ready(ctx)) {
        data->used_serial = segments->used_serial = ctx->serial;
        id<MTLRenderCommandEncoder> enc = ctx->enc;
        [enc setCullMode:MTLCullModeNone];
        [enc setTriangleFillMode:MTLTriangleFillModeFill];
        [enc setFrontFacingWinding:MTLWindingCounterClockwise];
        int offset = mode >= GL_TRIANGLES && (point ? ctx->polygon_offset_point : ctx->polygon_offset_line);
        [enc setDepthBias:offset ? ctx->polygon_units : 0 slopeScale:offset ? ctx->polygon_factor : 0 clamp:0];
        [enc setVertexBuffer:data->mtl offset:data_at atIndex:30];
        [enc setVertexBuffer:segments->mtl offset:segments_at atIndex:29];
        if (ctx->lines_variant > 1) [enc setFragmentBytes:&dashes length:sizeof(dashes) atIndex:MGL_STIPPLE_BUFFER];
        for (GLsizei i = 0; i < instances; ++i) {
            state.instance = (uint32_t)i;
            [enc setVertexBytes:&state length:sizeof(state) atIndex:28];
            [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6 instanceCount:(NSUInteger)m->nsegments];
        }
    }
    for (int k = 28; k <= 30; ++k) {
        ctx->bound.vbuf[k] = nil;
        ctx->bound.bytes[MGL_VERTEX][k].owner = NULL;
    }
    ctx->lines_variant = 0;
    ctx->points_variant = 0;
    ctx->vao = vao;
    ctx->dirty |= MGL_DIRTY_PIPELINE | MGL_DIRTY_VERTEX | MGL_DIRTY_RASTER;
}

/* Returns 1 when it has drawn everything, 0 when Metal can do so. */
int mgl_lines_draw(struct mgl_ctx *ctx, GLenum mode, GLint first, GLsizei count, GLenum type, const void *indices, GLsizei instances)
{
    if (mode == GL_POINTS || (ctx->cull && ctx->cull_face == GL_FRONT_AND_BACK && mode >= GL_TRIANGLES)) return 0;
    GLenum outline = GL_LINE;
    if (mode < GL_TRIANGLES) {
        if (ctx->line_width < 1.5f && !dashed_or_smooth(ctx)) return 0;
    } else {
        int front = !ctx->cull || ctx->cull_face == GL_BACK, back = !ctx->cull || ctx->cull_face == GL_FRONT;
        outline = front ? ctx->polygon_mode : ctx->polygon_mode_back;
        if (front && back && ctx->polygon_mode != ctx->polygon_mode_back) {
            GLenum face = ctx->cull_face;
            ctx->cull = 1;
            for (int side = 0; side < 2; ++side) {
                ctx->cull_face = side ? GL_FRONT : GL_BACK;
                ctx->dirty |= MGL_DIRTY_RASTER;
                if (!mgl_lines_draw(ctx, mode, first, count, type, indices, instances)) mgl_draw_again(ctx, mode, first, count, type, indices, instances);
            }
            ctx->cull = 0;
            ctx->cull_face = face;
            ctx->dirty |= MGL_DIRTY_RASTER;
            return 1;
        }
        if (metal_can(ctx, mode, outline)) return 0;
    }
    struct mgl_program *p = mgl_vertex_stage(ctx), *own;
    const struct mgl_lines *l = p ? mgl_program_lines(ctx, p) : NULL;
    if (!l) return 0;
    const float *matrix = mgl_vertex_program(ctx, &own) ? NULL : mgl_mvp(ctx);
    struct mesh m = {.count = count, .stride = 4 * (l->nlocs + 1), .perpendicular = mgl_draw_samples(ctx) > 1};
    m.data = malloc((size_t)count * (size_t)m.stride * sizeof(float));
    m.at = malloc((size_t)count * sizeof(*m.at));
    m.edge = malloc((size_t)count);
    m.placed = malloc((size_t)count);
    mgl_arrays_readable(ctx);
    unsigned arrays = mgl_edge_array(mode);
    for (int k = 0; k < l->nlocs; ++k) arrays |= 1u << l->locs[k];
    float raw[MGL_ATTRIBS + 1][4];
    memcpy(raw, ctx->current_attrib, sizeof(raw));
    int from = 0, flat = mgl_flat_shading(ctx);
    for (GLsizei k = 0; k < count; ++k) {
        uint32_t index = indices ? mgl_index_at(indices, type, k) : (uint32_t)k;
        if (indices && ctx->primitive_restart && index == ctx->primitive_restart_index) {
            assemble(&m, mode, from, outline, flat);
            from = m.n;
            continue;
        }
        mgl_fetch_vertex(ctx, arrays, (GLint)index + first, raw);
        add_vertex(&m, l, index + (uint32_t)first, raw, matrix, ctx->viewport);
    }
    assemble(&m, mode, from, outline, flat);
    draw_mesh(ctx, &m, mode, outline, instances);
    free(m.data);
    free(m.at);
    free(m.edge);
    free(m.placed);
    free(m.segments);
    return 1;
}
