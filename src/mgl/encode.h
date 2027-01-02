#ifndef S32_MGL_ENCODE_H
#define S32_MGL_ENCODE_H

#import <Metal/Metal.h>

struct mgl_exec;

struct mgl_exec *mgl_exec_create(id<MTLCommandQueue> queue);
void mgl_exec_drain(struct mgl_exec *x);
void mgl_exec_catch_up(struct mgl_exec *x);
void mgl_exec_destroy(struct mgl_exec *x);
id<MTLCommandBuffer> mgl_exec_command_buffer(struct mgl_exec *x, int slot);
void mgl_encode_pass(id<MTLCommandBuffer> cmd, MTLRenderPassDescriptor *d);
void mgl_encode_compute(id<MTLCommandBuffer> cmd, void (^encode)(id<MTLComputeCommandEncoder> e));

#endif
