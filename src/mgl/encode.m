#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <objc/runtime.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>

#include "encode.h"
#include "mgl.h"
#include "../cpu/cpu.h"
#include "../footprint.h"

enum {
    OP_WRAP = 1,
    OP_STOP,
    OP_CMD_NEW,
    OP_RENDER_BEGIN,
    OP_RENDER_END,
    OP_BLIT_BEGIN,
    OP_BLIT_END,
    OP_INVOKE,
    OP_SIGNAL,
    OP_COMMIT,
    OP_PRESENT,
    OP_PIPE,
    OP_DS,
    OP_VBUF,
    OP_FBUF,
    OP_VBYTES,
    OP_FBYTES,
    OP_VTEX,
    OP_FTEX,
    OP_VSAMP,
    OP_FSAMP,
    OP_VIEWPORT,
    OP_SCISSOR,
    OP_CULL,
    OP_WINDING,
    OP_FILL,
    OP_BIAS,
    OP_CLIP,
    OP_PROVOKING,
    OP_STENCIL2,
    OP_STENCIL1,
    OP_BLEND_COLOR,
    OP_VISIBILITY,
    OP_DRAW,
    OP_DRAW_INDEXED,
    OP_GLCALL,
    OP_BLIT_COPY,
    OP_BLIT_MIPS,
    OP_BLIT_LEVELS,
    OP_BLIT_UPLOAD,
    OP_BLIT_READ,
    OP_BLIT_BUFFER,
    OP_BLIT_WHOLE,
    OP_STORE,
    OP_WAIT,
    OP_COMPLETED,
    OP_COMPUTE,
    OP_PASS,
};

struct glcall {
    mgl_w_fn fn;
    struct mgl_ctx *ctx;
    uint32_t nargs;
    uint32_t size;
    uint32_t args[];
};

enum { TARGET_RENDER, TARGET_BLIT0, TARGET_BLIT1, TARGET_CMD0, TARGET_CMD1 };

struct header {
    uint32_t op;
    uint32_t size;
};

struct mgl_exec {
    uint8_t *ring;
    size_t size;
    _Atomic size_t head;
    _Atomic size_t tail;
    _Atomic int sleeping;
    _Atomic int producer_waiting;
    _Atomic size_t written; /* what the worker hasn't been told of lies between head and this */
    size_t drains;
    dispatch_semaphore_t wake;
    dispatch_semaphore_t space;
    pthread_t thread;
    id<MTLCommandQueue> queue;
    id<MTLCommandBuffer> cmd[2];
    id<MTLRenderCommandEncoder> enc;
    id<MTLBlitCommandEncoder> blit[2];
    id render_proxy, blit_proxies[2];
    int refused; /* the pipeline that is set: its draws are left out */
};

static size_t align16(size_t n) { return (n + 15) & ~(size_t)15; }

/* The worker hears of its work in pieces: if it waited for each call it would keep one of the few fast cores busy all the time. */
enum { PIECE = 128 << 10 };

/* from any thread */
static void hand_over(struct mgl_exec *x)
{
    size_t written = atomic_load_explicit(&x->written, memory_order_acquire), head = atomic_load(&x->head);
    while (head < written && !atomic_compare_exchange_weak(&x->head, &head, written)) {}
    if (atomic_load(&x->sleeping)) dispatch_semaphore_signal(x->wake);
}

static uint8_t *reserve(struct mgl_exec *x, size_t bytes, size_t *need_out)
{
    size_t need = align16(sizeof(struct header) + bytes);
    size_t head = atomic_load_explicit(&x->written, memory_order_relaxed);
    size_t pos = head % x->size;
    size_t room = x->size - pos;
    for (int pass = 0; pass < 2; ++pass) {
        size_t want = pass == 0 && room < need ? room : need;
        while (head + want - atomic_load_explicit(&x->tail, memory_order_acquire) > x->size) {
            hand_over(x);
            atomic_store(&x->producer_waiting, 1);
            if (head + want - atomic_load(&x->tail) > x->size)
                dispatch_semaphore_wait(x->space, dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_MSEC));
            atomic_store(&x->producer_waiting, 0);
        }
        if (pass == 0 && room < need) {
            struct header *h = (struct header *)(x->ring + pos);
            h->op = OP_WRAP;
            h->size = (uint32_t)room;
            head += room;
            atomic_store_explicit(&x->written, head, memory_order_release);
            pos = 0;
            continue;
        }
        break;
    }
    *need_out = need;
    return x->ring + pos;
}

static void publish(struct mgl_exec *x, uint8_t *at, uint32_t op, size_t need)
{
    struct header *h = (struct header *)at;
    h->op = op;
    h->size = (uint32_t)need;
    size_t written = atomic_load_explicit(&x->written, memory_order_relaxed) + need;
    atomic_store_explicit(&x->written, written, memory_order_release);
    int boundary = op == OP_COMMIT || op == OP_RENDER_END || op == OP_BLIT_END || op == OP_STOP || op == OP_PRESENT;
    if (boundary || written - atomic_load_explicit(&x->head, memory_order_relaxed) >= PIECE) hand_over(x);
}

