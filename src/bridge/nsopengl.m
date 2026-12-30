#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#import <AppKit/AppKit.h>
#import <QuartzCore/CALayer.h>
#import <objc/runtime.h>
#include <pthread.h>

#include "bridge.h"
#include "glcontext.h"
#include "handles.h"
#include "window.h"
#include "window_surface.h"
#include "../gmem.h"

@implementation NSOpenGLPixelFormat (S32Guest)
- (id)s32_guestInitWithAttributes:(const NSOpenGLPixelFormatAttribute *)attributes
{
    CGLError error = kCGLNoError;
    struct cgl_pf *pf = s32_cgl_choose_list((const int32_t *)attributes, &error);
    if (!pf) {
        [self release];
        return nil;
    }
    id result = [self initWithCGLPixelFormatObj:s32_cgl_pf_host(pf)];
    s32_cgl_pf_release(pf);
    return result;
}
@end

#ifdef S32_MGL
void s32_cgl_metal_view(CGLContextObj host, NSView *view, int best, int another);
void s32_cgl_metal_update(CGLContextObj host);
void s32_cgl_headless_whole(CGLContextObj host, NSView *view);
int s32_cgl_is_metal(CGLContextObj host);
void s32_cgl_set_swap_interval(CGLContextObj host, int interval);
void s32_cgl_set_backing_size(CGLContextObj host, int width, int height);
static int is_metal(NSOpenGLContext *context)
{
    return s32_cgl_is_metal([context CGLContextObj]);
}
#else
static int is_metal(NSOpenGLContext *context)
{
    (void)context;
    return 0;
}
#endif

static Class context_class;
static id (*original_init_format)(id, SEL, NSOpenGLPixelFormat *, NSOpenGLContext *);
static id (*original_init_cgl)(id, SEL, void *);

static void fill_context_ivars(const void *host, uint32_t handle)
{
    Class cls = object_getClass((id)host);
    while (cls && cls != context_class) cls = class_getSuperclass(cls);
    if (!cls) return;
    CGLContextObj cgl = [(NSOpenGLContext *)host CGLContextObj];
    gw32(handle + 8, cgl ? s32_cgl_guest_context(cgl) : 0);
}

static id refresh_handle(id context)
{
    if (context) s32_gl_forget_context([(NSOpenGLContext *)context CGLContextObj]);
    uint32_t handle = context ? handle_existing(context) : 0;
    if (handle) fill_context_ivars(context, handle);
    return context;
}

static id replacement_init_format(id self, SEL _cmd, NSOpenGLPixelFormat *format, NSOpenGLContext *share)
{
    id result = original_init_format(self, _cmd, format, share);
    if (result) s32_cgl_adopt_mgl([(NSOpenGLContext *)result CGLContextObj], [format CGLPixelFormatObj], share ? [share CGLContextObj] : NULL);
    return refresh_handle(result);
}

/* AppKit gives back the context it already has for cgl and drops the new one, whose drawable is not its to clear. */
static __thread int adopting;

static id replacement_init_cgl(id self, SEL _cmd, void *cgl)
{
    ++adopting;
    id result = original_init_cgl(self, _cmd, cgl);
    --adopting;
    return refresh_handle(result);
}

static void (*original_flush)(id, SEL);
static void (*original_set_view)(id, SEL, NSView *);
static IMP original_set_full_screen, original_set_offscreen;
static void (*original_make_current)(id, SEL);
static void (*original_clear_drawable)(id, SEL);
static id (*original_view)(id, SEL);
static void (*original_set_best)(id, SEL, BOOL);
static void (*original_update)(id, SEL);
static char attached_view;
static char headless_view;
static char told_view;
static char prepared;
static char chose_best;

