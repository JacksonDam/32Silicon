#define GL_DO_NOT_WARN_IF_MULTI_GL_VERSION_HEADERS_INCLUDED
#include "fixed.h"
#include "encode.h"

#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <string.h>

#include "api.h"

/* The accumulation buffer: a texture of floats next to the default framebuffer, made when it is first used. */

#define CTX                                                                                                            \
    struct mgl_ctx *ctx = mgl_current;                                                                                 \
    if (!ctx || !ctx->ffp) return

enum { FILL, SCALE_ADD, COMBINE };

struct accum_step {
    float value[4];
    float scale, color;
    uint32_t kind, x0, y0, x1, y1;
};

static const char kernel_text[] =
    "#include <metal_stdlib>\nusing namespace metal;\n"
    "struct Step { packed_float4 value; float scale, color; uint kind, x0, y0, x1, y1; };\n"
    "kernel void main0(texture2d<float> before [[texture(0)]], texture2d<float, access::write> after [[texture(1)]],\n"
    "    texture2d<float> color [[texture(2)]], constant Step &s [[buffer(0)]], uint2 at [[thread_position_in_grid]])\n{\n"
    "    float4 v = before.read(at);\n"
    "    if (at.x >= s.x0 && at.y >= s.y0 && at.x < s.x1 && at.y < s.y1) {\n"
    "        v = v * s.scale + float4(s.value);\n"
    "        if (s.kind == 2u) v += color.read(at) * s.color;\n"
    "    }\n"
    "    after.write(v, at);\n}\n";

static const char return_text[] =
    "#include <metal_stdlib>\nusing namespace metal;\n"
    "fragment float4 main0(float4 at [[position]], constant float &value [[buffer(0)]], texture2d<float> from [[texture(0)]])\n{\n"
    "    return saturate(from.read(uint2(at.xy)) * value);\n}\n";

static id<MTLTexture> new_buffer(struct mgl_ctx *ctx)
{
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float
                                                                                 width:(NSUInteger)ctx->fb0_width
                                                                                height:(NSUInteger)ctx->fb0_height
                                                                             mipmapped:NO];
    d.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
    d.storageMode = MTLStorageModePrivate;
    return [ctx->device newTextureWithDescriptor:d];
}

void mgl_accum_release(struct mgl_ctx *ctx)
{
    [ctx->accum.now release];
    [ctx->accum.next release];
    ctx->accum.now = ctx->accum.next = nil;
}

static void step(struct mgl_ctx *ctx, struct accum_step *s)
{
    if (!ctx->accum.kernel) {
        id<MTLFunction> f = mgl_compile_msl(ctx, kernel_text);
        if (f) ctx->accum.kernel = [ctx->device newComputePipelineStateWithFunction:f error:NULL];
        [f release];
    }
    if (!ctx->accum.kernel || !ctx->fb0_color) return;
    if (ctx->load.pending && !ctx->pass_open) mgl_ensure_pass(ctx);
    id<MTLCommandBuffer> cmd = mgl_between_passes(ctx);
    if (!ctx->accum.now) {
        ctx->accum.now = new_buffer(ctx);
        ctx->accum.next = new_buffer(ctx);
        if (s->kind != FILL) mgl_accum_clear(ctx);
    }
    NSUInteger w = ctx->accum.now.width, h = ctx->accum.now.height;
    s->x1 = (uint32_t)w;
    s->y1 = (uint32_t)h;
    if (ctx->scissor_test) {
        int x1 = mgl_scissor_end(ctx, 0), y1 = mgl_scissor_end(ctx, 1);
        s->x0 = (uint32_t)(ctx->scissor[0] > 0 ? ctx->scissor[0] : 0);
        s->y0 = (uint32_t)(ctx->scissor[1] > 0 ? ctx->scissor[1] : 0);
        s->x1 = (uint32_t)(x1 < 0 ? 0 : x1 < (int)w ? x1 : (int)w);
        s->y1 = (uint32_t)(y1 < 0 ? 0 : y1 < (int)h ? y1 : (int)h);
    }
    @autoreleasepool {
        id<MTLComputePipelineState> kernel = ctx->accum.kernel;
        id<MTLTexture> now = ctx->accum.now, next = ctx->accum.next, color = ctx->fb0_color;
        struct accum_step values = *s;
        mgl_encode_compute(cmd, ^(id<MTLComputeCommandEncoder> e) {
            [e setComputePipelineState:kernel];
            [e setTexture:now atIndex:0];
            [e setTexture:next atIndex:1];
            [e setTexture:color atIndex:2];
            [e setBytes:&values length:sizeof(values) atIndex:0];
            [e dispatchThreadgroups:MTLSizeMake((w + 7) / 8, (h + 7) / 8, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
        });
    }
    id<MTLTexture> t = ctx->accum.now;
    ctx->accum.now = ctx->accum.next;
    ctx->accum.next = t;
}

void mgl_accum_clear(struct mgl_ctx *ctx)
{
    if (!ctx->accum.bits || ctx->draw_fb->name) return;
    struct accum_step s = {.kind = FILL};
    memcpy(s.value, ctx->accum.clear, sizeof(s.value));
    step(ctx, &s);
}

void mgl_glClearAccum(GLfloat r, GLfloat g, GLfloat b, GLfloat a)
{
    CTX;
    MGL_LISTED(ctx, mgl_glClearAccum(r, g, b, a));
    if (ctx->ffp->imm.active) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    GLfloat v[4] = {r, g, b, a};
    for (int k = 0; k < 4; ++k) ctx->accum.clear[k] = v[k] < -1 ? -1 : v[k] > 1 ? 1 : v[k];
}

void mgl_glAccum(GLenum op, GLfloat value)
{
    CTX;
    MGL_LISTED(ctx, mgl_glAccum(op, value));
    if (ctx->ffp->imm.active || !ctx->accum.bits || ctx->draw_fb->name) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    if (op < GL_ACCUM || op > GL_ADD) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (ctx->render_mode || ctx->rasterizer_discard) return;
    struct accum_step s = {.kind = SCALE_ADD, .scale = 1};
    switch (op) {
    case GL_ACCUM:
    case GL_LOAD:
        s.kind = COMBINE;
        s.scale = op == GL_ACCUM;
        s.color = value;
        break;
    case GL_ADD:
        for (int k = 0; k < 4; ++k) s.value[k] = value;
        break;
    case GL_MULT: s.scale = value; break;
    default:
        if (!ctx->accum.now) mgl_accum_clear(ctx);
        if (!ctx->accum.give) ctx->accum.give = mgl_compile_msl(ctx, return_text);
        if (ctx->accum.now && ctx->accum.give) mgl_draw_quad(ctx, ctx->accum.give, &value, sizeof(value), ctx->accum.now);
        return;
    }
    step(ctx, &s);
}