#define RECORD(x, op, type, name)                                                                                       \
    size_t need_##name;                                                                                                 \
    uint8_t *at_##name = reserve(x, sizeof(type), &need_##name);                                                        \
    type *name = (type *)(at_##name + sizeof(struct header));
#define PUBLISH(x, op, name) publish(x, at_##name, op, need_##name)

struct obj_args {
    id obj;
    NSUInteger a, b;
};

static void put_obj(struct mgl_exec *x, uint32_t op, id obj, NSUInteger a, NSUInteger b)
{
    RECORD(x, op, struct obj_args, p);
    p->obj = [obj retain];
    p->a = a;
    p->b = b;
    PUBLISH(x, op, p);
}

static void put_value(struct mgl_exec *x, uint32_t op, const void *value, size_t size)
{
    size_t need;
    uint8_t *at = reserve(x, size, &need);
    memcpy(at + sizeof(struct header), value, size);
    publish(x, at, op, need);
}

struct bytes_args {
    NSUInteger length, index;
};

static void put_bytes(struct mgl_exec *x, uint32_t op, const void *bytes, NSUInteger length, NSUInteger index)
{
    size_t need;
    uint8_t *at = reserve(x, sizeof(struct bytes_args) + length, &need);
    struct bytes_args *p = (struct bytes_args *)(at + sizeof(struct header));
    p->length = length;
    p->index = index;
    memcpy(p + 1, bytes, length);
    publish(x, at, op, need);
}

enum { STORE_COLOUR, STORE_DEPTH, STORE_STENCIL };

static void put_store(struct mgl_exec *x, NSUInteger what, MTLStoreAction action, NSUInteger index)
{
    NSUInteger v[3] = {what, (NSUInteger)action, index};
    put_value(x, OP_STORE, v, sizeof(v));
}

struct draw_args {
    MTLPrimitiveType prim;
    NSUInteger start, count, instances, base_instance;
};

struct draw_indexed_args {
    MTLPrimitiveType prim;
    NSUInteger count;
    MTLIndexType type;
    id<MTLBuffer> buffer;
    NSUInteger offset, instances, base_instance;
    NSInteger base_vertex;
};

struct copy_args {
    id<MTLTexture> from, to;
    NSUInteger slice, level, to_slice, to_level;
    MTLOrigin origin, to_origin;
    MTLSize size;
    int slot;
};

struct levels_args {
    id<MTLTexture> from, to;
    NSUInteger slice, level, to_slice, to_level, slices, levels;
    int slot;
};

struct image_args { /* between a buffer and a texture */
    id<MTLBuffer> buffer;
    id<MTLTexture> texture;
    NSUInteger offset, row, image, slice, level;
    MTLSize size;
    MTLOrigin origin;
    MTLBlitOption options;
    int slot;
};

struct buffer_args {
    id<MTLBuffer> from, to;
    NSUInteger offset, to_offset, size;
    int slot;
};

struct invoke_args {
    int target;
    NSInvocation *invocation;
};

static NSMethodSignature *signature_from(Protocol *protocol, SEL sel)
{
    Protocol *chain[3] = {protocol, @protocol(MTLCommandEncoder), nil};
    for (int k = 0; chain[k]; ++k) {
        for (int required = 1; required >= 0; --required) {
            struct objc_method_description d = protocol_getMethodDescription(chain[k], sel, required, YES);
            if (d.types) return [NSMethodSignature signatureWithObjCTypes:d.types];
        }
    }
    return nil;
}

static void forward(struct mgl_exec *x, int target, NSInvocation *invocation)
{
    if (invocation.methodSignature.methodReturnLength > 0 && strcmp(invocation.methodSignature.methodReturnType, "v")) {
        fprintf(stderr, "32silicon: mgl: threaded encoder cannot defer %s, which returns a value\n",
                sel_getName(invocation.selector));
        abort();
    }
    [invocation retainArguments];
    RECORD(x, OP_INVOKE, struct invoke_args, p);
    p->target = target;
    p->invocation = [invocation retain];
    PUBLISH(x, OP_INVOKE, p);
}

@interface S32RenderProxy : NSObject {
@public
    struct mgl_exec *x;
}
@end

@interface S32BlitProxy : NSObject {
@public
    struct mgl_exec *x;
    int slot;
}
@end

@interface S32CommandProxy : NSObject {
@public
    struct mgl_exec *x;
    int slot;
}
@end

@implementation S32RenderProxy
- (void)setRenderPipelineState:(id<MTLRenderPipelineState>)s { put_obj(x, OP_PIPE, s, 0, 0); }
- (void)setDepthStencilState:(id<MTLDepthStencilState>)s { put_obj(x, OP_DS, s, 0, 0); }
- (void)setVertexBuffer:(id<MTLBuffer>)b offset:(NSUInteger)o atIndex:(NSUInteger)i { put_obj(x, OP_VBUF, b, o, i); }
- (void)setFragmentBuffer:(id<MTLBuffer>)b offset:(NSUInteger)o atIndex:(NSUInteger)i { put_obj(x, OP_FBUF, b, o, i); }
- (void)setVertexBytes:(const void *)p length:(NSUInteger)n atIndex:(NSUInteger)i { put_bytes(x, OP_VBYTES, p, n, i); }
- (void)setFragmentBytes:(const void *)p length:(NSUInteger)n atIndex:(NSUInteger)i { put_bytes(x, OP_FBYTES, p, n, i); }
- (void)setVertexTexture:(id<MTLTexture>)t atIndex:(NSUInteger)i { put_obj(x, OP_VTEX, t, i, 0); }
- (void)setFragmentTexture:(id<MTLTexture>)t atIndex:(NSUInteger)i { put_obj(x, OP_FTEX, t, i, 0); }
- (void)setVertexSamplerState:(id<MTLSamplerState>)s atIndex:(NSUInteger)i { put_obj(x, OP_VSAMP, s, i, 0); }
- (void)setFragmentSamplerState:(id<MTLSamplerState>)s atIndex:(NSUInteger)i { put_obj(x, OP_FSAMP, s, i, 0); }
- (void)setViewport:(MTLViewport)v { put_value(x, OP_VIEWPORT, &v, sizeof(v)); }
- (void)setScissorRect:(MTLScissorRect)r { put_value(x, OP_SCISSOR, &r, sizeof(r)); }
- (void)setCullMode:(MTLCullMode)m { put_value(x, OP_CULL, &m, sizeof(m)); }
- (void)setFrontFacingWinding:(MTLWinding)w { put_value(x, OP_WINDING, &w, sizeof(w)); }
- (void)setTriangleFillMode:(MTLTriangleFillMode)m { put_value(x, OP_FILL, &m, sizeof(m)); }
- (void)setDepthClipMode:(MTLDepthClipMode)m { put_value(x, OP_CLIP, &m, sizeof(m)); }
- (void)setProvokingVertexMode:(NSUInteger)m { put_value(x, OP_PROVOKING, &m, sizeof(m)); }
- (void)setDepthBias:(float)bias slopeScale:(float)slope clamp:(float)clamp
{
    float v[3] = {bias, slope, clamp};
    put_value(x, OP_BIAS, v, sizeof(v));
}
- (void)setStencilFrontReferenceValue:(uint32_t)front backReferenceValue:(uint32_t)back
{
    uint32_t v[2] = {front, back};
    put_value(x, OP_STENCIL2, v, sizeof(v));
}
- (void)setColorStoreAction:(MTLStoreAction)a atIndex:(NSUInteger)i { put_store(x, STORE_COLOUR, a, i); }
- (void)setDepthStoreAction:(MTLStoreAction)a { put_store(x, STORE_DEPTH, a, 0); }
- (void)setStencilStoreAction:(MTLStoreAction)a { put_store(x, STORE_STENCIL, a, 0); }
- (void)setStencilReferenceValue:(uint32_t)value { put_value(x, OP_STENCIL1, &value, sizeof(value)); }
- (void)setBlendColorRed:(float)r green:(float)g blue:(float)b alpha:(float)a
{
    float v[4] = {r, g, b, a};
    put_value(x, OP_BLEND_COLOR, v, sizeof(v));
}
- (void)setVisibilityResultMode:(MTLVisibilityResultMode)mode offset:(NSUInteger)offset
{
    NSUInteger v[2] = {(NSUInteger)mode, offset};
    put_value(x, OP_VISIBILITY, v, sizeof(v));
}
- (void)drawPrimitives:(MTLPrimitiveType)prim vertexStart:(NSUInteger)start vertexCount:(NSUInteger)count
{
    struct draw_args d = {prim, start, count, 1, 0};
    put_value(x, OP_DRAW, &d, sizeof(d));
}
- (void)drawPrimitives:(MTLPrimitiveType)prim
           vertexStart:(NSUInteger)start
           vertexCount:(NSUInteger)count
         instanceCount:(NSUInteger)instances
          baseInstance:(NSUInteger)base
{
    struct draw_args d = {prim, start, count, instances, base};
    put_value(x, OP_DRAW, &d, sizeof(d));
}
- (void)drawPrimitives:(MTLPrimitiveType)prim
           vertexStart:(NSUInteger)start
           vertexCount:(NSUInteger)count
         instanceCount:(NSUInteger)instances
{
    struct draw_args d = {prim, start, count, instances, 0};
    put_value(x, OP_DRAW, &d, sizeof(d));
}
- (void)drawIndexedPrimitives:(MTLPrimitiveType)prim
                   indexCount:(NSUInteger)count
                    indexType:(MTLIndexType)type
                  indexBuffer:(id<MTLBuffer>)buffer
            indexBufferOffset:(NSUInteger)offset
                instanceCount:(NSUInteger)instances
                   baseVertex:(NSInteger)base_vertex
                 baseInstance:(NSUInteger)base_instance
{
    RECORD(x, OP_DRAW_INDEXED, struct draw_indexed_args, p);
    p->prim = prim;
    p->count = count;
    p->type = type;
    p->buffer = [buffer retain];
    p->offset = offset;
    p->instances = instances;
    p->base_vertex = base_vertex;
    p->base_instance = base_instance;
    PUBLISH(x, OP_DRAW_INDEXED, p);
}
- (void)drawIndexedPrimitives:(MTLPrimitiveType)prim
                   indexCount:(NSUInteger)count
                    indexType:(MTLIndexType)type
                  indexBuffer:(id<MTLBuffer>)buffer
            indexBufferOffset:(NSUInteger)offset
                instanceCount:(NSUInteger)instances
{
    [self drawIndexedPrimitives:prim indexCount:count indexType:type indexBuffer:buffer indexBufferOffset:offset
                  instanceCount:instances baseVertex:0 baseInstance:0];
}
- (void)drawIndexedPrimitives:(MTLPrimitiveType)prim
                   indexCount:(NSUInteger)count
                    indexType:(MTLIndexType)type
                  indexBuffer:(id<MTLBuffer>)buffer
            indexBufferOffset:(NSUInteger)offset
{
    [self drawIndexedPrimitives:prim indexCount:count indexType:type indexBuffer:buffer indexBufferOffset:offset
                  instanceCount:1 baseVertex:0 baseInstance:0];
}
- (void)endEncoding
{
    size_t need;
    uint8_t *at = reserve(x, 0, &need);
    publish(x, at, OP_RENDER_END, need);
}
- (NSMethodSignature *)methodSignatureForSelector:(SEL)sel
{
    NSMethodSignature *s = signature_from(@protocol(MTLRenderCommandEncoder), sel);
    return s ? s : [super methodSignatureForSelector:sel];
}
- (void)forwardInvocation:(NSInvocation *)invocation { forward(x, TARGET_RENDER, invocation); }
@end

@implementation S32BlitProxy
- (void)endEncoding
{
    size_t need;
    uint8_t *at = reserve(x, sizeof(int), &need);
    *(int *)(at + sizeof(struct header)) = slot;
    publish(x, at, OP_BLIT_END, need);
}
- (void)copyFromTexture:(id<MTLTexture>)from
             sourceSlice:(NSUInteger)slice
             sourceLevel:(NSUInteger)level
            sourceOrigin:(MTLOrigin)origin
              sourceSize:(MTLSize)size
               toTexture:(id<MTLTexture>)to
        destinationSlice:(NSUInteger)to_slice
        destinationLevel:(NSUInteger)to_level
       destinationOrigin:(MTLOrigin)to_origin
{
    RECORD(x, OP_BLIT_COPY, struct copy_args, p);
    *p = (struct copy_args){[from retain], [to retain], slice, level, to_slice, to_level, origin, to_origin, size, slot};
    PUBLISH(x, OP_BLIT_COPY, p);
}
- (void)generateMipmapsForTexture:(id<MTLTexture>)t { put_obj(x, OP_BLIT_MIPS, t, (NSUInteger)slot, 0); }
- (void)copyFromTexture:(id<MTLTexture>)from toTexture:(id<MTLTexture>)to
{
    RECORD(x, OP_BLIT_WHOLE, struct levels_args, p);
    *p = (struct levels_args){.from = [from retain], .to = [to retain], .slot = slot};
    PUBLISH(x, OP_BLIT_WHOLE, p);
}
- (void)copyFromTexture:(id<MTLTexture>)from
             sourceSlice:(NSUInteger)slice
             sourceLevel:(NSUInteger)level
               toTexture:(id<MTLTexture>)to
        destinationSlice:(NSUInteger)to_slice
        destinationLevel:(NSUInteger)to_level
              sliceCount:(NSUInteger)slices
              levelCount:(NSUInteger)levels
{
    RECORD(x, OP_BLIT_LEVELS, struct levels_args, p);
    *p = (struct levels_args){[from retain], [to retain], slice, level, to_slice, to_level, slices, levels, slot};
    PUBLISH(x, OP_BLIT_LEVELS, p);
}
- (void)copyFromBuffer:(id<MTLBuffer>)from
           sourceOffset:(NSUInteger)offset
      sourceBytesPerRow:(NSUInteger)row
    sourceBytesPerImage:(NSUInteger)image
             sourceSize:(MTLSize)size
              toTexture:(id<MTLTexture>)to
       destinationSlice:(NSUInteger)slice
       destinationLevel:(NSUInteger)level
      destinationOrigin:(MTLOrigin)origin
                options:(MTLBlitOption)options
{
    RECORD(x, OP_BLIT_UPLOAD, struct image_args, p);
    *p = (struct image_args){[from retain], [to retain], offset, row, image, slice, level, size, origin, options, slot};
    PUBLISH(x, OP_BLIT_UPLOAD, p);
}
- (void)copyFromBuffer:(id<MTLBuffer>)from
           sourceOffset:(NSUInteger)offset
      sourceBytesPerRow:(NSUInteger)row
    sourceBytesPerImage:(NSUInteger)image
             sourceSize:(MTLSize)size
              toTexture:(id<MTLTexture>)to
       destinationSlice:(NSUInteger)slice
       destinationLevel:(NSUInteger)level
      destinationOrigin:(MTLOrigin)origin
{
    [self copyFromBuffer:from sourceOffset:offset sourceBytesPerRow:row sourceBytesPerImage:image sourceSize:size
               toTexture:to destinationSlice:slice destinationLevel:level destinationOrigin:origin options:MTLBlitOptionNone];
}
- (void)copyFromTexture:(id<MTLTexture>)from
                 sourceSlice:(NSUInteger)slice
                 sourceLevel:(NSUInteger)level
                sourceOrigin:(MTLOrigin)origin
                  sourceSize:(MTLSize)size
                    toBuffer:(id<MTLBuffer>)to
           destinationOffset:(NSUInteger)offset
      destinationBytesPerRow:(NSUInteger)row
    destinationBytesPerImage:(NSUInteger)image
                     options:(MTLBlitOption)options
{
    RECORD(x, OP_BLIT_READ, struct image_args, p);
    *p = (struct image_args){[to retain], [from retain], offset, row, image, slice, level, size, origin, options, slot};
    PUBLISH(x, OP_BLIT_READ, p);
}
- (void)copyFromTexture:(id<MTLTexture>)from
                 sourceSlice:(NSUInteger)slice
                 sourceLevel:(NSUInteger)level
                sourceOrigin:(MTLOrigin)origin
                  sourceSize:(MTLSize)size
                    toBuffer:(id<MTLBuffer>)to
           destinationOffset:(NSUInteger)offset
      destinationBytesPerRow:(NSUInteger)row
    destinationBytesPerImage:(NSUInteger)image
{
    [self copyFromTexture:from sourceSlice:slice sourceLevel:level sourceOrigin:origin sourceSize:size toBuffer:to
        destinationOffset:offset destinationBytesPerRow:row destinationBytesPerImage:image options:MTLBlitOptionNone];
}
- (void)copyFromBuffer:(id<MTLBuffer>)from
           sourceOffset:(NSUInteger)offset
               toBuffer:(id<MTLBuffer>)to
      destinationOffset:(NSUInteger)to_offset
                   size:(NSUInteger)size
{
    RECORD(x, OP_BLIT_BUFFER, struct buffer_args, p);
    *p = (struct buffer_args){[from retain], [to retain], offset, to_offset, size, slot};
    PUBLISH(x, OP_BLIT_BUFFER, p);
}
- (NSMethodSignature *)methodSignatureForSelector:(SEL)sel
{
    NSMethodSignature *s = signature_from(@protocol(MTLBlitCommandEncoder), sel);
    return s ? s : [super methodSignatureForSelector:sel];
}
- (void)forwardInvocation:(NSInvocation *)invocation { forward(x, slot ? TARGET_BLIT1 : TARGET_BLIT0, invocation); }
@end

@implementation S32CommandProxy
- (id<MTLRenderCommandEncoder>)renderCommandEncoderWithDescriptor:(MTLRenderPassDescriptor *)d
{
    RECORD(x, OP_RENDER_BEGIN, struct obj_args, p);
    p->obj = [d copy];
    PUBLISH(x, OP_RENDER_BEGIN, p);
    return x->render_proxy;
}
- (id<MTLBlitCommandEncoder>)blitCommandEncoder
{
    size_t need;
    uint8_t *at = reserve(x, sizeof(int), &need);
    *(int *)(at + sizeof(struct header)) = slot;
    publish(x, at, OP_BLIT_BEGIN, need);
    return x->blit_proxies[slot];
}
- (void)encodeSignalEvent:(id<MTLEvent>)event value:(uint64_t)value { put_obj(x, OP_SIGNAL, event, (NSUInteger)slot, (NSUInteger)value); }
- (void)encodeWaitForEvent:(id<MTLEvent>)event value:(uint64_t)value { put_obj(x, OP_WAIT, event, (NSUInteger)slot, (NSUInteger)value); }
- (void)addCompletedHandler:(MTLCommandBufferHandler)handler
{
    id held = [handler copy];
    put_obj(x, OP_COMPLETED, held, (NSUInteger)slot, 0);
    [held release];
}
- (void)commit { put_obj(x, OP_COMMIT, nil, (NSUInteger)slot, 0); }
- (void)presentDrawable:(id<MTLDrawable>)drawable { put_obj(x, OP_PRESENT, drawable, (NSUInteger)slot, 0); }
- (void)presentDrawable:(id<MTLDrawable>)drawable afterMinimumDuration:(CFTimeInterval)duration
{
    put_obj(x, OP_PRESENT, drawable, (NSUInteger)slot, (NSUInteger)(duration * 1e9));
}
- (NSMethodSignature *)methodSignatureForSelector:(SEL)sel
{
    NSMethodSignature *s = signature_from(@protocol(MTLCommandBuffer), sel);
    return s ? s : [super methodSignatureForSelector:sel];
}
- (void)forwardInvocation:(NSInvocation *)invocation { forward(x, slot ? TARGET_CMD1 : TARGET_CMD0, invocation); }
@end

static void compute(id<MTLCommandBuffer> cmd, void (^encode)(id<MTLComputeCommandEncoder> e))
{
    id<MTLComputeCommandEncoder> e = [cmd computeCommandEncoder];
    encode(e);
    [e endEncoding];
}

void mgl_encode_compute(id<MTLCommandBuffer> cmd, void (^encode)(id<MTLComputeCommandEncoder> e))
{
    if (![(id)cmd isKindOfClass:[S32CommandProxy class]]) {
        compute(cmd, encode);
        return;
    }
    S32CommandProxy *proxy = (S32CommandProxy *)cmd;
    id held = [encode copy];
    put_obj(proxy->x, OP_COMPUTE, held, (NSUInteger)proxy->slot, 0);
    [held release];
}

/* a pass that only clears */
void mgl_encode_pass(id<MTLCommandBuffer> cmd, MTLRenderPassDescriptor *d)
{
    if (![(id)cmd isKindOfClass:[S32CommandProxy class]]) {
        [[cmd renderCommandEncoderWithDescriptor:d] endEncoding];
        return;
    }
    S32CommandProxy *proxy = (S32CommandProxy *)cmd;
    id held = [d copy];
    put_obj(proxy->x, OP_PASS, held, (NSUInteger)proxy->slot, 0);
    [held release];
}

static id target_of(struct mgl_exec *x, int target)
{
    switch (target) {
    case TARGET_RENDER: return x->enc;
    case TARGET_BLIT0: return x->blit[0];
    case TARGET_BLIT1: return x->blit[1];
    case TARGET_CMD0: return x->cmd[0];
    default: return x->cmd[1];
    }
}

static int execute(struct mgl_exec *x, const struct header *h)
{
    const void *p = h + 1;
    const struct obj_args *o = p;
    switch (h->op) {
    case OP_WRAP: break;
    case OP_STOP: return 0;
    case OP_CMD_NEW: {
        int slot = *(const int *)p;
        if (!x->cmd[slot]) x->cmd[slot] = [[x->queue commandBuffer] retain];
        break;
    }
    case OP_RENDER_BEGIN:
        x->enc = [[x->cmd[0] renderCommandEncoderWithDescriptor:(MTLRenderPassDescriptor *)o->obj] retain];
        [o->obj release];
        break;
    case OP_RENDER_END:
        [x->enc endEncoding];
        [x->enc release];
        x->enc = nil;
        break;
    case OP_BLIT_BEGIN: {
        int slot = *(const int *)p;
        x->blit[slot] = [[x->cmd[slot] blitCommandEncoder] retain];
        break;
    }
    case OP_BLIT_END: {
        int slot = *(const int *)p;
        [x->blit[slot] endEncoding];
        [x->blit[slot] release];
        x->blit[slot] = nil;
        break;
    }
    case OP_BLIT_COPY: {
        const struct copy_args *a = p;
        [x->blit[a->slot] copyFromTexture:a->from
                              sourceSlice:a->slice
                              sourceLevel:a->level
                             sourceOrigin:a->origin
                               sourceSize:a->size
                                toTexture:a->to
                         destinationSlice:a->to_slice
                         destinationLevel:a->to_level
                        destinationOrigin:a->to_origin];
        [a->from release];
        [a->to release];
        break;
    }
    case OP_BLIT_MIPS:
        [x->blit[o->a] generateMipmapsForTexture:o->obj];
        [o->obj release];
        break;
    case OP_BLIT_LEVELS: {
        const struct levels_args *a = p;
        [x->blit[a->slot] copyFromTexture:a->from sourceSlice:a->slice sourceLevel:a->level toTexture:a->to
                         destinationSlice:a->to_slice destinationLevel:a->to_level sliceCount:a->slices levelCount:a->levels];
        [a->from release];
        [a->to release];
        break;
    }
    case OP_BLIT_UPLOAD: {
        const struct image_args *a = p;
        [x->blit[a->slot] copyFromBuffer:a->buffer
                            sourceOffset:a->offset
                       sourceBytesPerRow:a->row
                     sourceBytesPerImage:a->image
                              sourceSize:a->size
                               toTexture:a->texture
                        destinationSlice:a->slice
                        destinationLevel:a->level
                       destinationOrigin:a->origin
                                 options:a->options];
        [a->buffer release];
        [a->texture release];
        break;
    }
    case OP_BLIT_READ: {
        const struct image_args *a = p;
        [x->blit[a->slot] copyFromTexture:a->texture
                              sourceSlice:a->slice
                              sourceLevel:a->level
                             sourceOrigin:a->origin
                               sourceSize:a->size
                                 toBuffer:a->buffer
                        destinationOffset:a->offset
                   destinationBytesPerRow:a->row
                 destinationBytesPerImage:a->image
                                  options:a->options];
        [a->buffer release];
        [a->texture release];
        break;
    }
    case OP_BLIT_BUFFER: {
        const struct buffer_args *a = p;
        [x->blit[a->slot] copyFromBuffer:a->from sourceOffset:a->offset toBuffer:a->to destinationOffset:a->to_offset size:a->size];
        [a->from release];
        [a->to release];
        break;
    }
    case OP_BLIT_WHOLE: {
        const struct levels_args *a = p;
        [x->blit[a->slot] copyFromTexture:a->from toTexture:a->to];
        [a->from release];
        [a->to release];
        break;
    }
    case OP_STORE: {
        const NSUInteger *v = p;
        if (v[0] == STORE_COLOUR) [x->enc setColorStoreAction:(MTLStoreAction)v[1] atIndex:v[2]];
        else if (v[0] == STORE_DEPTH) [x->enc setDepthStoreAction:(MTLStoreAction)v[1]];
        else [x->enc setStencilStoreAction:(MTLStoreAction)v[1]];
        break;
    }
    case OP_WAIT:
        [x->cmd[o->a] encodeWaitForEvent:(id<MTLEvent>)o->obj value:(uint64_t)o->b];
        [o->obj release];
        break;
    case OP_COMPLETED:
        [x->cmd[o->a] addCompletedHandler:(MTLCommandBufferHandler)o->obj];
        [o->obj release];
        break;
    case OP_INVOKE: {
        const struct invoke_args *a = p;
        [a->invocation invokeWithTarget:target_of(x, a->target)];
        [a->invocation release];
        break;
    }
    case OP_PASS:
        [[x->cmd[o->a] renderCommandEncoderWithDescriptor:(MTLRenderPassDescriptor *)o->obj] endEncoding];
        [o->obj release];
        break;
    case OP_COMPUTE:
        @autoreleasepool {
            compute(x->cmd[o->a], (void (^)(id<MTLComputeCommandEncoder>))o->obj);
        }
        [o->obj release];
        break;
    case OP_SIGNAL:
        [x->cmd[o->a] encodeSignalEvent:(id<MTLEvent>)o->obj value:(uint64_t)o->b];
        [o->obj release];
        break;
    case OP_COMMIT:
        [x->cmd[o->a] commit];
        [x->cmd[o->a] release];
        x->cmd[o->a] = nil;
        break;
    case OP_PRESENT:
        if (o->b) [x->cmd[o->a] presentDrawable:(id<MTLDrawable>)o->obj afterMinimumDuration:o->b / 1e9];
        else [x->cmd[o->a] presentDrawable:(id<MTLDrawable>)o->obj];
        [o->obj release];
        break;
    case OP_PIPE:
        if (mgl_ahead_is(o->obj)) {
            id<MTLRenderPipelineState> state = mgl_ahead_state(o->obj);
            if (!(x->refused = !state)) [x->enc setRenderPipelineState:state];
        } else {
            x->refused = 0;
            [x->enc setRenderPipelineState:o->obj];
        }
        [o->obj release];
        break;
    case OP_DS:
        [x->enc setDepthStencilState:o->obj];
        [o->obj release];
        break;
    case OP_VBUF:
        [x->enc setVertexBuffer:o->obj offset:o->a atIndex:o->b];
        [o->obj release];
        break;
    case OP_FBUF:
        [x->enc setFragmentBuffer:o->obj offset:o->a atIndex:o->b];
        [o->obj release];
        break;
    case OP_VBYTES: {
        const struct bytes_args *b = p;
        [x->enc setVertexBytes:b + 1 length:b->length atIndex:b->index];
        break;
    }
    case OP_FBYTES: {
        const struct bytes_args *b = p;
        [x->enc setFragmentBytes:b + 1 length:b->length atIndex:b->index];
        break;
    }
    case OP_VTEX:
        [x->enc setVertexTexture:o->obj atIndex:o->a];
        [o->obj release];
        break;
    case OP_FTEX:
        [x->enc setFragmentTexture:o->obj atIndex:o->a];
        [o->obj release];
        break;
    case OP_VSAMP:
        [x->enc setVertexSamplerState:o->obj atIndex:o->a];
        [o->obj release];
        break;
    case OP_FSAMP:
        [x->enc setFragmentSamplerState:o->obj atIndex:o->a];
        [o->obj release];
        break;
    case OP_VIEWPORT: [x->enc setViewport:*(const MTLViewport *)p]; break;
    case OP_SCISSOR: [x->enc setScissorRect:*(const MTLScissorRect *)p]; break;
    case OP_CULL: [x->enc setCullMode:*(const MTLCullMode *)p]; break;
    case OP_WINDING: [x->enc setFrontFacingWinding:*(const MTLWinding *)p]; break;
    case OP_FILL: [x->enc setTriangleFillMode:*(const MTLTriangleFillMode *)p]; break;
    case OP_CLIP: [x->enc setDepthClipMode:*(const MTLDepthClipMode *)p]; break;
    case OP_PROVOKING: [(id<S32ProvokingVertex>)x->enc setProvokingVertexMode:*(const NSUInteger *)p]; break;
    case OP_BIAS: {
        const float *v = p;
        [x->enc setDepthBias:v[0] slopeScale:v[1] clamp:v[2]];
        break;
    }
    case OP_STENCIL2: {
        const uint32_t *v = p;
        [x->enc setStencilFrontReferenceValue:v[0] backReferenceValue:v[1]];
        break;
    }
    case OP_STENCIL1: [x->enc setStencilReferenceValue:*(const uint32_t *)p]; break;
    case OP_BLEND_COLOR: {
        const float *v = p;
        [x->enc setBlendColorRed:v[0] green:v[1] blue:v[2] alpha:v[3]];
        break;
    }
    case OP_VISIBILITY: {
        const NSUInteger *v = p;
        [x->enc setVisibilityResultMode:(MTLVisibilityResultMode)v[0] offset:v[1]];
        break;
    }
    case OP_DRAW: {
        const struct draw_args *d = p;
        if (x->refused) {
            mgl_left_out();
            break;
        }
        if (d->instances == 1 && d->base_instance == 0)
            [x->enc drawPrimitives:d->prim vertexStart:d->start vertexCount:d->count];
        else
            [x->enc drawPrimitives:d->prim
                       vertexStart:d->start
                       vertexCount:d->count
                     instanceCount:d->instances
                      baseInstance:d->base_instance];
        break;
    }
    case OP_GLCALL: {
        const struct glcall *g = p;
        struct gcall fake;
        memset(&fake, 0, sizeof(fake));
        fake.args = (uint32_t *)g->args;
        mgl_current = g->ctx;
        g->fn(&fake, g->args + g->nargs);
        break;
    }
    case OP_DRAW_INDEXED: {
        const struct draw_indexed_args *d = p;
        if (x->refused) {
            mgl_left_out();
            [d->buffer release];
            break;
        }
        if (d->instances == 1 && d->base_vertex == 0 && d->base_instance == 0)
            [x->enc drawIndexedPrimitives:d->prim
                               indexCount:d->count
                                indexType:d->type
                              indexBuffer:d->buffer
                        indexBufferOffset:d->offset];
        else
            [x->enc drawIndexedPrimitives:d->prim
                               indexCount:d->count
                                indexType:d->type
                              indexBuffer:d->buffer
                        indexBufferOffset:d->offset
                            instanceCount:d->instances
                               baseVertex:d->base_vertex
                             baseInstance:d->base_instance];
        [d->buffer release];
        break;
    }
    }
    return 1;
}

static void *worker(void *arg)
{
    struct mgl_exec *x = arg;
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    pthread_setname_np("32silicon metal encoder");
    for (;;) {
        size_t tail = atomic_load_explicit(&x->tail, memory_order_relaxed);
        size_t head = atomic_load(&x->head);
        if (tail == head) {
            uint64_t until = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) + 5000;
            while (tail == head) {
                for (int k = 0; k < 64 && tail == head; ++k) {
                    __asm__ volatile("yield");
                    head = atomic_load(&x->head);
                }
                if (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) > until) break;
            }
            if (tail == head) {
                atomic_store(&x->sleeping, 1);
                head = atomic_load(&x->head);
                if (tail == head) dispatch_semaphore_wait(x->wake, DISPATCH_TIME_FOREVER);
                atomic_store(&x->sleeping, 0);
                continue;
            }
        }
        int running = 1;
        @autoreleasepool {
            int n = 0;
            while (tail != head) {
                const struct header *h = (const struct header *)(x->ring + tail % x->size);
                running = execute(x, h);
                tail += h->size;
                if (++n % 32 == 0) {
                    atomic_store_explicit(&x->tail, tail, memory_order_release);
                    if (atomic_load(&x->producer_waiting)) dispatch_semaphore_signal(x->space);
                }
                if (!running) break;
            }
        }
        atomic_store_explicit(&x->tail, tail, memory_order_release);
        if (atomic_load(&x->producer_waiting)) dispatch_semaphore_signal(x->space);
        if (!running) break;
    }
    return NULL;
}

