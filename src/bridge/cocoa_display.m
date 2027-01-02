#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#import <AppKit/AppKit.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <pthread.h>

#include "bridge.h"
#include "cgdisplay.h"
#include "cocoa_display.h"
#include "objc.h"
#include "window.h"
#include "window_surface.h"
#include "../log.h"

struct cwindow *carbon_window_for_ns(NSWindow *ns);
int carbon_menu_bar_visible(void);
int carbon_windows_cover(int width, int height);
NSView *carbon_guest_view_for_ns(NSWindow *ns);
IMP objc_native_imp(id self, SEL sel);

/* A window that fills the screen of the mode the program switched to is shown over the picture of that mode: the program goes
   on seeing its frame in that mode, the content view's bounds do the scaling. The program did not ask for that size, so none
   of its code is told of it. */
@interface S32ModeWindow : NSObject {
@public
    NSRect guest, space;
    NSSize scale;
    NSView *content;
    BOOL full;
}
@end

@implementation S32ModeWindow
@end

static char placed_key;
static int busy, moving;
int s32_mode_placed;

#define NATIVE(result, self, sel, ...) ((result(*)(id, SEL, ##__VA_ARGS__))objc_native_imp(self, sel))

static S32ModeWindow *state_of(NSWindow *window)
{
    return s32_mode_placed && window ? objc_getAssociatedObject(window, &placed_key) : nil;
}

/* Another thread may ask while the main thread takes the window back. */
static NSRect guest_frame(NSWindow *window)
{
    S32ModeWindow *state = state_of(window);
    return state ? state->guest : [window frame];
}

static NSSize scale_of(NSWindow *window)
{
    S32ModeWindow *state = state_of(window);
    return state ? state->scale : NSMakeSize(1, 1);
}

NSRect s32_mode_guest_frame(NSWindow *window) { return guest_frame(window); }
NSSize s32_mode_scale(NSWindow *window) { return scale_of(window); }
int s32_mode_scaled(NSWindow *window) { return !NSEqualSizes(scale_of(window), NSMakeSize(1, 1)); }

/* The part of a view that the scroll view around it shows: an OpenGL surface covers no more than this. */
NSRect s32_shown_part(NSView *view)
{
    NSView *clip = [view superview];
    while (clip && ![clip isKindOfClass:[NSClipView class]]) clip = [clip superview];
    const NSRect all = [view bounds];
    if (!clip) return all;
    const NSRect part = NSIntersectionRect(all, [view convertRect:[clip bounds] fromView:clip]);
    return NSIsEmptyRect(part) ? all : part;
}

/* A surface is as large as its view is in the window, whatever the view's coordinates are. */
NSSize s32_view_points(NSView *view, NSSize size)
{
    NSView *content = carbon_window_for_ns([view window]) ? carbon_guest_view_for_ns([view window]) : nil;
    if (content && [view isDescendantOf:content]) return [view convertRect:(NSRect){NSZeroPoint, size} toView:content].size;
    const NSSize scale = scale_of([view window]);
    size = [view convertRect:(NSRect){NSZeroPoint, size} toView:nil].size;
    return NSMakeSize(size.width / scale.width, size.height / scale.height);
}

static BOOL on_first_screen(NSWindow *window);

static NSSize room_size(void)
{
    uint32_t w = 0, h = 0;
    s32_display_room(&w, &h);
    return NSMakeSize(w, h);
}

static NSSize mode_size(void)
{
    uint32_t w = 0, h = 0;
    s32_display_mode(&w, &h, NULL);
    return NSMakeSize(w, h);
}

static NSRect picture(void)
{
    double f[4];
    s32_display_host_frame(f);
    uint32_t w = 0, h = 0;
    s32_display_native(&w, &h);
    return NSMakeRect(f[0], h + s32_display_strip() - f[1] - f[3], f[2], f[3]);
}

static BOOL fills_mode(NSRect r)
{
    NSSize size = mode_size();
    return fabs(r.origin.x) <= 1 && fabs(r.origin.y) <= 1 && fabs(r.size.width - size.width) <= 1 &&
           fabs(r.size.height - size.height) <= 1;
}

/* Also a larger window: a real display shows the part of it that is on the screen. */
static BOOL covers_mode(NSRect r)
{
    NSSize size = mode_size();
    return NSMinX(r) <= 1 && NSMinY(r) <= 1 && NSMaxX(r) >= size.width - 1 && NSMaxY(r) >= size.height - 1;
}

static void set_frame(NSWindow *window, NSRect frame)
{
    ++busy;
    NATIVE(void, window, @selector(setFrame:display:), NSRect, BOOL)(window, @selector(setFrame:display:), frame, NO);
    --busy;
}

