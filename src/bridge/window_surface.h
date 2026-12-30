#pragma once
#include <CoreGraphics/CoreGraphics.h>

void s32_window_surface_flushed(CGContextRef context);
CGRect s32_window_surface_clip(CGContextRef context, CGRect clip);
void s32_drawing_save(CGContextRef context);
void s32_drawing_restore(CGContextRef context);
#ifdef __OBJC__
#import <AppKit/AppKit.h>
BOOL s32_window_has_surface(NSWindow *window);
void s32_window_surface_redraw(id target, const NSRect *rect);
int s32_redraw_later(id view, const NSRect *rect); /* 0 if it can be made now */
void s32_redraw_wanted(id target);                 /* before another thread displays it */
void s32_window_surface_uncover(NSView *view, const NSRect *rect);
NSGraphicsContext *s32_window_surface_beneath(NSWindow *window);
void s32_window_surface_view_draws(NSView *view, NSRect dirty);
uint32_t s32_window_surface_pixels(NSWindow *window, int32_t *row_bytes, int *width, int *height);
void s32_window_surface_opengl_changed(NSWindow *window);
void s32_window_surface_resized(NSWindow *window);
void s32_window_surface_drawn(NSWindow *window, BOOL flush, BOOL under_opengl);

struct s32_drawing {
    NSView *view;
    NSGraphicsContext *context;
    CGContextRef cg;
    CGAffineTransform base;
    int saves, locks, left, counts;
    struct s32_drawing *outer;
};
void s32_drawing_begin(struct s32_drawing *d, NSView *view);
void s32_drawing_end(struct s32_drawing *d);
BOOL s32_drawing_focus(id view, SEL sel);
#endif