static void leave_proxies(struct mgl_exec *x)
{
    [x->render_proxy release];
    for (int k = 0; k < 2; ++k) [x->blit_proxies[k] release];
}

struct mgl_exec *mgl_exec_create(id<MTLCommandQueue> queue)
{
    struct mgl_exec *x = calloc(1, sizeof(*x));
    x->size = 16u << 20;
    x->ring = mmap(NULL, x->size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, S32_VM(S32_VM_GL_COMMANDS), 0);
    if (x->ring == MAP_FAILED) {
        free(x);
        return NULL;
    }
    x->queue = [queue retain];
    x->wake = dispatch_semaphore_create(0);
    x->space = dispatch_semaphore_create(0);
    S32RenderProxy *render = [[S32RenderProxy alloc] init];
    render->x = x;
    x->render_proxy = render;
    for (int k = 0; k < 2; ++k) {
        S32BlitProxy *blit = [[S32BlitProxy alloc] init];
        blit->x = x;
        blit->slot = k;
        x->blit_proxies[k] = blit;
    }
    if (pthread_create(&x->thread, NULL, worker, x) != 0) {
        munmap(x->ring, x->size);
        [x->queue release];
        leave_proxies(x);
        free(x);
        return NULL;
    }
    return x;
}

/* until the worker has done what is in the queue now; from any thread */
void mgl_exec_catch_up(struct mgl_exec *x)
{
    size_t written = atomic_load(&x->written);
    if ((ptrdiff_t)(atomic_load(&x->tail) - written) >= 0) return;
    hand_over(x);
    uint64_t start = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    while ((ptrdiff_t)(atomic_load_explicit(&x->tail, memory_order_acquire) - written) < 0) {
        if (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - start < 2000000) {
            for (int k = 0; k < 32; ++k) __asm__ volatile("yield");
        } else {
            if (atomic_load(&x->sleeping)) dispatch_semaphore_signal(x->wake);
            usleep(50);
        }
    }
}