void s32_mode_hide(int on)
{
    moving += on ? 1 : -1;
    s32_mode_placed += on ? 1 : -1;
}

static void move(NSWindow *window, NSRect frame, NSSize bounds)
{
    NSView *content = [window contentView];
    BOOL resizes = [content autoresizesSubviews], posts = [content postsFrameChangedNotifications];
    s32_mode_hide(1);
    [content setAutoresizesSubviews:NO];
    [content setPostsFrameChangedNotifications:NO];
    set_frame(window, frame);
    [content setBoundsSize:bounds];
    [content setPostsFrameChangedNotifications:posts];
    [content setAutoresizesSubviews:resizes];
    if (posts) [[NSNotificationCenter defaultCenter] postNotificationName:NSViewFrameDidChangeNotification object:content];
    [content setNeedsDisplay:YES];
    s32_mode_hide(0);
}

int s32_mode_hides(id self, SEL sel, id argument)
{
    if (sel == @selector(frame)) {
        if ([self isKindOfClass:[NSWindow class]]) return state_of(self) != nil;
        S32ModeWindow *state = [self isKindOfClass:[NSView class]] ? state_of([(NSView *)self window]) : nil;
        return state && state->content == self;
    }
    if (!moving || !pthread_main_np()) return 0;
    if ([argument isKindOfClass:[NSNotification class]]) {
        id object = [(NSNotification *)argument object];
        return [object isKindOfClass:[NSWindow class]] || [object isKindOfClass:[NSView class]];
    }
    if (![self isKindOfClass:[NSView class]]) return 0;
    static const char *const names[] = {"setFrame", "setBounds", "setAutoresizesSubviews", "setPostsFrame", "setNeedsDisplay", "resize", "reshape", "update"};
    const char *name = sel_getName(sel);
    int found = 0;
    for (size_t k = 0; k < sizeof(names) / sizeof(names[0]) && !found; ++k) found = !strncmp(name, names[k], strlen(names[k]));
    return found;
}

void s32_mode_window_leave(NSWindow *window)
{
    S32ModeWindow *state = state_of(window);
    if (!state) return;
    [state retain];
    move(window, state->guest, [window contentRectForFrameRect:state->guest].size);
    objc_setAssociatedObject(window, &placed_key, nil, OBJC_ASSOCIATION_RETAIN);
    --s32_mode_placed;
    [state release];
    s32_window_surface_resized(window);
    s32_nsopengl_window_scaled(window);
}

/* AppKit gives such a window the size of the real display. */
static BOOL in_space(NSWindow *window) { return ([window styleMask] & NSWindowStyleMaskFullScreen) && !carbon_window_for_ns(window); }

static BOOL is_program_window(NSWindow *window)
{
    return !carbon_window_for_ns(window) && !s32_cgl_is_fullscreen_window(window) && !s32_display_is_shield(window) &&
           !([window styleMask] & NSWindowStyleMaskFullScreen);
}

int s32_mode_window_fills(NSWindow *window)
{
    return s32_display_mode_switched() && is_program_window(window) &&
           fills_mode([window contentRectForFrameRect:guest_frame(window)]);
}

static double whole(double v) { return fabs(v - round(v)) < 1e-6 ? round(v) : v; }

static void place(NSWindow *window, NSRect guest, BOOL full)
{
    if (state_of(window)) return;
    S32ModeWindow *state = [[[S32ModeWindow alloc] init] autorelease];
    NSRect to = picture(), content = [window contentRectForFrameRect:guest];
    NSSize size = mode_size();
    size = NSMakeSize(to.size.width / size.width, to.size.height / size.height);
    if (!fills_mode(content))
        to = NSMakeRect(to.origin.x + content.origin.x * size.width, to.origin.y + content.origin.y * size.height,
                        content.size.width * size.width, content.size.height * size.height);
    to.size = NSMakeSize(whole(to.size.width), whole(to.size.height)); /* AppKit rounds outwards, and 1.35 * 720 is a little more than 972 */
    to.origin = NSMakePoint(whole(to.origin.x), whole(to.origin.y));
    state->guest = guest;
    state->scale = size;
    state->full = full;
    state->content = [window contentView];
    ++s32_mode_placed;
    objc_setAssociatedObject(window, &placed_key, state, OBJC_ASSOCIATION_RETAIN);
    move(window, [window frameRectForContentRect:to], content.size);
    NSSize real = state->content ? NATIVE(NSRect, state->content, @selector(frame))(state->content, @selector(frame)).size : NSZeroSize;
    if (real.width > 0 && real.height > 0 && content.size.width > 0 && content.size.height > 0)
        state->scale = NSMakeSize(real.width / content.size.width, real.height / content.size.height);
    s32_debug("display: window %p of %.0fx%.0f is shown at %.0fx%.0f", (void *)window, guest.size.width, guest.size.height,
              to.size.width, to.size.height);
    s32_window_surface_resized(window);
    s32_nsopengl_window_scaled(window);
    s32_display_check_cover();
}

