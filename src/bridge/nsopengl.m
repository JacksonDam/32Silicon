#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#import <AppKit/AppKit.h>
#import <QuartzCore/CALayer.h>
#import <objc/runtime.h>
#include <pthread.h>

#include "bridge.h"
#include "cfm.h"
#include "cgdisplay.h"
#include "cocoa_display.h"
#include "glcontext.h"
#include "handles.h"
#include "surface_texture.h"
#include "window.h"
#include "window_surface.h"
#include "../gmem.h"

struct cwindow *carbon_window_for_ns(NSWindow *ns);
NSView *carbon_guest_view_for_ns(NSWindow *ns);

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
void s32_cgl_metal_update(CGLContextObj host, NSView *view);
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
    CGLPixelFormatObj fitting = share ? s32_cgl_format_to_share([format CGLPixelFormatObj], [share CGLContextObj]) : NULL;
    NSOpenGLPixelFormat *chosen = fitting ? [[[NSOpenGLPixelFormat alloc] initWithCGLPixelFormatObj:fitting] autorelease] : format;
    if (fitting) CGLReleasePixelFormat(fitting);
    id result = original_init_format(self, _cmd, chosen, share);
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
static void (*original_clear_current)(id, SEL);
static void (*original_clear_drawable)(id, SEL);
static id (*original_view)(id, SEL);
static void (*original_set_best)(id, SEL, BOOL);
static void (*original_update)(id, SEL);
static char attached_view;
static char headless_view;
static char told_view;
static char prepared;
static char chose_best;
static NSHashTable *best_views;