void mgl_exec_drain(struct mgl_exec *x)
{
    if (!x) return;
    ++x->drains;
    mgl_exec_catch_up(x);
}

void mgl_exec_destroy(struct mgl_exec *x)
{
    if (!x) return;
    size_t need;
    uint8_t *at = reserve(x, 0, &need);
    publish(x, at, OP_STOP, need);
    dispatch_semaphore_signal(x->wake);
    pthread_join(x->thread, NULL);
    for (int k = 0; k < 2; ++k) {
        [x->blit[k] endEncoding];
        [x->blit[k] release];
        [x->cmd[k] release];
    }
    [x->enc endEncoding];
    [x->enc release];
    [x->queue release];
    leave_proxies(x);
    munmap(x->ring, x->size);
    dispatch_release(x->wake);
    dispatch_release(x->space);
    free(x);
}

id<MTLCommandBuffer> mgl_exec_command_buffer(struct mgl_exec *x, int slot)
{
    size_t need;
    uint8_t *at = reserve(x, sizeof(int), &need);
    *(int *)(at + sizeof(struct header)) = slot;
    publish(x, at, OP_CMD_NEW, need);
    S32CommandProxy *c = [[S32CommandProxy alloc] init];
    c->x = x;
    c->slot = slot;
    return (id<MTLCommandBuffer>)c;
}