static void fill_space(NSWindow *window, NSRect real)
{
    s32_mode_window_fill(window, [window contentView]);
    if (state_of(window)) state_of(window)->space = real;
}

/* Retina Mode: the program's display ends lower than the real one until something covers it. These rectangles are from the bottom
   left of the program's. */
static NSWindow *showing, *told;
static int full_views;

static BOOL covers_desktop(NSRect r)
{
    uint32_t w = 0, h = 0;
    s32_display_desktop(&w, &h);
    return NSMinX(r) <= 1 && NSMinY(r) <= 1 && NSMaxX(r) >= w - 1.0 && NSMaxY(r) >= h - 1.0;
}

static BOOL on_other_screen(NSRect real)
{
    NSArray *screens = [NSScreen screens];
    for (NSUInteger k = 1; k < [screens count]; ++k)
        if (NSPointInRect(NSMakePoint(NSMidX(real), NSMidY(real)), [screens[k] frame])) return YES;
    return NO;
}

/* The same as s32_display_pull_in, for a window's content. What the program drags a little further stays there. */
int s32_mode_pull_in(NSWindow *window, double *x, double *y, double width, double height)
{
    if (!s32_display_lift()) return 0;
    uint32_t w = 0, h = 0, real = 0;
    s32_display_desktop(&w, &h);
    s32_display_native(NULL, &real);
    NSRect to = NSMakeRect(*x, real - *y - height, width, height);
    if (fabs(*x - (w - width) / 2) >= 24 && on_other_screen(to)) return 0;
    if (window && window != told && [window isVisible]) {
        NSRect now = [window contentRectForFrameRect:[window frame]];
        if (NSEqualSizes(now.size, to.size) && fabs(NSMinX(now) - NSMinX(to)) < 150 && fabs(NSMinY(now) - NSMinY(to)) < 150) return 0;
    }
    return s32_display_pull_in(x, y, width, height);
}

static NSRect on_desktop(NSWindow *window, NSRect content)
{
    const CGFloat lift = s32_display_lift();
    uint32_t h = 0;
    s32_display_native(NULL, &h);
    if (covers_desktop(content)) return NSOffsetRect(content, 0, -lift);
    double x = content.origin.x, y = h + lift - NSMaxY(content);
    s32_mode_pull_in(window, &x, &y, content.size.width, content.size.height);
    return NSMakeRect(x, h - y - content.size.height, content.size.width, content.size.height);
}

/* What the program gives a message that places a window. */
void s32_mode_to_desktop(NSWindow *window, SEL sel, float *to)
{
    if (!s32_display_lift()) return;
    int whole = sel == @selector(setFrame:display:) || sel == @selector(setFrame:display:animate:);
    int point = sel == @selector(setFrameOrigin:), corner = sel == @selector(setFrameTopLeftPoint:);
    if (!strncmp(sel_getName(sel), "initWithContentRect:", 20)) {
        NSRect r = on_desktop(nil, NSMakeRect(to[0], to[1], to[2], to[3]));
        to[0] = (float)r.origin.x;
        to[1] = (float)r.origin.y;
    } else if (whole || point || corner) {
        NSRect frame = NSMakeRect(to[0], to[1], whole ? to[2] : [window frame].size.width, whole ? to[3] : [window frame].size.height);
        if (corner) frame.origin.y -= frame.size.height;
        NSRect content = [window contentRectForFrameRect:frame], r = on_desktop(window, content);
        to[0] += (float)(r.origin.x - content.origin.x);
        to[1] += (float)(r.origin.y - content.origin.y);
    }
}

static void (*original_order_out)(id, SEL, id), (*original_close)(id, SEL);

static void order_out(NSWindow *self, SEL _cmd, id sender)
{
    original_order_out(self, _cmd, sender);
    s32_display_review();
}

static void close_window(NSWindow *self, SEL _cmd)
{
    NSWindow *window = [self retain];
    original_close(self, _cmd);
    [window release];
    s32_display_review();
}