static void replacement_set_best(id self, SEL _cmd, BOOL flag)
{
    objc_setAssociatedObject(self, &chose_best, @YES, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    original_set_best(self, _cmd, flag);
}

/* A program of 10.6 gets one pixel a point, and convertRectToBacking: has to say so too: for a program linked today
   AppKit's answer is the screen's scale. */
static void default_resolution(NSView *view)
{
    if (view && !objc_getAssociatedObject(view, &chose_best)) [view setWantsBestResolutionOpenGLSurface:NO];
}

static void attach_headless(NSOpenGLContext *context, NSView *view)
{
    if (pthread_main_np()) default_resolution(view);
    NSSize size = view ? [view bounds].size : NSMakeSize(640, 480);
    if (view && objc_getAssociatedObject(view, &chose_best) && [view wantsBestResolutionOpenGLSurface])
        size = [view convertSizeToBacking:size];
    if (size.width < 1 || size.height < 1) size = NSMakeSize(640, 480);
    s32_gl_attach_offscreen([context CGLContextObj], (int)size.width, (int)size.height);
#ifdef S32_MGL
    if (view) s32_cgl_headless_whole([context CGLContextObj], view);
#endif
}

static void replacement_flush(id self, SEL _cmd)
{
    (void)_cmd;
    s32_gl_present([(NSOpenGLContext *)self CGLContextObj]);
}

/* Today's AppKit takes a context to its view on the main thread only, 10.7 on any. The main thread may be
   waiting for this one, so the wait for it is short. */
static void on_main(dispatch_block_t block)
{
    if (pthread_main_np()) {
        block();
        return;
    }
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    dispatch_async(dispatch_get_main_queue(), ^{
        block();
        dispatch_semaphore_signal(done);
    });
    dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 100 * NSEC_PER_MSEC));
    dispatch_release(done);
}

static char frame_observer;
#ifdef S32_MGL
static char reshaped_size;
#endif

static void note_view_size(NSOpenGLContext *context, NSView *view)
{
    NSSize size = view ? [view convertSizeToBacking:[view bounds].size] : NSZeroSize;
    s32_gl_view_attached([context CGLContextObj], (int)lround(size.width), (int)lround(size.height));
}