void mgl_w_put(mgl_w_fn fn, struct gcall *c, int nargs, const void *data, size_t size)
{
    mgl_w_put_in(mgl_current, fn, c, nargs, data, size);
}

void mgl_w_put_in(struct mgl_ctx *ctx, mgl_w_fn fn, struct gcall *c, int nargs, const void *data, size_t size)
{
    struct mgl_exec *x = ctx->worker;
    if (size > (1u << 20)) {
        mgl_exec_drain(x);
        fn(c, data);
        return;
    }
    size_t need;
    uint8_t *at = reserve(x, sizeof(struct glcall) + (size_t)nargs * 4 + size, &need);
    struct glcall *g = (struct glcall *)(at + sizeof(struct header));
    g->fn = fn;
    g->ctx = ctx;
    g->nargs = (uint32_t)nargs;
    g->size = (uint32_t)size;
    for (int k = 0; k < nargs; ++k) g->args[k] = c->args[k];
    if (size == 16) memcpy(g->args + nargs, data, 16);
    else if (size) memcpy(g->args + nargs, data, size);
    publish(x, at, OP_GLCALL, need);
}

void mgl_w_drain(struct mgl_ctx *ctx)
{
    if (ctx && ctx->worker) mgl_exec_drain(ctx->worker);
}