int s32_mode_covered(void)
{
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        Method out = class_getInstanceMethod([NSWindow class], @selector(orderOut:)), close = class_getInstanceMethod([NSWindow class], @selector(close));
        *(IMP *)&original_order_out = method_setImplementation(out, (IMP)order_out);
        *(IMP *)&original_close = method_setImplementation(close, (IMP)close_window);
        [[NSNotificationCenter defaultCenter] addObserverForName:NSApplicationDidUnhideNotification object:nil queue:nil usingBlock:^(NSNotification *note) {
            (void)note;
            s32_display_review();
        }];
    });
    if (full_views > 0) return 1;
    if ([NSApp isHidden]) return s32_display_whole();
    const CGFloat lift = s32_display_lift();
    uint32_t w = 0, h = 0;
    s32_display_desktop(&w, &h);
    if (carbon_windows_cover((int)w, (int)h)) return 1;
    for (NSWindow *window in [NSApp windows]) {
        if ((![window isVisible] && ![window isMiniaturized] && window != showing) || s32_display_is_shield(window) ||
            s32_cgl_is_fullscreen_window(window) || carbon_window_for_ns(window)) continue;
        if (in_space(window) && on_first_screen(window)) return 1;
        S32ModeWindow *state = state_of(window);
        if (covers_desktop([window contentRectForFrameRect:state ? state->guest : NSOffsetRect([window frame], 0, lift)])) return 1;
    }
    return 0;
}

/* A view is about to fill the screen, or has left it. */
void s32_mode_view_fills(int by)
{
    full_views += by;
    s32_display_review();
}

void s32_mode_window_shows(NSWindow *window)
{
    NSWindow *before = showing;
    showing = window;
    s32_display_review();
    showing = before;
}

/* Its frame is on the program's display until this is called again, and AppKit is not to move it into the real one. */
NSWindow *s32_mode_window_told(NSWindow *window)
{
    NSWindow *before = told;
    told = window;
    return before;
}

/* The window has its frame on the program's display, and goes to the real desktop if that is what is shown now. */
void s32_mode_window_placed(NSWindow *window)
{
    NSWindow *before = told;
    told = state_of(window) ? nil : window;
    s32_display_review();
    told = before;
}

void s32_mode_window_follow(NSWindow *window)
{
    if (busy || !pthread_main_np() || !s32_display_mode_switched() || state_of(window)) return;
    if (in_space(window)) fill_space(window, s32_screen_area([window screen] ?: [[NSScreen screens] firstObject]));
    if (!is_program_window(window)) return;
    NSRect frame = [window frame];
    if (covers_mode([window contentRectForFrameRect:frame])) place(window, frame, NO);
}

/* The program sets the frame of the content view, in the mode's points. */
int s32_mode_content_moves(NSView *view, SEL sel, const float *to, void (^call)(void))
{
    NSWindow *window = [view window];
    S32ModeWindow *state = state_of(window);
    if (!state || state->content != view || moving || !pthread_main_np()) return 0;
    NSSize size = [window contentRectForFrameRect:state->guest].size;
    NSRect now = {NSZeroPoint, size}, next = now;
    if (sel != @selector(setFrameSize:)) next.origin = NSMakePoint(to[0], to[1]);
    if (sel == @selector(setFrame:)) next.size = NSMakeSize(to[2], to[3]);
    else if (sel == @selector(setFrameSize:)) next.size = NSMakeSize(to[0], to[1]);
    if (NSEqualRects(now, next)) return 1;
    BOOL full = state->full, space = in_space(window);
    NSRect real = state->space;
    s32_mode_window_leave(window);
    call();
    if (space) fill_space(window, real);
    else if (full) s32_mode_window_fill(window, view);
    else s32_mode_window_follow(window);
    return 1;
}

int s32_mode_window_spills(NSWindow *window)
{
    S32ModeWindow *state = state_of(window);
    return state && !fills_mode([window contentRectForFrameRect:state->guest]);
}

void s32_mode_window_centered(NSWindow *window)
{
    if (s32_display_lift() && pthread_main_np() && is_program_window(window)) {
        NSRect content = [window contentRectForFrameRect:[window frame]];
        NSSize size = mode_size();
        content.origin = NSMakePoint(floor((size.width - content.size.width) / 2), floor((size.height - content.size.height) / 2));
        if (covers_desktop(content)) set_frame(window, [window frameRectForContentRect:NSOffsetRect(content, 0, -s32_display_lift())]);
        return;
    }
    if (!s32_display_mode_switched() || !pthread_main_np() || !is_program_window(window)) return;
    NSRect content = [window contentRectForFrameRect:[window frame]];
    NSSize size = mode_size();
    content.origin = NSMakePoint(floor((size.width - content.size.width) / 2), floor((size.height - content.size.height) / 2));
    if (fills_mode(content)) set_frame(window, [window frameRectForContentRect:content]);
}

void s32_mode_window_fill(NSWindow *window, NSView *view)
{
    if (!window || state_of(window)) return;
    NSSize size = mode_size();
    NSRect guest = NSMakeRect(0, 0, size.width, size.height);
    if ([window contentView] == view) set_frame(window, [window frameRectForContentRect:guest]);
    else [view setFrameSize:size];
    place(window, [window frameRectForContentRect:guest], YES);
}

