#ifndef MGL_TRANSFER_H
#define MGL_TRANSFER_H

#include "mgl.h"

typedef double mgl_pixel[4];

int mgl_format_integer(GLenum format);
int mgl_format_signed(MTLPixelFormat format);
int mgl_metal_integer(MTLPixelFormat format);
GLenum mgl_base_format(GLenum internal);
int mgl_same_pixels(MTLPixelFormat dst, GLenum format, GLenum type);
GLenum mgl_sized_format(GLenum internal);
int mgl_channel_bits(GLenum internal, GLenum pname);
int mgl_channel_type(GLenum internal, GLenum pname);
int mgl_unpack_row(GLenum format, GLenum type, const uint8_t *in, int w, mgl_pixel *out);
int mgl_pack_row(GLenum format, GLenum type, const mgl_pixel *in, int w, uint8_t *out);
int mgl_load_row(MTLPixelFormat format, const uint8_t *in, int w, mgl_pixel *out);
int mgl_store_row(MTLPixelFormat format, const mgl_pixel *in, int w, uint8_t *out);
void mgl_to_channels(GLenum internal, mgl_pixel *row, int w);
void mgl_from_channels(GLenum internal, mgl_pixel *row, int w);
mgl_pixel *mgl_texture_pixels(struct mgl_ctx *ctx, struct mgl_texture *t, int level, int slice, GLint x, GLint y, GLsizei w, GLsizei h);
int mgl_load_block(MTLPixelFormat format, const uint8_t *in, mgl_pixel out[16]);
int mgl_store_block(GLenum internal, MTLPixelFormat format, const mgl_pixel in[16], uint8_t *out);

#endif