/* grows with every call that is queued and every one that waits for the queue and then runs by itself */
size_t mgl_w_written(struct mgl_ctx *ctx) { return atomic_load_explicit(&ctx->worker->written, memory_order_relaxed) + ctx->worker->drains; }

/* the name of the buffer that the program has bound there, or 0 where that isn't known */
uint32_t mgl_w_bound(struct mgl_ctx *ctx, uint32_t target)
{
    switch (target) {
    case GL_ARRAY_BUFFER: return ctx->sh_array;
    case GL_ELEMENT_ARRAY_BUFFER: return ctx->sh_element_known ? ctx->sh_element : 0;
    case GL_UNIFORM_BUFFER: return ctx->sh_uniform;
    case GL_PIXEL_PACK_BUFFER: return ctx->sh_pack;
    case GL_PIXEL_UNPACK_BUFFER: return ctx->sh_unpack;
    case GL_COPY_READ_BUFFER: return ctx->sh_copy_read;
    case GL_COPY_WRITE_BUFFER: return ctx->sh_copy_write;
    case GL_TEXTURE_BUFFER: return ctx->sh_texture;
    default: return 0;
    }
}

static int leaving(struct mgl_share *s, uint32_t name)
{
    if (!atomic_load(&s->nleaving)) return 0;
    pthread_mutex_lock(&s->lock);
    uint32_t n = atomic_load(&s->nleaving), k = 0;
    while (k < n && s->leaving[k] != name) ++k;
    pthread_mutex_unlock(&s->lock);
    return k < n;
}

struct mgl_buffer *mgl_w_buffer(struct mgl_ctx *ctx, uint32_t target)
{
    uint32_t name = mgl_w_bound(ctx, target);
    if (!name) return NULL;
    unsigned deletes = atomic_load(&ctx->share->buffer_deletes);
    if (name == ctx->w_buffer_name && deletes == ctx->w_buffer_deletes) return ctx->w_buffer;
    while (leaving(ctx->share, name)) usleep(20);
    ctx->w_buffer = mgl_buffer_made(ctx, name);
    ctx->w_buffer_name = name;
    ctx->w_buffer_deletes = deletes;
    return ctx->w_buffer;
}

/* A program may use a texture in another context as soon as the call that updated it returns. One context of a group at a time has
   updates in its queue, and the others wait for its worker before they go on with textures. */
void mgl_w_take_updates(struct mgl_ctx *ctx, struct mgl_ctx *next)
{
    static char taking;
    struct mgl_share *s = ctx->share;
    pthread_mutex_lock(&s->updates);
    struct mgl_ctx *other = atomic_load(&s->updating);
    if (other && other != ctx) {
        atomic_store(&s->updating, (struct mgl_ctx *)&taking);
        mgl_exec_catch_up(other->worker);
    }
    if (next || other != ctx) atomic_store(&s->updating, next);
    pthread_mutex_unlock(&s->updates);
}

void mgl_w_updated(struct mgl_ctx *ctx)
{
    if (atomic_load(&ctx->share->updating) != ctx) mgl_w_take_updates(ctx, ctx);
}