/* A window that would fill the new mode keeps its distance from the top of the display. Others stay at their place on the real one. */
static void keep_top(NSWindow *window, NSSize before)
{
    if (!s32_display_mode_switched() || !is_program_window(window)) return;
    NSRect frame = [window frame], content = [window contentRectForFrameRect:frame];
    if (fills_mode(content) || fabs(NSMaxY(content) - before.height) > 1) return;
    CGFloat down = mode_size().height - before.height;
    if (fills_mode(NSOffsetRect(content, 0, down))) set_frame(window, NSOffsetRect(frame, 0, down));
}

static void mode_changed(void *unused)
{
    (void)unused;
    if (!pthread_main_np()) {
        s32_main_turn(^{ mode_changed(NULL); });
        return;
    }
    static NSSize last;
    if (!last.height) {
        uint32_t w = 0, h = 0;
        s32_display_native(&w, &h);
        last = NSMakeSize(w, h);
    }
    static CGFloat last_lift = -1;
    if (last_lift < 0) {
        uint32_t h = 0;
        s32_display_desktop(NULL, &h);
        last_lift = h - last.height;
    }
    NSSize before = last;
    const CGFloat lift = s32_display_lift(), came = lift ? 0 : last_lift;
    last = room_size();
    last_lift = lift;
    s32_gl_views_follow_mode();
    for (NSWindow *window in [NSApp windows]) {
        S32ModeWindow *state = state_of(window);
        BOOL space = in_space(window);
        NSRect real = space && state ? state->space : [window frame];
        NSView *full = !space && state && state->full ? state->content : nil;
        BOOL moves = lift && (state || window == told);
        s32_mode_window_leave(window);
        if (space) {
            if (s32_display_mode_switched()) fill_space(window, real);
            else if (state) set_frame(window, real);
            continue;
        }
        NSRect up = [window contentRectForFrameRect:NSOffsetRect([window frame], 0, came)];
        if (came && is_program_window(window) && covers_desktop(up)) set_frame(window, [window frameRectForContentRect:up]);
        else keep_top(window, before);
        if (moves && !full && is_program_window(window))
            set_frame(window, [window frameRectForContentRect:on_desktop(nil, [window contentRectForFrameRect:[window frame]])]);
        if (full && s32_display_mode_switched()) s32_mode_window_fill(window, full);
        else if (full) set_frame(window, s32_screen_area([window screen] ?: [[NSScreen screens] firstObject]));
        else s32_mode_window_follow(window);
    }
}

static const NSEventMask from_mouse = NSEventMaskLeftMouseDown | NSEventMaskLeftMouseUp | NSEventMaskLeftMouseDragged | NSEventMaskRightMouseDown |
                                      NSEventMaskRightMouseUp | NSEventMaskRightMouseDragged | NSEventMaskOtherMouseDown | NSEventMaskOtherMouseUp |
                                      NSEventMaskOtherMouseDragged | NSEventMaskMouseMoved | NSEventMaskMouseEntered | NSEventMaskMouseExited |
                                      NSEventMaskScrollWheel;

static BOOL between_window_and_screen(SEL sel)
{
    return sel == @selector(convertBaseToScreen:) || sel == @selector(convertScreenToBase:) || sel == @selector(convertRectToScreen:) ||
           sel == @selector(convertRectFromScreen:);
}

static BOOL about_pixels(SEL sel)
{
    const char *name = sel_getName(sel);
    return sel == @selector(backingScaleFactor) || (!strncmp(name, "convert", 7) && strstr(name, "Backing:"));
}

static BOOL on_first_screen(NSWindow *window)
{
    NSScreen *screen = [window screen];
    return !screen || [screen isEqual:[[NSScreen screens] firstObject]];
}

static int mode_screen(NSScreen *screen)
{
    return s32_display_lift() || ((s32_display_mode_switched() || s32_display_strip() > 0) && [screen isEqual:[[NSScreen screens] firstObject]]);
}

static BOOL first_screen(NSScreen *screen) { return [screen isEqual:[[NSScreen screens] firstObject]]; }