static void replacement_set_best(id self, SEL _cmd, BOOL flag)
{
    objc_setAssociatedObject(self, &chose_best, @((BOOL)(flag != 0)), OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    if (flag && pthread_main_np()) {
        if (!best_views) best_views = [[NSHashTable weakObjectsHashTable] retain];
        [best_views addObject:self];
    }
    original_set_best(self, _cmd, flag && !s32_display_mode_switched());
}

static int wants_best(NSView *view)
{
    return view && [objc_getAssociatedObject(view, &chose_best) boolValue];
}

/* A mode the program switched to has one pixel a point: the display's pixels are not in it. */
void s32_gl_views_follow_mode(void)
{
    for (NSView *view in [best_views allObjects])
        if (wants_best(view)) original_set_best(view, @selector(setWantsBestResolutionOpenGLSurface:), !s32_display_mode_switched());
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
    NSSize size = view ? s32_shown_part(view).size : NSMakeSize(640, 480);
    if (wants_best(view) && !s32_display_mode_switched())
        size = [view convertSizeToBacking:size];
    else if (view)
        size = s32_view_points(view, size);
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
    s32_main_turn(^{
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

/* A window may be shown larger than the mode the program switched to. The AppKit of macOS 27 takes the size of a surface from the
   bounds of its view, which stay the mode's; others may not, so the size is given. */
static void note_view_size(NSOpenGLContext *context, NSView *view)
{
    NSSize size = view ? [view convertSizeToBacking:[view bounds].size] : NSZeroSize, mode = NSZeroSize;
    NSWindow *window = [view window];
    if (window && s32_mode_scaled(window)) mode = [view convertRect:[view bounds] toView:[window contentView]].size;
    NSView *content = carbon_window_for_ns(window) ? carbon_guest_view_for_ns(window) : nil;
    if (content && !NSEqualSizes([content bounds].size, [content frame].size)) mode = s32_view_points(view, [view bounds].size);
    s32_gl_view_attached([context CGLContextObj], view, (int)lround(size.width), (int)lround(size.height), (int)lround(mode.width), (int)lround(mode.height));
}


/* Today's AppKit moves the finished picture of a scrolled view, and there is none of an OpenGL surface. */
static void display_exposed(NSView *view, NSRect before, NSRect now)
{
    const NSRect kept = NSIntersectionRect(before, now);
    if (NSIsEmptyRect(kept)) {
        [view setNeedsDisplayInRect:now];
        return;
    }
    const NSRect parts[] = {
        NSMakeRect(NSMinX(now), NSMinY(now), NSWidth(now), NSMinY(kept) - NSMinY(now)),
        NSMakeRect(NSMinX(now), NSMaxY(kept), NSWidth(now), NSMaxY(now) - NSMaxY(kept)),
        NSMakeRect(NSMinX(now), NSMinY(kept), NSMinX(kept) - NSMinX(now), NSHeight(kept)),
        NSMakeRect(NSMaxX(kept), NSMinY(kept), NSMaxX(now) - NSMaxX(kept), NSHeight(kept)),
    };
    for (int k = 0; k < 4; ++k)
        if (!NSIsEmptyRect(parts[k])) [view setNeedsDisplayInRect:parts[k]];
}

static void watch_view(NSOpenGLContext *context, NSView *view)
{
    NSNotificationCenter *center = [NSNotificationCenter defaultCenter];
    NSArray *old = objc_getAssociatedObject(context, &frame_observer);
    for (id token in old) [center removeObserver:token];
    objc_setAssociatedObject(context, &frame_observer, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    if (!view) return;
    [view setPostsFrameChangedNotifications:YES];
    NSHashTable *watching = [NSHashTable weakObjectsHashTable]; /* the context, which would never go if this kept it */
    [watching addObject:context];
    void (^changed)(NSNotification *) = ^(NSNotification *note) {
        (void)note;
        NSOpenGLContext *context = [watching anyObject];
        if (!context) return;
        if (s32_headless()) attach_headless(context, view);
#ifdef S32_MGL
        else if (is_metal(context)) {
            s32_cgl_metal_update([context CGLContextObj], nil);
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
    __block NSRect shown = s32_shown_part(view);
    id scrolled = [center addObserverForName:NSViewBoundsDidChangeNotification object:nil queue:nil usingBlock:^(NSNotification *note) {
        NSView *clip = [note object];
        if (![clip isKindOfClass:[NSClipView class]] || ![view isDescendantOf:clip]) return;
        changed(note);
        const NSRect before = shown;
        shown = s32_shown_part(view);
        display_exposed(view, before, shown);
    }];
    if (!s32_headless() && !is_metal(context)) {
        id global = [center addObserverForName:NSViewGlobalFrameDidChangeNotification object:view queue:nil usingBlock:changed];
        objc_setAssociatedObject(context, &frame_observer, @[ frame, scrolled, global ], OBJC_ASSOCIATION_RETAIN_NONATOMIC);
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
    objc_setAssociatedObject(context, &frame_observer, @[ frame, scrolled, parents ], OBJC_ASSOCIATION_RETAIN_NONATOMIC);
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
        if (plain) {
            s32_cgl_entering(plain);
            CGLSetCurrentContext(plain);
            s32_cgl_entered();
        }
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
static Class backing_layer;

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
    /* A view that gets its context before it is displayed gets a layer that doesn't know it. */
    CALayer *layer = [view layer];
    if (prepares(view) && [layer isKindOfClass:backing_layer] && ![layer delegate]) [layer setDelegate:(id<CALayerDelegate>)view];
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

static void note_sizes(NSView *view)
{
    for (NSOpenGLContext *c in (NSHashTable *)objc_getAssociatedObject(view, &contexts_in_view))
        if (!is_metal(c) && original_view(c, @selector(view)) == view) note_view_size(c, view);
    for (NSView *inside in [view subviews]) note_sizes(inside);
}

void s32_nsopengl_window_scaled(NSWindow *window)
{
    if (!s32_headless()) note_sizes([window contentView]);
}

static void note_context(NSOpenGLContext *context, NSView *view)
{
    if (!view) return;
    NSHashTable *contexts = objc_getAssociatedObject(view, &contexts_in_view);
    if (!contexts) {
        contexts = [NSHashTable weakObjectsHashTable];
        objc_setAssociatedObject(view, &contexts_in_view, contexts, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    }
    [contexts addObject:context];
}

static void note_drawn_view(NSOpenGLContext *context, NSView *before, NSView *view)
{
    note_context(context, view);
    NSWindow *old = [before window], *now = [view window];
    if (old && old != now) s32_window_surface_opengl_changed(old);
    if (now && before != view) s32_window_surface_opengl_changed(now);
}

static void replacement_update(id self, SEL _cmd)
{
    s32_gl_changed();
#ifdef S32_MGL
    if (!s32_headless() && is_metal(self)) {
        s32_cgl_metal_update([(NSOpenGLContext *)self CGLContextObj], objc_getAssociatedObject(self, &attached_view));
        return;
    }
#endif
    if (!s32_headless() && !pthread_main_np()) {
        [self retain];
        s32_main_turn(^{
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
        note_context(self, view);
        if (view && !objc_getAssociatedObject(view, &chose_best)) on_main(^{ default_resolution(view); });
        s32_cgl_metal_view([(NSOpenGLContext *)self CGLContextObj], view, wants_best(view), another);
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
    note_context(self, view);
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
- (void)s32_guestCreateTexture:(GLenum)target fromView:(NSView *)view internalFormat:(GLenum)format
{
    NSOpenGLContext *shown = [view isKindOfClass:[NSOpenGLView class]] ? [(NSOpenGLView *)view openGLContext] : nil;
    for (NSOpenGLContext *c in (NSHashTable *)(view ? objc_getAssociatedObject(view, &contexts_in_view) : nil))
        if (!shown && [c view] == view) shown = c;
    if (shown) s32_cgl_surface_texture(record_of(self), target, format, record_of(shown));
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
    s32_cgl_entering([(NSOpenGLContext *)self CGLContextObj]);
    original_make_current(self, _cmd);
    s32_cgl_entered();
    if (!s32_headless()) s32_gl_view_entered([(NSOpenGLContext *)self CGLContextObj]);
    if (!s32_gl_vdf_current() && s32_headless()) {
        attach_headless(self, objc_getAssociatedObject(self, &headless_view));
    }
}

static void replacement_clear_current(id self, SEL _cmd)
{
    s32_gl_forget_thread_bindings();
    s32_cgl_entering(NULL);
    original_clear_current(self, _cmd);
    s32_cgl_entered();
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

static void (*original_copy)(id, SEL, NSOpenGLContext *, GLbitfield);

static void replacement_copy(id self, SEL _cmd, NSOpenGLContext *source, GLbitfield mask)
{
    struct cgl_ctx *from = record_of(source), *to = record_of(self);
    if (!from || !to) {
        original_copy(self, _cmd, source, mask);
        return;
    }
    s32_gl_changed();
    s32_cgl_copy(from, to, mask);
}

/* CGLCreatePBuffer fails on current systems, and AppKit's pixel buffers with it: here they are those of gl_more.c. */
@interface S32PixelBuffer : NSObject {
  @public
    struct s32_pbuffer *pb;
    uint32_t handle;
}
@end
@implementation S32PixelBuffer
- (void)dealloc
{
    s32_pbuffer_release(pb);
    [super dealloc];
}
@end

struct pixel_buffer_facts {
    int width, height, level;
    unsigned target, format;
};

static char pixel_buffer_key;
static IMP original_pixel_buffer;

static S32PixelBuffer *pixel_buffer(id object)
{
    return object ? objc_getAssociatedObject(object, &pixel_buffer_key) : nil;
}

static struct pixel_buffer_facts facts_of(id object)
{
    struct pixel_buffer_facts f = {0};
    S32PixelBuffer *mine = pixel_buffer(object);
    if (mine) s32_pbuffer_describe(mine->pb, &f.width, &f.height, &f.target, &f.format, &f.level);
    return f;
}

static id with_pixel_buffer(id self, uint32_t handle)
{
    struct s32_pbuffer *pb = s32_pbuffer_from_handle(handle);
    if (!pb) {
        [self release];
        return nil;
    }
    S32PixelBuffer *mine = [S32PixelBuffer new];
    mine->pb = pb;
    mine->handle = handle;
    objc_setAssociatedObject(self, &pixel_buffer_key, mine, OBJC_ASSOCIATION_RETAIN);
    [mine release];
    return self;
}

static id replacement_new_buffer(id self, SEL _cmd, GLenum target, GLenum format, GLint level, GLsizei width, GLsizei height)
{
    (void)_cmd;
    uint32_t handle = 0;
    s32_pbuffer_create(width, height, target, format, level, &handle);
    return with_pixel_buffer(self, handle);
}

static GLsizei replacement_wide(id self, SEL _cmd) { return (void)_cmd, facts_of(self).width; }
static GLsizei replacement_high(id self, SEL _cmd) { return (void)_cmd, facts_of(self).height; }
static GLenum replacement_target(id self, SEL _cmd) { return (void)_cmd, facts_of(self).target; }
static GLenum replacement_format(id self, SEL _cmd) { return (void)_cmd, facts_of(self).format; }
static GLint replacement_level(id self, SEL _cmd) { return (void)_cmd, facts_of(self).level; }

@interface NSObject (S32PixelBuffer)
@end
@implementation NSObject (S32PixelBuffer)
- (uint32_t)s32_guestPBuffer
{
    S32PixelBuffer *mine = pixel_buffer(self);
    return mine ? mine->handle : 0;
}
- (id)s32_guestInitWithPBuffer:(uint32_t)handle
{
    struct s32_pbuffer *pb = s32_pbuffer_from_handle(handle);
    if (pb) s32_pbuffer_retain(pb);
    return with_pixel_buffer(self, handle);
}
@end

static char drawn_buffer;

static void replacement_set_buffer(id self, SEL _cmd, id buffer, GLenum face, GLint level, GLint screen)
{
    (void)_cmd;
    struct cgl_ctx *ctx = record_of(self);
    S32PixelBuffer *mine = pixel_buffer(buffer);
    if (!ctx || !mine) return;
    s32_gl_changed();
    leave_view(self);
    if (!s32_pbuffer_attach(ctx, mine->pb, face, level, screen))
        objc_setAssociatedObject(self, &drawn_buffer, buffer, OBJC_ASSOCIATION_RETAIN);
}

static id attached_buffer(id self, unsigned *face, int *level)
{
    struct cgl_ctx *ctx = record_of(self);
    uint32_t handle = 0;
    int screen;
    if (ctx) s32_pbuffer_get(ctx, &handle, face, level, &screen);
    return handle ? objc_getAssociatedObject(self, &drawn_buffer) : nil;
}

static id replacement_buffer(id self, SEL _cmd)
{
    unsigned face;
    int level;
    return (void)_cmd, attached_buffer(self, &face, &level);
}

static GLenum replacement_buffer_face(id self, SEL _cmd)
{
    unsigned face = 0;
    int level;
    return (void)_cmd, attached_buffer(self, &face, &level), face;
}

static GLint replacement_buffer_level(id self, SEL _cmd)
{
    unsigned face;
    int level = 0;
    return (void)_cmd, attached_buffer(self, &face, &level), level;
}

static void replacement_buffer_image(id self, SEL _cmd, id buffer, GLenum source)
{
    (void)_cmd;
    struct cgl_ctx *ctx = record_of(self);
    S32PixelBuffer *mine = pixel_buffer(buffer);
    if (ctx && mine) s32_pbuffer_tex_image(ctx, mine->pb, source);
}

static void (*original_set_values)(id, SEL, const GLint *, NSOpenGLContextParameter);

static void replacement_set_values(id self, SEL _cmd, const GLint *values, NSOpenGLContextParameter param)
{
    if (param == 228 /* NSOpenGLCPSurfaceTexture */ && values) {
        s32_cgl_surface_texture(record_of(self), (GLenum)values[1], (GLenum)values[2], s32_cgl_from_surface_id((uint32_t)values[0]));
        return;
    }
#ifdef S32_MGL
    if (param == NSOpenGLContextParameterSwapInterval && values && is_metal(self))
        s32_cgl_set_swap_interval([(NSOpenGLContext *)self CGLContextObj], values[0]);
#endif
    if (param == NSOpenGLContextParameterSurfaceBackingSize && values && !is_metal(self) && record_of(self)) {
        s32_cgl_set_parameter(record_of(self), kCGLCPSurfaceBackingSize, values);
        return;
    }
    original_set_values(self, _cmd, values, param);
#ifdef S32_MGL
    if (param == NSOpenGLContextParameterSurfaceBackingSize && values && is_metal(self))
        s32_cgl_set_backing_size([(NSOpenGLContext *)self CGLContextObj], values[0], values[1]);
#endif
}

static void (*original_get_values)(id, SEL, GLint *, NSOpenGLContextParameter);

static void replacement_get_values(id self, SEL _cmd, GLint *values, NSOpenGLContextParameter param)
{
    if (param == NSOpenGLContextParameterSurfaceBackingSize && values && !is_metal(self) && record_of(self))
        s32_cgl_get_parameter(record_of(self), kCGLCPSurfaceBackingSize, values);
    else original_get_values(self, _cmd, values, param);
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
static char drawn;
static int asked_to_display;

static NSView *displayed[8]; /* only to compare with */
static int displaying;

int s32_nsopengl_is_displaying(NSView *view)
{
    if (!displaying || !pthread_main_np()) return 0;
    for (int k = 0; view && k < displaying && k < 8; ++k)
        if (displayed[k] == view) return 1;
    return !view;
}

static int is_attached(NSOpenGLView *view)
{
    NSOpenGLContext *context = [view openGLContext];
    return !context || [context view] == view || s32_cgl_is_fullscreen([context CGLContextObj]);
}

/* AppKit marks the layer and takes the mark off the view. */
static int is_marked(NSView *view) { return [view needsDisplay] || [[view layer] needsDisplay]; }

void s32_window_give_device(NSWindow *window)
{
    if ([window windowNumber] <= 0) [window windowRef];
}

/* Up to 10.13 AppKit locked the focus on an OpenGL view to draw it, which made the view's context current, and left it so:
   Apple's guide shows that lockFocus. Programs load their textures after they have shown the window. Today's AppKit puts the
   context back that was current before. A full screen context stays current: Equilibrio makes it so once, and its window is
   drawn again behind it. */
static void leave_current(NSView *view)
{
    if (![view isKindOfClass:[NSOpenGLView class]]) return;
    NSOpenGLContext *context = [(NSOpenGLView *)view openGLContext];
    CGLContextObj current = CGLGetCurrentContext();
    if (!context || current == [context CGLContextObj] || s32_cgl_is_fullscreen(current)) return;
    [context makeCurrentContext];
}

static void attach(NSOpenGLView *view)
{
    if (is_attached(view)) return;
    s32_window_give_device([view window]);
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

/* Only what is about to be displayed takes its context: the program may have given it to another view. */
static void attach_below(NSView *view, NSRect area, int marked)
{
    if ([view isHidden]) return;
    area = NSIntersectionRect(area, [view visibleRect]);
    if (NSIsEmptyRect(area)) return;
    if (prepares(view) && !objc_getAssociatedObject(view, &attaching) && (!marked || is_marked(view))) attach((NSOpenGLView *)view);
    for (NSView *below in [[[view subviews] copy] autorelease])
        if ([below superview] == view) attach_below(below, [view convertRect:area toView:below], marked);
}

static void attach_in(NSWindow *window, int marked)
{
    NSView *top = [window contentView];
    while ([top superview]) top = [top superview];
    [window retain];
    [top retain];
    @autoreleasepool {
        attach_below(top, [top bounds], marked);
    }
    [top release];
    [window release];
}

static void make_current_below(NSView *view)
{
    if ([view isHidden]) return;
    if ([view isKindOfClass:[NSOpenGLView class]] && !objc_getAssociatedObject(view, &drawn) && is_marked(view) &&
        !NSIsEmptyRect([view visibleRect]))
        leave_current(view);
    for (NSView *below in [[[view subviews] copy] autorelease]) make_current_below(below);
}

static void make_current_in(NSWindow *window)
{
    @autoreleasepool {
        NSView *top = [window contentView];
        while ([top superview]) top = [top superview];
        make_current_below(top);
    }
}

void s32_nsopengl_window_appears(NSWindow *window)
{
    if (!pthread_main_np() || [window isVisible]) return;
    attach_in(window, 1);
    make_current_in(window);
}

/* A view that came into a window already shown was drawn in the first pass of the run loop, before the program heard that it
   had launched. */
void s32_nsopengl_launched(void)
{
    @autoreleasepool {
        for (NSWindow *window in [[[NSApp windows] copy] autorelease]) {
            if (![window isVisible]) continue;
            attach_in(window, 1);
            make_current_in(window);
        }
    }
}

void s32_nsopengl_display(id target, const struct CGRect *area, int marked, void (^display)(void))
{
    if ([target isKindOfClass:[NSWindow class]]) {
        if ([target isVisible]) attach_in(target, marked);
    } else if ([target isKindOfClass:[NSView class]] && [[target window] isVisible] && ![target isHiddenOrHasHiddenAncestor]) {
        attach_below(target, area ? *area : [target bounds], marked);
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
    NSOpenGLContext *context = [view openGLContext];
    NSView *place = [context view];
    objc_setAssociatedObject(view, &attaching, @YES, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    CFRunLoopTimerRef timer = CFRunLoopTimerCreateWithHandler(NULL, 0, 0, 0, 0, ^(CFRunLoopTimerRef t) {
        (void)t;
        @autoreleasepool {
            objc_setAssociatedObject(view, &attaching, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
            int moved = [view openGLContext] == context && [context view] != place;
            if ([view window] && !moved) attach(view);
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
    if (!pthread_main_np() || ![view isKindOfClass:[NSOpenGLView class]]) {
        original_layer_display(self, _cmd);
        return;
    }
    CGLContextObj before = CGLGetCurrentContext();
    int outer = displaying;
    if (outer < 8) displayed[outer] = view;
    displaying = outer + 1;
    @try {
        original_layer_display(self, _cmd);
    } @finally {
        displaying = outer;
    }
    if ([view isHiddenOrHasHiddenAncestor]) return;
    if (!objc_getAssociatedObject(view, &drawn)) objc_setAssociatedObject(view, &drawn, @YES, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    /* AppKit knows only the context that was current through NSOpenGLContext, not one of CGL or AGL. */
    if (before != CGLGetCurrentContext() && s32_cgl_is_fullscreen(before)) s32_cgl_make_current(s32_cgl_from_host(before));
    leave_current(view);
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
    swap_method(object_getClass(cls), @selector(clearCurrentContext), (IMP)replacement_clear_current, &original_clear_current);
    swap_method(cls, @selector(clearDrawable), (IMP)replacement_clear_drawable, &original_clear_drawable);
    swap_method(cls, @selector(view), (IMP)replacement_view, &original_view);
    swap_method(cls, @selector(update), (IMP)replacement_update, &original_update);
    swap_method(cls, @selector(setValues:forParameter:), (IMP)replacement_set_values, &original_set_values);
    swap_method(cls, @selector(getValues:forParameter:), (IMP)replacement_get_values, &original_get_values);
    swap_method(cls, @selector(copyAttributesFromContext:withMask:), (IMP)replacement_copy, &original_copy);
    static const struct {
        const char *name;
        IMP replacement;
    } of_context[] = {
        {"setPixelBuffer:cubeMapFace:mipMapLevel:currentVirtualScreen:", (IMP)replacement_set_buffer},
        {"pixelBuffer", (IMP)replacement_buffer},
        {"pixelBufferCubeMapFace", (IMP)replacement_buffer_face},
        {"pixelBufferMipMapLevel", (IMP)replacement_buffer_level},
        {"setTextureImageToPixelBuffer:colorBuffer:", (IMP)replacement_buffer_image},
    }, of_buffer[] = {
        {"initWithTextureTarget:textureInternalFormat:textureMaxMipMapLevel:pixelsWide:pixelsHigh:", (IMP)replacement_new_buffer},
        {"pixelsWide", (IMP)replacement_wide},
        {"pixelsHigh", (IMP)replacement_high},
        {"textureTarget", (IMP)replacement_target},
        {"textureInternalFormat", (IMP)replacement_format},
        {"textureMaxMipMapLevel", (IMP)replacement_level},
    };
    for (size_t k = 0; k < sizeof(of_context) / sizeof(of_context[0]); ++k)
        swap_method(cls, sel_registerName(of_context[k].name), of_context[k].replacement, &original_pixel_buffer);
    for (size_t k = 0; k < sizeof(of_buffer) / sizeof(of_buffer[0]); ++k)
        swap_method(objc_getClass("NSOpenGLPixelBuffer"), sel_registerName(of_buffer[k].name), of_buffer[k].replacement,
                    &original_pixel_buffer);
    swap_method(objc_getClass("NSOpenGLView"), @selector(openGLContext), (IMP)replacement_view_context,
                &original_view_context);
    backing_layer = objc_getClass("_NSOpenGLViewBackingLayer");
    if (backing_layer) swap_method(backing_layer, @selector(display), (IMP)replacement_layer_display, &original_layer_display);
    swap_method(objc_getClass("NSView"), @selector(setWantsBestResolutionOpenGLSurface:), (IMP)replacement_set_best,
                &original_set_best);
}