void mgl_w_leaves(struct mgl_ctx *ctx)
{
    struct mgl_share *s = ctx->share;
    pthread_mutex_lock(&s->updates);
    if (atomic_load(&s->updating) == ctx) atomic_store(&s->updating, NULL);
    pthread_mutex_unlock(&s->updates);
}

static int wait_unless(int ok)
{
    if (!ok) {
        mgl_exec_drain(mgl_current->worker);
        ++mgl_current->sh_syncs;
    }
    return ok;
}

int mgl_w_pack_ok(void) { return wait_unless(mgl_current->sh_pack != 0); }
int mgl_w_unpack_ok(uint32_t pointer) { return wait_unless(mgl_current->sh_unpack != 0 || !pointer); }

/* How much of the program's memory a texture update reads from its pointer on, if the queue is to take that along: the
   program may change its pixels as soon as the call returns, and would have to wait for the worker otherwise. 0 where
   waiting is better or there is nothing to take. */
size_t mgl_w_texels(struct mgl_ctx *ctx, uint32_t w, uint32_t h, uint32_t format, uint32_t type, uint32_t pointer)
{
    enum { SIDE_MOST = 16384, BYTES_MOST = 256 << 10 };
    if (ctx->sh_unpack || ctx->sh_skip_images || type == 0x1A00 /* GL_BITMAP */ || !pointer || !w || !h || w > SIDE_MOST || h > SIDE_MOST) return 0;
    int32_t row = ctx->sh_row_length > 0 ? ctx->sh_row_length : (int32_t)w, align = ctx->sh_alignment > 0 ? ctx->sh_alignment : 1;
    int texel = mgl_pixel_size(format, type);
    if (texel <= 0 || row > SIDE_MOST || align > 8 || ctx->sh_skip_rows < 0 || ctx->sh_skip_rows > SIDE_MOST || ctx->sh_skip_pixels < 0 ||
        ctx->sh_skip_pixels > SIDE_MOST)
        return 0;
    size_t bytes = ((size_t)row * (size_t)texel + (size_t)align - 1) / (size_t)align * (size_t)align;
    size_t size = ((size_t)ctx->sh_skip_rows + h - 1) * bytes + ((size_t)ctx->sh_skip_pixels + w) * (size_t)texel;
    return size > BYTES_MOST ? 0 : size;
}

/* the worker starts on what is there, however little */
void mgl_w_kick(struct mgl_ctx *ctx)
{
    hand_over(ctx->worker);
}

/* until the worker has counted that far */
void mgl_w_wait(struct mgl_ctx *ctx, _Atomic uint32_t *count, uint32_t least)
{
    struct mgl_exec *x = ctx->worker;
    if ((int32_t)(atomic_load(count) - least) >= 0) return;
    hand_over(x);
    for (int k = 0; (int32_t)(atomic_load(count) - least) < 0; ++k) {
        if (k < 200) {
            for (int j = 0; j < 32; ++j) __asm__ volatile("yield");
            continue;
        }
        atomic_store(&x->producer_waiting, 1);
        if ((int32_t)(atomic_load(count) - least) < 0) dispatch_semaphore_wait(x->space, dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_MSEC));
        atomic_store(&x->producer_waiting, 0);
    }
}

static void shadow_store(struct mgl_ctx *ctx)
{
    for (unsigned k = 0; k < ctx->sh_nvaos; ++k)
        if (ctx->sh_vaos[k][0] == ctx->sh_vao) {
            ctx->sh_vaos[k][1] = ctx->sh_element;
            return;
        }
    unsigned slot = ctx->sh_nvaos < 32 ? ctx->sh_nvaos++ : ctx->sh_vao % 32;
    ctx->sh_vaos[slot][0] = ctx->sh_vao;
    ctx->sh_vaos[slot][1] = ctx->sh_element;
}

void mgl_w_refresh(struct mgl_ctx *ctx)
{
    ctx->sh_array = ctx->array_buffer ? ctx->array_buffer->name : 0;
    ctx->sh_vao = ctx->vao ? ctx->vao->name : 0;
    ctx->sh_element = ctx->vao && ctx->vao->elements ? ctx->vao->elements->name : 0;
    ctx->sh_element_known = 1;
    ctx->sh_uniform = ctx->uniform_buffer ? ctx->uniform_buffer->name : 0;
    ctx->sh_pack = ctx->pack_buffer ? ctx->pack_buffer->name : 0;
    ctx->sh_unpack = ctx->unpack_buffer ? ctx->unpack_buffer->name : 0;
    ctx->sh_copy_read = ctx->copy_read ? ctx->copy_read->name : 0;
    ctx->sh_copy_write = ctx->copy_write ? ctx->copy_write->name : 0;
    ctx->sh_texture = ctx->texture_buffer ? ctx->texture_buffer->name : 0;
    ctx->sh_alignment = ctx->unpack_alignment;
    ctx->sh_row_length = ctx->unpack_row_length;
    ctx->sh_skip_rows = ctx->unpack_skip_rows;
    ctx->sh_skip_pixels = ctx->unpack_skip_pixels;
    ctx->sh_skip_images = ctx->unpack_skip_images;
    ctx->w_buffer_name = 0;
    shadow_store(ctx);
}

/* the program deletes buffers; the worker does it when it comes to that call, and until then nobody uses their names again */
void mgl_w_forget_buffers(struct mgl_ctx *ctx, uint32_t n, const uint32_t *names)
{
    struct mgl_share *s = ctx->share;
    pthread_mutex_lock(&s->lock);
    uint32_t count = atomic_load(&s->nleaving);
    s->leaving = realloc(s->leaving, (count + n) * sizeof(uint32_t));
    memcpy(s->leaving + count, names, n * sizeof(uint32_t));
    atomic_store(&s->nleaving, count + n);
    pthread_mutex_unlock(&s->lock);
    uint32_t *bound[] = {&ctx->sh_array, &ctx->sh_uniform, &ctx->sh_pack, &ctx->sh_unpack, &ctx->sh_copy_read, &ctx->sh_copy_write, &ctx->sh_texture};
    for (uint32_t k = 0; k < n; ++k) {
        if (!names[k]) continue;
        for (unsigned b = 0; b < sizeof(bound) / sizeof(bound[0]); ++b)
            if (*bound[b] == names[k]) *bound[b] = 0;
        if (ctx->sh_element_known && ctx->sh_element == names[k]) {
            ctx->sh_element = 0;
            shadow_store(ctx);
        }
        if (ctx->w_buffer_name == names[k]) ctx->w_buffer_name = 0;
    }
}

void mgl_w_buffers_left(struct mgl_ctx *ctx, uint32_t n, const uint32_t *names)
{
    struct mgl_share *s = ctx->share;
    pthread_mutex_lock(&s->lock);
    uint32_t count = atomic_load(&s->nleaving);
    for (uint32_t k = 0; k < n; ++k)
        for (uint32_t i = 0; i < count; ++i)
            if (s->leaving[i] == names[k]) {
                s->leaving[i] = s->leaving[--count];
                break;
            }
    atomic_store(&s->nleaving, count);
    pthread_mutex_unlock(&s->lock);
}

/* what the program's arrays read, while the worker rests */
void mgl_w_note_arrays(struct mgl_ctx *ctx)
{
    const struct mgl_vao *vaos[] = {ctx->vao, &ctx->default_vao};
    for (unsigned k = 0; k < 4 * MGL_ATTRIBS; ++k) {
        int fixed = k / MGL_ATTRIBS & 1;
        const struct mgl_attrib *a = mgl_vao_kept(vaos[k / MGL_ATTRIBS / 2], k % MGL_ATTRIBS, fixed);
        uint64_t bit = 1ull << (k % MGL_ATTRIBS + (fixed ? MGL_W_FIXED : 0));
        if (a->enabled) ctx->sh_enabled |= bit;
        if (!a->buffer && a->offset) ctx->sh_client |= bit;
    }
}