int s32_mode_answers(id target, SEL sel)
{
    if (sel == @selector(deviceDescription)) return [target isKindOfClass:[NSScreen class]];
    int switched = s32_display_mode_switched(), full = s32_cgl_fullscreen_contexts();
    int strip = s32_display_strip() > 0, lift = s32_display_lift();
    if (!switched && !s32_mode_placed && !full && !strip && !lift) return 0;
    if (about_pixels(sel)) {
        if ([target isKindOfClass:[NSScreen class]]) return (switched || lift || s32_display_pretended()) && [target isEqual:[[NSScreen screens] firstObject]];
        if (!switched) return 0;
        return on_first_screen([target isKindOfClass:[NSView class]] ? [(NSView *)target window] : [target isKindOfClass:[NSWindow class]] ? target : nil);
    }
    if (sel == @selector(mainScreen)) return switched && target == (id)[NSScreen class];
    if ([target isKindOfClass:[NSScreen class]]) return mode_screen(target);
    if ([target isKindOfClass:[NSEvent class]]) {
        NSEventType type = [(NSEvent *)target type];
        if (type == NSEventTypePeriodic) return 0;
        NSWindow *window = [(NSEvent *)target window];
        return window ? state_of(window) || s32_cgl_is_fullscreen_window(window) || s32_display_is_shield(window) : (full || lift) && (from_mouse & NSEventMaskFromType(type)) != 0;
    }
    if ([target isKindOfClass:[NSWindow class]]) return state_of(target) || ((switched || lift) && between_window_and_screen(sel)) || (lift && sel == @selector(frame));
    if (!s32_mode_placed || ![target isKindOfClass:[NSView class]]) return 0;
    S32ModeWindow *state = state_of([(NSView *)target window]);
    return state && (sel != @selector(frame) || state->content == target);
}

static NSPoint times(NSPoint p, NSSize scale) { return NSMakePoint(p.x * scale.width, p.y * scale.height); }
static NSSize size_times(NSSize s, NSSize scale) { return NSMakeSize(s.width * scale.width, s.height * scale.height); }
static NSRect rect_times(NSRect r, NSSize scale) { return (NSRect){times(r.origin, scale), size_times(r.size, scale)}; }
static NSSize both(double scale) { return NSMakeSize(scale, scale); }
static NSSize inverse(NSSize scale) { return NSMakeSize(1 / scale.width, 1 / scale.height); }

/* A mode that was switched to has one pixel a point, whatever the real display has. */
@implementation NSScreen (S32Mode)
/* The one with the keyboard focus may be another, whose size the mode does not change. */
+ (NSScreen *)s32_modeMainScreen { return [[NSScreen screens] firstObject]; }
- (NSRect)s32_modeFrame
{
    if (!first_screen(self)) return NSOffsetRect([self frame], 0, s32_display_lift());
    NSSize size = mode_size();
    return NSMakeRect(0, 0, size.width, size.height);
}
- (NSRect)s32_modeVisibleFrame
{
    if (s32_display_lift()) {
        NSSize real = room_size();
        NSRect visible = [self visibleFrame];
        if (first_screen(self)) visible = NSIntersectionRect(visible, NSMakeRect(0, 0, real.width, real.height));
        return NSOffsetRect(visible, 0, s32_display_lift());
    }
    if (!s32_display_mode_switched()) return NSIntersectionRect([self visibleFrame], [self s32_modeFrame]);
    NSSize size = mode_size();
    return NSMakeRect(0, 0, size.width, size.height - (carbon_menu_bar_visible() ? 22 : 0));
}
- (NSDictionary *)s32_modeDeviceDescription
{
    NSMutableDictionary *d = [[[self deviceDescription] mutableCopy] autorelease];
    if (mode_screen(self) && first_screen(self)) [d setObject:[NSValue valueWithSize:mode_size()] forKey:NSDeviceSize];
    NSNumber *number = [d objectForKey:@"NSScreenNumber"];
    if (number) [d setObject:[NSNumber numberWithUnsignedInt:s32_shown_display([number unsignedIntValue])] forKey:@"NSScreenNumber"];
    return d;
}
- (CGFloat)s32_modeBackingScaleFactor { return s32_display_scale(); }
- (NSRect)s32_modeConvertRectToBacking:(NSRect)r { return rect_times(r, both(s32_display_scale())); }
- (NSRect)s32_modeConvertRectFromBacking:(NSRect)r { return rect_times(r, both(1 / s32_display_scale())); }
@end

@interface NSWindow (S32Mode)
- (NSPoint)s32_modeConvertScreenToBase:(NSPoint)p;
@end

static NSPoint pointer_in(NSWindow *told, NSWindow *window, NSPoint p)
{
    p = s32_guest_screen_point(window ? [window convertPointToScreen:p] : p);
    double x = p.x, height = mode_size().height, y = height - p.y;
    s32_display_hold_pointer(&x, &y);
    p = NSMakePoint(x, height - y);
    return told ? [told s32_modeConvertScreenToBase:p] : p;
}

/* A full screen context has no window on a real Mac, and its events are at a point of the screen. */
@implementation NSEvent (S32Mode)
- (NSWindow *)s32_modeWindow
{
    NSWindow *window = [self window];
    return s32_cgl_is_fullscreen_window(window) ? nil : s32_display_is_shield(window) ? s32_display_game_window() : window;
}
- (NSPoint)s32_modeLocationInWindow
{
    return pointer_in([self s32_modeWindow], [self window], [self locationInWindow]);
}
@end

