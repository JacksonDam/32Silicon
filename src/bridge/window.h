#ifndef S32_WINDOW_H
#define S32_WINDOW_H

#include <stdint.h>

#ifdef __OBJC__
@class NSView;
@class NSWindow;
#else
typedef struct objc_object NSView;
typedef struct objc_object NSWindow;
#endif

int s32_headless(void);
#ifdef __OBJC__
void s32_gl_shot(const char *path);
int s32_cgl_is_fullscreen_window(NSWindow *window);
NSWindow *s32_cgl_new_fullscreen_window(void);
void s32_cgl_show_fullscreen_window(NSWindow *window);
int s32_cgl_fullscreen_contexts(void);
int s32_cgl_gone_with_picture(NSWindow *window); /* transparent while another program is in front */
void s32_cgl_show_uncovered_windows(void);
void s32_gl_views_follow_mode(void);
int s32_cgl_is_surface_view(NSView *view);
int s32_nsopengl_draws_in(NSView *view);
void s32_nsopengl_window_scaled(NSWindow *window); /* shown at another size than before */
int s32_nsopengl_hold(id view, SEL sel);
void s32_nsopengl_display(id target, const struct CGRect *area, int marked, void (^display)(void));
void s32_nsopengl_window_appears(NSWindow *window);
void s32_nsopengl_launched(void);
void s32_window_give_device(NSWindow *window);
int s32_nsopengl_is_displaying(NSView *view); /* the main thread, this OpenGL view; nil for any */
#endif
int s32_muted(void);

NSWindow *s32_window_host(uint32_t window_ref);
NSWindow *s32_cocoa_port_window(uint32_t port);
NSView *s32_window_content_view(uint32_t window_ref);
uint32_t s32_window_for_port(uint32_t port);
int s32_port_is_display(uint32_t port); /* made by CreateNewPortForCGDisplayID */
uint32_t s32_window_port(uint32_t window_ref);
int s32_window_content_size(uint32_t window_ref, int *width, int *height);
void s32_window_register_drawable_observer(uint32_t window_ref, void (*changed)(uint32_t window_ref, void *context),
                                           void *context);
void s32_window_unregister_drawable_observer(uint32_t window_ref, void (*changed)(uint32_t window_ref, void *context),
                                             void *context);

#endif
