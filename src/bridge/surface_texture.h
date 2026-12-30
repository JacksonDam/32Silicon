#ifndef S32_SURFACE_TEXTURE_H
#define S32_SURFACE_TEXTURE_H

#include "glcontext.h"

/* where a context has its picture: a framebuffer and its color buffer, 0 for the window's */
struct s32_surface_source {
    GLuint fbo;
    GLenum buffer;
    int width, height;
};

extern int s32_surface_textures; /* how many there are, and surfaces that they show, on Apple's OpenGL */

CGLError s32_surface_texture_tie(CGLContextObj reader, GLenum target, GLenum internal, struct cgl_ctx *surface);
void s32_surface_texture_show(CGLContextObj surface, const struct s32_surface_source *source);
void s32_surface_texture_gone(CGLContextObj context);
void s32_surface_texture_deleted(GLsizei count, const GLuint *names);
void s32_surface_texture_defined(GLenum target);
/* around each change of the context that is current on a thread */
void s32_surface_texture_entering(CGLContextObj host);
void s32_surface_texture_entered(void);

CGLError s32_cgl_surface_texture(struct cgl_ctx *reader, GLenum target, GLenum internal, struct cgl_ctx *surface);
struct s32_surface_source s32_cgl_surface_source(struct cgl_ctx *ctx, int here);
struct cgl_ctx *s32_cgl_from_surface_id(uint32_t id);
uint32_t s32_cgl_surface_id(struct cgl_ctx *ctx);

#endif