static NSRect rect_between(NSRect r, NSPoint (*convert)(NSPoint p))
{
    NSPoint a = convert(r.origin), b = convert(NSMakePoint(NSMaxX(r), NSMaxY(r)));
    return NSMakeRect(a.x, a.y, b.x - a.x, b.y - a.y);
}

/* Also a window that was not shown yet. SDL asks one like that for the pointer while a full screen context covers it. */
static BOOL is_on_mode(NSWindow *window) { return state_of(window) || s32_mode_window_fills(window); }

/* The frame of a window that does not fill the mode's screen is the host's, but the pointer is on the mode's. */
@implementation NSWindow (S32Mode)
- (NSRect)s32_modeFrame { return state_of(self) ? guest_frame(self) : NSOffsetRect([self frame], 0, s32_display_lift()); }
- (NSPoint)s32_modeConvertBaseToScreen:(NSPoint)p
{
    if (!is_on_mode(self)) return s32_guest_screen_point([self convertPointToScreen:p]);
    NSPoint origin = guest_frame(self).origin;
    return NSMakePoint(p.x + origin.x, p.y + origin.y);
}
- (NSPoint)s32_modeConvertScreenToBase:(NSPoint)p
{
    if (!is_on_mode(self)) return [self convertPointFromScreen:s32_host_screen_point(p)];
    NSPoint origin = guest_frame(self).origin;
    return NSMakePoint(p.x - origin.x, p.y - origin.y);
}
- (NSRect)s32_modeConvertRectToScreen:(NSRect)r
{
    if (!is_on_mode(self)) return rect_between([self convertRectToScreen:r], s32_guest_screen_point);
    NSPoint origin = guest_frame(self).origin;
    return NSOffsetRect(r, origin.x, origin.y);
}
- (NSRect)s32_modeConvertRectFromScreen:(NSRect)r
{
    if (!is_on_mode(self)) return [self convertRectFromScreen:rect_between(r, s32_host_screen_point)];
    NSPoint origin = guest_frame(self).origin;
    return NSOffsetRect(r, -origin.x, -origin.y);
}
- (CGFloat)s32_modeBackingScaleFactor { return 1; }
- (NSRect)s32_modeConvertRectToBacking:(NSRect)r { return r; }
- (NSRect)s32_modeConvertRectFromBacking:(NSRect)r { return r; }
- (NSPoint)s32_modeMouseLocation
{
    return pointer_in(self, self, [self mouseLocationOutsideOfEventStream]);
}
@end

static NSSize pixels_of(NSView *view)
{
    NSSize one = NSMakeSize(1000, 1000);
    NSSize pixels = NATIVE(NSSize, view, @selector(convertSizeToBacking:), NSSize)(view, @selector(convertSizeToBacking:), one);
    NSSize points = NATIVE(NSSize, view, @selector(convertSize:toView:), NSSize, NSView *)(view, @selector(convertSize:toView:), one, nil);
    if (!points.width || !points.height || !pixels.width || !pixels.height) return scale_of([view window]);
    return size_times(scale_of([view window]), NSMakeSize(fabs(pixels.width / points.width), fabs(pixels.height / points.height)));
}