static void watch_view(NSOpenGLContext *context, NSView *view)
{
    NSNotificationCenter *center = [NSNotificationCenter defaultCenter];
    NSArray *old = objc_getAssociatedObject(context, &frame_observer);
    for (id token in old) [center removeObserver:token];
    objc_setAssociatedObject(context, &frame_observer, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    if (!view) return;
    [view setPostsFrameChangedNotifications:YES];
    void (^changed)(NSNotification *) = ^(NSNotification *note) {
        (void)note;
        if (s32_headless()) attach_headless(context, view);
#ifdef S32_MGL
        else if (is_metal(context)) {
            s32_cgl_metal_update([context CGLContextObj]);
            NSValue *last = objc_getAssociatedObject(view, &reshaped_size);
            NSSize now = [view bounds].size;
            if ([view isKindOfClass:[NSOpenGLView class]] && (!last || !NSEqualSizes([last sizeValue], now))) {
                objc_setAssociatedObject(view, &reshaped_size, [NSValue valueWithSize:now], OBJC_ASSOCIATION_RETAIN_NONATOMIC);
                if (last) [(NSOpenGLView *)view reshape];
            }
        }
#endif
        else note_view_size(context, view);
    };
    id frame = [center addObserverForName:NSViewFrameDidChangeNotification object:view queue:nil usingBlock:changed];
    if (!s32_headless() && !is_metal(context)) {
        id global = [center addObserverForName:NSViewGlobalFrameDidChangeNotification object:view queue:nil usingBlock:changed];
        objc_setAssociatedObject(context, &frame_observer, @[ frame, global ], OBJC_ASSOCIATION_RETAIN_NONATOMIC);
        return;
    }
    /* AppKit says this only of views it draws OpenGL in itself. */
    __block NSRect place = [view convertRect:[view bounds] toView:nil];
    id parents = [center addObserverForName:NSViewFrameDidChangeNotification object:nil queue:nil usingBlock:^(NSNotification *note) {
        if (![view isDescendantOf:[note object]]) return;
        NSRect now = [view convertRect:[view bounds] toView:nil];
        if (NSEqualRects(now, place)) return;
        place = now;
        [[NSNotificationCenter defaultCenter] postNotificationName:NSViewGlobalFrameDidChangeNotification object:view];
    }];
    objc_setAssociatedObject(context, &frame_observer, @[ frame, parents ], OBJC_ASSOCIATION_RETAIN_NONATOMIC);
}

/* What AppKit does inside setView: when a context reaches an OpenGL view: the view's prepareOpenGL, once for each context,
   and its reshape, both with that context current. */
static void tell(NSOpenGLContext *context, NSOpenGLView *view, int prepare, int reshape)
{
    NSOpenGLContext *before = [[NSOpenGLContext currentContext] retain];
    CGLContextObj plain = before ? NULL : CGLGetCurrentContext();
    [context retain];
    [view retain];
    [context makeCurrentContext];
    if (prepare) [view prepareOpenGL];
    if (reshape) [view reshape];
    if (before) [before makeCurrentContext];
    else {
        s32_gl_changed();
        s32_gl_forget_thread_bindings();
        [NSOpenGLContext clearCurrentContext];
        if (plain) CGLSetCurrentContext(plain);
    }
    [before release];
    [view release];
    [context release];
}

static void tell_view(NSOpenGLContext *context, NSView *view)
{
    if (objc_getAssociatedObject(context, &told_view) == view) return;
    objc_setAssociatedObject(context, &told_view, view, OBJC_ASSOCIATION_ASSIGN);
    if (![view isKindOfClass:[NSOpenGLView class]]) return;
    int first = !objc_getAssociatedObject(context, &prepared);
    if (first) objc_setAssociatedObject(context, &prepared, @YES, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    tell(context, (NSOpenGLView *)view, first, 1);
}

/* A program may start all of itself in prepareOpenGL, event loop included. */
static int prepares(id view)
{
    SEL sel = @selector(prepareOpenGL);
    return [view isKindOfClass:[NSOpenGLView class]] &&
           class_getMethodImplementation(object_getClass(view), sel) != class_getMethodImplementation([NSOpenGLView class], sel);
}

/* AppKit holds the screen while it is in its setView:, so no window of the program would appear. The view is told afterwards. */
struct held {
    NSView *view;
    int prepare, reshape;
};
static struct held held;

int s32_nsopengl_hold(id view, SEL sel)
{
    if (!held.view || view != held.view || !pthread_main_np()) return 0;
    if (sel == @selector(prepareOpenGL)) held.prepare = 1;
    else if (sel == @selector(reshape)) held.reshape = 1;
    else return 0;
    return 1;
}

static struct held set_view_quietly(id self, SEL _cmd, NSView *view)
{
    struct held outer = held, now;
    held = (struct held){prepares(view) ? view : nil, 0, 0};
    @try {
        original_set_view(self, _cmd, view);
    } @finally {
        now = held;
        held = outer;
    }
    return now;
}

static char contexts_in_view;

/* Whether AppKit shows a context's drawing in a view itself. Without this file's views, nothing else marks where it lies. */
int s32_nsopengl_draws_in(NSView *view)
{
    for (NSOpenGLContext *c in (NSHashTable *)objc_getAssociatedObject(view, &contexts_in_view))
        if (original_view(c, @selector(view)) == view) return 1;
    return 0;
}

static void note_drawn_view(NSOpenGLContext *context, NSView *before, NSView *view)
{
    if (view) {
        NSHashTable *contexts = objc_getAssociatedObject(view, &contexts_in_view);
        if (!contexts) {
            contexts = [NSHashTable weakObjectsHashTable];
            objc_setAssociatedObject(view, &contexts_in_view, contexts, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
        }
        [contexts addObject:context];
    }
    NSWindow *old = [before window], *now = [view window];
    if (old && old != now) s32_window_surface_opengl_changed(old);
    if (now && before != view) s32_window_surface_opengl_changed(now);
}

static void replacement_update(id self, SEL _cmd)
{
    s32_gl_changed();
#ifdef S32_MGL
    if (!s32_headless() && is_metal(self)) {
        s32_cgl_metal_update([(NSOpenGLContext *)self CGLContextObj]);
        return;
    }
#endif
    if (!s32_headless() && !pthread_main_np()) {
        [self retain];
        dispatch_async(dispatch_get_main_queue(), ^{
            original_update(self, _cmd);
            note_view_size(self, original_view(self, @selector(view)));
            [self release];
        });
        return;
    }
    original_update(self, _cmd);
    if (!s32_headless()) {
        note_view_size(self, original_view(self, @selector(view)));
        return;
    }
    NSView *view = objc_getAssociatedObject(self, &headless_view);
    if (view) attach_headless(self, view);
}

static void leave_view(id self)
{
    watch_view(self, nil);
    objc_setAssociatedObject(self, &told_view, nil, OBJC_ASSOCIATION_ASSIGN);
    objc_setAssociatedObject(self, &attached_view, nil, OBJC_ASSOCIATION_ASSIGN);
    objc_setAssociatedObject(self, &headless_view, nil, OBJC_ASSOCIATION_ASSIGN);
}

static struct cgl_ctx *record_of(NSOpenGLContext *context)
{
    CGLContextObj host = [context CGLContextObj];
    return host && s32_cgl_guest_context(host) ? s32_cgl_from_host(host) : NULL;
}

static void replacement_set_full_screen(id self, SEL _cmd)
{
    (void)_cmd;
    struct cgl_ctx *ctx = record_of(self);
    if (!ctx) return;
    s32_gl_changed();
    leave_view(self);
    s32_cgl_attach_fullscreen(ctx, self);
}

static void replacement_set_offscreen(id self, SEL _cmd, void *base, GLsizei width, GLsizei height, GLint rowbytes)
{
    (void)_cmd;
    struct cgl_ctx *ctx = record_of(self);
    if (!ctx || !base || !h_in_guest(base) || width <= 0 || height <= 0 || rowbytes < width * 2) return;
    s32_gl_changed();
    leave_view(self);
    s32_cgl_attach_buffer(ctx, width, height, rowbytes, h2g(base));
}

static void replacement_set_view(id self, SEL _cmd, NSView *view)
{
    if (s32_cgl_is_fullscreen([(NSOpenGLContext *)self CGLContextObj]) && !s32_cgl_is_surface_view(view)) return;
    s32_gl_changed();
#ifdef S32_MGL
    if (!s32_headless() && is_metal(self)) {
        int another = objc_getAssociatedObject(self, &attached_view) != view;
        objc_setAssociatedObject(self, &attached_view, view, OBJC_ASSOCIATION_ASSIGN);
        if (view && !objc_getAssociatedObject(view, &chose_best)) on_main(^{ default_resolution(view); });
        int best = view && objc_getAssociatedObject(view, &chose_best) && [view wantsBestResolutionOpenGLSurface];
        s32_cgl_metal_view([(NSOpenGLContext *)self CGLContextObj], view, best, another);
        watch_view(self, view);
        if (view) objc_setAssociatedObject(view, &reshaped_size, [NSValue valueWithSize:[view bounds].size],
                                           OBJC_ASSOCIATION_RETAIN_NONATOMIC);
        tell_view(self, view);
        return;
    }
#endif
    if (!s32_headless()) {
        on_main(^{
            NSView *before = original_view(self, @selector(view));
            default_resolution(view);
            struct held told = set_view_quietly(self, _cmd, view);
            note_drawn_view(self, before, view);
            watch_view(self, s32_cgl_is_fullscreen([(NSOpenGLContext *)self CGLContextObj]) ? nil : view);
            note_view_size(self, view);
            if (told.prepare || told.reshape) tell(self, (NSOpenGLView *)view, told.prepare, told.reshape);
        });
        return;
    }
    objc_setAssociatedObject(self, &headless_view, view, OBJC_ASSOCIATION_ASSIGN);
    objc_setAssociatedObject(self, &attached_view, view, OBJC_ASSOCIATION_ASSIGN);
    attach_headless(self, view);
    watch_view(self, view);
    tell_view(self, view);
}

/* An OpenGL view that is displayed takes its context to itself: only the program ends the full screen. */
@implementation NSOpenGLContext (S32Guest)
- (void)s32_guestSetView:(NSView *)view
{
    s32_cgl_leave_fullscreen([self CGLContextObj], view);
    [self setView:view];
}
@end

static id replacement_view(id self, SEL _cmd)
{
    if (s32_headless() || is_metal(self)) return objc_getAssociatedObject(self, &attached_view);
    return original_view(self, _cmd);
}

static void replacement_make_current(id self, SEL _cmd)
{
    s32_gl_changed();
    s32_gl_forget_thread_bindings();
    original_make_current(self, _cmd);
    if (s32_headless() && !s32_gl_vdf_current()) {
        attach_headless(self, objc_getAssociatedObject(self, &headless_view));
    }
}

static void replacement_clear_drawable(id self, SEL _cmd)
{
    if (adopting) return;
    s32_gl_changed();
    objc_setAssociatedObject(self, &told_view, nil, OBJC_ASSOCIATION_ASSIGN);
#ifdef S32_MGL
    if (!s32_headless() && is_metal(self)) {
        s32_cgl_leave_fullscreen([(NSOpenGLContext *)self CGLContextObj], nil);
        watch_view(self, nil);
        objc_setAssociatedObject(self, &attached_view, nil, OBJC_ASSOCIATION_ASSIGN);
        s32_cgl_metal_view([(NSOpenGLContext *)self CGLContextObj], nil, 0, 0);
        return;
    }
#endif
    if (!s32_headless()) watch_view(self, nil);
    NSView *before = s32_headless() || !pthread_main_np() ? nil : [[original_view(self, @selector(view)) retain] autorelease];
    original_clear_drawable(self, _cmd);
    if (before) note_drawn_view(self, before, nil);
    if (s32_headless()) objc_setAssociatedObject(self, &attached_view, nil, OBJC_ASSOCIATION_ASSIGN);
    s32_gl_drawable_cleared([(NSOpenGLContext *)self CGLContextObj]);
}

static void (*original_set_values)(id, SEL, const GLint *, NSOpenGLContextParameter);

static void replacement_set_values(id self, SEL _cmd, const GLint *values, NSOpenGLContextParameter param)
{
#ifdef S32_MGL
    if (param == NSOpenGLContextParameterSwapInterval && values && is_metal(self))
        s32_cgl_set_swap_interval([(NSOpenGLContext *)self CGLContextObj], values[0]);
#endif
    original_set_values(self, _cmd, values, param);
#ifdef S32_MGL
    if (param == NSOpenGLContextParameterSurfaceBackingSize && values && is_metal(self))
        s32_cgl_set_backing_size([(NSOpenGLContext *)self CGLContextObj], values[0], values[1]);
#endif
}

static id (*original_view_context)(id, SEL);

static id replacement_view_context(id self, SEL _cmd)
{
    id context = original_view_context(self, _cmd);
    if (context && s32_headless() && objc_getAssociatedObject(context, &headless_view) != self &&
        !s32_cgl_is_fullscreen([(NSOpenGLContext *)context CGLContextObj])) {
        objc_setAssociatedObject(context, &headless_view, self, OBJC_ASSOCIATION_ASSIGN);
        attach_headless(context, self);
        watch_view(context, self);
    }
    return context;
}

/* Up to 10.13 a window displayed its views as it was ordered in, or in a run loop observer of its alone. Now they are
   displayed inside a commit, where no other window appears. */
static char attaching;
static int asked_to_display;

static int is_attached(NSOpenGLView *view)
{
    NSOpenGLContext *context = [view openGLContext];
    return !context || [context view] == view || s32_cgl_is_fullscreen([context CGLContextObj]);
}

static void attach(NSOpenGLView *view)
{
    if (is_attached(view)) return;
    int asked = asked_to_display;
    asked_to_display = 0;
    objc_setAssociatedObject(view, &attaching, @YES, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    @try {
        [[view openGLContext] setView:view];
        [view setNeedsDisplay:YES];
    } @finally {
        objc_setAssociatedObject(view, &attaching, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
        asked_to_display = asked;
    }
}

static void attach_below(NSView *view)
{
    if ([view isHidden]) return;
    if (prepares(view) && !objc_getAssociatedObject(view, &attaching) && !NSIsEmptyRect([view visibleRect]))
        attach((NSOpenGLView *)view);
    for (NSView *below in [[[view subviews] copy] autorelease])
        if ([below superview] == view) attach_below(below);
}

static void attach_in(NSWindow *window)
{
    NSView *top = [window contentView];
    while ([top superview]) top = [top superview];
    [window retain];
    [top retain];
    @autoreleasepool {
        attach_below(top);
    }
    [top release];
    [window release];
}

void s32_nsopengl_window_appears(NSWindow *window)
{
    if (pthread_main_np() && ![window isVisible]) attach_in(window);
}

void s32_nsopengl_display(id target, void (^display)(void))
{
    if ([target isKindOfClass:[NSWindow class]]) {
        if ([target isVisible]) attach_in(target);
    } else if ([target isKindOfClass:[NSView class]] && [[target window] isVisible] && ![target isHiddenOrHasHiddenAncestor]) {
        attach_below(target);
    }
    ++asked_to_display;
    @try {
        display();
    } @finally {
        --asked_to_display;
    }
}

static void attach_soon(NSOpenGLView *view)
{
    objc_setAssociatedObject(view, &attaching, @YES, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    CFRunLoopTimerRef timer = CFRunLoopTimerCreateWithHandler(NULL, 0, 0, 0, 0, ^(CFRunLoopTimerRef t) {
        (void)t;
        @autoreleasepool {
            objc_setAssociatedObject(view, &attaching, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
            if ([view window]) attach(view);
        }
    });
    CFRunLoopAddTimer(CFRunLoopGetMain(), timer, kCFRunLoopCommonModes);
    CFRelease(timer);
}

static void (*original_layer_display)(id, SEL);

static void replacement_layer_display(CALayer *self, SEL _cmd)
{
    id view = [self delegate];
    if (pthread_main_np() && prepares(view)) {
        if (objc_getAssociatedObject(view, &attaching)) {
            if (!asked_to_display) return;
        } else if (!is_attached(view)) {
            if (!asked_to_display) {
                attach_soon(view);
                return;
            }
            attach(view);
        }
    }
    original_layer_display(self, _cmd);
}

static void swap_method(Class cls, SEL selector, IMP replacement, void *original)
{
    Method method = class_getInstanceMethod(cls, selector);
    if (!method) return;
    *(IMP *)original = method_setImplementation(method, replacement);
}

__attribute__((constructor)) static void install_nsopengl_hooks(void)
{
    Class cls = objc_getClass("NSOpenGLContext");
    if (!cls) return;
    context_class = cls;
    handle_set_layout_provider(fill_context_ivars);
    swap_method(cls, @selector(initWithFormat:shareContext:), (IMP)replacement_init_format, &original_init_format);
    swap_method(cls, @selector(initWithCGLContextObj:), (IMP)replacement_init_cgl, &original_init_cgl);
    swap_method(cls, @selector(flushBuffer), (IMP)replacement_flush, &original_flush);
    swap_method(cls, @selector(setView:), (IMP)replacement_set_view, &original_set_view);
    swap_method(cls, @selector(setFullScreen), (IMP)replacement_set_full_screen, &original_set_full_screen);
    swap_method(cls, @selector(setOffScreen:width:height:rowbytes:), (IMP)replacement_set_offscreen, &original_set_offscreen);
    swap_method(cls, @selector(makeCurrentContext), (IMP)replacement_make_current, &original_make_current);
    swap_method(cls, @selector(clearDrawable), (IMP)replacement_clear_drawable, &original_clear_drawable);
    swap_method(cls, @selector(view), (IMP)replacement_view, &original_view);
    swap_method(cls, @selector(update), (IMP)replacement_update, &original_update);
    swap_method(cls, @selector(setValues:forParameter:), (IMP)replacement_set_values, &original_set_values);
    swap_method(objc_getClass("NSOpenGLView"), @selector(openGLContext), (IMP)replacement_view_context,
                &original_view_context);
    Class backing = objc_getClass("_NSOpenGLViewBackingLayer");
    if (backing) swap_method(backing, @selector(display), (IMP)replacement_layer_display, &original_layer_display);
    swap_method(objc_getClass("NSView"), @selector(setWantsBestResolutionOpenGLSurface:), (IMP)replacement_set_best,
                &original_set_best);
}