/* gl calls run on a worker from here on, whatever the context has been used for before */
void mgl_w_start(struct mgl_ctx *ctx)
{
    if (ctx->worker || !(ctx->worker = mgl_exec_create(ctx->share->queue))) return;
    mgl_w_storage(ctx);
    ctx->sh_enabled = ctx->sh_client = 0;
    ctx->sh_nvaos = 0;
    mgl_w_note_arrays(ctx);
    mgl_w_refresh(ctx);
}

static void demote(struct mgl_ctx *ctx, const char *why)
{
    mgl_exec_drain(ctx->worker);
    ctx->worker_off = 1;
    mgl_log("context leaves the gl worker thread: %s", why);
}

void mgl_w_leave(struct mgl_ctx *ctx, const char *why)
{
    if (!ctx->worker) return;
    if (!ctx->worker_off) demote(ctx, why);
    ctx->w_rest = 0;
}

void mgl_w_note_buffer(uint32_t target, uint32_t name)
{
    struct mgl_ctx *ctx = mgl_current;
    if (target == GL_ARRAY_BUFFER) {
        ctx->sh_array = name;
    } else if (target == GL_ELEMENT_ARRAY_BUFFER) {
        ctx->sh_element = name;
        ctx->sh_element_known = 1;
        shadow_store(ctx);
    } else {
        switch (target) {
        case GL_UNIFORM_BUFFER: ctx->sh_uniform = name; break;
        case GL_PIXEL_PACK_BUFFER: ctx->sh_pack = name; break;
        case GL_PIXEL_UNPACK_BUFFER: ctx->sh_unpack = name; break;
        case GL_COPY_READ_BUFFER: ctx->sh_copy_read = name; break;
        case GL_COPY_WRITE_BUFFER: ctx->sh_copy_write = name; break;
        case GL_TEXTURE_BUFFER: ctx->sh_texture = name; break;
        default: break;
        }
    }
}

void mgl_w_note_indexed(uint32_t target, uint32_t index, uint32_t name)
{
    if (target == GL_UNIFORM_BUFFER && index < MGL_UNIFORM_BINDINGS) mgl_current->sh_uniform = name;
}

void mgl_w_note_store(uint32_t pname, int32_t value)
{
    struct mgl_ctx *ctx = mgl_current;
    switch (pname) {
    case GL_UNPACK_ALIGNMENT: ctx->sh_alignment = value; break;
    case GL_UNPACK_ROW_LENGTH: ctx->sh_row_length = value; break;
    case GL_UNPACK_SKIP_ROWS: ctx->sh_skip_rows = value; break;
    case GL_UNPACK_SKIP_PIXELS: ctx->sh_skip_pixels = value; break;
    case GL_UNPACK_SKIP_IMAGES: ctx->sh_skip_images = value; break;
    default: break;
    }
}

void mgl_w_note_serial(uint32_t target, uint32_t pname, uint32_t value)
{
    struct mgl_buffer *b = pname == GL_BUFFER_SERIALIZED_MODIFY_APPLE ? mgl_w_buffer(mgl_current, target) : NULL;
    if (b) b->told.unserialized = !value;
}

void mgl_w_note_vao(uint32_t name)
{
    struct mgl_ctx *ctx = mgl_current;
    ctx->sh_vao = name;
    ctx->sh_element_known = 0;
    for (unsigned k = 0; k < ctx->sh_nvaos; ++k)
        if (ctx->sh_vaos[k][0] == name) {
            ctx->sh_element = ctx->sh_vaos[k][1];
            ctx->sh_element_known = 1;
        }
}

int mgl_w_elements_ok(void)
{
    struct mgl_ctx *ctx = mgl_current;
    if (!ctx->sh_element_known) {
        mgl_exec_drain(ctx->worker);
        mgl_w_refresh(ctx);
    }
    if (ctx->sh_element) return 1;
    demote(ctx, "indices from client memory");
    return 0;
}

int mgl_w_array_ok(uint32_t index, uint32_t pointer)
{
    struct mgl_ctx *ctx = mgl_current;
    uint64_t bit = index < 64 ? 1ull << index : 0;
    if (!pointer || ctx->sh_array) {
        ctx->sh_client &= ~bit;
        return 1;
    }
    if (!bit) {
        demote(ctx, "fixed-function arrays in client memory");
        return 0;
    }
    ctx->sh_client |= bit;
    mgl_exec_drain(ctx->worker);
    return 0;
}

void mgl_w_note_enable(uint32_t index, int on)
{
    struct mgl_ctx *ctx = mgl_current;
    if (index >= 64) return;
    if (on) ctx->sh_enabled |= 1ull << index;
    else ctx->sh_enabled &= ~(1ull << index);
}

void mgl_w_note_client_unit(uint32_t unit)
{
    mgl_current->sh_client_unit = unit >= GL_TEXTURE0 ? unit - GL_TEXTURE0 : 0;
}

uint32_t mgl_w_texcoord_index(void)
{
    return MGL_W_FIXED + 8 + mgl_current->sh_client_unit;
}

void mgl_w_note_client_state(uint32_t cap, int on)
{
    uint32_t index;
    switch (cap) {
    case 0x8074 /* GL_VERTEX_ARRAY */: index = MGL_W_FIXED; break;
    case 0x8075 /* GL_NORMAL_ARRAY */: index = MGL_W_FIXED + 2; break;
    case 0x8076 /* GL_COLOR_ARRAY */: index = MGL_W_FIXED + 3; break;
    case 0x845E /* GL_SECONDARY_COLOR_ARRAY */: index = MGL_W_FIXED + 4; break;
    case 0x8457 /* GL_FOG_COORD_ARRAY */: index = MGL_W_FIXED + 5; break;
    case 0x8078 /* GL_TEXTURE_COORD_ARRAY */: index = mgl_w_texcoord_index(); break;
    default: return;
    }
    mgl_w_note_enable(index, on);
}

int mgl_w_draw_ok(void)
{
    struct mgl_ctx *ctx = mgl_current;
    if (!(ctx->sh_client & ctx->sh_enabled)) return 1;
    mgl_exec_drain(ctx->worker);
    return 0;
}

int s32_mgl_presync(void)
{
    struct mgl_ctx *ctx = mgl_current;
    mgl_w_others(ctx);
    if (!ctx || !ctx->worker || ctx->worker_off) return 0;
    mgl_exec_drain(ctx->worker);
    ++ctx->sh_syncs;
    return 1;
}

void s32_mgl_postsync(int invalidate)
{
    struct mgl_ctx *ctx = mgl_current;
    if (!ctx || !ctx->worker) return;
    if (invalidate) ctx->sh_nvaos = 0;
    mgl_w_refresh(ctx);
}

/* Loading screens wait for one gl result after another. A context that does so for a few frames makes its calls itself for a
   while, for longer each time. */
void mgl_w_frame(struct mgl_ctx *ctx)
{
    if (!ctx->worker) return;
    if (ctx->worker_off) {
        if (ctx->w_rest && !--ctx->w_rest) {
            ctx->worker_off = 0;
            ctx->sh_enabled = ctx->sh_client = 0;
            ctx->sh_nvaos = 0;
            mgl_w_note_arrays(ctx);
            mgl_w_refresh(ctx);
        }
        return;
    }
    ctx->sh_heavy = ctx->sh_syncs > 400 ? ctx->sh_heavy + 1 : 0;
    ctx->sh_syncs = 0;
    if (ctx->sh_heavy < 3) return;
    ctx->sh_heavy = 0;
    mgl_exec_drain(ctx->worker);
    ctx->worker_off = 1;
    ctx->w_rest = ctx->w_rests = ctx->w_rests ? MIN(ctx->w_rests * 2, 4096u) : 32;
}