@implementation NSView (S32Mode)
- (NSRect)s32_modeFrame
{
    return (NSRect){NSZeroPoint, [[self window] contentRectForFrameRect:guest_frame([self window])].size};
}
- (NSPoint)s32_modeConvertPoint:(NSPoint)p fromView:(NSView *)view
{
    if (!view) p = times(p, scale_of([self window]));
    return NATIVE(NSPoint, self, @selector(convertPoint:fromView:), NSPoint, NSView *)(self, @selector(convertPoint:fromView:), p, view);
}
- (NSPoint)s32_modeConvertPoint:(NSPoint)p toView:(NSView *)view
{
    p = NATIVE(NSPoint, self, @selector(convertPoint:toView:), NSPoint, NSView *)(self, @selector(convertPoint:toView:), p, view);
    return view ? p : times(p, inverse(scale_of([self window])));
}
- (NSSize)s32_modeConvertSize:(NSSize)s fromView:(NSView *)view
{
    if (!view) s = size_times(s, scale_of([self window]));
    return NATIVE(NSSize, self, @selector(convertSize:fromView:), NSSize, NSView *)(self, @selector(convertSize:fromView:), s, view);
}
- (NSSize)s32_modeConvertSize:(NSSize)s toView:(NSView *)view
{
    s = NATIVE(NSSize, self, @selector(convertSize:toView:), NSSize, NSView *)(self, @selector(convertSize:toView:), s, view);
    return view ? s : size_times(s, inverse(scale_of([self window])));
}
- (NSRect)s32_modeConvertRect:(NSRect)r fromView:(NSView *)view
{
    if (!view) r = rect_times(r, scale_of([self window]));
    return NATIVE(NSRect, self, @selector(convertRect:fromView:), NSRect, NSView *)(self, @selector(convertRect:fromView:), r, view);
}
- (NSRect)s32_modeConvertRect:(NSRect)r toView:(NSView *)view
{
    r = NATIVE(NSRect, self, @selector(convertRect:toView:), NSRect, NSView *)(self, @selector(convertRect:toView:), r, view);
    return view ? r : rect_times(r, inverse(scale_of([self window])));
}
- (NSPoint)s32_modeConvertPointToBacking:(NSPoint)v { return times(NATIVE(NSPoint, self, @selector(convertPointToBacking:), NSPoint)(self, @selector(convertPointToBacking:), v), inverse(pixels_of(self))); }
- (NSPoint)s32_modeConvertPointFromBacking:(NSPoint)v { return NATIVE(NSPoint, self, @selector(convertPointFromBacking:), NSPoint)(self, @selector(convertPointFromBacking:), times(v, pixels_of(self))); }
- (NSSize)s32_modeConvertSizeToBacking:(NSSize)v { return size_times(NATIVE(NSSize, self, @selector(convertSizeToBacking:), NSSize)(self, @selector(convertSizeToBacking:), v), inverse(pixels_of(self))); }
- (NSSize)s32_modeConvertSizeFromBacking:(NSSize)v { return NATIVE(NSSize, self, @selector(convertSizeFromBacking:), NSSize)(self, @selector(convertSizeFromBacking:), size_times(v, pixels_of(self))); }
- (NSRect)s32_modeConvertRectToBacking:(NSRect)v { return rect_times(NATIVE(NSRect, self, @selector(convertRectToBacking:), NSRect)(self, @selector(convertRectToBacking:), v), inverse(pixels_of(self))); }
- (NSRect)s32_modeConvertRectFromBacking:(NSRect)v { return NATIVE(NSRect, self, @selector(convertRectFromBacking:), NSRect)(self, @selector(convertRectFromBacking:), rect_times(v, pixels_of(self))); }
@end

static NSRect (*original_constrain)(id, SEL, NSRect, NSScreen *);

static NSRect constrain(NSWindow *self, SEL _cmd, NSRect frame, NSScreen *screen)
{
    if (state_of(self) || self == told || (s32_display_mode_switched() && covers_mode([self contentRectForFrameRect:frame]))) return frame;
    const int lift = s32_display_lift();
    if (lift && covers_desktop([self contentRectForFrameRect:NSOffsetRect(frame, 0, lift)])) return frame;
    NSRect to = original_constrain(self, _cmd, frame, screen);
    /* A program that captured the display makes its titled window as large as the screen and a title bar of 22 points, and AppKit
       put the title bar at the top of the screen. Today's bar is higher, so the content is too small and a full screen context that
       goes by it leaves a black strip; and it stays below the camera, which puts the pointer off. */
    NSRect area = s32_screen_area(screen ?: [[NSScreen screens] firstObject]);
    if (s32_display_captured() && is_program_window(self) && [self styleMask] & NSWindowStyleMaskTitled &&
        to.size.width >= area.size.width && to.size.height >= area.size.height && to.size.height <= area.size.height + 40) {
        NSRect all = [self frameRectForContentRect:area];
        all.origin.y = NSMaxY(area) - all.size.height;
        if (!NSEqualRects(all, to)) s32_debug("appkit: a window as large as the screen gets %.0fx%.0f from the top", all.size.width, all.size.height);
        to = all;
    }
    return to;
}

static void space_changes(NSNotification *note)
{
    NSWindow *window = [note object];
    if (!in_space(window)) return;
    s32_display_review();
    S32ModeWindow *state = state_of(window);
    if ([[note name] isEqualToString:NSWindowDidEnterFullScreenNotification]) {
        if (!state && s32_display_mode_switched()) fill_space(window, [window frame]);
    } else if (state) {
        NSRect real = state->space;
        s32_mode_window_leave(window);
        set_frame(window, real);
    }
}

__attribute__((constructor)) static void install_mode_windows(void)
{
    s32_display_add_observer(mode_changed, NULL);
    for (NSNotificationName name in @[ NSWindowDidEnterFullScreenNotification, NSWindowWillExitFullScreenNotification ])
        [[NSNotificationCenter defaultCenter] addObserverForName:name object:nil queue:nil usingBlock:^(NSNotification *note) { space_changes(note); }];
    Method m = class_getInstanceMethod(objc_getClass("NSWindow"), @selector(constrainFrameRect:toScreen:));
    if (m) original_constrain = (NSRect(*)(id, SEL, NSRect, NSScreen *))method_setImplementation(m, (IMP)constrain);
}
