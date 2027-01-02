#include <stdlib.h>
#include <string.h>

#include "fixed.h"
#include "legacy.h"

/* Clip planes for vertex stages that are programs. Metal clips by distances that a vertex function returns, and a function that
   returns them costs something even with every plane off, so there is a second one that is made when a plane is first on.

   As OpenGL's compatibility profile has it, the planes hold for gl_ClipVertex, or for gl_Position in a shader that doesn't write
   that. ARB programs are only clipped with ARB_position_invariant. */

static int clip_source(struct mgl_program *p)
{
    const char *text = p->sl.msl[MGL_VERTEX];
    if (p->clip_from) return p->clip_from;
    if (!text || strstr(text, "gl_ClipDistance") || strstr(text, "[[buffer(12)]]")) return p->clip_from = MGL_CLIP_NONE;
    if (p->made[MGL_VERTEX]) return p->clip_from = MGL_CLIP_EYE;
    return p->clip_from = strstr(text, "float4 mgl_ClipVertex") ? MGL_CLIP_VERTEX : MGL_CLIP_POSITION;
}

/* 0 for the program's plain vertex function, 1 for the one with the first plane, 2 for the one with all eight */
int mgl_clip_form(struct mgl_ctx *ctx, struct mgl_program *p)
{
    unsigned planes = ctx->ffp && !ctx->core ? ctx->ffp->s.clip_enabled : 0;
    if (!planes || clip_source(p) == MGL_CLIP_NONE) return 0;
    return planes == 1 ? 1 : 2;
}

static NSString *clipping(const char *msl, int from, int count)
{
    NSMutableString *s = [NSMutableString stringWithUTF8String:msl];
    NSRange start = [s rangeOfString:@"vertex main0_out main0("];
    if (start.location == NSNotFound) return nil;
    NSRange line = [s lineRangeForRange:start];
    NSUInteger close = [s rangeOfString:@")" options:NSBackwardsSearch range:line].location;
    NSRange depth = [s rangeOfString:@"    out.gl_Position.z = (out.gl_Position.z + out.gl_Position.w)" options:0
                               range:NSMakeRange(line.location, s.length - line.location)];
    if (close == NSNotFound || depth.location == NSNotFound || (from == MGL_CLIP_EYE && !strstr(msl, "in.mgl_Vertex"))) return nil;
    NSString *eye = [NSString stringWithFormat:@"(float4x4(mgl_planes[%d], mgl_planes[%d], mgl_planes[%d], mgl_planes[%d]) * in.mgl_Vertex)",
                                               count, count + 1, count + 2, count + 3];
    [s insertString:[NSString stringWithFormat:@"    for (int k = 0; k < %d; ++k) out.gl_ClipDistance[k] = dot(mgl_planes[k], %@);\n", count,
                                               from == MGL_CLIP_EYE ? eye : from == MGL_CLIP_VERTEX ? @"mgl_ClipVertex" : @"out.gl_Position"]
            atIndex:depth.location];
    [s insertString:[NSString stringWithFormat:@"%sconstant float4 *mgl_planes [[buffer(%d)]]", [s characterAtIndex:close - 1] == '(' ? "" : ", ", MGL_CLIP_BUFFER]
            atIndex:close];
    [s replaceOccurrencesOfString:@"struct main0_out\n{\n"
                       withString:[NSString stringWithFormat:@"struct main0_out\n{\n    float gl_ClipDistance [[clip_distance]] [%d];\n", count]
                          options:0
                            range:NSMakeRange(0, s.length)];
    return s;
}

const char *mgl_vertex_text(struct mgl_ctx *ctx, struct mgl_program *p)
{
    int form = mgl_clip_form(ctx, p);
    if (!form) return p->sl.msl[MGL_VERTEX];
    struct mgl_clipped *c = &p->clipped[form - 1];
    if (!c->text) {
        @autoreleasepool {
            NSString *s = clipping(p->sl.msl[MGL_VERTEX], clip_source(p), form == 1 ? 1 : MGL_LEGACY_CLIP_PLANES);
            if (!s) mgl_log("%s cannot be clipped", p->title);
            c->text = strdup(s ? s.UTF8String : p->sl.msl[MGL_VERTEX]);
        }
    }
    return c->text;
}

/* The first draw with a plane on is seldom the only one: what drew before is likely to be drawn clipped in the same frame. */
static void begin_all(struct mgl_ctx *ctx, int form)
{
    struct mgl_names *all = &ctx->share->programs;
    pthread_mutex_lock(&ctx->share->lock);
    for (uint32_t k = 0; k < all->capacity; ++k) {
        struct mgl_program *p = all->keys[k] ? all->values[k] : NULL;
        if (!p || !(p->functions[MGL_VERTEX] || p->drawn) || mgl_clip_form(ctx, p) != form) continue;
        struct mgl_clipped *c = &p->clipped[form - 1];
        if (!c->function && !c->build) c->build = mgl_build_begin(ctx->device, mgl_vertex_text(ctx, p), MGL_VERTEX, p->title);
    }
    pthread_mutex_unlock(&ctx->share->lock);
}

id<MTLFunction> mgl_clipped_function(struct mgl_ctx *ctx, struct mgl_program *p)
{
    int form = mgl_clip_form(ctx, p);
    if (!form) return nil;
    struct mgl_clipped *c = &p->clipped[form - 1];
    if (c->function) return c->function;
    if (!ctx->share->clip_begun[form - 1]) {
        ctx->share->clip_begun[form - 1] = 1;
        begin_all(ctx, form);
    }
    struct mgl_build *build = c->build ? c->build : mgl_build_begin(ctx->device, mgl_vertex_text(ctx, p), MGL_VERTEX, p->title);
    c->build = NULL;
    id<MTLLibrary> library = mgl_build_finish(build, NULL);
    c->function = [library newFunctionWithName:@"main0"];
    [library release];
    return c->function;
}

void mgl_clip_release(struct mgl_program *p)
{
    for (int k = 0; k < 2; ++k) {
        if (p->clipped[k].build) mgl_build_drop(p->clipped[k].build);
        free(p->clipped[k].text);
        [p->clipped[k].function release];
        [p->clipped[k].points release];
        mgl_lines_free(p->clipped[k].lines);
    }
    memset(p->clipped, 0, sizeof(p->clipped));
    p->clip_from = 0;
}

void mgl_clip_bind(struct mgl_ctx *ctx, struct mgl_program *p, int form)
{
    const struct mgl_fixed_state *s = &ctx->ffp->s;
    int count = form == 1 ? 1 : MGL_LEGACY_CLIP_PLANES;
    float planes[MGL_LEGACY_CLIP_PLANES + 4][4];
    int eye = clip_source(p) == MGL_CLIP_EYE;
    for (int k = 0; k < count; ++k)
        for (int i = 0; i < 4; ++i) planes[k][i] = s->clip_enabled >> k & 1 ? s->clip[k][i] : 0;
    if (eye) memcpy(planes[count], mgl_ffp_modelview(ctx), 64);
    size_t size = sizeof(planes[0]) * (size_t)(eye ? count + 4 : count);
    if (!(ctx->dirty & MGL_DIRTY_PIPELINE) && !memcmp(ctx->clip_planes, planes, size)) return;
    memcpy(ctx->clip_planes, planes, size);
    [ctx->enc setVertexBytes:planes length:size atIndex:MGL_CLIP_BUFFER];
    ctx->bound.bytes[MGL_VERTEX][MGL_CLIP_BUFFER].owner = NULL;
}
