#ifndef S32_GLCONTEXT_H
#define S32_GLCONTEXT_H

#ifndef GL_SILENCE_DEPRECATION
#define GL_SILENCE_DEPRECATION
#endif
#include <OpenGL/OpenGL.h>
#include <stddef.h>
#include <stdint.h>

#include "window.h"

struct s32_vdf {
    GLuint fbo;
    GLuint color;
    GLuint depth;
    GLsizei width;
    GLsizei height;
    GLenum draw_mode;
    GLenum read_mode;
    GLint double_buffer;
    uint32_t offscreen_base;
    int32_t offscreen_rowbytes;
    int offscreen_color_size;
    int offscreen_left; /* the program let go of the memory, but may still draw */
    uint64_t offscreen_hash; /* of the picture last seen in the memory */
};

extern int s32_gl_vdf_live;
extern int s32_gl_iosurface_textures;

struct s32_vdf *s32_gl_vdf_current(void);
int s32_gl_offscreen_current(void);
void s32_gl_flushed(void);
void s32_gl_pass_mark(const char *what);
void s32_gl_forget_thread_bindings(void);
void s32_mgl_let_go(void);
void s32_gl_forget_context(CGLContextObj context);
void s32_gl_context_dying(CGLContextObj context, int alive);
void s32_gl_twin_stats(void);
void s32_gl_gpu_frame(void);
char *s32_gl_invariant_position(const char *text);
void s32_gl_write_png(const char *path, int w, int h, const uint8_t *rgba_bottom_up);
void s32_gl_forget_bindings(void);
void s32_gl_forget_textures(void);
void s32_gl_present_scaled(GLuint fbo, int width, int height, int shown_width, int shown_height, GLint guest[2]);
void s32_gl_present_scaled_done(const GLint guest[2]);
void s32_gl_view_attached(CGLContextObj host, NSView *view, int width, int height, int mode_width, int mode_height);
void s32_gl_view_entered(CGLContextObj host);
int s32_gl_presents_scaled(CGLContextObj host);

unsigned s32_gl_dispatch_slots(void);
const char *s32_gl_dispatch_name(unsigned slot);
uint32_t s32_gl_guest_string(const char *text);

uint32_t s32_cgl_guest_context(CGLContextObj host);
void s32_cgl_adopt_mgl(CGLContextObj host, CGLPixelFormatObj format, CGLContextObj share);
CGLContextObj s32_cgl_host_context(uint32_t guest);
int s32_gl_attach_offscreen(CGLContextObj host, int width, int height);
void s32_gl_detach_offscreen(CGLContextObj host);
void s32_gl_present(CGLContextObj host);
void s32_gl_drawable_cleared(CGLContextObj host);
void s32_gl_note_perspective(void);

struct cgl_pf;
struct cgl_ctx;

struct cgl_pf *s32_cgl_choose(const int32_t *attributes, int count, int fullscreen, int offscreen, CGLError *error);
struct cgl_pf *s32_cgl_choose_list(const int32_t *list, CGLError *error);
struct cgl_pf *s32_cgl_pf_from_handle(uint32_t handle);
uint32_t s32_cgl_pf_handle(struct cgl_pf *pf);
uint32_t s32_cgl_pf_guest(CGLPixelFormatObj host);
CGLPixelFormatObj s32_cgl_format_to_share(CGLPixelFormatObj format, CGLContextObj share);
CGLPixelFormatObj s32_cgl_pf_host(struct cgl_pf *pf);
int s32_cgl_pf_fullscreen(struct cgl_pf *pf);
void s32_cgl_pf_retain(struct cgl_pf *pf);
void s32_cgl_pf_release(struct cgl_pf *pf);
GLint s32_cgl_describe(struct cgl_pf *pf, GLint screen, int32_t attribute, CGLError *error);

struct cgl_ctx *s32_cgl_create(struct cgl_pf *pf, struct cgl_ctx *share, CGLError *error);
void s32_cgl_release(struct cgl_ctx *ctx);
void s32_cgl_destroy(struct cgl_ctx *ctx);
void s32_cgl_entering(CGLContextObj host); /* before and after this thread gets another context, or none */
void s32_cgl_entered(void);
struct cgl_ctx *s32_cgl_from_guest(uint32_t guest);
uint32_t s32_cgl_new_macro_record(struct cgl_ctx *ctx);
struct cgl_ctx *s32_cgl_from_host(CGLContextObj host);
uint32_t s32_cgl_guest(struct cgl_ctx *ctx);
CGLContextObj s32_cgl_host(struct cgl_ctx *ctx);
CGLError s32_cgl_copy(struct cgl_ctx *src, struct cgl_ctx *dst, GLbitfield mask);
void *s32_cgl_user(struct cgl_ctx *ctx);
void s32_cgl_set_user(struct cgl_ctx *ctx, void *user);
CGLError s32_cgl_make_current(struct cgl_ctx *ctx);
CGLError s32_cgl_set_parameter(struct cgl_ctx *ctx, CGLContextParameter pname, const GLint *v);
CGLError s32_cgl_get_parameter(struct cgl_ctx *ctx, CGLContextParameter pname, GLint *v);
CGLError s32_cgl_enable(struct cgl_ctx *ctx, CGLContextEnable which, int on);
CGLError s32_cgl_is_enabled(struct cgl_ctx *ctx, CGLContextEnable which, GLint *v);
void s32_cgl_attach_view(struct cgl_ctx *ctx, NSView *parent, const int *rect);
void s32_cgl_attach_offscreen(struct cgl_ctx *ctx, int width, int height);
void s32_cgl_attach_pbuffer(struct cgl_ctx *ctx, int width, int height); /* of this size, whatever the surface size is */
void s32_cgl_attach_fullscreen(struct cgl_ctx *ctx, void *program); /* program: the NSOpenGLContext that was sent setFullScreen, or NULL */
int s32_cgl_is_fullscreen(CGLContextObj host);
void s32_cgl_leave_fullscreen(CGLContextObj host, NSView *view);
void s32_cgl_attach_buffer(struct cgl_ctx *ctx, int width, int height, int rowbytes, uint32_t base);
int s32_cgl_let_go_of_buffer(struct cgl_ctx *ctx);
void s32_cgl_fill_offscreen(struct cgl_ctx *ctx, GLsizei width, GLsizei height, const uint8_t *rgba);
void s32_cgl_detach(struct cgl_ctx *ctx);
void s32_cgl_update(struct cgl_ctx *ctx);
void s32_cgl_flush(struct cgl_ctx *ctx);

uint32_t s32_cgl_query_renderers(uint32_t display_mask, GLint *count);
CGLError s32_cgl_describe_renderer(uint32_t handle, GLint index, int32_t property, GLint *value);
void s32_cgl_destroy_renderers(uint32_t handle);

char *s32_arb_guard_math(const char *source, size_t size, size_t *out_size);
char *s32_arb_plain_shadow_targets(const char *source, size_t size, size_t *out_size);

void bridge_gl_register(void);
void bridge_cgl_register(void);
void bridge_agl_register(void);
void bridge_cgdisplay_register(void);
void bridge_cgimage_register(void);

#endif
