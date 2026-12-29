#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>
#import <objc/runtime.h>

#include "window_surface.h"
#include "cgdisplay.h"
#include "cocoa_display.h"
#include "objc_internal.h"
#include "window.h"
#include "../gmem.h"

#include <pthread.h>
#include <stdatomic.h>

enum { STALE_MAX = 32, HOLES_MAX = 16 };

/* What a program draws straight into a window, or into a view it locked focus on, not from drawRect:, with Quartz or QuickDraw.
   It covers what the views drew until a view draws there again. */
@interface S32WindowSurface : NSObject {
@public
    NSData *memory;
    uint32_t *pixels;
    uint32_t guest; /* the address of the pixels for the program */
    int width, height; /* in the program's points, also while the window is shown larger (cocoa_display.m) */
    NSWindow *window;
    id held; /* the window, weakly */
    NSView *view;
    CALayer *layer;
    NSGraphicsContext *own;
    NSRect stale[STALE_MAX];
    int stale_count;
    _Atomic int waiting; /* painted, and not presented yet */
    NSRect holes[HOLES_MAX]; /* where OpenGL's surfaces lie, in the content view */
    int hole_count;
    BOOL under; /* QuickDraw drew beneath an OpenGL surface, so nothing is to show */
}
@end

@interface S32WindowSurfaceView : NSView {
@public
    CALayer *shown;
}
@end

@implementation S32WindowSurfaceView
- (void)dealloc
{
    [shown release];
    [super dealloc];
}
- (NSView *)hitTest:(NSPoint)point { (void)point; return nil; }
- (BOOL)wantsUpdateLayer { return YES; }
- (void)updateLayer {}
- (CALayer *)makeBackingLayer { return shown; }
- (void)drawRect:(NSRect)dirty
{
    (void)dirty;
    CGImageRef image = (CGImageRef)[shown contents];
    if (image) CGContextDrawImage([[NSGraphicsContext currentContext] CGContext], CGRectMake(0, 0, CGImageGetWidth(image), CGImageGetHeight(image)), image);
}
- (void)setFrameSize:(NSSize)size
{
    NSSize old = [self frame].size;
    [super setFrameSize:size];
    if ([self superview] && !NSEqualSizes(old, size)) s32_window_surface_redraw([self superview], NULL);
}
- (BOOL)mouseDownCanMoveWindow { return [[self superview] mouseDownCanMoveWindow]; }
@end

struct drawn_context {
    CGContextRef context;
    S32WindowSurface *surface; /* nil once the window is gone */
    NSData *memory;
    struct drawn_context *next;
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct drawn_context *contexts;
static _Atomic int surfaces;
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
static char surface_key, screen_key;

@implementation S32WindowSurface
- (void)dealloc
{
    pthread_mutex_lock(&lock);
    for (struct drawn_context *d = contexts; d; d = d->next) {
        if (d->surface == self) d->surface = nil;
    }
    pthread_mutex_unlock(&lock);
    objc_storeWeak(&held, nil);
    [view removeFromSuperview];
    [view release];
    [layer release];
    [own release];
    [memory release];
    [super dealloc];
}
@end

static S32WindowSurface *surface_of(NSWindow *window) { return window ? objc_getAssociatedObject(window, &surface_key) : nil; }

static S32WindowSurface *surface_for(NSWindow *window)
{
    @synchronized(window) {
        S32WindowSurface *s = surface_of(window);
        if (s) return s;
        NSSize size = s32_mode_guest_frame(window).size;
        for (NSScreen *screen in [NSScreen screens]) {
            size.width = MAX(size.width, NSWidth([screen frame]));
            size.height = MAX(size.height, NSHeight([screen frame]));
        }
        s = [[[S32WindowSurface alloc] init] autorelease];
        s->width = (int)ceil(size.width);
        s->height = (int)ceil(size.height);
        uint32_t guest = gcalloc((size_t)s->height, (size_t)s->width * 4);
        if (!guest) return nil;
        s->guest = guest;
        s->pixels = g2h(guest);
        s->memory = [[NSData alloc] initWithBytesNoCopy:s->pixels length:(NSUInteger)s->width * (NSUInteger)s->height * 4
                                            deallocator:^(void *bytes, NSUInteger length) { (void)bytes; (void)length; gfree(guest); }];
        s->window = window;
        objc_storeWeak(&s->held, window);
        s->layer = [[CALayer alloc] init];
        [s->layer setMagnificationFilter:kCAFilterNearest];
        [s->layer setContentsGravity:kCAGravityBottomLeft];
        objc_setAssociatedObject(window, &surface_key, s, OBJC_ASSOCIATION_RETAIN);
        atomic_fetch_add(&surfaces, 1);
        return s;
    }
}

static void context_gone(void *info, void *data)
{
    (void)data;
    struct drawn_context *old = info;
    pthread_mutex_lock(&lock);
    for (struct drawn_context **p = &contexts; *p; p = &(*p)->next) {
        if (*p != old) continue;
        *p = old->next;
        break;
    }
    pthread_mutex_unlock(&lock);
    [old->memory release];
    free(old);
}

static NSGraphicsContext *context_for(NSWindow *window, NSView *view)
{
    S32WindowSurface *s = surface_for(window);
    struct drawn_context *d = s ? calloc(1, sizeof(*d)) : NULL;
    if (!d) return nil;
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    d->surface = s;
    d->memory = [s->memory retain];
    d->context = CGBitmapContextCreateWithData(s->pixels, (size_t)s->width, (size_t)s->height, 8, (size_t)s->width * 4, space,
        (CGBitmapInfo)kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Host, context_gone, d);
    CGColorSpaceRelease(space);
    if (!d->context) {
        [d->memory release];
        free(d);
        return nil;
    }
    pthread_mutex_lock(&lock);
    d->next = contexts;
    contexts = d;
    pthread_mutex_unlock(&lock);
    if (view) {
        NSPoint o = [view convertPoint:NSZeroPoint toView:nil], x = [view convertPoint:NSMakePoint(1, 0) toView:nil],
                y = [view convertPoint:NSMakePoint(0, 1) toView:nil];
        double scale = 1 / s32_mode_scale(window);
        CGContextScaleCTM(d->context, scale, scale);
        CGContextConcatCTM(d->context, CGAffineTransformMake(x.x - o.x, x.y - o.y, y.x - o.x, y.y - o.y, o.x, o.y));
        CGContextClipToRect(d->context, [view visibleRect]);
    }
    NSGraphicsContext *g = [NSGraphicsContext graphicsContextWithCGContext:d->context flipped:view && [view isFlipped]];
    CGContextRelease(d->context);
    objc_setAssociatedObject(g, &screen_key, @"", OBJC_ASSOCIATION_RETAIN);
    return g;
}

static void place(S32WindowSurface *s)
{
    NSView *content = [s->window contentView];
    if (!content) return;
    if (!s->view) {
        s->view = [[S32WindowSurfaceView alloc] initWithFrame:[content bounds]];
        ((S32WindowSurfaceView *)s->view)->shown = [s->layer retain];
        [s->view setWantsLayer:YES];
        [s->view setAutoresizingMask:NSViewWidthSizable | NSViewHeightSizable];
    }
    if ([s->view superview] == content && [[content subviews] lastObject] == s->view) return;
    [s->view removeFromSuperview];
    [s->view setFrame:[content bounds]];
    [content addSubview:s->view];
}

static void release_copy(void *info, const void *data, size_t size)
{
    (void)info;
    (void)size;
    free((void *)(uintptr_t)data);
}

/* A program may lock focus only to set up OpenGL, or to read the view. */
static BOOL painted(S32WindowSurface *s)
{
    if (s->view) return YES;
    NSSize size = s32_mode_guest_frame(s->window).size;
    int width = MIN((int)ceil(size.width), s->width), height = MIN((int)ceil(size.height), s->height);
    for (int y = s->height - height; y < s->height; ++y) {
        const uint32_t *row = s->pixels + (size_t)y * (size_t)s->width;
        for (int x = 0; x < width; ++x)
            if (row[x]) return YES;
    }
    return NO;
}

static BOOL shows_opengl(NSView *view) { return s32_cgl_is_surface_view(view) || s32_nsopengl_draws_in(view); }

static void find_holes(NSView *view, NSView *content, NSRect *holes, int *count)
{
    for (NSView *v in [view subviews]) {
        if ([v isHidden]) continue;
        if (!shows_opengl(v)) find_holes(v, content, holes, count);
        else if (*count < HOLES_MAX) holes[(*count)++] = [v convertRect:[v bounds] toView:content];
    }
}

/* OpenGL's surface lay over the window's buffer. */
static void cut_holes(S32WindowSurface *s, uint8_t *copy, int width, int height)
{
    NSRect holes[HOLES_MAX];
    int count = 0;
    if ([NSThread isMainThread]) {
        NSView *content = [s->window contentView];
        if (shows_opengl(content)) holes[count++] = [content bounds];
        else find_holes(content, content, holes, &count);
        pthread_mutex_lock(&lock);
        memcpy(s->holes, holes, sizeof(holes[0]) * (size_t)count);
        s->hole_count = count;
    } else {
        pthread_mutex_lock(&lock);
        count = s->hole_count;
        memcpy(holes, s->holes, sizeof(holes[0]) * (size_t)count);
    }
    pthread_mutex_unlock(&lock);
    BOOL flipped = [[s->window contentView] isFlipped];
    for (int k = 0; k < count; ++k) {
        NSRect r = NSIntersectionRect(holes[k], NSMakeRect(0, 0, width, height));
        if (NSIsEmptyRect(r)) continue;
        int left = (int)floor(NSMinX(r)), across = (int)ceil(NSMaxX(r)) - left;
        int top = (int)floor(flipped ? NSMinY(r) : height - NSMaxY(r)), end = (int)ceil(flipped ? NSMaxY(r) : height - NSMinY(r));
        for (int y = MAX(top, 0); y < MIN(end, height); ++y)
            memset(copy + ((size_t)y * (size_t)width + (size_t)left) * 4, 0, (size_t)MIN(across, width - left) * 4);
    }
}

static void present(S32WindowSurface *s)
{
    atomic_store(&s->waiting, 0);
    if (s->under || !painted(s)) return;
    if ([NSThread isMainThread]) place(s);
    else if (!s->view) dispatch_async(dispatch_get_main_queue(), ^{ place(s); });
    NSRect frame = s32_mode_guest_frame(s->window), content = [s->window contentRectForFrameRect:frame];
    int left = (int)(NSMinX(content) - NSMinX(frame)), low = (int)(NSMinY(content) - NSMinY(frame));
    int width = MIN((int)NSWidth(content), s->width - left), height = MIN((int)NSHeight(content), s->height - low);
    if (width <= 0 || height <= 0 || left < 0 || low < 0) return;
    size_t row = (size_t)width * 4;
    uint8_t *copy = malloc(row * (size_t)height);
    if (!copy) return;
    const uint32_t *from = s->pixels + (size_t)(s->height - low - height) * (size_t)s->width + left;
    for (int y = 0; y < height; ++y) {
        const uint32_t *in = from + (size_t)y * (size_t)s->width;
        uint32_t *out = (uint32_t *)(copy + (size_t)y * row);
        for (int x = 0; x < width; ++x) out[x] = in[x] && !(in[x] >> 24) ? in[x] | 0xff000000u : in[x]; /* written to the port with the spare byte 0 */
    }
    cut_holes(s, copy, width, height);
    CGDataProviderRef provider = CGDataProviderCreateWithData(NULL, copy, row * (size_t)height, release_copy);
    CGColorSpaceRef space = [[s->window colorSpace] CGColorSpace];
    if (space) CGColorSpaceRetain(space);
    else space = CGColorSpaceCreateDeviceRGB();
    CGImageRef image = CGImageCreate((size_t)width, (size_t)height, 8, 32, row, space,
        (CGBitmapInfo)kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Host, provider, NULL, false, kCGRenderingIntentDefault);
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    BOOL larger = s32_mode_scale(s->window) != 1;
    [s->layer setContentsGravity:larger ? kCAGravityResize : kCAGravityBottomLeft];
    [s->layer setMagnificationFilter:larger && !s32_display_sharp() ? kCAFilterLinear : kCAFilterNearest];
    [s->layer setContents:(id)image];
    [CATransaction commit];
    CGImageRelease(image);
    CGColorSpaceRelease(space);
    CGDataProviderRelease(provider);
}

/* Until the program flushes, 10.6 showed what was painted when the run loop next went round. */
static void present_later(S32WindowSurface *s)
{
    if (atomic_exchange(&s->waiting, 1)) return;
    dispatch_async(dispatch_get_main_queue(), ^{
        if (objc_loadWeak(&s->held) && atomic_load(&s->waiting)) present(s);
    });
}

static S32WindowSurface *surface_drawn_by(CGContextRef context)
{
    S32WindowSurface *s = nil;
    pthread_mutex_lock(&lock);
    for (struct drawn_context *d = contexts; d && !s; d = d->next) {
        if (d->context == context) s = [d->surface retain];
    }
    pthread_mutex_unlock(&lock);
    return [s autorelease];
}

void s32_window_surface_flushed(CGContextRef context)
{
    if (!atomic_load_explicit(&surfaces, memory_order_relaxed)) return;
    S32WindowSurface *s = surface_drawn_by(context);
    if (!s) return;
    present(s);
    [CATransaction flush];
}

CGRect s32_window_surface_clip(CGContextRef context, CGRect clip)
{
    if (!atomic_load_explicit(&surfaces, memory_order_relaxed)) return clip;
    S32WindowSurface *s = surface_drawn_by(context);
    if (!s) return clip;
    NSSize size = s32_mode_guest_frame(s->window).size;
    CGAffineTransform back = CGAffineTransformInvert(CGContextGetCTM(context));
    return CGRectIntersection(clip, CGRectApplyAffineTransform(CGRectMake(0, 0, size.width, size.height), back));
}

BOOL s32_window_has_surface(NSWindow *window)
{
    S32WindowSurface *s = atomic_load_explicit(&surfaces, memory_order_relaxed) ? surface_of(window) : nil;
    return s && s->view;
}

static NSRect in_window(NSView *view, NSRect r)
{
    r = [view convertRect:NSIntersectionRect(r, [view visibleRect]) toView:nil];
    double scale = s32_mode_scale([view window]);
    if (scale != 1) /* 240 / 2.4 is a little more than 100 */
        r = NSInsetRect(NSMakeRect(r.origin.x / scale, r.origin.y / scale, r.size.width / scale, r.size.height / scale), .001, .001);
    return NSIntegralRect(r);
}

void s32_window_surface_redraw(id target, const NSRect *rect)
{
    if (!atomic_load_explicit(&surfaces, memory_order_relaxed)) return;
    NSView *view = [target isKindOfClass:[NSWindow class]] ? [target contentView] : target;
    S32WindowSurface *s = [view isKindOfClass:[NSView class]] ? surface_of([view window]) : nil;
    if (!s) return;
    NSRect r = in_window(view, rect ? *rect : [view bounds]);
    if (NSIsEmptyRect(r)) return;
    pthread_mutex_lock(&lock);
    if (s->stale_count < STALE_MAX) s->stale[s->stale_count++] = r;
    else s->stale[STALE_MAX - 1] = NSUnionRect(s->stale[STALE_MAX - 1], r);
    pthread_mutex_unlock(&lock);
}

static void erase(S32WindowSurface *s, NSRect r)
{
    int left = MAX((int)NSMinX(r), 0), right = MIN((int)NSMaxX(r), s->width);
    int low = MAX((int)NSMinY(r), 0), high = MIN((int)NSMaxY(r), s->height);
    for (int y = low; left < right && y < high; ++y)
        memset(s->pixels + (size_t)(s->height - 1 - y) * (size_t)s->width + left, 0, (size_t)(right - left) * 4);
}

/* An OpenGL surface came, went or moved. */
void s32_window_surface_opengl_changed(NSWindow *window)
{
    if (s32_window_has_surface(window)) present(surface_of(window));
}

/* The window is now shown larger than the program made it, or no longer. */
void s32_window_surface_resized(NSWindow *window)
{
    if (s32_window_has_surface(window)) present(surface_of(window));
}

/* The part of a view that goes away, or that AppKit draws and no drawRect: of the program's announces */
void s32_window_surface_uncover(NSView *view, const NSRect *rect)
{
    if (!s32_window_has_surface([view window])) return;
    S32WindowSurface *s = surface_of([view window]);
    erase(s, in_window(view, rect ? *rect : [view bounds]));
    present_later(s);
}

/* AppKit now redraws views on its own, even for a plain lockFocus, so only what the program asked for goes away. */
void s32_window_surface_view_draws(NSView *view, NSRect dirty)
{
    if (!atomic_load_explicit(&surfaces, memory_order_relaxed)) return;
    S32WindowSurface *s = surface_of([view window]);
    CGContextRef into = s && s->stale_count ? [[NSGraphicsContext currentContext] CGContext] : NULL;
    if (!into || CGBitmapContextGetData(into)) return;
    NSRect r = in_window(view, dirty);
    int erased = 0;
    pthread_mutex_lock(&lock);
    for (int k = s->stale_count - 1; k >= 0; --k) {
        if (!NSIntersectsRect(s->stale[k], r)) continue;
        erase(s, s->stale[k]);
        s->stale[k] = s->stale[--s->stale_count];
        erased = 1;
    }
    pthread_mutex_unlock(&lock);
    if (erased) present(s);
}

/* The pixels a QuickDraw port has: the window's content from its top left corner, with the port's 0,0 there */
uint32_t s32_window_surface_pixels(NSWindow *window, int32_t *row_bytes, int *width, int *height)
{
    S32WindowSurface *s = surface_for(window);
    if (!s) return 0;
    NSRect frame = s32_mode_guest_frame(window), content = [window contentRectForFrameRect:frame];
    int left = (int)(NSMinX(content) - NSMinX(frame)), high = (int)(NSMaxY(content) - NSMinY(frame));
    int top = MAX(s->height - high, 0); /* a window taller than the screens loses its lowest rows */
    if (left < 0 || left >= s->width || high <= 0) return 0;
    *row_bytes = s->width * 4;
    *width = MIN((int)NSWidth(content), s->width - left);
    *height = MIN((int)NSHeight(content), s->height - top);
    if (*width <= 0 || *height <= 0) return 0;
    return s->guest + ((uint32_t)top * (uint32_t)s->width + (uint32_t)left) * 4;
}

void s32_window_surface_drawn(NSWindow *window, BOOL flush, BOOL under_opengl)
{
    S32WindowSurface *s = surface_of(window);
    if (!s) return;
    s->under = under_opengl;
    if (!flush) {
        present_later(s);
        return;
    }
    present(s);
    [CATransaction flush];
}

/* What a view draws after giving up the focus or taking it again inside its drawRect: went to the same window until 10.13.
   Today AppKit's second lockFocus answers with a context that is never shown, so there the view keeps the first one. */
static __thread struct s32_drawing *drawing;
static char refocuses_key;

void s32_drawing_begin(struct s32_drawing *d, NSView *view)
{
    NSGraphicsContext *context = [NSGraphicsContext currentContext];
    *d = (struct s32_drawing){view, context, [context CGContext], CGAffineTransformIdentity, 0, 0, 0, 0, drawing};
    if (d->cg) d->base = CGContextGetCTM(d->cg);
    if (s32_display_sharp() && s32_mode_scale([view window]) != 1) [context setImageInterpolation:NSImageInterpolationNone];
    d->counts = objc_getAssociatedObject(view, &refocuses_key) != nil;
    drawing = d;
}

static void drop_saves(struct s32_drawing *d)
{
    for (; d->saves > 0; --d->saves) CGContextRestoreGState(d->cg);
}

void s32_drawing_end(struct s32_drawing *d)
{
    if (d->counts) drop_saves(d);
    drawing = d->outer;
}

void s32_drawing_save(CGContextRef context)
{
    if (drawing && drawing->cg == context) ++drawing->saves;
    CGContextSaveGState(context);
}

void s32_drawing_restore(CGContextRef context)
{
    if (drawing && drawing->cg == context) {
        if (drawing->saves > 0) --drawing->saves;
        else if (drawing->counts) return;
    }
    CGContextRestoreGState(context);
}

BOOL s32_drawing_focus(id view, SEL sel)
{
    struct s32_drawing *d = drawing;
    if (!d || d->view != view || !d->cg) return NO;
    if (!d->counts) objc_setAssociatedObject(view, &refocuses_key, @"", OBJC_ASSOCIATION_RETAIN);
    d->counts = 1;
    if (sel == @selector(unlockFocus)) {
        if (d->locks) {
            --d->locks;
            s32_drawing_restore(d->cg);
        } else {
            drop_saves(d);
            d->left = 1;
        }
        return YES;
    }
    if (d->left) {
        d->left = 0;
    } else {
        ++d->locks;
        s32_drawing_save(d->cg);
    }
    [NSGraphicsContext setCurrentContext:d->context];
    CGContextConcatCTM(d->cg, CGAffineTransformConcat(d->base, CGAffineTransformInvert(CGContextGetCTM(d->cg))));
    return YES;
}

@implementation NSGraphicsContext (S32WindowSurface)
+ (id)s32_guestGraphicsContextWithWindow:(NSWindow *)window { return window ? context_for(window, nil) : nil; }

- (BOOL)s32_guestIsDrawingToScreen
{
    return objc_getAssociatedObject(self, &screen_key) ? YES : [self isDrawingToScreen];
}

- (void)s32_guestFlushGraphics
{
    [self flushGraphics];
    s32_window_surface_flushed([self CGContext]);
}
@end

struct focus {
    NSView *view;
    NSGraphicsContext *context, *beneath; /* no context when AppKit was already drawing */
    struct focus *next;
};

static __thread struct focus *focus;

static void end_focus(void)
{
    struct focus *f = focus;
    focus = f->next;
    [f->context release];
    [f->beneath release];
    free(f);
}

static BOOL under_opengl(NSView *view)
{
    if (s32_nsopengl_draws_in(view)) return YES;
    for (NSView *v in [view subviews])
        if (shows_opengl(v) && ![v isHidden] && NSContainsRect([v frame], [view visibleRect])) return YES;
    return NO;
}

static void begin_focus(NSView *view, BOOL drawing)
{
    struct focus *f = calloc(1, sizeof(*f));
    if (!f) return;
    f->view = view;
    f->next = focus;
    focus = f;
    if (drawing || ![view window] || [view isKindOfClass:[NSOpenGLView class]] || under_opengl(view)) return;
    f->context = [context_for([view window], view) retain];
    if (!f->context) return;
    f->beneath = [[NSGraphicsContext currentContext] retain];
    [NSGraphicsContext setCurrentContext:f->context];
}

/* Whether AppKit has a view drawing, rather than the program having locked focus */
static BOOL appkit_draws(void)
{
    if (![NSView focusView]) {
        while (focus) end_focus(); /* left by an exception */
        return NO;
    }
    return !focus || !focus->context;
}

/* The context to read the window with while the program has focus locked, nil otherwise */
NSGraphicsContext *s32_window_surface_beneath(NSWindow *window)
{
    S32WindowSurface *s = atomic_load_explicit(&surfaces, memory_order_relaxed) ? surface_of(window) : nil;
    if (!s) return nil;
    BOOL locked = focus && focus->context && [NSGraphicsContext currentContext] == focus->context;
    if (locked || atomic_load(&s->waiting)) present(s);
    return locked ? focus->beneath : nil;
}

@implementation NSView (S32WindowSurface)
- (void)s32_guestLockFocus
{
    BOOL drawing = appkit_draws();
    ((void (*)(id, SEL))objc_native_imp(self, @selector(lockFocus)))(self, @selector(lockFocus));
    begin_focus(self, drawing);
}

- (BOOL)s32_guestLockFocusIfCanDraw
{
    BOOL drawing = appkit_draws();
    if (!((BOOL (*)(id, SEL))objc_native_imp(self, @selector(lockFocusIfCanDraw)))(self, @selector(lockFocusIfCanDraw))) return NO;
    begin_focus(self, drawing);
    return YES;
}

- (void)s32_guestUnlockFocus
{
    if (focus && focus->view == self) {
        if (focus->context) {
            [NSGraphicsContext setCurrentContext:focus->beneath];
            S32WindowSurface *s = surface_of([self window]);
            if (s) present_later(s);
        }
        end_focus();
    }
    ((void (*)(id, SEL))objc_native_imp(self, @selector(unlockFocus)))(self, @selector(unlockFocus));
}

- (NSArray *)s32_guestSubviews
{
    NSArray *all = ((id (*)(id, SEL))objc_native_imp(self, @selector(subviews)))(self, @selector(subviews));
    if (!atomic_load_explicit(&surfaces, memory_order_relaxed)) return all;
    S32WindowSurface *s = surface_of([self window]);
    if (!s || !s->view || [s->view superview] != self) return all;
    NSMutableArray *own = [[all mutableCopy] autorelease];
    [own removeObjectIdenticalTo:s->view];
    return own;
}
@end

@implementation NSWindow (S32WindowSurface)
- (id)s32_guestGraphicsContext
{
    S32WindowSurface *s = surface_for(self);
    if (!s) return nil;
    if (!s->own) s->own = [context_for(self, nil) retain];
    return s->own;
}

- (void)s32_guestFlushWindow
{
    [self flushWindow];
    S32WindowSurface *s = surface_of(self);
    if (!s) return;
    present(s);
    [CATransaction flush];
}
@end
