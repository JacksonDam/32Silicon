#import "carbon_menus.h"
#import "carbon_controls.h"
#include "carbon_files.h"
#include "carbon_dialogs.h"
#include "cf.h"
#include "cgdisplay.h"
#include "cocoa_display.h"
#include "image_data.h"
#include "ls_open.h"
#include "screen_memory.h"
#include "thread_alert.h"
#include "window_surface.h"

#include "../loader/loader.h"
#include "../log.h"
#include "../record.h"

#import <IOSurface/IOSurface.h>
#import <ImageIO/ImageIO.h>
#import <QuartzCore/QuartzCore.h>
#import <objc/runtime.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>

void s32_fsref_store(uint32_t ref, const char *path);
int32_t hiobject_default_handler(struct hiobject *o, uint32_t event);
void carbon_target_set_object(uint32_t target, uint32_t object);

struct cport {
    uint32_t ref;
    uint32_t window;
    CGContextRef context;
    CGImageRef image;
    int drawn; /* since the image was made */
    struct pixels *pixels;
    double resized_at;
};

static uint32_t control_for_ns(id ns);
static int takes_activation(struct cwindow *w);

static struct cwindow *window_list;
uint32_t qt_raw_port(void);
void qt_set_current_port(uint32_t port);
void qt_forget_port(uint32_t port);
int qt_port_flush(uint32_t port, uint32_t rgn);
uint32_t qd_window_record_new(uint32_t ref, int width, int height);
void qd_window_record_size(uint32_t ref, int width, int height);
void qd_window_pixels(uint32_t ref, uint32_t pixels, int32_t row_bytes, int width, int height);
uint8_t *s32_window_port_pixels(uint32_t port_ref, int32_t *row_bytes, int *width, int *height);
uint32_t qt_new_region(void);

static uint32_t active_window;
static uint32_t focus_window;
static int app_suspended;
static int host_syncing;
static int updates_held(void);
static int creating_custom;
static int custom_part(struct cwindow *w, double h, double v);
int carbon_window_region(struct cwindow *w, uint32_t code, struct qrgn *out);
static uint32_t next_cg_id = 1;
static struct cgroup *root_group;
enum { GROUP_OVERLAY, GROUP_HELP, GROUP_MENU_BAR, GROUP_UTILITY, GROUP_MODAL, GROUP_FLOATING, GROUP_TOOLBAR, GROUP_DOCUMENT, GROUP_COUNT };
static struct cgroup *class_groups[GROUP_COUNT];

enum { SCOPE_NONE = kWindowActivationScopeNone, SCOPE_INDEPENDENT = kWindowActivationScopeIndependent,
       SCOPE_ALL = kWindowActivationScopeAll };

#define ATTR(bit) ((uint64_t)1 << ((bit) - 1))

#define RESIZE_REST 0.25

@interface S32CarbonView : NSView {
    IOSurfaceRef surfaces[3];
}
@property(nonatomic) uint32_t windowRef;
@end

@interface S32CarbonContainer : NSView
@property(nonatomic) uint32_t windowRef;
@end

@interface S32CarbonWindow : NSWindow
@property(nonatomic) uint32_t windowRef;
@end

@interface S32CarbonDelegate : NSObject <NSWindowDelegate, NSApplicationDelegate>
@end

@interface S32CommandTarget : NSObject
- (void)fire:(id)sender;
@end

static S32CarbonDelegate *delegate;
static S32CommandTarget *command_target;

double carbon_screen_height(void)
{
    NSArray *screens = [NSScreen screens];
    return [screens count] ? [[screens objectAtIndex:0] frame].size.height : 900;
}

static NSPoint display_global_to_screen(double h, double v)
{
    if (s32_display_mapped()) s32_display_to_host(h, v, &h, &v);
    return NSMakePoint(h, carbon_screen_height() - v);
}

static void display_screen_to_global(NSPoint p, double *h, double *v)
{
    double x = p.x, y = carbon_screen_height() - p.y;
    if (s32_display_mapped()) s32_display_to_guest(x, y, &x, &y);
    *h = x;
    *v = y;
}

static NSRect content_rect_from_qd(int16_t top, int16_t left, int16_t bottom, int16_t right);
static void structure_rect(struct cwindow *w, int16_t out[4]);
static void structure_widths(struct cwindow *w, int16_t out[4]);

static int presented_natural(struct cwindow *w)
{
    NSRect want = content_rect_from_qd(w->guest[0], w->guest[1], w->guest[2], w->guest[3]);
    NSSize have = [w->content frame].size;
    return fabs(want.size.width - have.width) < 1 && fabs(want.size.height - have.height) < 1;
}

static struct cwindow *scaled_window(void)
{
    for (struct cwindow *w = window_list; w; w = w->next) {
        if (!w->disposed && w->visible && w->scalable && !presented_natural(w)) return w;
    }
    return NULL;
}

NSPoint carbon_global_to_screen(double h, double v)
{
    struct cwindow *w = scaled_window();
    if (!w) return display_global_to_screen(h, v);
    NSPoint local = NSMakePoint(h - w->guest[1], v - w->guest[0]);
    return [w->ns convertPointToScreen:[w->content convertPoint:local toView:nil]];
}

void carbon_screen_to_global(NSPoint p, double *h, double *v)
{
    struct cwindow *w = scaled_window();
    if (!w) {
        display_screen_to_global(p, h, v);
        return;
    }
    NSPoint local = [w->content convertPoint:[w->ns convertPointFromScreen:p] fromView:nil];
    *h = w->guest[1] + local.x;
    *v = w->guest[0] + local.y;
}

void carbon_pointer_to_global(NSPoint p, double *h, double *v)
{
    carbon_screen_to_global(p, h, v);
    s32_display_hold_pointer(h, v);
}

/* Between the host's screen and the screen a program sees, both from the bottom left: they differ while it has switched the mode. */
NSPoint s32_guest_screen_point(NSPoint host)
{
    if (!s32_display_mode_switched()) return NSMakePoint(host.x, host.y + s32_display_lift());
    double h, v;
    carbon_screen_to_global(host, &h, &v);
    uint32_t height = 0;
    s32_display_mode(NULL, &height, NULL);
    return NSMakePoint(h, (double)height - v);
}

NSPoint s32_host_screen_point(NSPoint guest)
{
    if (!s32_display_mode_switched()) return NSMakePoint(guest.x, guest.y - s32_display_lift());
    uint32_t height = 0;
    s32_display_mode(NULL, &height, NULL);
    return carbon_global_to_screen(guest.x, (double)height - guest.y);
}

@implementation NSEvent (S32Guest)
+ (NSPoint)s32_guestMouseLocation
{
    s32_settle_pointer();
    NSPoint p = s32_guest_screen_point([NSEvent mouseLocation]);
    uint32_t height = 0;
    s32_display_mode(NULL, &height, NULL);
    double x = p.x, y = height - p.y;
    s32_display_hold_pointer(&x, &y);
    s32_mouse_read(S32_MOUSE_PLACE, x, y);
    return NSMakePoint(x, height - y);
}

- (CGFloat)s32_guestDeltaX
{
    CGFloat x = [self deltaX];
    if ([self type] != NSEventTypeScrollWheel) s32_mouse_read(S32_MOUSE_DELTA, x, [self deltaY]);
    return x;
}
@end

static NSRect content_rect_from_qd(int16_t top, int16_t left, int16_t bottom, int16_t right)
{
    NSPoint a = display_global_to_screen(left, top), b = display_global_to_screen(right, bottom);
    return NSMakeRect(a.x, b.y, b.x - a.x, a.y - b.y);
}

static void qd_from_screen_rect(NSRect r, int16_t out[4])
{
    double left, top, right, bottom;
    display_screen_to_global(NSMakePoint(r.origin.x, NSMaxY(r)), &left, &top);
    display_screen_to_global(NSMakePoint(NSMaxX(r), r.origin.y), &right, &bottom);
    out[0] = (int16_t)lround(top);
    out[1] = (int16_t)lround(left);
    out[2] = (int16_t)lround(bottom);
    out[3] = (int16_t)lround(right);
}

static void set_view_bounds(struct cwindow *w)
{
    NSSize size = NSMakeSize(w->guest[3] - w->guest[1], w->guest[2] - w->guest[0]);
    if (size.width > 0 && size.height > 0 && !NSEqualSizes([w->content bounds].size, size)) {
        [w->content setBoundsSize:size];
    }
    carbon_cocoa_views_fit(w->content);
}

static int covers(const struct cwindow *w, int width, int height)
{
    return w->guest[0] <= 1 && w->guest[1] <= 1 && w->guest[2] >= height - 1 && w->guest[3] >= width - 1;
}

/* Retina Mode: without its border, which is a point wide and would take pixels from the picture. */
static int fills_whole(const struct cwindow *w)
{
    uint32_t width = 0, height = 0;
    if (!s32_display_whole()) return 0;
    s32_display_desktop(&width, &height);
    return covers(w, (int)width, (int)height);
}

static void layout_content(struct cwindow *w)
{
    if (!w || !w->container) return;
    NSRect area = [w->container bounds];
    if (w->frameless && !fills_whole(w)) {
        area.origin.x += w->frame_widths[1];
        area.origin.y += w->frame_widths[2];
        area.size.width -= w->frame_widths[1] + w->frame_widths[3];
        area.size.height -= w->frame_widths[0] + w->frame_widths[2];
    }
    NSRect frame = area;
    double gw = w->guest[3] - w->guest[1], gh = w->guest[2] - w->guest[0];
    if (w->scalable && !s32_display_stretched() && gw > 0 && gh > 0 && area.size.width > 0 && area.size.height > 0) {
        double scale = fmin(area.size.width / gw, area.size.height / gh);
        double fw = round(gw * scale), fh = round(gh * scale);
        frame = NSMakeRect(area.origin.x + floor((area.size.width - fw) / 2), area.origin.y + floor((area.size.height - fh) / 2),
                           fw, fh);
        [w->ns setContentAspectRatio:NSMakeSize(gw, gh)];
    }
    if (!NSEqualRects([w->content frame], frame)) [w->content setFrame:frame];
    set_view_bounds(w);
}

static int host_fullscreen(struct cwindow *w)
{
    return ([w->ns styleMask] & NSWindowStyleMaskFullScreen) != 0;
}

static void allow_full_screen(struct cwindow *w)
{
    NSWindowCollectionBehavior full = NSWindowCollectionBehaviorFullScreenPrimary | NSWindowCollectionBehaviorFullScreenAuxiliary;
    NSWindowCollectionBehavior now = [w->ns collectionBehavior] & ~(full | NSWindowCollectionBehaviorFullScreenNone);
    if (w->attributes >> 44 & 1) now |= NSWindowCollectionBehaviorFullScreenPrimary;
    else if (w->attributes >> 45 & 1) now |= NSWindowCollectionBehaviorFullScreenAuxiliary;
    [w->ns setCollectionBehavior:now];
}

static void update_views_geometry(struct cwindow *w) { carbon_views_geometry(w); }

static char shadow_hidden_key;

static void shadow_for_cover(NSWindow *window)
{
    if (!window || s32_headless()) return;
    NSScreen *screen = [window screen] ?: [NSScreen mainScreen];
    int fills = s32_display_mode_switched() && s32_display_covered_by(window); /* also with black bars around its picture */
    int covers = screen && [window isVisible] && (fills || NSContainsRect([window frame], s32_screen_area(screen))) &&
                 !([window styleMask] & NSWindowStyleMaskFullScreen) && !getenv("S32_FULLSCREEN_SHADOW");
    int hidden = objc_getAssociatedObject(window, &shadow_hidden_key) != nil;
    if (covers && !hidden && [window hasShadow]) {
        objc_setAssociatedObject(window, &shadow_hidden_key, @YES, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
        [window setHasShadow:NO];
    } else if (!covers && hidden) {
        objc_setAssociatedObject(window, &shadow_hidden_key, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
        [window setHasShadow:YES];
    }
}

__attribute__((constructor)) static void watch_covering_windows(void)
{
    if (getenv("S32_HEADLESS")) return;
    NSNotificationCenter *center = [NSNotificationCenter defaultCenter];
    for (NSNotificationName name in @[ NSWindowDidResizeNotification, NSWindowDidMoveNotification,
                                       NSWindowDidChangeScreenNotification, NSWindowDidBecomeKeyNotification,
                                       NSWindowDidBecomeMainNotification, NSWindowDidChangeOcclusionStateNotification,
                                       NSWindowDidExitFullScreenNotification ]) {
        [center addObserverForName:name object:nil queue:nil usingBlock:^(NSNotification *note) {
            if (![note.object isKindOfClass:[NSWindow class]]) return;
            shadow_for_cover(note.object);
            s32_display_check_cover();
        }];
    }
}

static void update_shadow(struct cwindow *w)
{
    shadow_for_cover(w->ns);
    s32_display_check_cover();
}

static void apply_geometry(struct cwindow *w)
{
    int16_t s[4];
    structure_rect(w, s);
    w->applying = 1;
    if (!host_fullscreen(w)) {
        if (w->frameless && !fills_whole(w)) [w->ns setFrame:content_rect_from_qd(s[0], s[1], s[2], s[3]) display:NO];
        else {
            NSRect content = content_rect_from_qd(w->guest[0], w->guest[1], w->guest[2], w->guest[3]);
            [w->ns setFrame:[w->ns frameRectForContentRect:content] display:NO];
        }
    }
    layout_content(w);
    w->applying = 0;
    update_shadow(w);
    update_views_geometry(w);
    carbon_window_notify(w);
}

static void sync_from_host(struct cwindow *w)
{
    if (w->applying) return;
    NSRect frame = [w->ns frame];
    if (w->frameless) {
        int16_t s[4];
        qd_from_screen_rect(frame, s);
        w->guest[0] = (int16_t)(s[0] + w->frame_widths[0]);
        w->guest[1] = (int16_t)(s[1] + w->frame_widths[1]);
        w->guest[2] = (int16_t)(s[2] - w->frame_widths[2]);
        w->guest[3] = (int16_t)(s[3] - w->frame_widths[3]);
    } else {
        qd_from_screen_rect([w->ns contentRectForFrameRect:frame], w->guest);
    }
    set_view_bounds(w);
    update_shadow(w);
    update_views_geometry(w);
}

static void pull_in(struct cwindow *w, int16_t r[4])
{
    double x = r[1], y = r[0];
    if (!s32_mode_pull_in(w ? w->ns : nil, &x, &y, r[3] - r[1], r[2] - r[0])) return;
    const int by[2] = {(int)y - r[0], (int)x - r[1]};
    for (int k = 0; k < 4; ++k) r[k] = (int16_t)(r[k] + by[k & 1]);
}

static void tell_bounds_changed(struct cwindow *w, const int16_t original[4], const int16_t old[4], const int16_t now[4], uint32_t attributes);

static void display_changed(void *context)
{
    (void)context;
    s32_main_now(^{
        static int lifted = -1;
        int lift = s32_display_lift(), returns = lift && !lifted, n = 0;
        struct {
            uint32_t ref;
            int16_t old[4];
        } moved[32];
        lifted = lift;
        for (struct cwindow *w = window_list; w; w = w->next) {
            if (w->disposed) continue;
            int16_t old[4];
            memcpy(old, w->guest, 8);
            if (returns) pull_in(NULL, w->guest);
            apply_geometry(w);
            if (!returns || !memcmp(old, w->guest, 8) || n == 32) continue;
            moved[n].ref = w->ref;
            memcpy(moved[n++].old, old, 8);
        }
        for (int k = 0; k < n; ++k) {
            struct cwindow *w = carbon_window(moved[k].ref);
            if (w) tell_bounds_changed(w, moved[k].old, moved[k].old, w->guest, kWindowBoundsChangeOriginChanged);
        }
    });
}

int carbon_windows_cover(int width, int height)
{
    for (struct cwindow *w = window_list; w; w = w->next) {
        if (w->disposed || !w->visible) continue;
        if (host_fullscreen(w) || covers(w, width, height)) return 1;
    }
    return 0;
}

static void read_rect(uint32_t address, int16_t r[4])
{
    for (int k = 0; k < 4; ++k) r[k] = (int16_t)gr16(address + 2 * (uint32_t)k);
}

static void write_rect(uint32_t address, const int16_t r[4])
{
    if (!address) return;
    for (int k = 0; k < 4; ++k) gw16(address + 2 * (uint32_t)k, (uint16_t)r[k]);
}

static int rect_empty(const int16_t r[4]) { return r[2] <= r[0] || r[3] <= r[1]; }

__attribute__((weak)) void s32_app_ensure(void)
{
    static int done;
    if (done) return;
    done = 1;
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:s32_headless() ? NSApplicationActivationPolicyProhibited
                                              : NSApplicationActivationPolicyRegular];
    [NSApp finishLaunching];
}

void carbon_ui_ensure_app(void)
{
    static int done;
    if (done) return;
    done = 1;
    s32_app_ensure();
    if (!delegate) delegate = [[S32CarbonDelegate alloc] init];
    if (![NSApp delegate]) [NSApp setDelegate:delegate];
    if (!command_target) command_target = [[S32CommandTarget alloc] init];
    carbon_watch_sleep();
}

struct cwindow *carbon_windows(void) { return window_list; }
struct cgroup *carbon_root_group(void) { return root_group; }

struct cwindow *carbon_window(uint32_t ref)
{
    struct hiobject *o = hiobject_live(ref);
    if (!o || o->kind != HI_WINDOW || !o->family) return NULL;
    struct cwindow *w = o->family;
    return w->disposed ? NULL : w;
}

struct cwindow *carbon_window_for_ns(NSWindow *ns)
{
    if (!ns) return NULL;
    for (struct cwindow *w = window_list; w; w = w->next) {
        if (w->ns == ns && !w->disposed) return w;
    }
    return NULL;
}

struct cwindow *carbon_window_for_target(uint32_t target)
{
    struct hiobject *o = hiobject_for_target(target);
    return o && o->kind == HI_WINDOW ? carbon_window(o->ref) : NULL;
}

NSView *carbon_guest_view_for_ns(NSWindow *ns)
{
    struct cwindow *w = carbon_window_for_ns(ns);
    return w ? w->content : [ns contentView];
}

uint32_t carbon_window_target(uint32_t ref)
{
    struct cwindow *w = carbon_window(ref);
    return w ? w->target : carbon_application_target();
}

void carbon_window_notify(struct cwindow *w)
{
    for (int k = 0; k < w->nobservers; ++k) w->observers[k].fn(w->ref, w->observers[k].context);
}

static int class_group_index(uint32_t window_class)
{
    switch (window_class) {
    case kAlertWindowClass:
    case kMovableAlertWindowClass:
    case kModalWindowClass:
    case kMovableModalWindowClass:
        return GROUP_MODAL;
    case kFloatingWindowClass:
        return GROUP_FLOATING;
    case kUtilityWindowClass:
        return GROUP_UTILITY;
    case kHelpWindowClass:
        return GROUP_HELP;
    case kToolbarWindowClass:
        return GROUP_TOOLBAR;
    case kOverlayWindowClass:
        return GROUP_OVERLAY;
    default:
        return GROUP_DOCUMENT;
    }
}

static struct cgroup *group_new(int class_group)
{
    struct cgroup *g = calloc(1, sizeof(*g));
    g->refs = 1;
    g->class_group = class_group;
    g->ref = handle_for_opaque(g);
    return g;
}

static void group_insert(struct cgroup *g, int index, int is_group, void *p)
{
    if (g->nitems == g->capacity) {
        g->capacity = g->capacity ? g->capacity * 2 : 8;
        g->items = realloc(g->items, (size_t)g->capacity * sizeof(*g->items));
    }
    if (index < 0 || index > g->nitems) index = g->nitems;
    memmove(g->items + index + 1, g->items + index, (size_t)(g->nitems - index) * sizeof(*g->items));
    g->items[index].is_group = is_group;
    g->items[index].p = p;
    ++g->nitems;
}

static int group_index_of(struct cgroup *g, void *p)
{
    for (int k = 0; k < g->nitems; ++k) {
        if (g->items[k].p == p) return k;
    }
    return -1;
}

static void group_remove(struct cgroup *g, void *p)
{
    int k = group_index_of(g, p);
    if (k < 0) return;
    memmove(g->items + k, g->items + k + 1, (size_t)(g->nitems - k - 1) * sizeof(*g->items));
    --g->nitems;
}

static void ensure_groups(void)
{
    if (!root_group) root_group = group_new(1);
}

static struct cgroup *new_class_group(int which)
{
    static const CGWindowLevelKey keys[GROUP_COUNT] = {kCGOverlayWindowLevelKey, kCGHelpWindowLevelKey, kCGMainMenuWindowLevelKey, kCGUtilityWindowLevelKey, kCGModalPanelWindowLevelKey,
                                                       kCGFloatingWindowLevelKey, kCGFloatingWindowLevelKey, kCGNormalWindowLevelKey};
    struct cgroup *g = group_new(1);
    int32_t level = (int32_t)CGWindowLevelForKey(keys[which]);
    int index = 0;
    g->parent = root_group;
    g->level[0] = g->level[1] = g->level[2] = level;
    if (keys[which] == kCGModalPanelWindowLevelKey || keys[which] == kCGFloatingWindowLevelKey) g->level[1] = 0;
    for (int k = which - 1; k >= 0 && !index; --k)
        if (class_groups[k]) index = group_index_of(root_group, class_groups[k]) + 1;
    group_insert(root_group, index, 1, g);
    return class_groups[which] = g;
}

struct cgroup *carbon_class_group(uint32_t window_class)
{
    ensure_groups();
    int which = class_group_index(window_class);
    return class_groups[which] ? class_groups[which] : new_class_group(which);
}

/* The menu bar has a group from the moment that the program first comes to the front. */
void carbon_menu_bar_group(void)
{
    ensure_groups();
    if (!class_groups[GROUP_MENU_BAR]) new_class_group(GROUP_MENU_BAR);
}

static void list_walk(struct cgroup *g, struct cwindow **out, int *n, int max)
{
    for (int k = 0; k < g->nitems && *n < max; ++k) {
        if (g->items[k].is_group) list_walk(g->items[k].p, out, n, max);
        else out[(*n)++] = g->items[k].p;
    }
}

static int window_order(struct cwindow ***out)
{
    ensure_groups();
    int count = 0;
    for (struct cwindow *w = window_list; w; w = w->next) ++count;
    *out = calloc((size_t)count + 1, sizeof(**out));
    int n = 0;
    list_walk(root_group, *out, &n, count);
    return n;
}

uint32_t carbon_front_window(void)
{
    struct cwindow **order;
    int n = window_order(&order);
    uint32_t found = 0;
    for (int k = 0; k < n && !found; ++k) {
        if (order[k]->visible) found = order[k]->ref;
    }
    free(order);
    return found;
}

static void place_in_group(struct cwindow *w, struct cgroup *g, int index)
{
    if (w->group) group_remove(w->group, w);
    w->group = g;
    group_insert(g, index, 0, w);
}

static uint32_t activation_scope_for(uint32_t window_class)
{
    switch (window_class) {
    case kFloatingWindowClass:
    case kUtilityWindowClass:
        return SCOPE_INDEPENDENT;
    case kHelpWindowClass:
    case kToolbarWindowClass:
    case kOverlayWindowClass:
        return SCOPE_NONE;
    default:
        return SCOPE_ALL;
    }
}

static int takes_activation(struct cwindow *w)
{
    return w->activation_scope != SCOPE_NONE;
}

/* The outermost group around the window whose windows have the attribute in common */
static struct cgroup *group_with(struct cwindow *w, uint32_t attribute)
{
    struct cgroup *found = NULL;
    for (struct cgroup *g = w->group; g && g->parent; g = g->parent)
        if (g->attributes & attribute) found = g;
    return found;
}

static struct cgroup *layer_of(struct cwindow *w) { return group_with(w, kWindowGroupAttrLayerTogether); }

static int frontmost_in_group(struct cwindow *w)
{
    if (!w->group) return 1;
    struct cgroup *layer = layer_of(w);
    if (layer) {
        for (int k = 0; k < layer->parent->nitems && layer->parent->items[k].p != layer; ++k)
            if (!layer->parent->items[k].is_group && ((struct cwindow *)layer->parent->items[k].p)->visible) return 0;
        return 1;
    }
    for (int k = 0; k < w->group->nitems; ++k) {
        if (w->group->items[k].is_group) continue;
        struct cwindow *other = w->group->items[k].p;
        if (other == w) return 1;
        if (other->visible) return 0;
    }
    return 1;
}

uint32_t carbon_active_window(void)
{
    return carbon_window(active_window) ? active_window : 0;
}

uint32_t carbon_focus_window(void)
{
    return carbon_window(focus_window) ? focus_window : 0;
}

static void post_unhandled(uint32_t window, uint32_t kind)
{
    uint32_t event = carbon_event_create(kEventClassWindow, kind, nil);
    carbon_event_set_param(event, kEventParamDirectObject, typeWindowRef, 4, &window);
    uint32_t target = carbon_window_target(window);
    /* With the standard handler the event is done once a handler of the program has seen it; without
       one it is posted, so that a handler installed after the activation still hears of it. */
    int seen = carbon_window(window)->standard && carbon_target_handles(target, kEventClassWindow, kind);
    int32_t status = carbon_send(event, target, kEventTargetSendToAllHandlers);
    if (status == eventNotHandledErr && !seen) carbon_event_post_priority(event, kEventPriorityHigh);
    carbon_event_release(event);
}

static void send_activation(struct cwindow *w, int activated)
{
    w->hilited = activated;
    if (w->attributes & kWindowNoActivatesAttribute) return;
    carbon_queue_forget_window(w->ref, 1);
    post_unhandled(w->ref, activated ? kEventWindowActivated : kEventWindowDeactivated);
}

static void set_focus(uint32_t now)
{
    uint32_t old = carbon_focus_window();
    if (old == now) return;
    focus_window = now;
    if (old) carbon_send_window_event(old, kEventWindowFocusRelinquish);
    if (now && carbon_focus_window() == now) carbon_send_window_event(now, kEventWindowFocusAcquired);
}

static int app_inactive(void)
{
    return app_suspended && (s32_headless() || ![NSApp isActive]);
}

static void suspend_floaters(int suspended);

static void suspend_active(int suspended)
{
    struct cwindow *w = carbon_window(carbon_active_window());
    if (suspended == app_suspended) return;
    app_suspended = suspended;
    if (!w) return;
    uint32_t ref = w->ref;
    if (suspended) {
        send_activation(w, 0);
        set_focus(0);
    } else {
        w->hilited = 1;
        set_focus(ref);
        if (carbon_window(ref)) send_activation(w, 1);
    }
}

void carbon_script_key_change(int key)
{
    suspend_floaters(!key);
    suspend_active(!key);
}

static int host_inactive;

static int in_class_group(struct cwindow *w, int which)
{
    for (struct cgroup *g = w->group; g; g = g->parent) {
        if (g == class_groups[which]) return 1;
        if (g->has_level) return 0;
    }
    return 0;
}

static int on_host(struct cwindow *w) { return w->visible && w->ns && [w->ns isVisible]; }

/* A changed level brings a window to the front of it, so it is put back between its neighbours there. */
static void host_set_level(struct cwindow **order, int n, int k, NSInteger level)
{
    NSWindow *ns = order[k]->ns, *front = nil, *behind = nil;
    if ([ns level] == level) return;
    [ns setLevel:level];
    for (int j = k - 1; j >= 0 && !front; --j)
        if (on_host(order[j]) && [order[j]->ns level] == level) front = order[j]->ns;
    for (int j = k + 1; j < n && !behind; ++j)
        if (on_host(order[j]) && [order[j]->ns level] == level) behind = order[j]->ns;
    if (front) [ns orderWindow:NSWindowBelow relativeTo:[front windowNumber]];
    else if (behind) [ns orderWindow:NSWindowAbove relativeTo:[behind windowNumber]];
}

static NSInteger usual_level(struct cgroup *g);
static NSInteger given_level(struct cgroup *g);

/* Dialogs, help tags and utility windows belong over floating panels. They get a level above the panels only while there
   are some and the program is active, because such a window also covers those of other programs. The groups in front of
   a raised dialog are raised with it, as Carbon promotes them (MacWindows.h, kWindowGroupLevelPromoted). */
static void host_raise_dialogs(void)
{
    if (s32_headless()) return;
    struct cwindow **order;
    int n = window_order(&order), raise = 0, was_syncing = host_syncing;
    for (int k = 0; k < n && !raise; ++k)
        raise = !host_inactive && on_host(order[k]) && !in_class_group(order[k], GROUP_UTILITY) &&
                given_level(order[k]->group) == NSFloatingWindowLevel;
    host_syncing = 1;
    NSInteger beneath = NSIntegerMin;
    for (int k = n - 1; k >= 0; --k) {
        struct cwindow *o = order[k];
        if (!on_host(o)) continue;
        if (in_class_group(o, GROUP_MODAL)) {
            host_set_level(order, n, k, raise ? NSModalPanelWindowLevel : NSNormalWindowLevel);
            if (raise) beneath = NSModalPanelWindowLevel;
        } else if (in_class_group(o, GROUP_HELP)) {
            host_set_level(order, n, k, raise ? CGWindowLevelForKey(kCGHelpWindowLevelKey) : NSNormalWindowLevel);
        } else if (in_class_group(o, GROUP_UTILITY)) {
            host_set_level(order, n, k, raise ? CGWindowLevelForKey(kCGUtilityWindowLevelKey) : NSFloatingWindowLevel);
        } else {
            NSInteger level = given_level(o->group);
            int promote = beneath > level && !(o->group && (o->group->attributes & kWindowGroupAttrFixedLevel));
            if (promote || o->promoted) host_set_level(order, n, k, promote ? beneath : level);
            o->promoted = promote;
        }
    }
    host_syncing = was_syncing;
    free(order);
}

static void host_ordered(void)
{
    host_raise_dialogs();
    host_syncing = 0;
    s32_display_check_cover();
}

static void host_order_layer(struct cwindow *w, NSWindow *above, int back)
{
    struct cgroup *layer = layer_of(w);
    struct cwindow **order;
    int n = window_order(&order);
    for (int k = 0; k < n; ++k) {
        struct cwindow *o = order[k];
        if (!o->visible || !o->ns || layer_of(o) != layer || (o != w && ![o->ns isVisible])) continue;
        if (back) [o->ns orderBack:nil];
        else if (above && [above level] == [o->ns level]) [o->ns orderWindow:NSWindowBelow relativeTo:[above windowNumber]];
        else [o->ns orderFront:nil];
        above = o->ns;
    }
    free(order);
}

/* The lowest window that comes before this one and its layer */
static NSWindow *host_before(struct cwindow *w)
{
    struct cgroup *layer = layer_of(w);
    struct cwindow **order;
    int n = window_order(&order);
    NSWindow *before = nil;
    for (int k = 0; k < n && order[k] != w; ++k) {
        struct cwindow *o = order[k];
        if (layer && layer_of(o) == layer) break;
        if (o->visible && o->ns && [o->ns isVisible] && [o->ns level] == [w->ns level]) before = o->ns;
    }
    free(order);
    return before;
}

/* To the front while the program is not active yet. macOS leaves a window behind the key window of the active program then,
   unless it is told not to, so the windows that come before this one are brought along. */
static void host_bring_along(struct cwindow *w)
{
    struct cgroup *layer = layer_of(w);
    struct cwindow **order;
    int n = window_order(&order), last = 0;
    NSWindow *above = nil;
    for (int k = 0; k < n; ++k)
        if (order[k] == w || (layer && layer_of(order[k]) == layer)) last = k;
    for (int k = 0; k <= last; ++k) {
        struct cwindow *o = order[k];
        if (o != w && !(o->visible && o->ns && [o->ns isVisible] && [o->ns level] == [w->ns level])) continue;
        if (above) [o->ns orderWindow:NSWindowBelow relativeTo:[above windowNumber]];
        else [o->ns orderFrontRegardless];
        above = o->ns;
    }
    free(order);
}

static void host_bring_front(struct cwindow *w, int key)
{
    static int brought;
    NSWindow *before = host_before(w);
    if ((key || brought) && s32_never_active()) {
        brought = 1;
        host_bring_along(w);
    } else if (layer_of(w)) {
        host_order_layer(w, before, 0);
    } else if (before) {
        [w->ns orderWindow:NSWindowBelow relativeTo:[before windowNumber]];
    } else if (key) {
        [w->ns makeKeyAndOrderFront:nil];
        return;
    } else {
        [w->ns orderFront:nil];
    }
    if (key) [w->ns makeKeyWindow];
}

static void host_make_key(struct cwindow *w)
{
    if (s32_headless() || !w || !w->visible || !w->ns) return;
    host_syncing = 1;
    host_bring_front(w, 1);
    host_ordered();
}

static void set_active(struct cwindow *w)
{
    uint32_t old = carbon_active_window();
    uint32_t now = w ? w->ref : 0;
    if (app_inactive()) {
        active_window = now;
        return;
    }
    if (old == now) {
        if (w) suspend_active(0);
        return;
    }
    active_window = now;
    struct cwindow *previous = carbon_window(old);
    if (previous) send_activation(previous, 0);
    w = carbon_window(now);
    if (w) w->hilited = 1;
    app_suspended = w ? 0 : app_suspended;
    set_focus(w ? now : 0);
    if (carbon_window(now)) send_activation(w, 1);
}

static int activatable(struct cwindow *w)
{
    return w->visible && !w->collapsed && w->activation_scope == SCOPE_ALL;
}

static struct cwindow *activatable_after(struct cwindow *after)
{
    struct cwindow **order;
    int n = window_order(&order), start = 0;
    struct cwindow *found = NULL;
    for (int k = 0; after && k < n; ++k) {
        if (order[k] == after) start = k + 1;
    }
    for (int k = 0; k < n && !found; ++k) {
        struct cwindow *w = order[(start + k) % n];
        if (w != after && activatable(w)) found = w;
    }
    free(order);
    return found;
}

static struct cwindow *front_activatable(void) { return activatable_after(NULL); }

static void recompute_active(void)
{
    struct cwindow *found = front_activatable();
    set_active(found);
    if (found) host_make_key(found);
}

static void move_to_front(struct cwindow *w)
{
    if (!w->group) return;
    struct cgroup *layer = layer_of(w), *in = layer ? layer->parent : w->group;
    void *item = layer ? (void *)layer : w;
    group_remove(in, item);
    group_insert(in, 0, layer != NULL, item);
}

static void activate_shown(struct cwindow *w)
{
    if (w->activation_scope == SCOPE_ALL) {
        struct cwindow *front = front_activatable();
        if (front) set_active(front);
    } else if (takes_activation(w) && !w->hilited) {
        send_activation(w, 1);
    }
}

static int behind_modal(struct cwindow *w)
{
    struct cwindow **order;
    int n = window_order(&order), found = 0;
    for (int k = 0; k < n && order[k] != w && !found; ++k)
        found = activatable(order[k]) && class_group_index(order[k]->window_class) == GROUP_MODAL;
    free(order);
    return found;
}

void carbon_window_select(struct cwindow *w)
{
    if (!w) return;
    move_to_front(w);
    if (w->visible && w->activation_scope != SCOPE_ALL) activate_shown(w);
    else if (activatable(w) && !behind_modal(w)) set_active(w);
    if (!s32_headless() && carbon_window(w->ref) && w->visible) {
        host_syncing = 1;
        host_bring_front(w, takes_activation(w) && (w->activation_scope != SCOPE_ALL || w->ref == active_window));
        host_ordered();
    }
}

static int app_in_front(void);

int32_t carbon_select_window_command(uint32_t window)
{
    carbon_window_select(carbon_window(window));
    return noErr;
}

static int16_t nominal_title(struct cwindow *w)
{
    switch (w->frame_class) {
    case kDocumentWindowClass:
    case kMovableModalWindowClass:
    case kMovableAlertWindowClass:
        return 22;
    case kFloatingWindowClass:
    case kUtilityWindowClass:
        return w->title && CFStringGetLength(w->title) ? 16 : 12;
    default:
        return 0;
    }
}

static int16_t title_excess(struct cwindow *w)
{
    if (w->frameless || !w->ns || w->frame_class == kDrawerWindowClass) return 0;
    NSWindowStyleMask style = [w->ns styleMask];
    if (!(style & NSWindowStyleMaskTitled) || (style & NSWindowStyleMaskFullScreen)) return 0;
    NSRect content = NSMakeRect(0, 0, 100, 100);
    long title = lround(NSHeight([NSWindow frameRectForContentRect:content styleMask:style]) - NSHeight(content));
    int16_t nominal = nominal_title(w);
    return title > nominal ? (int16_t)(title - nominal) : 0;
}

enum { DRAWER_FRAME = 11 };

static void structure_rect(struct cwindow *w, int16_t out[4])
{
    if (w->frame_class == kDrawerWindowClass && !w->custom_def) {
        for (int k = 0; k < 4; ++k) out[k] = (int16_t)(w->guest[k] + (k < 2 ? -DRAWER_FRAME : DRAWER_FRAME));
        return;
    }
    if (w->frameless || !w->ns) {
        out[0] = (int16_t)(w->guest[0] - w->frame_widths[0] - w->toolbar_height);
        out[1] = (int16_t)(w->guest[1] - w->frame_widths[1]);
        out[2] = (int16_t)(w->guest[2] + w->frame_widths[2]);
        out[3] = (int16_t)(w->guest[3] + w->frame_widths[3]);
        return;
    }
    if (s32_display_mode_switched() && !host_fullscreen(w)) {
        NSRect frame = [w->ns frame], content = [w->ns contentRectForFrameRect:frame];
        out[0] = (int16_t)(w->guest[0] - lround(NSMaxY(frame) - NSMaxY(content)));
        out[1] = (int16_t)(w->guest[1] - lround(NSMinX(content) - NSMinX(frame)));
        out[2] = (int16_t)(w->guest[2] + lround(NSMinY(content) - NSMinY(frame)));
        out[3] = (int16_t)(w->guest[3] + lround(NSMaxX(frame) - NSMaxX(content)));
    } else {
        qd_from_screen_rect([w->ns frame], out);
    }
    out[0] = (int16_t)(out[0] + title_excess(w));
    if (w->toolbar_height && ![w->ns toolbar]) out[0] = (int16_t)(out[0] - w->toolbar_height);
}

void carbon_window_structure(struct cwindow *w, int16_t out[4]) { structure_rect(w, out); }

static void structure_widths(struct cwindow *w, int16_t out[4])
{
    int16_t s[4];
    structure_rect(w, s);
    out[0] = (int16_t)(w->guest[0] - s[0]);
    out[1] = (int16_t)(w->guest[1] - s[1]);
    out[2] = (int16_t)(s[2] - w->guest[2]);
    out[3] = (int16_t)(s[3] - w->guest[3]);
}

void carbon_window_structure_origin(struct cwindow *w, double *left, double *top)
{
    int16_t s[4];
    structure_rect(w, s);
    *left = s[1];
    *top = s[0];
}

void carbon_window_content_origin(struct cwindow *w, double *left, double *top)
{
    *left = w->guest[1];
    *top = w->guest[0];
}

static int title_bar_rect(struct cwindow *w, int16_t out[4])
{
    int16_t wd[4];
    structure_widths(w, wd);
    if (w->frameless || wd[0] <= 0) {
        memset(out, 0, 8);
        return 0;
    }
    int16_t s[4];
    structure_rect(w, s);
    out[0] = s[0];
    out[1] = s[1];
    out[2] = w->guest[0];
    out[3] = s[3];
    return 1;
}

static int button_rect(struct cwindow *w, NSWindowButton which, int16_t out[4])
{
    memset(out, 0, 8);
    if (w->frameless || !w->ns) return 0;
    NSButton *button = [w->ns standardWindowButton:which];
    if (!button || [button isHidden]) return 0;
    NSRect screen = [w->ns convertRectToScreen:[button convertRect:[button bounds] toView:nil]];
    qd_from_screen_rect(screen, out);
    if (title_excess(w) > 0) {
        int16_t s[4];
        structure_rect(w, s);
        int16_t title = nominal_title(w), height = (int16_t)(out[2] - out[0] > title ? title : out[2] - out[0]);
        out[0] = (int16_t)(s[0] + (title - height) / 2);
        out[2] = (int16_t)(out[0] + height);
    }
    return 1;
}

static int pt_in(const int16_t r[4], double h, double v)
{
    return v >= r[0] && v < r[2] && h >= r[1] && h < r[3];
}

static int in_standard_state(struct cwindow *w);

int carbon_window_part(struct cwindow *w, double h, double v)
{
    int16_t s[4];
    structure_rect(w, s);
    if (!pt_in(s, h, v)) {
        int16_t strip[4] = {(int16_t)(s[0] - title_excess(w)), s[1], s[0], s[3]};
        return !w->custom_def && pt_in(strip, h, v) ? inDrag : inDesk;
    }
    if (w->custom_def) return custom_part(w, h, v);
    if (w->framed) return inContent;
    int16_t r[4];
    if ((w->attributes & kWindowCloseBoxAttribute) && button_rect(w, NSWindowCloseButton, r) && pt_in(r, h, v))
        return inGoAway;
    if ((w->attributes & kWindowFullZoomAttribute) && button_rect(w, NSWindowZoomButton, r) && pt_in(r, h, v))
        return in_standard_state(w) ? inZoomIn : inZoomOut;
    if ((w->attributes & kWindowCollapseBoxAttribute) && button_rect(w, NSWindowMiniaturizeButton, r) && pt_in(r, h, v))
        return inCollapseBox;
    if (!w->collapsed && pt_in(w->guest, h, v)) {
        if ((w->attributes & kWindowResizableAttribute) && h >= w->guest[3] - 15 && v >= w->guest[2] - 15 &&
            w->ref == carbon_active_window())
            return inGrow;
        if ((w->border[0] > 0 && v < w->guest[0] + w->border[0]) || (w->border[1] > 0 && v >= w->guest[2] - w->border[1]))
            return inDrag;
        return inContent;
    }
    if (title_bar_rect(w, r) && pt_in(r, h, v)) return inDrag;
    return inStructure;
}

uint32_t carbon_window_at(double h, double v, int *part)
{
    struct cwindow **order;
    int n = window_order(&order);
    uint32_t found = 0;
    *part = inDesk;
    for (int k = 0; k < n && !found; ++k) {
        struct cwindow *w = order[k];
        if (!w->visible || (w->attributes & kWindowIgnoreClicksAttribute)) continue;
        int p = carbon_window_part(w, h, v);
        if (p != inDesk) {
            found = w->ref;
            *part = p;
        }
    }
    free(order);
    return found;
}

int carbon_host_frame_click(struct cwindow *w, double h, double v)
{
    if (s32_headless() || w->frameless || w->collapsed) return 0;
    return !pt_in(w->guest, h, v);
}

static int compositing(struct cwindow *w) { return (w->attributes & kWindowCompositingAttribute) != 0; }

static CGImageRef port_image(struct cport *port);
static void port_flush(struct cport *port);
int carbon_update_picture(struct cwindow *w);
void carbon_screen_updates(int disable);
static int begin_context(uint32_t port_ref);

static void content_local_rect(struct cwindow *w, int16_t out[4])
{
    out[0] = out[1] = 0;
    out[2] = (int16_t)(w->guest[2] - w->guest[0]);
    out[3] = (int16_t)(w->guest[3] - w->guest[1]);
}

static int see_through(struct cwindow *w) { return w->see_through || w->window_class == kOverlayWindowClass; }

static int16_t class_brush(struct cwindow *w)
{
    switch (w->window_class) {
    case kAlertWindowClass:
    case kMovableAlertWindowClass:
        return kThemeBrushAlertBackgroundActive;
    case kModalWindowClass:
    case kMovableModalWindowClass:
        return kThemeBrushDialogBackgroundActive;
    case kSheetWindowClass:
    case kSheetAlertWindowClass:
        return kThemeBrushSheetBackgroundOpaque;
    case kFloatingWindowClass:
    case kUtilityWindowClass:
        return kThemeBrushUtilityWindowBackgroundActive;
    default:
        return kThemeBrushDocumentWindowBackground;
    }
}

enum { BG_CLASS, BG_BRUSH, BG_COLOR, BG_PATTERN, BG_PROC };

static void fill_brush(uint32_t port, struct qrgn *local, int16_t brush)
{
    CGColorRef color = NULL;
    if (HIThemeBrushCreateCGColor(brush, &color) == noErr && color) {
        wm_fill_cg(port, local, color);
        CGColorRelease(color);
        return;
    }
    static const uint16_t white[3] = {0xFFFF, 0xFFFF, 0xFFFF};
    wm_fill_rgb(port, local, white);
}

static void erase_local(struct cwindow *w, struct qrgn *local)
{
    if (wm_rgn_empty(local) || begin_context(w->port)) return;
    switch (w->bg_kind) {
    case BG_PROC: {
        uint32_t rgn = wm_rgn_handle(local);
        uint32_t args[6] = {carbon_main_device(), w->port, w->ref, rgn, 0, w->paint_refcon};
        uint32_t old = qt_raw_port();
        qt_set_current_port(w->port);
        cpu_call(w->paint_proc, args, 6);
        qt_set_current_port(old);
        uint32_t dispose = bridge_lookup("_DisposeRgn");
        if (dispose && rgn) cpu_call(dispose, &rgn, 1);
        break;
    }
    case BG_PATTERN:
        wm_fill_pattern(w->port, local, w->content_pattern);
        break;
    case BG_COLOR:
        wm_fill_rgb(w->port, local, w->content_color);
        break;
    case BG_BRUSH:
        fill_brush(w->port, local, w->theme_brush);
        break;
    default:
        if (see_through(w) && compositing(w)) wm_clear(w->port, local);
        else fill_brush(w->port, local, class_brush(w));
        break;
    }
    w->dirty = 1;
}

static void invalidate_local(struct cwindow *w, struct qrgn *local)
{
    if (compositing(w)) {
        if (ctl_canvas(w)) ctl_mark_region(ctl_canvas(w), local, 1);
        return;
    }
    int16_t r[4];
    content_local_rect(w, r);
    struct qrgn *add = wm_rgn_new();
    wm_rgn_copy(add, local);
    wm_rgn_sect_rect(add, r);
    if (!wm_rgn_empty(add)) {
        wm_rgn_union(w->update, add);
        static uint32_t serial;
        if (!w->update_armed) w->update_serial = ++serial;
        w->update_armed = 1;
    }
    wm_rgn_free(add);
}

static void mark_view_all(struct hiobject *v) { ctl_mark_subtree(v, NULL, 1); }

static void expose(struct cwindow *w, struct qrgn *local)
{
    if (compositing(w)) {
        if (ctl_canvas(w)) mark_view_all(ctl_canvas(w));
        return;
    }
    erase_local(w, local);
    invalidate_local(w, local);
}

static void expose_all(struct cwindow *w)
{
    int16_t r[4];
    content_local_rect(w, r);
    struct qrgn *all = wm_rgn_new();
    wm_rgn_rect(all, r);
    expose(w, all);
    wm_rgn_free(all);
}

void carbon_invalidate_window(struct cwindow *w)
{
    if (!w || w->disposed) return;
    int16_t r[4];
    content_local_rect(w, r);
    struct qrgn *all = wm_rgn_new();
    wm_rgn_rect(all, r);
    invalidate_local(w, all);
    wm_rgn_free(all);
}

static int32_t send_draw_content(struct cwindow *w)
{
    uint32_t old = qt_raw_port();
    qt_set_current_port(w->port);
    int32_t status = carbon_send_window_event(w->ref, kEventWindowDrawContent);
    if (carbon_window(w->ref)) qt_set_current_port(old);
    return status;
}

/* the port's visible region without its origin, which a program may move during an update */
static void visible_in_window(struct cwindow *w, struct qrgn *out)
{
    int16_t r[4];
    wm_port_rect(w->port, r);
    wm_vis_get(w->port, out);
    wm_rgn_offset(out, -r[1], -r[0]);
}

static void set_visible_in_window(struct cwindow *w, const struct qrgn *visible)
{
    int16_t r[4];
    wm_port_rect(w->port, r);
    struct qrgn *local = wm_rgn_new();
    wm_rgn_copy(local, visible);
    wm_rgn_offset(local, r[1], r[0]);
    wm_vis_set(w->port, local);
    wm_rgn_free(local);
}

static void begin_update(struct cwindow *w)
{
    if (compositing(w)) return;
    struct qrgn **saved = realloc(w->saved_vis, (size_t)(w->in_update + 1) * sizeof(*saved));
    if (!saved) return;
    w->saved_vis = saved;
    struct qrgn *vis = wm_rgn_new(), *now = wm_rgn_new();
    visible_in_window(w, now);
    wm_rgn_copy(vis, now);
    wm_rgn_sect(vis, w->update);
    set_visible_in_window(w, vis);
    wm_rgn_free(vis);
    wm_rgn_clear(w->update);
    saved[w->in_update++] = now;
}

static void end_update(struct cwindow *w)
{
    if (compositing(w)) return;
    if (w->in_update) {
        struct qrgn *was = w->saved_vis[--w->in_update];
        set_visible_in_window(w, was);
        wm_rgn_free(was);
    }
    struct cport *port = handle_host(w->port);
    if (port && !updates_held()) port_flush(port);
}

static int wants_update(struct cwindow *w)
{
    return w->visible && !w->collapsed && w->update_armed && !compositing(w) && !(w->attributes & kWindowNoUpdatesAttribute) &&
           !wm_rgn_empty(w->update);
}

static struct cwindow *next_update(void)
{
    struct cwindow **order;
    int n = window_order(&order);
    struct cwindow *found = NULL;
    for (int k = 0; k < n; ++k) {
        struct cwindow *w = order[k];
        if (wants_update(w))
            found = found && found->update_serial < w->update_serial ? found : w;
        else if (w->update_armed && wm_rgn_empty(w->update))
            w->update_armed = 0;
    }
    free(order);
    return found;
}

int carbon_update_waits(void) { return next_update() != NULL; }

int carbon_pending_update(void)
{
    struct cwindow *found = next_update();
    if (!found) return 0;
    found->update_armed = 0;
    if (carbon_update_picture(found)) return 1;
    uint32_t window = found->ref;
    uint32_t event = carbon_event_create(kEventClassWindow, kEventWindowUpdate, nil);
    carbon_event_set_param(event, kEventParamDirectObject, typeWindowRef, 4, &window);
    carbon_event_post_priority(event, kEventPriorityLow);
    carbon_event_release(event);
    return 1;
}

static struct cview *view_of(struct hiobject *o) { return o && o->kind == HI_VIEW ? o->family : NULL; }

static void render_window(struct cwindow *w) { ctl_render(w, NULL); }

int carbon_window_is_compositing(struct cwindow *w) { return w && compositing(w); }

int carbon_windows_needing_update(uint32_t *out, int max)
{
    struct cwindow **order;
    int n = window_order(&order), found = 0;
    for (int k = 0; k < n && found < max; ++k) {
        struct cwindow *w = order[k];
        if (w->visible && !w->collapsed && !compositing(w) && !(w->attributes & kWindowNoUpdatesAttribute) &&
            !wm_rgn_empty(w->update))
            out[found++] = w->ref;
    }
    free(order);
    return found;
}

void carbon_window_mark_dirty(struct cwindow *w)
{
    if (w) w->dirty = 1;
}

static void release_shared_pixels(void *info, void *data)
{
    (void)data;
    CGContextRelease(info);
}

/* The context views draw with: the pixels of the port's context, in root view coordinates (from the structure's top left, y down). */
uint32_t carbon_window_view_context(struct cwindow *w, CGPoint content, CGContextRef *out)
{
    *out = NULL;
    int status = begin_context(w->port);
    if (status) return (uint32_t)status;
    struct cport *port = handle_host(w->port);
    if (!port || !port->context) return (uint32_t)paramErr;
    CGContextRef shared = port->context;
    size_t height = CGBitmapContextGetHeight(shared);
    CGAffineTransform root = CGAffineTransformMake(1, 0, 0, -1, -content.x, (double)height + content.y);
    if (w->view_context && (CGBitmapContextGetData(w->view_context) != CGBitmapContextGetData(shared) ||
                            CGBitmapContextGetWidth(w->view_context) != CGBitmapContextGetWidth(shared) ||
                            CGBitmapContextGetHeight(w->view_context) != height ||
                            !CGAffineTransformEqualToTransform(w->view_origin, root))) {
        CGContextRelease(w->view_context);
        w->view_context = NULL;
    }
    if (!w->view_context) {
        w->view_context = CGBitmapContextCreateWithData(CGBitmapContextGetData(shared), CGBitmapContextGetWidth(shared), height, 8,
                                                        CGBitmapContextGetBytesPerRow(shared), CGBitmapContextGetColorSpace(shared),
                                                        CGBitmapContextGetBitmapInfo(shared), release_shared_pixels,
                                                        CGContextRetain(shared));
        if (!w->view_context) {
            CGContextRelease(shared);
            return memFullErr;
        }
        CGContextConcatCTM(w->view_context, root);
        w->view_origin = root;
    }
    *out = w->view_context;
    return noErr;
}

void carbon_window_back_color(struct cwindow *w, uint16_t rgb[3])
{
    rgb[0] = rgb[1] = rgb[2] = 0xFFFF;
    if (w->bg_kind == BG_COLOR) memcpy(rgb, w->content_color, 6);
    else ctl_theme_brush_rgb(w->bg_kind == BG_BRUSH ? w->theme_brush : class_brush(w), rgb);
}

void carbon_window_erase_local(struct cwindow *w, const struct qrgn *local)
{
    struct qrgn *copy = wm_rgn_new();
    wm_rgn_copy(copy, local);
    erase_local(w, copy);
    wm_rgn_free(copy);
}

void carbon_window_inval_local(struct cwindow *w, const struct qrgn *local)
{
    struct qrgn *copy = wm_rgn_new();
    wm_rgn_copy(copy, local);
    invalidate_local(w, copy);
    wm_rgn_free(copy);
}

int carbon_windows_need_present(void)
{
    for (struct cwindow *w = window_list; w; w = w->next) {
        if (w->disposed) continue;
        if (w->dirty || (w->visible && w->root_view && ctl_needs_display(w->root_view))) return 1;
    }
    return 0;
}

void carbon_present_dirty(void)
{
    for (struct cwindow *w = window_list; w; w = w->next) {
        if (w->disposed) continue;
        render_window(w);
        if (w->dirty && !updates_held()) {
            struct cport *port = handle_host(w->port);
            if (port) port_flush(port);
        }
    }
}

static int window_dump_enabled(void)
{
    const char *dir = getenv("S32_WINDOW_DUMP");
    return dir && *dir;
}

static void write_png(CGImageRef image, NSString *path)
{
    CFURLRef url = CFURLCreateWithFileSystemPath(NULL, (CFStringRef)path, kCFURLPOSIXPathStyle, false);
    CGImageDestinationRef out = url ? CGImageDestinationCreateWithURL(url, CFSTR("public.png"), 1, NULL) : NULL;
    if (out) {
        CGImageDestinationAddImage(out, image, NULL);
        CGImageDestinationFinalize(out);
        CFRelease(out);
    }
    if (url) CFRelease(url);
}

static CGImageRef window_image(struct cwindow *w)
{
    struct cport *port = handle_host(w->port);
    if (!port || begin_context(w->port) || !port->context) return NULL;
    CGImageRef content = CGBitmapContextCreateImage(port->context);
    if (!content || !w->frameless) return content;
    int16_t s[4];
    structure_rect(w, s);
    size_t width = (size_t)(s[3] - s[1]), height = (size_t)(s[2] - s[0]);
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGContextRef cg = CGBitmapContextCreate(NULL, width, height, 8, 0, space,
                                            kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Host);
    CGColorSpaceRelease(space);
    if (!cg) return content;
    if (!see_through(w)) {
        CGContextSetRGBFillColor(cg, 0, 0, 0, 1);
        CGContextFillRect(cg, CGRectMake(0, 0, width, height));
    }
    size_t cw = CGImageGetWidth(content), ch = CGImageGetHeight(content);
    CGContextDrawImage(cg, CGRectMake(w->frame_widths[1], (double)height - w->frame_widths[0] - ch, cw, ch), content);
    CGImageRelease(content);
    CGImageRef whole = CGBitmapContextCreateImage(cg);
    CGContextRelease(cg);
    return whole;
}

static void dump_now(struct cwindow *w)
{
    const char *dir = getenv("S32_WINDOW_DUMP");
    if (!dir || !*dir || !w || w->disposed) return;
    NSString *path = [NSString stringWithFormat:@"%s/window-%08x.png", dir, w->ref];
    if (w->dialog) {
        NSView *view = [w->ns contentView];
        struct cport *port = handle_host(w->port);
        if (port) port_image(port);
        NSBitmapImageRep *rep = [view bitmapImageRepForCachingDisplayInRect:[view bounds]];
        [view cacheDisplayInRect:[view bounds] toBitmapImageRep:rep];
        [[rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:path atomically:YES];
        return;
    }
    CGImageRef image = window_image(w);
    if (!image) return;
    write_png(image, path);
    CGImageRelease(image);
}

static void dump_window(struct cwindow *w)
{
    if (!window_dump_enabled()) return;
    uint32_t ref = w->ref;
    s32_main_turn_after(0.5, ^{
        dump_now(carbon_window(ref));
    });
}

void carbon_window_dump_all(void)
{
    if (!window_dump_enabled()) return;
    for (struct cwindow *w = window_list; w; w = w->next) {
        if (!w->disposed && w->visible) dump_now(w);
    }
}

void ctl_describe_view(struct hiobject *v, char *out, size_t size);

enum { VIEWS_VERBOSE, VIEWS_DUMP, VIEWS_ALWAYS };

static void log_view(struct cwindow *w, struct hiobject *v, int depth, int how)
{
    struct cview *cv = view_of(v);
    if (!cv) return;
    int16_t wd[4];
    structure_widths(w, wd);
    CGRect r = ctl_window_rect(v);
    char line[600];
    ctl_describe_view(v, line, sizeof(line));
    if (how == VIEWS_ALWAYS)
        s32_warn("carbon: %*s%s %.0f,%.0f %.0fx%.0f%s", depth * 2, "", line, r.origin.x - wd[1], r.origin.y - wd[0],
                 r.size.width, r.size.height, cv->visible ? "" : " hidden");
    else if (how == VIEWS_DUMP)
        fprintf(stderr, "hiview %*s%s %.0f,%.0f %.0fx%.0f frame %.0f,%.0f %.0fx%.0f%s\n", depth * 2, "", line,
                r.origin.x - wd[1], r.origin.y - wd[0], r.size.width, r.size.height, cv->frame.origin.x,
                cv->frame.origin.y, cv->frame.size.width, cv->frame.size.height, cv->visible ? "" : " hidden");
    else
        s32_debug("input script: hiview %*s%s %.0f,%.0f %.0fx%.0f%s", depth * 2, "", line, r.origin.x - wd[1],
                  r.origin.y - wd[0], r.size.width, r.size.height, cv->visible ? "" : " hidden");
    for (int k = cv->nsubviews - 1; k >= 0; --k) log_view(w, cv->subviews[k], depth + 1, how);
}

void carbon_log_views(struct cwindow *w)
{
    if (w && w->root_view) log_view(w, w->root_view, 0, VIEWS_VERBOSE);
}

static int buttons_outside(struct hiobject *v, CGRect inside)
{
    struct cview *cv = view_of(v);
    if (!cv || !cv->visible) return 0;
    int count = cv->kind && cv->kind->code == 'push' && !CGRectIntersectsRect(ctl_window_rect(v), inside);
    for (int k = 0; k < cv->nsubviews; ++k) count += buttons_outside(cv->subviews[k], inside);
    return count;
}

/* A notice without a button to press holds the program up for good. Its views say in the log what went wrong. */
void carbon_check_modal(struct cwindow *w)
{
    int count = w->content_view ? buttons_outside(w->root_view, ctl_window_rect(w->content_view)) : 0;
    if (!count) return;
    s32_warn("carbon: a modal window of class %u with attributes %08llx has %d buttons outside its content", w->window_class,
             (unsigned long long)w->attributes, count);
    log_view(w, w->root_view, 0, VIEWS_ALWAYS);
}

static int16_t region_rect(struct cwindow *w, uint32_t region, int16_t out[4]);

void carbon_dump_windows(void)
{
    for (struct cwindow *w = window_list; w; w = w->next) {
        int16_t content[4], structure[4];
        region_rect(w, kWindowContentRgn, content);
        region_rect(w, kWindowStructureRgn, structure);
        fprintf(stderr, "carbon window %08x class %u visible %d scalable %d content %d,%d-%d,%d structure %d,%d-%d,%d ns %ld\n",
                w->ref, w->window_class, w->visible, w->scalable, content[1], content[0], content[3], content[2],
                structure[1], structure[0], structure[3], structure[2], (long)[w->ns windowNumber]);
        if (w->visible && w->root_view) log_view(w, w->root_view, 1, VIEWS_DUMP);
    }
    fflush(stderr);
}

static void host_order_front(struct cwindow *w, int key)
{
    if (s32_headless() || !w->visible) return;
    host_syncing = 1;
    host_bring_front(w, key);
    host_ordered();
}

static void show_window(struct cwindow *w, int activate)
{
    if (w->visible) return;
    if (app_inactive() && (w->attributes & kWindowHideOnSuspendAttribute)) {
        w->latent_hidden = 1;
        return;
    }
    carbon_send_window_event(w->ref, kEventWindowShowing);
    if (!carbon_window(w->ref)) return;
    w->visible = 1;
    s32_display_review();
    if (!compositing(w)) {
        int16_t r[4];
        content_local_rect(w, r);
        struct qrgn *all = wm_rgn_new();
        wm_rgn_rect(all, r);
        erase_local(w, all);
        w->showing = 1;
        int32_t drawn = send_draw_content(w);
        if (carbon_window(w->ref)) w->showing = 0;
        if (drawn == eventNotHandledErr && carbon_window(w->ref)) invalidate_local(w, all);
        wm_rgn_free(all);
        if (!carbon_window(w->ref)) return;
    } else if (w->root_view) {
        mark_view_all(w->root_view);
    }
    int becomes_active = activate && (w->activation_scope == SCOPE_ALL ? front_activatable() == w
                                                                       : takes_activation(w) && frontmost_in_group(w));
    static int first_shown;
    if (becomes_active && !first_shown++) s32_request_activation();
    ctl_window_shown(w, 1);
    if (carbon_window(w->ref) && compositing(w)) ctl_render(w, NULL);
    if (!carbon_window(w->ref)) return;
    host_order_front(w, becomes_active);
    carbon_send_window_event(w->ref, kEventWindowShown);
    if (!carbon_window(w->ref)) return;
    if (activate) activate_shown(w);
    if (!carbon_window(w->ref)) return;
    s32_record_window([[w->ns title] UTF8String], (int)[w->ns contentLayoutRect].size.width, (int)[w->ns contentLayoutRect].size.height);
    dump_window(w);
    carbon_window_notify(w);
}

static void send_hiding(struct cwindow *w)
{
    carbon_send_window_event(w->ref, kEventWindowHiding);
    if (!carbon_window(w->ref)) return;
    w->visible = 0;
    s32_display_review();
    ctl_window_shown(w, 0);
    if (!carbon_window(w->ref)) return;
    if (!s32_headless()) {
        host_syncing = 1;
        [w->ns orderOut:nil];
        host_ordered();
    }
    if (focus_window == w->ref) set_focus(active_window == w->ref ? 0 : carbon_active_window());
    if (carbon_window(w->ref)) carbon_send_window_event(w->ref, kEventWindowHidden);
}

static void hide_window(struct cwindow *w)
{
    w->latent_hidden = 0;
    if (!w->visible) return;
    send_hiding(w);
    if (!carbon_window(w->ref)) return;
    w->collapsed = 0;
    if (w->ref == active_window) {
        struct cwindow *next = activatable_after(w);
        set_active(next);
        if (next && carbon_active_window() == next->ref) host_make_key(next);
    }
    if (carbon_window(w->ref)) carbon_window_notify(w);
}

static int32_t window_basic(struct cwindow *w, uint32_t event);
static int32_t window_standard(struct cwindow *w, uint32_t event);
static int32_t window_command(struct cwindow *w, uint32_t command);

static int32_t window_builtin(uint32_t target, uint32_t event, void *data)
{
    (void)target;
    struct cwindow *w = data;
    if (!carbon_window(w->ref)) return eventNotHandledErr;
    int32_t status = eventNotHandledErr;
    if (w->standard > 0) {
        status = window_standard(w, event);
        if (status != eventNotHandledErr || !carbon_window(w->ref)) return status;
    }
    status = window_basic(w, event);
    if (status != eventNotHandledErr) return status;
    return hiobject_default_handler(w->obj, event);
}

static uint32_t click_kind_for_part(int part)
{
    switch (part) {
    case inDrag: return kEventWindowClickDragRgn;
    case inGrow: return kEventWindowClickResizeRgn;
    case inGoAway: return kEventWindowClickCloseRgn;
    case inZoomIn:
    case inZoomOut: return kEventWindowClickZoomRgn;
    case inCollapseBox: return kEventWindowClickCollapseRgn;
    case inContent: return kEventWindowClickContentRgn;
    case inProxyIcon: return kEventWindowClickProxyIconRgn;
    case inToolbarButton: return kEventWindowClickToolbarButtonRgn;
    case inStructure: return kEventWindowClickStructureRgn;
    default: return 0;
    }
}

static uint32_t window_click_event(struct cwindow *w, uint32_t from, uint32_t kind, int part)
{
    uint32_t click = carbon_event_create(kEventClassWindow, kind, nil);
    double h = 0, v = 0;
    carbon_event_get_point(from, kEventParamMouseLocation, &h, &v);
    float p[2] = {(float)h, (float)v};
    carbon_event_set_param(click, kEventParamDirectObject, typeWindowRef, 4, &w->ref);
    carbon_event_set_param(click, kEventParamWindowRef, typeWindowRef, 4, &w->ref);
    carbon_event_set_param(click, kEventParamMouseLocation, typeHIPoint, 8, p);
    double left, top;
    carbon_window_structure_origin(w, &left, &top);
    float local[2] = {(float)(h - left), (float)(v - top)};
    carbon_event_set_param(click, kEventParamWindowMouseLocation, typeHIPoint, 8, local);
    int16_t code = (int16_t)part;
    carbon_event_set_param(click, kEventParamWindowPartCode, typeWindowPartCode, 2, &code);
    uint32_t modifiers = 0, clicks = 1;
    uint16_t button = 1;
    if (carbon_event_get_param(from, kEventParamKeyModifiers, typeUInt32, 4, &modifiers) || 1)
        carbon_event_set_param(click, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
    if (carbon_event_get_param(from, kEventParamMouseButton, typeMouseButton, 2, &button) || 1)
        carbon_event_set_param(click, kEventParamMouseButton, typeMouseButton, 2, &button);
    if (carbon_event_get_param(from, kEventParamClickCount, typeUInt32, 4, &clicks) || 1)
        carbon_event_set_param(click, kEventParamClickCount, typeUInt32, 4, &clicks);
    return click;
}

int32_t carbon_standard_click(struct cwindow *w, uint32_t click, uint32_t kind);

static uint32_t click_modifiers(uint32_t event)
{
    uint32_t modifiers = 0;
    carbon_event_get_param(event, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
    return modifiers;
}

static int behind_another(struct cwindow *w)
{
    return (w->ref != carbon_active_window() && w->activation_scope == SCOPE_ALL) || !frontmost_in_group(w);
}

/* returns whether the click goes on after it */
static int click_activates(struct cwindow *w, uint32_t event)
{
    uint32_t window = w->ref, modifiers = click_modifiers(event), activation = kActivateAndIgnoreClick;
    double h = 0, v = 0;
    carbon_event_get_point(event, kEventParamMouseLocation, &h, &v);
    float at[2] = {(float)h, (float)v};
    int16_t part = (int16_t)carbon_window_part(w, h, v), control_part = 0;
    struct hiobject *control = part == inContent ? ctl_find(w, ctl_global_to_window(w, h, v), &control_part, 0, 1) : NULL;
    uint32_t ask = carbon_event_create(kEventClassWindow, kEventWindowGetClickActivation, nil);
    carbon_event_set_param(ask, kEventParamDirectObject, typeWindowRef, 4, &window);
    carbon_event_set_param(ask, kEventParamWindowRef, typeWindowRef, 4, &window);
    carbon_event_set_param(ask, kEventParamMouseLocation, typeHIPoint, 8, at);
    carbon_event_set_param(ask, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
    carbon_event_set_param(ask, kEventParamWindowPartCode, typeWindowPartCode, 2, &part);
    carbon_event_set_param(ask, kEventParamWindowDefPart, typeWindowDefPartCode, 2, &part);
    if (control) carbon_event_set_param(ask, kEventParamControlRef, typeControlRef, 4, &control->ref);
    carbon_send(ask, w->target, 0);
    carbon_event_get_param(ask, kEventParamClickActivation, typeClickActivationResult, 4, &activation);
    carbon_event_release(ask);
    if (carbon_trace()) s32_warn("carbon: a click on window %08x behind another is answered with %u", window, activation);
    if (!carbon_window(window)) return 0;
    if (activation == kActivateAndIgnoreClick || activation == kActivateAndHandleClick) carbon_window_select(w);
    return activation == kActivateAndHandleClick || activation == kDoNotActivateAndHandleClick;
}

static int32_t standard_mouse_down(struct cwindow *w, uint32_t event)
{
    double h = 0, v = 0;
    if (!carbon_event_get_point(event, kEventParamMouseLocation, &h, &v)) return eventNotHandledErr;
    int part = carbon_window_part(w, h, v);
    uint32_t ref = w->ref;
    if (part != inDrag && behind_another(w) && (!click_activates(w, event) || !carbon_window(ref))) return noErr;
    if (part == inContent && compositing(w)) {
        int handled = 0;
        ctl_window_content_click(w, event, &handled);
        return handled ? noErr : eventNotHandledErr;
    }
    uint32_t kind = click_kind_for_part(part);
    if (!kind) return eventNotHandledErr;
    uint32_t click = window_click_event(w, event, kind, part);
    int32_t status = carbon_send(click, w->target, 0);
    carbon_event_release(click);
    return status;
}


int32_t carbon_standard_key(struct cwindow *w, uint32_t event);
int32_t carbon_basic_zoom(struct cwindow *w);

static int32_t window_standard(struct cwindow *w, uint32_t event)
{
    uint32_t cls = carbon_event_class(event), kind = carbon_event_kind(event);
    if (cls == kEventClassMouse && kind == kEventMouseDown) return standard_mouse_down(w, event);
    if (cls == kEventClassKeyboard) return carbon_standard_key(w, event);
    if (cls == kEventClassCommand && kind == kEventCommandProcess) {
        uint32_t command[4] = {0};
        carbon_event_get_param(event, kEventParamDirectObject, typeHICommand, sizeof(command), command);
        return window_command(w, command[1]);
    }
    if (cls != kEventClassWindow) return eventNotHandledErr;
    switch (kind) {
    case kEventWindowUpdate: {
        begin_update(w);
        uint32_t old = qt_raw_port();
        qt_set_current_port(w->port);
        carbon_send_window_event(w->ref, kEventWindowDrawContent);
        if (!carbon_window(w->ref)) return noErr;
        end_update(w);
        qt_set_current_port(old);
        return noErr;
    }
    case kEventWindowDrawContent:
        ctl_draw_window(w);
        return noErr;
    case kEventWindowClose:
        hiobject_release(w->obj);
        return noErr;
    case kEventWindowActivated:
    case kEventWindowDeactivated:
        carbon_send_window_event(w->ref, kind == kEventWindowActivated ? kEventWindowHandleActivate
                                                                       : kEventWindowHandleDeactivate);
        return eventNotHandledErr;
    case kEventWindowHandleActivate:
    case kEventWindowHandleDeactivate: {
        struct hiobject *root = ctl_root_control(w, 0);
        if (root) {
            if (kind == kEventWindowHandleActivate) ctl_set_active(root, 1);
            else ctl_set_active(root, 0);
        }
        return noErr;
    }
    default:
        if (kind >= kEventWindowClickDragRgn && kind <= kEventWindowClickStructureRgn)
            return carbon_standard_click(w, event, kind);
        return eventNotHandledErr;
    }
}

static int32_t window_basic(struct cwindow *w, uint32_t event)
{
    uint32_t cls = carbon_event_class(event), kind = carbon_event_kind(event);
    if (cls == kEventClassMouse && kind == kEventMouseDown) {
        if (!s32_headless() && ![NSApp isActive]) s32_request_activation();
        return eventNotHandledErr;
    }
    if (cls != kEventClassWindow) return eventNotHandledErr;
    switch (kind) {
    case kEventWindowGetClickActivation: {
        double h = 0, v = 0;
        carbon_event_get_point(event, kEventParamMouseLocation, &h, &v);
        int part = carbon_window_part(w, h, v);
        uint32_t result = part == inContent ? kActivateAndIgnoreClick
                        : (part == inGoAway || part == inZoomIn || part == inZoomOut || part == inCollapseBox)
                            ? kDoNotActivateAndHandleClick
                            : kActivateAndHandleClick;
        carbon_event_set_param(event, kEventParamClickActivation, typeClickActivationResult, 4, &result);
        return noErr;
    }
    case kEventWindowGetMinimumSize:
    case kEventWindowGetMaximumSize: {
        float *size = kind == kEventWindowGetMinimumSize ? w->min_size : w->max_size;
        int16_t q[2] = {(int16_t)lround(size[1]), (int16_t)lround(size[0])};
        carbon_event_set_param(event, kEventParamDimensions, typeQDPoint, 4, q);
        return noErr;
    }
    case kEventWindowZoom:
        return carbon_basic_zoom(w);
    case kEventWindowCollapse:
    case kEventWindowExpand: {
        uint32_t collapse = bridge_lookup("_CollapseWindow");
        uint32_t args[2] = {w->ref, kind == kEventWindowCollapse};
        if (collapse) cpu_call(collapse, args, 2);
        return noErr;
    }
    default:
        return eventNotHandledErr;
    }
}

static uint32_t modality_of(struct cwindow *w)
{
    if (!w->modality && class_group_index(w->window_class) == GROUP_MODAL) return kWindowModalityAppModal;
    return w->modality;
}

int carbon_window_blocked_by_modal(struct cwindow *w)
{
    struct cwindow **order;
    int n = window_order(&order);
    int blocked = 0;
    for (int k = 0; k < n; ++k) {
        struct cwindow *other = order[k];
        if (other == w) break;
        if (!other->visible || other->collapsed) continue;
        if (other->app_modal || modality_of(other) == kWindowModalityAppModal) {
            blocked = 1;
            break;
        }
    }
    if (!blocked && w->modality != kWindowModalityAppModal) {
        for (int k = 0; k < n; ++k) {
            struct cwindow *other = order[k];
            if (other != w && other->visible && other->app_modal && other->window_class != kFloatingWindowClass) {
                int above = 0;
                for (int j = 0; j < n && order[j] != other; ++j) {
                    if (order[j] == w) above = 1;
                }
                if (!above) blocked = 1;
            }
        }
    }
    if (!blocked) {
        for (struct cwindow *s = window_list; s; s = s->next) {
            if (!s->disposed && s->visible && s->modality == kWindowModalityWindowModal && s->modal_parent == w->ref) {
                blocked = 1;
                break;
            }
        }
    }
    free(order);
    return blocked;
}

int32_t carbon_click_modality(uint32_t event)
{
    uint32_t window = 0;
    carbon_event_get_param(event, kEventParamDirectObject, typeWindowRef, 4, &window);
    struct cwindow *w = carbon_window(window);
    uint32_t result = kHIModalClickAllowEvent;
    if (w && carbon_window_blocked_by_modal(w)) result = kHIModalClickIsModal | kHIModalClickAnnounce;
    carbon_event_set_param(event, kEventParamModalClickResult, typeModalClickResult, 4, &result);
    return noErr;
}

int carbon_route_click(uint32_t window, uint32_t event)
{
    struct cwindow *w = carbon_window(window);
    if (!w) return 1;
    double h = 0, v = 0;
    carbon_event_get_point(event, kEventParamMouseLocation, &h, &v);
    int16_t part = (int16_t)carbon_window_part(w, h, v);
    uint32_t modifiers = click_modifiers(event);
    uint32_t modality = carbon_event_create(kEventClassWindow, kEventWindowGetClickModality, nil);
    carbon_event_set_param(modality, kEventParamDirectObject, typeWindowRef, 4, &window);
    carbon_event_set_param(modality, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
    carbon_event_set_param(modality, kEventParamWindowPartCode, typeWindowPartCode, 2, &part);
    carbon_event_set_param(modality, kEventParamEventRef, typeEventRef, 4, &event);
    uint32_t result = kHIModalClickAllowEvent;
    if (carbon_send(modality, w->target, 0) == noErr)
        carbon_event_get_param(modality, kEventParamModalClickResult, typeModalClickResult, 4, &result);
    carbon_event_release(modality);
    if (!carbon_window(window)) return 0;
    if ((result & kHIModalClickIsModal) && !(result & kHIModalClickAllowEvent)) return 0;
    if (carbon_event_kind(event) != kEventMouseDown || !app_suspended || s32_headless()) return 1;
    return click_activates(w, event) && carbon_window(window);
}

void carbon_cursor_change(uint32_t window, uint32_t event)
{
    struct cwindow *w = carbon_window(window);
    double h = 0, v = 0;
    if (!w || !carbon_event_get_point(event, kEventParamMouseLocation, &h, &v) || !pt_in(w->guest, h, v)) return;
    uint32_t change = carbon_event_create(kEventClassWindow, kEventWindowCursorChange, nil);
    carbon_event_set_param(change, kEventParamDirectObject, typeWindowRef, 4, &window);
    int16_t q[2] = {(int16_t)lround(v), (int16_t)lround(h)};
    carbon_event_set_param(change, kEventParamMouseLocation, typeQDPoint, 4, q);
    uint32_t modifiers = carbon_input_state()->modifiers;
    carbon_event_set_param(change, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
    carbon_send(change, w->target, kEventTargetDontPropagate);
    carbon_event_release(change);
}

int32_t carbon_begin_app_modal(uint32_t window)
{
    struct cwindow *w = carbon_window(window);
    if (!w) return window ? errInvalidWindowRef : paramErr;
    if (!w->visible) return windowWrongStateErr;
    if (w->app_modal) return windowAppModalStateAlreadyExistsErr;
    w->app_modal = 1;
    return noErr;
}

int32_t carbon_end_app_modal(uint32_t window)
{
    struct cwindow *w = carbon_window(window);
    if (!w) return window ? errInvalidWindowRef : noErr;
    w->app_modal = 0;
    return noErr;
}


int32_t carbon_install_standard_handler(uint32_t target)
{
    struct cwindow *w = carbon_window_for_target(target);
    if (!w) return carbon_target_valid(target) ? noErr : paramErr;
    if (w->standard++ == 0) w->attributes |= kWindowStandardHandlerAttribute;
    return noErr;
}

int32_t carbon_remove_standard_handler(uint32_t target)
{
    struct cwindow *w = carbon_window_for_target(target);
    if (!w) return paramErr;
    if (w->standard > 0 && --w->standard == 0) w->attributes &= ~(uint64_t)kWindowStandardHandlerAttribute;
    return noErr;
}

uint32_t carbon_view_for_ref(uint32_t ref)
{
    struct hiobject *o = hiobject_live(ref);
    return o && o->kind == HI_VIEW ? ref : 0;
}

static NSWindowStyleMask style_for(uint32_t window_class, uint64_t attributes)
{
    NSWindowStyleMask style;
    switch (window_class) {
    case kDocumentWindowClass:
    case kAlertWindowClass:
    case kMovableAlertWindowClass:
    case kModalWindowClass:
    case kMovableModalWindowClass:
    case kFloatingWindowClass:
    case kUtilityWindowClass:
    case kDrawerWindowClass:
        style = NSWindowStyleMaskTitled;
        break;
    default:
        style = NSWindowStyleMaskBorderless;
        break;
    }
    if (attributes & kWindowNoTitleBarAttribute) style = NSWindowStyleMaskBorderless;
    if (style != NSWindowStyleMaskBorderless) {
        if (attributes & kWindowCloseBoxAttribute) style |= NSWindowStyleMaskClosable;
        if (attributes & kWindowCollapseBoxAttribute) style |= NSWindowStyleMaskMiniaturizable;
        if (attributes & (kWindowResizableAttribute | kWindowFullZoomAttribute)) style |= NSWindowStyleMaskResizable;
    }
    return style;
}

static int scalable_for(uint32_t window_class, uint64_t attributes)
{
    return window_class == kDocumentWindowClass && !(attributes & (kWindowResizableAttribute | kWindowNoTitleBarAttribute));
}

static uint32_t features_for(struct cwindow *w);

static void frameless_widths(struct cwindow *w)
{
    memset(w->frame_widths, 0, sizeof(w->frame_widths));
    if (w->frame_class == kPlainWindowClass) {
        w->frame_widths[0] = w->frame_widths[1] = w->frame_widths[2] = w->frame_widths[3] = 1;
    } else if (w->frame_class == kAltPlainWindowClass) {
        w->frame_widths[0] = w->frame_widths[1] = 1;
        w->frame_widths[2] = w->frame_widths[3] = 3;
    }
}

static void window_teardown(struct hiobject *o);

static struct cwindow *create_window(uint32_t window_class, uint64_t attributes, const int16_t guest[4])
{
    carbon_ui_ensure_app();
    ensure_groups();
    static int observing;
    if (!observing) {
        observing = 1;
        s32_display_add_observer(display_changed, NULL);
    }
    struct cwindow *w = calloc(1, sizeof(*w));
    int16_t at[4];
    memcpy(at, guest, sizeof(at));
    pull_in(NULL, at);
    guest = at;
    memcpy(w->guest, guest, sizeof(w->guest));
    memcpy(w->original, guest, sizeof(w->original));
    memcpy(w->user_state, guest, sizeof(w->user_state));
    w->window_class = w->frame_class = window_class;
    w->attributes = attributes;
    w->alpha = 1;
    w->kind = kApplicationWindowKind;
    w->scalable = scalable_for(window_class, attributes);
    w->activation_scope = activation_scope_for(window_class);
    w->min_size[0] = w->min_size[1] = 128;
    w->max_size[0] = w->max_size[1] = 32767;
    w->content_color[0] = w->content_color[1] = w->content_color[2] = 0xFFFF;
    w->update = wm_rgn_new();
    w->title = CFSTR("");
    w->features = features_for(w);
    w->sharing = kHIWindowSharingReadOnly;
    w->depth = kHIWindowDepth32Bit;
    w->availability = window_class == kDocumentWindowClass ? 0 : kHIWindowExposeHidden;
    w->standard = (attributes & kWindowStandardHandlerAttribute) ? 1 : 0;
    NSWindowStyleMask style = creating_custom ? NSWindowStyleMaskBorderless : style_for(window_class, attributes);
    w->frameless = style == NSWindowStyleMaskBorderless;
    if (w->frameless) frameless_widths(w);
    NSRect content = content_rect_from_qd(guest[0], guest[1], guest[2], guest[3]);
    NSRect initial = content;
    if (w->frameless) {
        int16_t s[4];
        structure_rect(w, s);
        initial = content_rect_from_qd(s[0], s[1], s[2], s[3]);
    }
    S32CarbonWindow *ns = [[S32CarbonWindow alloc] initWithContentRect:initial styleMask:style
                                                               backing:NSBackingStoreBuffered defer:NO];
    /* AppKit moves a new titled window that is not on the screen with the focus: to its x modulo 1120 and y modulo 832. */
    [ns setFrame:[ns frameRectForContentRect:initial] display:NO];
    w->ns = ns;
    [ns setAppearance:[NSAppearance appearanceNamed:NSAppearanceNameAqua]];
    [w->ns setReleasedWhenClosed:NO];
    allow_full_screen(w);
    [w->ns setDelegate:delegate];
    [w->ns setAcceptsMouseMovedEvents:YES];
    if (window_class == kFloatingWindowClass || window_class == kUtilityWindowClass) [w->ns setLevel:NSFloatingWindowLevel];
    if (window_class == kOverlayWindowClass) {
        [w->ns setLevel:CGWindowLevelForKey(kCGOverlayWindowLevelKey)];
        [w->ns setOpaque:NO];
        [w->ns setBackgroundColor:[NSColor clearColor]];
    }
    if (attributes & kWindowNoShadowAttribute) [w->ns setHasShadow:NO];
    if (attributes & kWindowIgnoreClicksAttribute) [w->ns setIgnoresMouseEvents:YES];
    if ((attributes & kWindowHideOnSuspendAttribute) && !s32_headless()) [w->ns setHidesOnDeactivate:YES];
    s32_debug("carbon: window class %u attributes %08llx: minimize %d, zoom %d, clicks through %d", window_class,
              (unsigned long long)attributes, [[ns standardWindowButton:NSWindowMiniaturizeButton] isEnabled],
              [[ns standardWindowButton:NSWindowZoomButton] isEnabled], [ns ignoresMouseEvents]);
    NSRect area = NSMakeRect(0, 0, initial.size.width, initial.size.height);
    S32CarbonContainer *container = [[S32CarbonContainer alloc] initWithFrame:area];
    S32CarbonView *view = [[S32CarbonView alloc] initWithFrame:NSMakeRect(0, 0, content.size.width, content.size.height)];
    [container addSubview:view];
    [w->ns setContentView:container];
    [w->ns makeFirstResponder:view];
    w->container = container;
    w->content = view;
    struct hiobject *o = hiobject_new(hiclass_find(CFSTR("com.apple.hiwindow")), HI_WINDOW, w, carbon_application_target());
    o->teardown = window_teardown;
    w->obj = o;
    w->ref = o->ref;
    w->target = o->target;
    carbon_target_set_builtin(w->target, window_builtin, w);
    view.windowRef = w->ref;
    container.windowRef = w->ref;
    ns.windowRef = w->ref;
    [view release];
    [container release];
    layout_content(w);
    struct cport *port = calloc(1, sizeof(*port));
    port->window = w->ref;
    port->ref = handle_for_opaque(port);
    w->port = port->ref;
    qd_window_record_new(port->ref, guest[3] - guest[1], guest[2] - guest[0]);
    carbon_views_create(w);
    update_views_geometry(w);
    if (s32_headless() || ![ns windowNumber]) w->cg_id = next_cg_id++;
    w->next = window_list;
    window_list = w;
    place_in_group(w, carbon_class_group(window_class), 0);
    return w;
}

static void unlink_window(struct cwindow *w)
{
    for (struct cwindow **link = &window_list; *link; link = &(*link)->next) {
        if (*link == w) {
            *link = w->next;
            break;
        }
    }
}

void carbon_window_release_extras(struct cwindow *w);

static void window_teardown(struct hiobject *o)
{
    struct cwindow *w = o->family;
    if (!w || w->disposed) return;
    uint32_t ref = w->ref;
    s32_debug("carbon: window %08x disposed", ref);
    if (w->visible) send_hiding(w);
    carbon_send_window_event(ref, kEventWindowClosed);
    uint32_t dispose = carbon_event_create(kEventClassWindow, kEventWindowDispose, nil);
    carbon_event_set_param(dispose, kEventParamDirectObject, typeWindowRef, 4, &ref);
    carbon_send(dispose, w->target, kEventTargetDontPropagate);
    carbon_event_release(dispose);
    carbon_window_release_extras(w);
    struct cwindow *next = activatable_after(w);
    carbon_queue_forget_window(ref, 0);
    w->disposed = 1;
    carbon_modal_window_gone(ref);
    if (w->group) group_remove(w->group, w);
    w->group = NULL;
    unlink_window(w);
    carbon_views_destroy(w);
    ((S32CarbonWindow *)w->ns).windowRef = 0;
    if (w->view_context) CGContextRelease(w->view_context);
    w->view_context = NULL;
    [w->ns setDelegate:nil];
    [w->ns orderOut:nil];
    [w->ns close];
    [w->ns release];
    w->ns = nil;
    s32_display_check_cover();
    w->container = w->content = nil;
    if (focus_window == ref) focus_window = 0;
    qt_forget_port(w->port);
    for (int k = 0; k < w->nproperties; ++k) free(w->properties[k].bytes);
    free(w->properties);
    w->properties = NULL;
    w->nproperties = 0;
    if (active_window == ref) {
        active_window = 0;
        set_active(next);
        if (next && carbon_window(next->ref)) host_make_key(next);
    }
    for (int k = 0; k < w->nobservers; ++k) w->observers[k].fn(ref, w->observers[k].context);
}

static void resize_port(struct cwindow *w)
{
    qd_window_record_size(w->port, w->guest[3] - w->guest[1], w->guest[2] - w->guest[0]);
}

static void put_rect_param(uint32_t event, uint32_t name, const int16_t r[4])
{
    carbon_event_set_param(event, name, typeQDRectangle, 8, r);
}

static uint32_t bounds_attributes(const int16_t old[4], const int16_t now[4], uint32_t extra)
{
    uint32_t attrs = extra;
    if (now[2] - now[0] != old[2] - old[0] || now[3] - now[1] != old[3] - old[1]) attrs |= kWindowBoundsChangeSizeChanged;
    if (now[0] != old[0] || now[1] != old[1]) attrs |= kWindowBoundsChangeOriginChanged;
    return attrs;
}

static int moves_untold;

static void tell_bounds_changed(struct cwindow *w, const int16_t original[4], const int16_t old[4], const int16_t now[4], uint32_t attributes)
{
    uint32_t ref = w->ref, event = carbon_event_create(kEventClassWindow, kEventWindowBoundsChanged, nil);
    carbon_event_set_param(event, kEventParamDirectObject, typeWindowRef, 4, &ref);
    carbon_event_set_param(event, kEventParamAttributes, typeUInt32, 4, &attributes);
    put_rect_param(event, kEventParamOriginalBounds, original);
    put_rect_param(event, kEventParamPreviousBounds, old);
    put_rect_param(event, kEventParamCurrentBounds, now);
    carbon_send(event, w->target, 0);
    carbon_event_release(event);
}

static void seen_before(const struct cwindow *w, int16_t r[4])
{
    for (int e = 0; e < 4; ++e) r[e] = (int16_t)(r[e] - w->untold[e & 1]);
}

void carbon_settle_moves(void)
{
    if (!moves_untold) return;
    moves_untold = 0;
    uint32_t moved[64];
    int n = 0;
    for (struct cwindow *w = window_list; w; w = w->next) {
        if (w->disposed || (!w->untold[0] && !w->untold[1])) continue;
        if (n < 64) moved[n++] = w->ref;
        else w->untold[0] = w->untold[1] = 0;
    }
    for (int k = 0; k < n; ++k) {
        struct cwindow *w = carbon_window(moved[k]);
        if (!w || (!w->untold[0] && !w->untold[1])) continue;
        int16_t old[4], now[4];
        memcpy(now, w->guest, 8);
        memcpy(old, w->guest, 8);
        seen_before(w, old);
        w->untold[0] = w->untold[1] = 0;
        tell_bounds_changed(w, old, old, now, kWindowBoundsChangeUserDrag | kWindowBoundsChangeOriginChanged);
    }
}

static int told_at_once(const struct cwindow *w)
{
    return !(w->attributes & kWindowCompositingAttribute) &&
           (w->window_class == kSimpleWindowClass || w->window_class == kPlainWindowClass || w->window_class == kOverlayWindowClass);
}

/* Who follows is settled before the program hears that a window is about to change: what it places from that event, or takes out of the
   group even for a moment, stays where it is. */
struct followers {
    int n;
    struct { uint32_t ref; unsigned placed; } window[];
};

static struct followers *followers_of(struct cwindow *w)
{
    struct cgroup *group = group_with(w, kWindowGroupAttrMoveTogether);
    if (!group) return NULL;
    int n = 0;
    for (struct cwindow *o = window_list; o; o = o->next) ++n;
    struct followers *f = malloc(sizeof(*f) + (size_t)n * sizeof(f->window[0]));
    f->n = 0;
    for (struct cwindow *o = window_list; o; o = o->next) {
        if (o == w || o->disposed || group_with(o, kWindowGroupAttrMoveTogether) != group) continue;
        f->window[f->n].ref = o->ref;
        f->window[f->n++].placed = o->placed;
    }
    return f;
}

/* They follow at once. Those with a frame say so, and get their event, when the program is back in its event loop. */
static void move_others(struct cwindow *w, const int16_t old[4], struct followers *f)
{
    int by[2] = {w->guest[0] - old[0], w->guest[1] - old[1]}, untold = 0;
    w->untold[0] = w->untold[1] = 0;
    for (int k = 0; f && (by[0] || by[1]) && k < f->n; ++k) {
        struct cwindow *o = carbon_window(f->window[k].ref);
        if (!o || o->placed != f->window[k].placed) continue;
        for (int e = 0; e < 4; ++e) o->guest[e] = (int16_t)(o->guest[e] + by[e & 1]);
        apply_geometry(o);
        if (told_at_once(o)) continue;
        o->untold[0] += by[0];
        o->untold[1] += by[1];
        untold = 1;
    }
    free(f);
    if (!untold || moves_untold) return;
    moves_untold = 1;
    CFRunLoopPerformBlock(CFRunLoopGetMain(), kCFRunLoopCommonModes, ^{ carbon_settle_moves(); });
    CFRunLoopWakeUp(CFRunLoopGetMain());
}

static int move_content_bounds(struct cwindow *w, const int16_t want[4], uint32_t extra, int front)
{
    int16_t old[4], now[4];
    memcpy(old, w->guest, 8);
    memcpy(now, want, 8);
    if (!(extra & (kWindowBoundsChangeUserDrag | kWindowBoundsChangeUserResize))) pull_in(w, now);
    if (!memcmp(now, old, 8) && extra) return 0;
    uint32_t ref = w->ref;
    uint32_t attrs = bounds_attributes(old, now, extra);
    struct followers *others = followers_of(w);
    uint32_t changing = carbon_event_create(kEventClassWindow, kEventWindowBoundsChanging, nil);
    carbon_event_set_param(changing, kEventParamDirectObject, typeWindowRef, 4, &ref);
    carbon_event_set_param(changing, kEventParamAttributes, typeUInt32, 4, &attrs);
    put_rect_param(changing, kEventParamOriginalBounds, (extra & (kWindowBoundsChangeUserDrag | kWindowBoundsChangeUserResize)) ? w->original : old);
    put_rect_param(changing, kEventParamPreviousBounds, old);
    put_rect_param(changing, kEventParamCurrentBounds, now);
    int32_t status = carbon_send(changing, w->target, 0);
    if (status == noErr) carbon_event_get_param(changing, kEventParamCurrentBounds, typeQDRectangle, 8, now);
    carbon_event_release(changing);
    if (!carbon_window(ref) || !memcmp(now, old, 8)) free(others);
    if (!carbon_window(ref)) return 0;
    if (!memcmp(now, old, 8)) {
        w->untold[0] = w->untold[1] = 0;
        if (front) carbon_window_select(w);
        return 0;
    }
    attrs = bounds_attributes(old, now, extra);
    int16_t from[4];
    memcpy(from, w->guest, 8);
    memcpy(w->guest, now, 8);
    w->placed++;
    resize_port(w);
    apply_geometry(w);
    move_others(w, from, others);
    if (front) carbon_window_select(w);
    if (!carbon_window(ref)) return 1;
    int grew = now[2] - now[0] > old[2] - old[0] || now[3] - now[1] > old[3] - old[1];
    if (grew && w->visible && !w->collapsed) {
        int16_t all[4], kept[4] = {0, 0, (int16_t)(old[2] - old[0]), (int16_t)(old[3] - old[1])};
        content_local_rect(w, all);
        struct qrgn *exposed = wm_rgn_new(), *keep = wm_rgn_new();
        wm_rgn_rect(exposed, all);
        wm_rgn_rect(keep, kept);
        wm_rgn_diff(exposed, keep);
        if (compositing(w)) {
            if (ctl_canvas(w)) mark_view_all(ctl_canvas(w));
        } else {
            erase_local(w, exposed);
            invalidate_local(w, exposed);
        }
        wm_rgn_free(exposed);
        wm_rgn_free(keep);
    }
    tell_bounds_changed(w, (extra & (kWindowBoundsChangeUserDrag | kWindowBoundsChangeUserResize)) ? w->original : old, old, now, attrs);
    return 1;
}

static int set_content_bounds(struct cwindow *w, const int16_t want[4], uint32_t extra)
{
    return move_content_bounds(w, want, extra, 0);
}

static uint64_t automatic_attributes(uint32_t window_class, uint64_t attributes)
{
    switch (window_class) {
    case kDocumentWindowClass:
        attributes |= kWindowInWindowMenuAttribute;
        break;
    case kFloatingWindowClass:
        attributes &= ~(uint64_t)kWindowCollapseBoxAttribute;
    case kHelpWindowClass:
    case kToolbarWindowClass:
        attributes |= kWindowHideOnSuspendAttribute;
        break;
    case kSheetWindowClass:
    case kSheetAlertWindowClass:
    case kDrawerWindowClass:
        attributes |= kWindowDoesNotCycleAttribute;
        break;
    case kOverlayWindowClass:
        attributes |= kWindowNoShadowAttribute;
        break;
    case kUtilityWindowClass:
        attributes &= ~(uint64_t)kWindowCollapseBoxAttribute;
        attributes |= kWindowHideOnFullScreenAttribute | ATTR(kHIWindowBitDoesNotHide);
        break;
    }
    if (attributes & kWindowCompositingAttribute) attributes |= ATTR(kHIWindowBitAutoCalibration);
    return attributes;
}

int32_t carbon_create_window(uint32_t window_class, uint64_t attributes, const int16_t bounds[4], uint32_t *out);
int32_t carbon_check_window_class(uint32_t window_class, uint64_t attributes);


int32_t carbon_create_window(uint32_t window_class, uint64_t attributes, const int16_t bounds[4], uint32_t *out)
{
    *out = 0;
    int32_t status = carbon_check_window_class(window_class, attributes);
    if (status != noErr) return status;
    struct cwindow *w = create_window(window_class, automatic_attributes(window_class, attributes), bounds);
    *out = w->ref;
    return noErr;
}

BRIDGE(b_CreateNewWindow)
{
    int16_t r[4];
    read_rect(A(c, 2), r);
    uint32_t ref = 0;
    int32_t status = carbon_create_window(A(c, 0), A(c, 1), r, &ref);
    s32_debug("carbon: window %08x class %u attributes %08x at (%d, %d, %d, %d)", ref, A(c, 0), A(c, 1), r[0], r[1],
              r[2], r[3]);
    if (A(c, 3)) gw32(A(c, 3), ref);
    R32(c, (uint32_t)status);
}

enum { COCOA_WINDOW_MAGIC = 0x53334357, COCOA_PORT_MAGIC = 0x53334350 };

struct cocoa_window;

struct cocoa_port {
    uint32_t magic;
    struct cocoa_window *window;
};

struct cocoa_window {
    uint32_t magic;
    uint32_t ref;
    uint32_t port_ref;
    struct cocoa_port port;
    NSWindow *ns;
    id resize_observer;
    struct observer observers[8];
    int nobservers;
    uint32_t pixels; /* what QuickDraw last had */
    int width, height;
};

static struct cocoa_window *cocoa_window(uint32_t ref)
{
    struct cocoa_window *w = handle_is(ref) ? handle_host(ref) : NULL;
    if (!w || cf_is_tagged(w) || w->magic != COCOA_WINDOW_MAGIC || w->ref != ref) return NULL;
    return w->ns ? w : NULL;
}

static struct cocoa_window *cocoa_window_for_port(uint32_t ref)
{
    struct cocoa_port *port = handle_is(ref) ? handle_host(ref) : NULL;
    if (!port || cf_is_tagged(port) || port->magic != COCOA_PORT_MAGIC) return NULL;
    return port->window && port->window->port_ref == ref && port->window->ns ? port->window : NULL;
}

static void cocoa_rects(struct cocoa_window *w, int16_t content[4], int16_t structure[4])
{
    NSRect f = s32_mode_guest_frame(w->ns), inner = [w->ns contentRectForFrameRect:f];
    uint32_t top = 0;
    s32_display_room(NULL, &top);
    int16_t s[4] = {(int16_t)lround(top - NSMaxY(f)), (int16_t)lround(NSMinX(f)), (int16_t)lround(top - NSMinY(f)), (int16_t)lround(NSMaxX(f))};
    int16_t r[4] = {(int16_t)lround(top - NSMaxY(inner)), (int16_t)lround(NSMinX(inner)), (int16_t)lround(top - NSMinY(inner)),
                    (int16_t)lround(NSMaxX(inner))};
    if (structure) memcpy(structure, s, 8);
    if (content) memcpy(content, r, 8);
}

static void cocoa_port_rect(struct cocoa_window *w, int16_t r[4])
{
    int16_t s[4];
    cocoa_rects(w, NULL, s);
    r[0] = r[1] = 0;
    r[2] = (int16_t)(s[2] - s[0]);
    r[3] = (int16_t)(s[3] - s[1]);
}

/* The Window Manager answers for a Cocoa window but leaves its place and size to AppKit. */
static uint32_t cocoa_status(uint32_t ref) { return cocoa_window(ref) ? noErr : (uint32_t)errInvalidWindowRef; }

BRIDGE(b_DisposeWindow)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (w) hiobject_release(w->obj);
}

BRIDGE(b_ShowWindow)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (w) show_window(w, 1);
    else if (cocoa_window(A(c, 0))) [cocoa_window(A(c, 0))->ns orderFront:nil];
}

BRIDGE(b_HideWindow)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (w) hide_window(w);
    else if (cocoa_window(A(c, 0))) [cocoa_window(A(c, 0))->ns orderOut:nil];
}

BRIDGE(b_ShowHide)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) return;
    if (!(uint8_t)A(c, 1)) {
        w->latent_hidden = 0;
        if (!w->visible) return;
        int active = w->ref == active_window;
        send_hiding(w);
        if (active && active_window == w->ref) active_window = 0;
        return;
    }
    show_window(w, 0);
}

BRIDGE(b_SelectWindow)
{
    carbon_window_select(carbon_window(A(c, 0)));
}

BRIDGE(b_BringToFront)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) return;
    move_to_front(w);
    host_order_front(w, 0);
}

/* Behind a window of another group is as close to it as the item's group allows. */
static int index_behind(struct cgroup *in, struct cwindow *behind)
{
    if (!behind || !behind->group) return -1;
    void *item = behind;
    for (struct cgroup *g = behind->group; g; item = g, g = g->parent)
        if (g == in) return group_index_of(in, item) + 1;
    struct cwindow **order;
    int n = window_order(&order), index = -1;
    for (int k = 0; k < n && order[k] != behind; ++k)
        if (order[k]->group == in) n = 0;
    if (n) index = 0;
    free(order);
    return index;
}

BRIDGE(b_SendBehind)
{
    struct cwindow *w = carbon_window(A(c, 0)), *behind = carbon_window(A(c, 1));
    if (!w || !w->group || w == behind) return;
    struct cgroup *layer = layer_of(w), *in = layer ? layer->parent : w->group;
    if (layer && behind && layer_of(behind) == layer) return;
    void *item = layer ? (void *)layer : w;
    group_remove(in, item);
    group_insert(in, index_behind(in, behind), layer != NULL, item);
    if (!s32_headless() && w->visible) {
        host_syncing = 1;
        if (layer) host_order_layer(w, behind ? behind->ns : nil, !behind);
        else if (behind) [w->ns orderWindow:NSWindowBelow relativeTo:[behind->ns windowNumber]];
        else [w->ns orderBack:nil];
        host_syncing = 0;
    }
    if (w->ref == carbon_active_window()) recompute_active();
}

BRIDGE(b_ActivateWindow)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    if ((uint8_t)A(c, 1)) {
        if (w->activation_scope != SCOPE_ALL) {
            activate_shown(w);
        } else {
            active_window = w->ref;
            w->hilited = 1;
            set_focus(w->ref);
            if (carbon_window(w->ref)) send_activation(w, 1);
        }
        if (carbon_window(w->ref)) host_make_key(w);
    } else {
        if (w->ref == carbon_active_window()) active_window = 0;
        send_activation(w, 0);
    }
    R32(c, noErr);
}

BRIDGE(b_FrontWindow) { R32(c, carbon_front_window()); }

BRIDGE(b_FrontNonFloatingWindow)
{
    struct cwindow **order;
    int n = window_order(&order);
    uint32_t found = 0;
    for (int k = 0; k < n && !found; ++k) {
        struct cwindow *w = order[k];
        int group = class_group_index(w->window_class);
        if (w->visible && group != GROUP_FLOATING && group != GROUP_UTILITY && group != GROUP_HELP && group != GROUP_OVERLAY)
            found = w->ref;
    }
    free(order);
    R32(c, found);
}

BRIDGE(b_ActiveNonFloatingWindow) { R32(c, carbon_active_window()); }
BRIDGE(b_GetUserFocusWindow) { R32(c, carbon_focus_window()); }

BRIDGE(b_SetUserFocusWindow)
{
    uint32_t window = A(c, 0);
    if (window == 0xFFFFFFFFu) {
        window = carbon_active_window();
    } else if (!carbon_window(window)) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    set_focus(window);
    R32(c, noErr);
}

BRIDGE(b_IsWindowVisible)
{
    struct cwindow *w = carbon_window(A(c, 0));
    struct cocoa_window *cocoa = w ? NULL : cocoa_window(A(c, 0));
    R32(c, cocoa ? [cocoa->ns isVisible] : w && w->visible);
}

static int window_active(struct cwindow *w)
{
    if (!w || !w->visible) return 0;
    if (w->activation_scope == SCOPE_ALL) {
        if (app_suspended) return 0;
        struct cwindow *active = carbon_window(carbon_active_window());
        if (!active) return w->hilited;
        if (active == w) return 1;
        return w->group && w->group == active->group && (w->group->attributes & kWindowGroupAttrSharedActivation);
    }
    return w->hilited && frontmost_in_group(w);
}

BRIDGE(b_IsWindowActive) 
{
    struct cocoa_window *cocoa = cocoa_window(A(c, 0));
    R32(c, cocoa ? [cocoa->ns isMainWindow] || [cocoa->ns isKeyWindow] : window_active(carbon_window(A(c, 0))));
}
BRIDGE(b_IsValidWindowPtr) { R32(c, carbon_window(A(c, 0)) || cocoa_window(A(c, 0))); }

BRIDGE(b_IsWindowCollapsed)
{
    struct cwindow *w = carbon_window(A(c, 0));
    R32(c, w && w->collapsed);
}

static void host_collapse(struct cwindow *w)
{
    if (s32_headless()) return;
    host_syncing = 1;
    if (w->collapsed) [w->ns miniaturize:nil];
    else [w->ns deminiaturize:nil];
    host_syncing = 0;
}

static void collapsed_inactive(struct cwindow *w)
{
    if (w->ref != active_window) return;
    struct cwindow *next = activatable_after(w);
    if (next) move_to_front(next);
    set_active(next);
    if (next && carbon_window(next->ref)) host_make_key(next);
}

static void collapse_window(struct cwindow *w, int collapse)
{
    uint32_t ref = w->ref;
    if (!w->visible || collapse == w->collapsed) return;
    carbon_send_window_event(ref, collapse ? kEventWindowCollapsing : kEventWindowExpanding);
    if (!carbon_window(ref)) return;
    w->collapsed = collapse;
    host_collapse(w);
    if (collapse) collapsed_inactive(w);
    else activate_shown(w);
    if (carbon_window(ref)) carbon_send_window_event(ref, collapse ? kEventWindowCollapsed : kEventWindowExpanded);
}

/* A program may collapse its full screen window as it is left, and wait for kEventWindowExpanded before it goes on.
   AppKit doesn't always put such a window into the Dock. If it isn't there, no click can expand it, so coming back does. */
static void expand_kept_windows(void)
{
    for (;;) {
        struct cwindow *w = window_list;
        while (w && !(w->visible && w->collapsed && w->ns && ![w->ns isMiniaturized])) w = w->next;
        if (!w) return;
        uint32_t ref = w->ref;
        collapse_window(w, 0);
        w = carbon_window(ref);
        if (w && w->collapsed) return;
    }
}

BRIDGE(b_CollapseWindow)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (w) collapse_window(w, (uint8_t)A(c, 1) != 0);
    R32(c, w ? noErr : (uint32_t)errInvalidWindowRef);
}

BRIDGE(b_GetWindowClass)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (A(c, 1)) gw32(A(c, 1), w ? w->window_class : cocoa_window(A(c, 0)) ? kDocumentWindowClass : 0);
    R32(c, w ? noErr : cocoa_status(A(c, 0)));
}

BRIDGE(b_GetWindowAttributes)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (A(c, 1)) gw32(A(c, 1), w ? (uint32_t)w->attributes : 0);
    R32(c, w ? noErr : cocoa_status(A(c, 0)));
}

int32_t carbon_change_attributes(struct cwindow *w, uint64_t set, uint64_t clear);


BRIDGE(b_ChangeWindowAttributes)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    R32(c, (uint32_t)carbon_change_attributes(w, A(c, 1), A(c, 2)));
}

static int has_button(struct cwindow *w, uint64_t attribute)
{
    if (!nominal_title(w) || (w->attributes & kWindowNoTitleBarAttribute)) return 0;
    return w->frame_class == kDocumentWindowClass || (w->attributes & attribute);
}

static void framed_content(struct cwindow *w, int16_t out[4])
{
    memcpy(out, w->guest, 8);
    if (!w->framed || !w->content_view || w->content_view == w->root_view) return;
    CGRect r = ctl_window_rect(w->content_view);
    out[0] = (int16_t)(w->guest[0] + lround(CGRectGetMinY(r)));
    out[1] = (int16_t)(w->guest[1] + lround(CGRectGetMinX(r)));
    out[2] = (int16_t)(w->guest[0] + lround(CGRectGetMaxY(r)));
    out[3] = (int16_t)(w->guest[1] + lround(CGRectGetMaxX(r)));
}

static int16_t region_rect(struct cwindow *w, uint32_t region, int16_t out[4])
{
    int16_t s[4];
    structure_rect(w, s);
    memset(out, 0, 8);
    int titled = nominal_title(w) > 0, untitled = w->frame_class == kAlertWindowClass || w->frame_class == kModalWindowClass;
    int named = titled && w->title && CFStringGetLength(w->title) && !(w->attributes & kWindowNoTitleBarAttribute);
    switch (region) {
    case kWindowStructureRgn:
        memcpy(out, s, 8);
        return noErr;
    case kWindowContentRgn:
        framed_content(w, out);
        return noErr;
    case kWindowGlobalPortRgn:
        memcpy(out, w->guest, 8);
        return noErr;
    case kWindowUpdateRgn:
        wm_rgn_bounds(w->update, out);
        if (rect_empty(out)) {
            out[0] = out[2] = s[0];
            out[1] = out[3] = s[1];
        } else {
            out[0] = (int16_t)(out[0] + w->guest[0]);
            out[1] = (int16_t)(out[1] + w->guest[1]);
            out[2] = (int16_t)(out[2] + w->guest[0]);
            out[3] = (int16_t)(out[3] + w->guest[1]);
        }
        return noErr;
    case kWindowOpaqueRgn:
        if (w->frame_class != kOverlayWindowClass) memcpy(out, (w->attributes & kWindowMetalAttribute) ? s : w->guest, 8);
        return noErr;
    case kWindowTitleBarRgn:
    case kWindowDragRgn:
        title_bar_rect(w, out);
        return titled || untitled ? noErr : errWindowRegionCodeInvalid;
    case kWindowTitleTextRgn:
        if (named) title_bar_rect(w, out);
        return named || untitled ? noErr : errWindowRegionCodeInvalid;
    case kWindowTitleProxyIconRgn:
        return named ? noErr : errWindowRegionCodeInvalid;
    case kWindowCloseBoxRgn:
        if (w->attributes & kWindowCloseBoxAttribute) button_rect(w, NSWindowCloseButton, out);
        return has_button(w, kWindowCloseBoxAttribute) || untitled ? noErr : errWindowRegionCodeInvalid;
    case kWindowZoomBoxRgn:
        if (w->attributes & kWindowFullZoomAttribute) button_rect(w, NSWindowZoomButton, out);
        return has_button(w, kWindowFullZoomAttribute) || untitled ? noErr : errWindowRegionCodeInvalid;
    case kWindowCollapseBoxRgn:
        if (w->attributes & kWindowCollapseBoxAttribute) button_rect(w, NSWindowMiniaturizeButton, out);
        return has_button(w, kWindowCollapseBoxAttribute) || untitled ? noErr : errWindowRegionCodeInvalid;
    case kWindowGrowRgn:
        if (!(w->attributes & kWindowResizableAttribute)) return untitled ? noErr : errWindowRegionCodeInvalid;
        out[0] = (int16_t)(w->guest[2] - 15);
        out[1] = (int16_t)(w->guest[3] - 15);
        out[2] = w->guest[2];
        out[3] = w->guest[3];
        return noErr;
    case kWindowToolbarButtonRgn:
        return w->toolbar_height || untitled ? noErr : errWindowRegionCodeInvalid;
    default:
        return errWindowRegionCodeInvalid;
    }
}

BRIDGE(b_GetWindowBounds)
{
    struct cwindow *w = carbon_window(A(c, 0));
    struct cocoa_window *cocoa = w ? NULL : cocoa_window(A(c, 0));
    if (cocoa) {
        int16_t content[4], structure[4], none[4] = {0};
        cocoa_rects(cocoa, content, structure);
        uint16_t region = (uint16_t)A(c, 1);
        write_rect(A(c, 2), region == kWindowStructureRgn || region == kWindowOpaqueRgn ? structure :
                            region == kWindowContentRgn || region == kWindowGlobalPortRgn ? content : none);
        R32(c, noErr);
        return;
    }
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    int16_t r[4];
    uint16_t code = (uint16_t)A(c, 1);
    int16_t status;
    if (w->custom_def && code != kWindowStructureRgn && code != kWindowContentRgn && code != kWindowGlobalPortRgn &&
        code != kWindowUpdateRgn) {
        struct qrgn *q = wm_rgn_new();
        status = (int16_t)carbon_window_region(w, code, q);
        wm_rgn_bounds(q, r);
        wm_rgn_free(q);
    } else {
        status = region_rect(w, code, r);
    }
    if (status == noErr && !rect_empty(r)) seen_before(w, r);
    if (status == noErr) write_rect(A(c, 2), r);
    R32(c, (uint32_t)(int32_t)status);
}

static int usable_size(double width, double height) { return width >= 0 && height >= 0 && (width > 0 || height > 0); }

BRIDGE(b_SetWindowBounds)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, cocoa_status(A(c, 0)));
        return;
    }
    int16_t r[4];
    read_rect(A(c, 2), r);
    uint16_t region = (uint16_t)A(c, 1);
    s32_debug("carbon: window %08x region %u bounds set to (%d, %d, %d, %d)", A(c, 0), region, r[0], r[1], r[2], r[3]);
    if (!usable_size(r[3] - r[1], r[2] - r[0])) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (region == kWindowStructureRgn) {
        int16_t wd[4];
        structure_widths(w, wd);
        r[0] = (int16_t)(r[0] + wd[0]);
        r[1] = (int16_t)(r[1] + wd[1]);
        r[2] = (int16_t)(r[2] - wd[2]);
        r[3] = (int16_t)(r[3] - wd[3]);
    } else if (region != kWindowContentRgn) {
        R32(c, (uint32_t)errWindowRegionCodeInvalid);
        return;
    } else {
        int16_t now[4];
        framed_content(w, now);
        for (int k = 0; k < 4; ++k) r[k] = (int16_t)(r[k] + w->guest[k] - now[k]);
    }
    set_content_bounds(w, r, 0);
    R32(c, noErr);
}

BRIDGE(b_GetWindowPortBounds)
{
    struct cwindow *w = carbon_window(A(c, 0));
    struct cocoa_window *cocoa = w ? NULL : cocoa_window(A(c, 0));
    if (!w && !cocoa) return;
    int16_t r[4];
    if (cocoa) cocoa_port_rect(cocoa, r);
    else wm_port_rect(w->port, r);
    write_rect(A(c, 1), r);
    R32(c, A(c, 1));
}

BRIDGE(b_SizeWindow)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) return;
    int16_t r[4], width = (int16_t)A(c, 1), height = (int16_t)A(c, 2);
    if (!width && !height) return;
    memcpy(r, w->guest, 8);
    r[2] = (int16_t)(r[0] + (height > 0 ? height : 0));
    r[3] = (int16_t)(r[1] + (width > 0 ? width : 0));
    set_content_bounds(w, r, 0);
}

BRIDGE(b_MoveWindow)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) return;
    int16_t r[4];
    int16_t dh = (int16_t)((int16_t)A(c, 1) - w->guest[1]), dv = (int16_t)((int16_t)A(c, 2) - w->guest[0]);
    r[0] = (int16_t)(w->guest[0] + dv);
    r[2] = (int16_t)(w->guest[2] + dv);
    r[1] = (int16_t)(w->guest[1] + dh);
    r[3] = (int16_t)(w->guest[3] + dh);
    move_content_bounds(w, r, 0, (uint8_t)A(c, 3));
}

static void guest_display_size(double *width, double *height)
{
    uint32_t w = 0, h = 0;
    s32_display_mode(&w, &h, NULL);
    if (w && h) {
        *width = w;
        *height = h;
        return;
    }
    NSScreen *screen = [[NSScreen screens] firstObject];
    NSSize size = screen ? [screen frame].size : NSMakeSize(1280, 800);
    *width = size.width;
    *height = size.height;
}

/* How far the menu bar reaches down in the program's coordinates, which begin below a camera in the display. */
int menu_bar_edge(void)
{
    double edge = menu_bar_height() - s32_display_strip();
    NSScreen *screen = s32_headless() || s32_display_mode_switched() ? nil : [[NSScreen screens] firstObject];
    if (screen) edge = fmax(edge, NSMaxY(s32_screen_area(screen)) - NSMaxY([screen visibleFrame]));
    return (int)lround(fmax(edge, 0));
}

static void available_bounds(int16_t out[4])
{
    uint32_t width = 0, height = 0;
    s32_display_room(&width, &height);
    out[0] = (int16_t)carbon_menu_bar_height();
    out[1] = 0;
    out[2] = (int16_t)height;
    out[3] = (int16_t)width;
    if (s32_headless() || s32_display_mode_switched()) return;
    NSScreen *screen = [[NSScreen screens] firstObject];
    if (!screen) return;
    NSRect full = s32_screen_area(screen), visible = NSIntersectionRect([screen visibleFrame], full);
    out[1] = (int16_t)lround(visible.origin.x - full.origin.x);
    out[2] = (int16_t)lround(NSMaxY(full) - visible.origin.y);
    out[3] = (int16_t)lround(NSMaxX(visible) - full.origin.x);
}

static void standard_state(struct cwindow *w, int16_t out[4])
{
    if (w->has_standard_state) {
        memcpy(out, w->standard_state, 8);
        return;
    }
    int16_t a[4], wd[4];
    available_bounds(a);
    structure_widths(w, wd);
    out[0] = (int16_t)(a[0] + wd[0]);
    out[1] = (int16_t)(a[1] + wd[1]);
    out[2] = (int16_t)(a[2] - wd[2]);
    out[3] = (int16_t)(a[3] - wd[3]);
}

static int in_standard_state(struct cwindow *w)
{
    int16_t r[4];
    standard_state(w, r);
    return !memcmp(r, w->guest, 8);
}

int32_t carbon_reposition_window(struct cwindow *w, struct cwindow *parent, uint32_t method);


BRIDGE(b_RepositionWindow)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    R32(c, (uint32_t)carbon_reposition_window(w, carbon_window(A(c, 1)), A(c, 2)));
}

static void set_title(struct cwindow *w, CFStringRef title)
{
    CFStringRef copy = CFStringCreateCopy(NULL, title ? title : CFSTR(""));
    if (w->title) CFRelease(w->title);
    w->title = copy;
    NSWindow *ns = w->ns;
    NSString *text = (NSString *)copy;
    if (pthread_main_np()) [ns setTitle:text];
    else s32_main_turn(^{ [ns setTitle:text]; });
    carbon_send_window_event(w->ref, kEventWindowTitleChanged);
}

BRIDGE(b_SetWindowTitleWithCFString)
{
    struct cwindow *w = carbon_window(A(c, 0));
    CFStringRef title = (CFStringRef)s32_cf_from_guest(A(c, 1));
    if (w && title && CFGetTypeID(title) == CFStringGetTypeID()) set_title(w, title);
    R32(c, w ? noErr : cocoa_status(A(c, 0)));
}

BRIDGE(b_CopyWindowTitleAsCFString)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w && !cocoa_window(A(c, 0))) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    CFStringRef copy = CFStringCreateCopy(NULL, w && w->title ? w->title : CFSTR(""));
    if (A(c, 1)) gw32(A(c, 1), s32_cf_to_guest(copy));
    R32(c, noErr);
}

BRIDGE(b_SetWTitle)
{
    struct cwindow *w = carbon_window(A(c, 0));
    const uint8_t *p = AP(c, 1);
    if (!w || !p) return;
    CFStringRef title = CFStringCreateWithBytes(NULL, p + 1, p[0], kCFStringEncodingMacRoman, false);
    set_title(w, title ? title : CFSTR(""));
    if (title) CFRelease(title);
}

BRIDGE(b_SetWRefCon)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (w) w->refcon = A(c, 1);
}

BRIDGE(b_GetWRefCon)
{
    struct cwindow *w = carbon_window(A(c, 0));
    R32(c, w ? w->refcon : 0);
}

static struct property *find_property(struct cwindow *w, uint32_t creator, uint32_t tag)
{
    for (int k = 0; k < w->nproperties; ++k) {
        if (w->properties[k].creator == creator && w->properties[k].tag == tag) return &w->properties[k];
    }
    return NULL;
}

BRIDGE(b_SetWindowProperty)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    struct property *p = find_property(w, A(c, 1), A(c, 2));
    if (!p) {
        w->properties = realloc(w->properties, (size_t)(w->nproperties + 1) * sizeof(*w->properties));
        p = &w->properties[w->nproperties++];
        memset(p, 0, sizeof(*p));
        p->creator = A(c, 1);
        p->tag = A(c, 2);
    }
    uint8_t *bytes = malloc(A(c, 3) ? A(c, 3) : 1);
    if (A(c, 3) && A(c, 4)) memcpy(bytes, AP(c, 4), A(c, 3));
    free(p->bytes);
    p->bytes = bytes;
    p->size = A(c, 3);
    R32(c, noErr);
}

BRIDGE(b_GetWindowProperty)
{
    struct cwindow *w = carbon_window(A(c, 0));
    struct property *p = w ? find_property(w, A(c, 1), A(c, 2)) : NULL;
    if (!p) {
        R32(c, (uint32_t)(w ? errWindowPropertyNotFound : errInvalidWindowRef));
        return;
    }
    uint32_t n = A(c, 3) < p->size ? A(c, 3) : p->size;
    if (A(c, 5) && n) memcpy(AP(c, 5), p->bytes, n);
    if (A(c, 4)) gw32(A(c, 4), p->size);
    R32(c, noErr);
}

BRIDGE(b_GetWindowPropertySize)
{
    struct cwindow *w = carbon_window(A(c, 0));
    struct property *p = w ? find_property(w, A(c, 1), A(c, 2)) : NULL;
    if (!p) {
        R32(c, (uint32_t)(w ? errWindowPropertyNotFound : errInvalidWindowRef));
        return;
    }
    if (A(c, 3)) gw32(A(c, 3), p->size);
    R32(c, noErr);
}

BRIDGE(b_RemoveWindowProperty)
{
    struct cwindow *w = carbon_window(A(c, 0));
    struct property *p = w ? find_property(w, A(c, 1), A(c, 2)) : NULL;
    if (!p) {
        R32(c, (uint32_t)(w ? noErr : errInvalidWindowRef));
        return;
    }
    free(p->bytes);
    *p = w->properties[--w->nproperties];
    R32(c, noErr);
}

BRIDGE(b_SetWindowAlpha)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        if (cocoa_window(A(c, 0))) [cocoa_window(A(c, 0))->ns setAlphaValue:AF(c, 1)];
        R32(c, cocoa_status(A(c, 0)));
        return;
    }
    w->alpha = AF(c, 1);
    [w->ns setAlphaValue:w->alpha];
    R32(c, noErr);
}

BRIDGE(b_GetWindowAlpha)
{
    struct cwindow *w = carbon_window(A(c, 0));
    struct cocoa_window *cocoa = w ? NULL : cocoa_window(A(c, 0));
    float alpha = cocoa ? (float)[cocoa->ns alphaValue] : w ? (float)w->alpha : 1;
    if (A(c, 1)) memcpy(AP(c, 1), &alpha, 4);
    R32(c, w ? noErr : cocoa_status(A(c, 0)));
}

BRIDGE(b_GetWindowResizeLimits)
{
    struct cwindow *w = carbon_window(A(c, 0));
    float minimum[2] = {64, 64}, maximum[2] = {32767, 32767};
    if (w) {
        memcpy(minimum, w->min_size, 8);
        memcpy(maximum, w->max_size, 8);
    }
    if (A(c, 1)) memcpy(AP(c, 1), minimum, 8);
    if (A(c, 2)) memcpy(AP(c, 2), maximum, 8);
    R32(c, w ? noErr : (uint32_t)errInvalidWindowRef);
}

struct cgroup *carbon_group(uint32_t ref)
{
    ensure_groups();
    if (!handle_is(ref)) return NULL;
    struct cgroup *g = handle_host(ref);
    if (!g || cf_is_tagged(g)) return NULL;
    if (g == root_group) return g;
    for (int k = 0; k < GROUP_COUNT; ++k) {
        if (class_groups[k] == g) return g;
    }
    extern struct cgroup **carbon_custom_groups(int *n);
    int n = 0;
    struct cgroup **list = carbon_custom_groups(&n);
    for (int k = 0; k < n; ++k) {
        if (list[k] == g) return g->released ? NULL : g;
    }
    return NULL;
}

static struct cgroup **custom_groups;
static int ncustom_groups;

struct cgroup **carbon_custom_groups(int *n)
{
    *n = ncustom_groups;
    return custom_groups;
}

static struct cgroup *new_custom_group(uint32_t attributes)
{
    ensure_groups();
    struct cgroup *g = group_new(0);
    g->attributes = attributes;
    g->parent = root_group;
    group_insert(root_group, 0, 1, g);
    custom_groups = realloc(custom_groups, (size_t)(ncustom_groups + 1) * sizeof(*custom_groups));
    custom_groups[ncustom_groups++] = g;
    return g;
}

static int32_t promoted_level(struct cgroup *g)
{
    int32_t level = g->level[0];
    if (g->has_promoted) return g->level[2];
    if (g->class_group || (g->attributes & kWindowGroupAttrFixedLevel) || !g->parent) return level;
    for (int k = group_index_of(g->parent, g) + 1; k < g->parent->nitems; ++k) {
        if (!g->parent->items[k].is_group) continue;
        int32_t beneath = promoted_level(g->parent->items[k].p);
        return beneath > level ? beneath : level;
    }
    return level;
}

static int32_t group_level(struct cgroup *g)
{
    for (; g; g = g->parent) {
        if (g->has_level || g->class_group) return g->level[0];
    }
    return (int32_t)CGWindowLevelForKey(kCGNormalWindowLevelKey);
}

static NSInteger usual_level(struct cgroup *g)
{
    for (; g; g = g->parent) {
        if (g == class_groups[GROUP_FLOATING] || g == class_groups[GROUP_UTILITY]) return NSFloatingWindowLevel;
        if (g == class_groups[GROUP_OVERLAY]) return CGWindowLevelForKey(kCGOverlayWindowLevelKey);
    }
    return NSNormalWindowLevel;
}

static int level_is_given(struct cgroup *g)
{
    for (; g && !g->class_group; g = g->parent)
        if (g->has_level) return 1;
    return !g;
}

static NSInteger given_level(struct cgroup *g) { return g && level_is_given(g) ? group_level(g) : usual_level(g); }

static void apply_group_level(struct cwindow *w)
{
    if (w->group && !s32_headless() && w->ns && level_is_given(w->group)) [w->ns setLevel:group_level(w->group)];
}

static void apply_levels(void)
{
    for (struct cwindow *w = window_list; w; w = w->next) {
        if (!w->disposed) apply_group_level(w);
    }
}

static void release_group(struct cgroup *g)
{
    if (!g || g->class_group || g->released) return;
    if (--g->refs > 0) return;
    g->released = 1;
    while (g->nitems) {
        struct gitem item = g->items[0];
        group_remove(g, item.p);
        if (item.is_group) {
            struct cgroup *child = item.p;
            child->parent = root_group;
            group_insert(root_group, 0, 1, child);
        } else {
            struct cwindow *w = item.p;
            w->group = NULL;
            place_in_group(w, carbon_class_group(w->window_class), 0);
        }
    }
    if (g->parent) group_remove(g->parent, g);
    g->parent = NULL;
    if (g->name) CFRelease(g->name);
    g->name = NULL;
}

BRIDGE(b_CreateWindowGroup)
{
    struct cgroup *g = new_custom_group(A(c, 0));
    if (A(c, 1)) gw32(A(c, 1), g->ref);
    R32(c, noErr);
}

BRIDGE(b_ReleaseWindowGroup)
{
    struct cgroup *g = carbon_group(A(c, 0));
    if (!g) {
        R32(c, (uint32_t)windowGroupInvalidErr);
        return;
    }
    release_group(g);
    R32(c, noErr);
}

BRIDGE(b_RetainWindowGroup)
{
    struct cgroup *g = carbon_group(A(c, 0));
    if (!g) {
        R32(c, (uint32_t)windowGroupInvalidErr);
        return;
    }
    if (!g->class_group) ++g->refs;
    R32(c, noErr);
}

BRIDGE(b_GetWindowGroupOfClass)
{
    ensure_groups();
    R32(c, (A(c, 0) == kAllWindowClasses ? root_group : carbon_class_group(A(c, 0)))->ref);
}

static int group_has_windows(struct cgroup *g)
{
    for (int k = 0; k < g->nitems; ++k) {
        if (!g->items[k].is_group || group_has_windows(g->items[k].p)) return 1;
    }
    return 0;
}

BRIDGE(b_SetWindowGroupParent)
{
    struct cgroup *g = carbon_group(A(c, 0)), *parent = carbon_group(A(c, 1));
    if (!g || !parent || g == root_group || g == parent || group_has_windows(g)) {
        R32(c, (uint32_t)(g && parent && group_has_windows(g) ? paramErr : windowGroupInvalidErr));
        return;
    }
    for (struct cgroup *k = parent; k; k = k->parent) {
        if (k == g) {
            R32(c, (uint32_t)windowGroupInvalidErr);
            return;
        }
    }
    if (g->parent) group_remove(g->parent, g);
    g->parent = parent;
    group_insert(parent, 0, 1, g);
    apply_levels();
    R32(c, noErr);
}

BRIDGE(b_ChangeWindowGroupAttributes)
{
    struct cgroup *g = carbon_group(A(c, 0));
    if (!g) {
        R32(c, (uint32_t)windowGroupInvalidErr);
        return;
    }
    for (struct cwindow *w = window_list; w && (A(c, 2) & g->attributes & kWindowGroupAttrMoveTogether); w = w->next)
        for (struct cgroup *k = w->group; k; k = k->parent) w->placed += k == g;
    g->attributes = (g->attributes | A(c, 1)) & ~A(c, 2);
    R32(c, noErr);
}

BRIDGE(b_SetWindowGroup)
{
    struct cwindow *w = carbon_window(A(c, 0));
    struct cgroup *g = carbon_group(A(c, 1));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    if (!g || g == root_group) {
        R32(c, (uint32_t)windowGroupInvalidErr);
        return;
    }
    if (w->group != g) {
        w->placed++;
        int from_below = 0;
        for (struct cgroup *k = g; k && k->parent && !from_below; k = k->parent) {
            for (struct cgroup *own = w->group; own; own = own->parent) {
                if (own->parent == k->parent) from_below = group_index_of(k->parent, own) > group_index_of(k->parent, k);
            }
        }
        place_in_group(w, g, from_below ? g->nitems : 0);
        if (!s32_headless()) [w->ns setLevel:usual_level(g)];
    }
    apply_group_level(w);
    R32(c, noErr);
}

BRIDGE(b_GetWindowGroup)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w && cocoa_window(A(c, 0))) R32(c, carbon_class_group(kDocumentWindowClass)->ref);
    else R32(c, w && w->group ? w->group->ref : 0);
}

BRIDGE(b_SetWindowGroupLevel)
{
    struct cgroup *g = carbon_group(A(c, 0));
    if (!g) {
        R32(c, (uint32_t)windowGroupInvalidErr);
        return;
    }
    if (g->parent && g->parent != root_group) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    g->level[0] = g->level[1] = g->level[2] = (int32_t)A(c, 1);
    g->has_level = 1;
    apply_levels();
    R32(c, noErr);
}

BRIDGE(b_GetWindowGroupLevel)
{
    struct cgroup *g = carbon_group(A(c, 0));
    if (A(c, 1)) gw32(A(c, 1), g ? (uint32_t)(app_in_front() ? promoted_level(g) : g->level[1]) : 0);
    R32(c, g ? noErr : (uint32_t)windowGroupInvalidErr);
}

BRIDGE(b_FindWindow)
{
    uint32_t point = A(c, 0);
    double v = (int16_t)(point & 0xffff), h = (int16_t)(point >> 16);
    if (A(c, 1)) gw32(A(c, 1), 0);
    double width = 0, height = 0;
    guest_display_size(&width, &height);
    if (carbon_menu_bar_hit(h, v) && h < width) {
        R32(c, inMenuBar);
        return;
    }
    int part = inDesk;
    uint32_t window = carbon_window_at(h, v, &part);
    if (window) {
        if (A(c, 1)) gw32(A(c, 1), window);
    }
    R32(c, (uint32_t)part);
}

NSWindow *s32_cocoa_port_window(uint32_t port)
{
    struct cocoa_window *w = cocoa_window_for_port(port);
    return w ? w->ns : nil;
}

BRIDGE(b_GetWindowPort)
{
    struct cwindow *w = carbon_window(A(c, 0));
    struct cocoa_window *cocoa = w ? NULL : cocoa_window(A(c, 0));
    R32(c, w ? w->port : cocoa ? cocoa->port_ref : 0);
}

static struct cport *port_for(uint32_t ref)
{
    if (!handle_is(ref)) return NULL;
    struct cport *port = handle_host(ref);
    if (!port || cf_is_tagged(port) || port->ref != ref) return NULL;
    return port;
}

BRIDGE(b_GetWindowFromPort)
{
    struct cport *port = port_for(A(c, 0));
    if (port && carbon_window(port->window)) {
        R32(c, port->window);
        return;
    }
    struct cocoa_window *cocoa = cocoa_window_for_port(A(c, 0));
    R32(c, cocoa ? cocoa->ref : 0);
}

BRIDGE(b_SetPort) { qt_set_current_port(A(c, 0)); }
BRIDGE(b_GetPort)
{
    if (A(c, 0)) gw32(A(c, 0), qt_raw_port());
}
BRIDGE(b_SetPortWindowPort)
{
    struct cwindow *w = carbon_window(A(c, 0));
    struct cocoa_window *cocoa = w ? NULL : cocoa_window(A(c, 0));
    if (w || cocoa) qt_set_current_port(w ? w->port : cocoa->port_ref);
}
BRIDGE(b_GetQDGlobalsThePort) { R32(c, qt_raw_port()); }

BRIDGE(b_GetMouse)
{
    double h, v;
    s32_picture_due(0);
    carbon_live_mouse(&h, &v);
    s32_mouse_read(S32_MOUSE_PLACE, h, v);
    if (!A(c, 0)) return;
    gw16(A(c, 0), (uint16_t)(int16_t)lround(v));
    gw16(A(c, 0) + 2, (uint16_t)(int16_t)lround(h));
    DG("_GlobalToLocal", A(c, 0));
}

static struct cwindow *window_of_port_or_window(uint32_t ref)
{
    struct cwindow *w = carbon_window(ref);
    if (w) return w;
    struct cport *port = port_for(ref);
    return port ? carbon_window(port->window) : NULL;
}

static void inval_region(struct cwindow *w, struct qrgn *local, int add)
{
    if (add) invalidate_local(w, local);
    else wm_rgn_diff(w->update, local);
}

BRIDGE(b_InvalWindowRect)
{
    struct cwindow *w = window_of_port_or_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    int16_t r[4];
    read_rect(A(c, 1), r);
    struct qrgn *local = wm_rgn_new();
    wm_rgn_rect(local, r);
    inval_region(w, local, 1);
    wm_rgn_free(local);
    R32(c, noErr);
}

BRIDGE(b_InvalWindowRgn)
{
    struct cwindow *w = window_of_port_or_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    struct qrgn *local = wm_rgn_new();
    wm_rgn_read(A(c, 1), local);
    inval_region(w, local, 1);
    wm_rgn_free(local);
    R32(c, noErr);
}

BRIDGE(b_ValidWindowRect)
{
    struct cwindow *w = window_of_port_or_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    int16_t r[4];
    read_rect(A(c, 1), r);
    struct qrgn *local = wm_rgn_new();
    wm_rgn_rect(local, r);
    inval_region(w, local, 0);
    wm_rgn_free(local);
    R32(c, noErr);
}

BRIDGE(b_ValidWindowRgn)
{
    struct cwindow *w = window_of_port_or_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    struct qrgn *local = wm_rgn_new();
    wm_rgn_read(A(c, 1), local);
    inval_region(w, local, 0);
    wm_rgn_free(local);
    R32(c, noErr);
}

BRIDGE(b_BeginUpdate)
{
    struct cwindow *w = window_of_port_or_window(A(c, 0));
    if (w) begin_update(w);
}

BRIDGE(b_EndUpdate)
{
    struct cwindow *w = window_of_port_or_window(A(c, 0));
    if (w) end_update(w);
}

/* A copy of the pixels, made when the view draws and not at each flush. */
static CGImageRef port_image(struct cport *port)
{
    if (port->context && (port->drawn || !port->image)) {
        port->drawn = 0;
        if (port->image) CGImageRelease(port->image);
        port->image = CGBitmapContextCreateImage(port->context);
    }
    return port->image;
}

static void port_flush(struct cport *port)
{
    struct cwindow *w = carbon_window(port->window);
    if (w) w->dirty = 0;
    if (!port->context || !w) return;
    if (s32_headless() && !w->dialog) return;
    port->drawn = 1;
    if (!s32_headless()) [w->content setNeedsDisplay:YES];
}

struct pixels {
    uint32_t at;
    size_t row, height; /* the room there is, more than a resized window fills */
    _Atomic unsigned users;
};

static void release_pixels(void *info, void *data)
{
    (void)data;
    struct pixels *p = info;
    if (--p->users) return;
    gfree(p->at);
    free(p);
}

static struct pixels *new_pixels(size_t width, size_t height, int resized)
{
    size_t spare = resized ? 256 : 0, row = ((width + spare) * 4 + 31) & ~(size_t)31;
    if (row > 0x3fe0) row = (width * 4 + 31) & ~(size_t)31;
    struct pixels *p = calloc(1, sizeof(*p));
    if (!p) return NULL;
    p->at = gmemalign_as_is(16, row * (height + spare));
    if (!p->at) {
        free(p);
        return NULL;
    }
    p->row = row;
    p->height = height + spare;
    return p;
}

static int fits(const struct pixels *p, size_t width, size_t height)
{
    return p && width * 4 <= p->row && height <= p->height && p->row * p->height <= 4 * width * 4 * height + (1 << 20);
}

static int begin_context(uint32_t port_ref)
{
    struct cport *port = port_for(port_ref);
    struct cwindow *w = port ? carbon_window(port->window) : NULL;
    if (!port || !w) return paramErr;
    int gw = w->guest[3] - w->guest[1], gh = w->guest[2] - w->guest[0];
    size_t width = gw > 0 ? (size_t)gw : 1, height = gh > 0 ? (size_t)gh : 1;
    if (!port->context || CGBitmapContextGetWidth(port->context) != width ||
        CGBitmapContextGetHeight(port->context) != height) {
        int stays = fits(port->context ? port->pixels : NULL, width, height);
        struct pixels *pixels = stays ? port->pixels : new_pixels(width, height, port->context != NULL);
        if (!pixels) return memFullErr;
        uint8_t *now = g2h(pixels->at), *old = port->context ? CGBitmapContextGetData(port->context) : NULL;
        size_t row = pixels->row, old_row = old ? CGBitmapContextGetBytesPerRow(port->context) : 0;
        size_t ow = old ? CGBitmapContextGetWidth(port->context) : 0, oh = old ? CGBitmapContextGetHeight(port->context) : 0;
        size_t cw = ow < width ? ow : width, ch = oh < height ? oh : height;
        for (size_t y = 0; y < height; ++y) {
            size_t kept = y < ch ? cw * 4 : 0;
            if (kept && !stays) memcpy(now + y * row, old + y * old_row, kept);
            memset(now + y * row + kept, 0, width * 4 - kept);
        }
        CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
        ++pixels->users;
        CGContextRef context = CGBitmapContextCreateWithData(now, width, height, 8, row, space,
                                                             kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Host,
                                                             release_pixels, pixels);
        CGColorSpaceRelease(space);
        if (!context) {
            release_pixels(pixels, NULL);
            return memFullErr;
        }
        if (port->context) {
            port->resized_at = CACurrentMediaTime();
            CGContextRelease(port->context);
        }
        port->context = context;
        port->pixels = pixels;
        qd_window_pixels(port_ref, pixels->at, (int32_t)row, (int)width, (int)height);
    }
    qd_window_record_size(port_ref, (int)width, (int)height);
    return noErr;
}

int s32_window_port_bounds(uint32_t port_ref, int16_t r[4])
{
    struct cport *port = port_for(port_ref);
    struct cwindow *w = port ? carbon_window(port->window) : NULL;
    struct cocoa_window *cocoa = w ? NULL : cocoa_window_for_port(port_ref);
    if (cocoa) {
        cocoa_port_rect(cocoa, r);
        qd_window_record_size(port_ref, r[3], r[2]);
        return 1;
    }
    if (!w) return 0;
    content_local_rect(w, r);
    qd_window_record_size(port_ref, r[3], r[2]);
    return 1;
}

int s32_window_port_origin(uint32_t port_ref, int *left, int *top)
{
    struct cport *port = port_for(port_ref);
    struct cwindow *w = port ? carbon_window(port->window) : NULL;
    struct cocoa_window *cocoa = w ? NULL : cocoa_window_for_port(port_ref);
    if (cocoa) {
        int16_t r[4];
        cocoa_rects(cocoa, r, NULL);
        *left = r[1];
        *top = r[0];
        return 1;
    }
    if (!w) return 0;
    *left = w->guest[1];
    *top = w->guest[0];
    return 1;
}
static NSWindow *display_window;
static CALayer *display_layer;
static _Atomic int display_shown;
static _Atomic(CGImageRef) display_waiting;

static void show_in_display(CGImageRef image)
{
    double f[4];
    NSRect all = [display_window frame];
    s32_display_picture_in(all.size.width, all.size.height - s32_display_strip(), f);
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    [display_layer setFrame:CGRectMake(f[0], f[1], f[2], f[3])];
    [display_layer setMagnificationFilter:s32_display_sharp() ? kCAFilterNearest : kCAFilterLinear];
    [display_layer setContents:(id)image];
    [CATransaction commit];
    CGImageRelease(image);
}

void s32_display_port_present(const uint8_t *pixels, int width, int height, int32_t row_bytes, int depth)
{
    if (s32_headless() || !pixels || width <= 0 || height <= 0) return;
    CFDataRef data = CFDataCreate(NULL, pixels, (CFIndex)row_bytes * height);
    CGDataProviderRef provider = CGDataProviderCreateWithCFData(data);
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGImageRef image = CGImageCreate((size_t)width, (size_t)height, depth == 16 ? 5 : 8, depth == 16 ? 16 : 32, (size_t)row_bytes, space,
                                     kCGImageAlphaNoneSkipFirst | (depth == 16 ? kCGBitmapByteOrder16Little : kCGBitmapByteOrder32Little),
                                     provider, NULL, false, kCGRenderingIntentDefault);
    CGColorSpaceRelease(space);
    CGDataProviderRelease(provider);
    CFRelease(data);
    if (!image) return;
    if (display_shown) {
        show_in_display(image);
        [CATransaction flush];
        return;
    }
    CGImageRef old = atomic_exchange(&display_waiting, image);
    CGImageRelease(old);
    if (old) return;
    s32_main_turn(^{
        CGImageRef latest = atomic_exchange(&display_waiting, NULL);
        if (!latest) return;
        if (!display_window) {
            display_window = s32_cgl_new_fullscreen_window();
            [[display_window contentView] setWantsLayer:YES];
            display_layer = [[CALayer alloc] init];
            [display_layer setContentsGravity:kCAGravityResizeAspect];
            [[[display_window contentView] layer] addSublayer:display_layer];
        }
        show_in_display(latest);
        s32_cgl_show_fullscreen_window(display_window);
        display_shown = 1;
    });
}

void s32_display_port_hide(void)
{
    if (s32_headless()) return;
    display_shown = 0;
    CGImageRelease(atomic_exchange(&display_waiting, NULL));
    s32_main_turn(^{
        if (!display_shown) [display_window orderOut:nil];
    });
}

void s32_host_hilite_rgb(uint16_t out[3])
{
    @autoreleasepool {
        NSColor *color = [[NSColor selectedTextBackgroundColor] colorUsingColorSpace:[NSColorSpace deviceRGBColorSpace]];
        if (!color) return;
        out[0] = (uint16_t)lround([color redComponent] * 65535);
        out[1] = (uint16_t)lround([color greenComponent] * 65535);
        out[2] = (uint16_t)lround([color blueComponent] * 65535);
    }
}
BRIDGE(b_SetRect)
{
    int16_t r[4] = {(int16_t)A(c, 2), (int16_t)A(c, 1), (int16_t)A(c, 4), (int16_t)A(c, 3)};
    write_rect(A(c, 0), r);
}
BRIDGE(b_OffsetRect)
{
    int16_t r[4];
    read_rect(A(c, 0), r);
    int16_t dh = (int16_t)A(c, 1), dv = (int16_t)A(c, 2);
    r[0] = (int16_t)(r[0] + dv);
    r[2] = (int16_t)(r[2] + dv);
    r[1] = (int16_t)(r[1] + dh);
    r[3] = (int16_t)(r[3] + dh);
    write_rect(A(c, 0), r);
}
BRIDGE(b_InsetRect)
{
    int16_t r[4];
    read_rect(A(c, 0), r);
    int16_t dh = (int16_t)A(c, 1), dv = (int16_t)A(c, 2);
    r[0] = (int16_t)(r[0] + dv);
    r[2] = (int16_t)(r[2] - dv);
    r[1] = (int16_t)(r[1] + dh);
    r[3] = (int16_t)(r[3] - dh);
    write_rect(A(c, 0), r);
}
BRIDGE(b_EqualRect)
{
    int16_t a[4], b[4];
    read_rect(A(c, 0), a);
    read_rect(A(c, 1), b);
    R32(c, !memcmp(a, b, sizeof(a)));
}
BRIDGE(b_EmptyRect)
{
    int16_t r[4];
    read_rect(A(c, 0), r);
    R32(c, r[2] <= r[0] || r[3] <= r[1]);
}
BRIDGE(b_PtInRect)
{
    int16_t v = (int16_t)(A(c, 0) & 0xffff), h = (int16_t)(A(c, 0) >> 16);
    int16_t r[4];
    read_rect(A(c, 1), r);
    R32(c, v >= r[0] && v < r[2] && h >= r[1] && h < r[3]);
}
BRIDGE(b_SectRect)
{
    int16_t a[4], b[4], r[4];
    read_rect(A(c, 0), a);
    read_rect(A(c, 1), b);
    r[0] = a[0] > b[0] ? a[0] : b[0];
    r[1] = a[1] > b[1] ? a[1] : b[1];
    r[2] = a[2] < b[2] ? a[2] : b[2];
    r[3] = a[3] < b[3] ? a[3] : b[3];
    int empty = r[2] <= r[0] || r[3] <= r[1];
    if (empty) memset(r, 0, sizeof(r));
    write_rect(A(c, 2), r);
    R32(c, !empty);
}
BRIDGE(b_UnionRect)
{
    int16_t a[4], b[4], r[4];
    read_rect(A(c, 0), a);
    read_rect(A(c, 1), b);
    r[0] = a[0] < b[0] ? a[0] : b[0];
    r[1] = a[1] < b[1] ? a[1] : b[1];
    r[2] = a[2] > b[2] ? a[2] : b[2];
    r[3] = a[3] > b[3] ? a[3] : b[3];
    write_rect(A(c, 2), r);
}

static uint32_t main_device;

static void update_main_device(void *context)
{
    (void)context;
    uint32_t width, height, depth;
    s32_display_mode(&width, &height, &depth);
    uint32_t gdevice = gr32(main_device), pixmap = gr32(gr32(gdevice + 22));
    int16_t r[4] = {0, 0, (int16_t)height, (int16_t)width};
    uint32_t row_bytes = width * depth / 8;
    write_rect(gdevice + 34, r);
    gw16(pixmap + 4, (uint16_t)(0x8000 | (row_bytes > 0x3fff ? 0x3fff : row_bytes)));
    write_rect(pixmap + 6, r);
    gw16(pixmap + 32, (uint16_t)depth);
    gw16(pixmap + 36, depth == 16 ? 5 : 8);
    gw32(pixmap + 38, depth == 16 ? 'L555' : 'BGRA');
    gw32(pixmap, s32_screen_memory());
}

void carbon_screen_memory_changed(void)
{
    if (main_device) update_main_device(NULL);
}

uint32_t carbon_main_device(void)
{
    static pthread_mutex_t device_lock = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&device_lock);
    if (!main_device) {
        uint32_t pixmap_handle = s32_handle_new(50, 1), device = s32_handle_new(62, 1);
        uint32_t gdevice = gr32(device), pixmap = gr32(pixmap_handle);
        gw16(gdevice + 4, 2);
        gw16(gdevice + 20, 1 << 0 | 1 << 11 | 1 << 13 | 1 << 15);
        gw32(gdevice + 22, pixmap_handle);
        gw32(pixmap + 22, 72 << 16);
        gw32(pixmap + 26, 72 << 16);
        gw16(pixmap + 30, 16);
        gw16(pixmap + 34, 3);
        main_device = device;
        update_main_device(NULL);
        s32_display_add_observer(update_main_device, NULL);
    }
    pthread_mutex_unlock(&device_lock);
    return main_device;
}

BRIDGE(b_GetMainDevice) { R32(c, carbon_main_device()); }
BRIDGE(b_GetDeviceList) { R32(c, carbon_main_device()); }

/* OpenGL's surface lies over what else is in the window. */
static BOOL opengl_over(NSView *view)
{
    if (s32_cgl_is_surface_view(view)) return YES;
    for (NSView *v in [view subviews])
        if (![v isHidden] && opengl_over(v)) return YES;
    return NO;
}

static void cocoa_port_drawn(struct cocoa_window *w, BOOL flush)
{
    s32_window_surface_drawn(w->ns, flush, w->nobservers || opengl_over([w->ns contentView]));
}

int s32_window_port_opaque(uint32_t port_ref)
{
    if (cocoa_window_for_port(port_ref)) return 1;
    struct cport *port = port_for(port_ref);
    struct cwindow *w = port ? carbon_window(port->window) : NULL;
    return w && !see_through(w);
}

uint8_t *s32_window_port_pixels(uint32_t port_ref, int32_t *row_bytes, int *width, int *height)
{
    struct cocoa_window *cocoa = cocoa_window_for_port(port_ref);
    if (cocoa) {
        uint32_t pixels = s32_window_surface_pixels(cocoa->ns, row_bytes, width, height);
        if (!pixels) return NULL;
        if (pixels != cocoa->pixels || *width != cocoa->width || *height != cocoa->height) {
            cocoa->pixels = pixels;
            cocoa->width = *width;
            cocoa->height = *height;
            qd_window_pixels(port_ref, pixels, *row_bytes, *width, *height);
        }
        int16_t r[4];
        s32_window_port_bounds(port_ref, r);
        return g2h(pixels);
    }
    struct cport *port = port_for(port_ref);
    if (!port || !carbon_window(port->window) || begin_context(port_ref)) return NULL;
    *row_bytes = (int32_t)CGBitmapContextGetBytesPerRow(port->context);
    *width = (int)CGBitmapContextGetWidth(port->context);
    *height = (int)CGBitmapContextGetHeight(port->context);
    return CGBitmapContextGetData(port->context);
}

void s32_window_port_flush(uint32_t port_ref)
{
    struct cocoa_window *cocoa = cocoa_window_for_port(port_ref);
    if (cocoa) {
        cocoa_port_drawn(cocoa, NO);
        return;
    }
    struct cport *port = port_for(port_ref);
    struct cwindow *w = port ? carbon_window(port->window) : NULL;
    if (!w) return;
    w->dirty = 1;
    if (!updates_held()) port_flush(port);
}

/* The window server turns updates on again when a program leaves them off for about a second (MacWindows.h, DisableScreenUpdates). */
#define UPDATES_OFF_MOST 1.0
static int updates_disabled, updates_watched;
static double updates_disabled_at;

static int updates_held(void)
{
    if (updates_disabled && CACurrentMediaTime() - updates_disabled_at >= UPDATES_OFF_MOST) {
        s32_warn("carbon: the program left screen updates off for a second, so they are on again");
        updates_disabled = 0;
    }
    return updates_disabled > 0;
}

static void watch_updates(double seconds)
{
    updates_watched = 1;
    s32_main_turn_after(seconds, ^{
        updates_watched = 0;
        if (!updates_disabled) return;
        if (updates_held()) watch_updates(updates_disabled_at + UPDATES_OFF_MOST - CACurrentMediaTime());
        else carbon_present_dirty();
    });
}

void carbon_screen_updates(int disable)
{
    if (!disable) {
        if (updates_disabled > 0 && --updates_disabled == 0) carbon_present_dirty();
        return;
    }
    if (updates_disabled++) return;
    updates_disabled_at = CACurrentMediaTime();
    if (!updates_watched) watch_updates(UPDATES_OFF_MOST);
}

CGContextRef s32_window_port_context(uint32_t port_ref)
{
    struct cport *port = port_for(port_ref);
    return port ? port->context : NULL;
}

/* On the screen now, not at the event loop: the program may be in a loop of its own (StillDown, Delay, MoviesTask). */
static double next_display;
static int displaying;

static int can_display(struct cwindow *w) { return !w->disposed && w->visible && (!s32_headless() || w->dialog); }

static void display_flushed(uint64_t rest)
{
    double start = CACurrentMediaTime();
    if (!pthread_main_np() || displaying || start + (double)rest / 1e9 < next_display) return;
    __atomic_store_n(&s32_picture_waits, NULL, __ATOMIC_RELAXED);
    if (updates_held()) return;
    displaying = 1;
    for (struct cwindow *w = window_list; w; w = w->next)
        if (can_display(w)) [w->ns displayIfNeeded];
    [CATransaction flush];
    displaying = 0;
    double end = CACurrentMediaTime();
    next_display = fmax(start + 1.0 / 120, end + 2 * (end - start));
}

/* Programs flush after every shape they draw. What comes sooner than a display shows it waits for the next flush, or until the
   program looks at the clock or the mouse, sleeps or takes an event. */
static void display_now(struct cwindow *w)
{
    if (!can_display(w) || !pthread_main_np()) return;
    __atomic_store_n(&s32_picture_waits, display_flushed, __ATOMIC_RELAXED);
    display_flushed(0);
}

void s32_window_port_display(uint32_t port_ref)
{
    struct cport *port = port_for(port_ref);
    struct cwindow *w = port ? carbon_window(port->window) : NULL;
    if (w && !updates_held()) display_now(w);
}

BRIDGE(b_QDFlushPortBuffer)
{
    if (qt_port_flush(A(c, 0), A(c, 1))) return;
    struct cocoa_window *cocoa = cocoa_window_for_port(A(c, 0));
    if (cocoa) {
        cocoa_port_drawn(cocoa, YES);
        return;
    }
    struct cport *port = port_for(A(c, 0));
    struct cwindow *w = port ? carbon_window(port->window) : NULL;
    if (!w) return;
    render_window(w);
    if (updates_held()) return;
    port_flush(port);
    display_now(w);
}

static struct cview *nib_view(uint32_t ref);

static uint32_t view_window(uint32_t view)
{
    struct hiobject *o = hiobject_live(view);
    if (o && o->kind == HI_VIEW && o->family) return ((struct cview *)o->family)->window;
    struct cview *v = nib_view(view);
    if (v) return v->window;
    return carbon_window(view) ? view : 0;
}

struct nib_control {
    uint32_t window;
    uint32_t signature;
    int32_t id;
    uint32_t view;
};
static struct nib_control *nib_controls;
static int nib_control_count;

static uint32_t find_control(uint32_t window, uint32_t signature, int32_t id)
{
    for (int k = 0; k < nib_control_count; ++k) {
        struct nib_control *n = &nib_controls[k];
        if (n->window == window && n->signature == signature && n->id == id) return n->view;
    }
    for (int k = 0; k < nib_control_count; ++k) {
        struct nib_control *n = &nib_controls[k];
        if (n->window == window && n->id == id && (!signature || !n->signature)) return n->view;
    }
    return 0;
}

static struct cview *nib_view(uint32_t ref)
{
    for (int k = 0; k < nib_control_count; ++k) {
        if (nib_controls[k].view == ref) return handle_host(ref);
    }
    return NULL;
}

static uint32_t control_for_ns(id ns)
{
    for (int k = 0; k < nib_control_count; ++k) {
        struct cview *v = handle_host(nib_controls[k].view);
        if (v && v->ns == ns) return nib_controls[k].view;
    }
    return 0;
}

uint32_t carbon_control_window(uint32_t control)
{
    struct cview *v = nib_view(control);
    if (v) return v->window;
    struct hiobject *o = hiobject_live(control);
    if (o && o->kind == HI_VIEW && o->family) return ((struct cview *)o->family)->window;
    return 0;
}

int carbon_nib_is_control(uint32_t control) { return nib_view(control) != NULL; }

int carbon_nib_set_text(uint32_t control, uint32_t tag, uint32_t size, uint32_t data)
{
    struct cview *v = nib_view(control);
    if (!v) return 0;
    NSString *text = nil;
    if (data && tag == kControlStaticTextCFStringTag && size >= 4) {
        CFTypeRef string = s32_cf_from_guest(gr32(data));
        if (string && CFGetTypeID(string) == CFStringGetTypeID()) text = (NSString *)string;
    } else if (data && tag == kControlStaticTextTextTag) {
        text = [[[NSString alloc] initWithBytes:g2h(data) length:size encoding:NSMacOSRomanStringEncoding] autorelease];
    }
    if (text && [v->ns isKindOfClass:[NSTextField class]]) [(NSTextField *)v->ns setStringValue:text];
    return 1;
}

uint32_t carbon_nib_find_control(uint32_t window, uint32_t signature, int32_t id) { return find_control(window, signature, id); }

void ctl_nib_appkit_click(uint32_t control, uint32_t command, uint32_t window)
{
    uint32_t event = carbon_event_create(kEventClassControl, kEventControlHit, nil);
    carbon_event_set_param(event, kEventParamDirectObject, typeControlRef, 4, &control);
    int16_t part = kControlButtonPart;
    carbon_event_set_param(event, kEventParamControlPart, typeControlPartCode, 2, &part);
    uint32_t modifiers = 0;
    carbon_event_set_param(event, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
    carbon_send(event, carbon_window_target(window), 0);
    carbon_event_release(event);
    if (carbon_window(window)) carbon_post_control_command(command, control, window);
}

static int content_view_id(uint32_t signature, int32_t id) { return signature == 'wind' && id == 1; }

struct hiobject *ctl_find_by_id(struct hiobject *start, uint32_t signature, int32_t id);

static const struct window_part {
    int32_t id;
    uint32_t region;
    uint32_t attribute;
    NSWindowButton button;
} window_parts[] = {
    {2, kWindowCloseBoxRgn, kWindowCloseBoxAttribute, NSWindowCloseButton},
    {3, kWindowCollapseBoxRgn, kWindowCollapseBoxAttribute, NSWindowMiniaturizeButton},
    {4, kWindowZoomBoxRgn, kWindowFullZoomAttribute, NSWindowZoomButton},
    {7, kWindowGrowRgn, kWindowResizableAttribute, 0},
};

static struct hiobject *window_part(struct cwindow *w, int32_t id)
{
    uint32_t boxes = kWindowCloseBoxAttribute | kWindowCollapseBoxAttribute | kWindowFullZoomAttribute;
    for (size_t k = 0; k < sizeof(window_parts) / sizeof(*window_parts); ++k) {
        const struct window_part *p = &window_parts[k];
        if (p->id != id) continue;
        int has = (w->attributes & p->attribute) != 0;
        int row = id != 7 && w->window_class == kDocumentWindowClass && (w->attributes & boxes);
        if (!has && !row) return NULL;
        int16_t s[4], r[4];
        structure_rect(w, s);
        if (id == 7) region_rect(w, p->region, r);
        else button_rect(w, p->button, r);
        return ctl_window_part(w, id, CGRectMake(r[1] - s[1], r[0] - s[0], r[3] - r[1], r[2] - r[0]), has);
    }
    return NULL;
}

void carbon_window_part_shown(struct cwindow *w, int32_t id, int shown)
{
    for (size_t k = 0; k < sizeof(window_parts) / sizeof(*window_parts); ++k)
        if (window_parts[k].id == id && id != 7) [[w->ns standardWindowButton:window_parts[k].button] setHidden:!shown];
}

BRIDGE(b_HIViewFindByID)
{
    if (!A(c, 0)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint32_t window = view_window(A(c, 0));
    uint32_t found = 0;
    struct cwindow *w = carbon_window(window);
    if (w && content_view_id(A(c, 1), (int32_t)A(c, 2)) && w->root_view && A(c, 0) == w->root_view->ref)
        found = w->content_view->ref;
    struct hiobject *start = ctl_live(A(c, 0));
    struct hiobject *hit = !found && start ? ctl_find_by_id(start, A(c, 1), (int32_t)A(c, 2)) : NULL;
    if (hit) found = hit->ref;
    if (!found && w && start && start == w->root_view && A(c, 1) == 'wind') {
        struct hiobject *part = window_part(w, (int32_t)A(c, 2));
        if (part) found = part->ref;
    }
    if (!found) found = find_control(window, A(c, 1), (int32_t)A(c, 2));
    if (A(c, 3)) gw32(A(c, 3), found);
    R32(c, found ? noErr : (uint32_t)errUnknownControl);
}

int carbon_nib_set_image(uint32_t control, CGImageRef image)
{
    struct cview *v = nib_view(control);
    if (!v) return 0;
    CGImageRetain(image);
    if (v->image) CGImageRelease(v->image);
    v->image = image;
    if (v->ns && [v->ns isKindOfClass:[NSImageView class]]) {
        CGImageRef now = s32_image_now(image, 0, SIZE_MAX);
        NSImage *picture = now ? [[NSImage alloc] initWithCGImage:now size:NSZeroSize] : nil;
        [(NSImageView *)v->ns setImage:picture];
        [picture release];
        CGImageRelease(now);
    }
    return 1;
}

void carbon_nib_draw_again(uint32_t control)
{
    struct cview *v = nib_view(control);
    if (v && v->image) carbon_nib_set_image(control, v->image);
}

struct cnib {
    NSXMLDocument *document;
    NSDictionary *names;
};

static NSXMLElement *nib_object(struct cnib *nib, NSString *name)
{
    NSString *identifier = [nib->names objectForKey:name];
    if (!identifier) return nil;
    NSArray *found = [nib->document nodesForXPath:[NSString stringWithFormat:@"//object[@id='%@']", identifier]
                                            error:nil];
    return [found count] ? [found objectAtIndex:0] : nil;
}

static NSXMLElement *child_named(NSXMLElement *element, NSString *name)
{
    for (NSXMLNode *node in [element children]) {
        if ([node kind] != NSXMLElementKind) continue;
        NSXMLElement *child = (NSXMLElement *)node;
        if ([[[child attributeForName:@"name"] stringValue] isEqualToString:name]) return child;
    }
    return nil;
}

static NSString *string_named(NSXMLElement *element, NSString *name)
{
    return [child_named(element, name) stringValue];
}

static int int_named(NSXMLElement *element, NSString *name, int fallback)
{
    NSString *s = string_named(element, name);
    return s ? [s intValue] : fallback;
}

/* Interface Builder wrote the four bytes of a code as Mac Roman text, also those that XML doesn't allow, as in a command
   that is a small number. Those are replaced for the parser. */
enum { RAW_BYTE = 0xe000 };

static NSData *parsable(NSData *data)
{
    static const char opening[] = "<ostype", closing[] = "</ostype";
    const uint8_t *from = [data bytes], *end = from + [data length];
    NSMutableData *out = [NSMutableData dataWithCapacity:[data length]];
    int inside = 0;
    for (const uint8_t *p = from; p < end; ++p) {
        if (*p == '<') {
            if ((size_t)(end - p) > sizeof(closing) && !memcmp(p, closing, sizeof(closing) - 1)) inside = 0;
            else if ((size_t)(end - p) > sizeof(opening) && !memcmp(p, opening, sizeof(opening) - 1)) inside = 1;
        }
        if (*p >= 32 || (!inside && (*p == '\t' || *p == '\n' || *p == '\r'))) {
            [out appendBytes:p length:1];
        } else if (inside) {
            const uint8_t stands[3] = {0xee, 0x80, (uint8_t)(0x80 | *p)};
            [out appendBytes:stands length:3];
        }
    }
    return out;
}

static uint32_t ostype_named(NSXMLElement *element, NSString *name)
{
    NSString *s = string_named(element, name);
    if ([s length] < 4) return 0;
    uint32_t code = 0;
    for (NSUInteger k = 0; k < 4; ++k) {
        unichar c = [s characterAtIndex:k];
        uint8_t byte = '?';
        if (c >= RAW_BYTE && c < RAW_BYTE + 32) byte = (uint8_t)(c - RAW_BYTE);
        else CFStringGetBytes((CFStringRef)s, CFRangeMake((CFIndex)k, 1), kCFStringEncodingMacRoman, '?', false, &byte, 1, NULL);
        code = code << 8 | byte;
    }
    return code;
}

static int rect_named(NSXMLElement *element, NSString *name, int16_t r[4])
{
    NSArray *parts = [[string_named(element, name) stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceCharacterSet]]
        componentsSeparatedByString:@" "];
    if ([parts count] < 4) return 0;
    for (int k = 0; k < 4; ++k) r[k] = (int16_t)[[parts objectAtIndex:(NSUInteger)k] intValue];
    return 1;
}

static NSString *bundle_path(void)
{
    const char *exe = loader_process.executable_path;
    if (!exe) return nil;
    NSString *path = [NSString stringWithUTF8String:exe];
    for (int k = 0; k < 3; ++k) path = [path stringByDeletingLastPathComponent];
    return [path hasSuffix:@".app"] ? path : nil;
}

static int32_t open_nib(NSString *bundle, CFStringRef name, uint32_t out)
{
    NSBundle *b = [NSBundle bundleWithPath:bundle];
    NSString *path = [b pathForResource:(NSString *)name ofType:@"nib"];
    NSString *xib = path ? [path stringByAppendingPathComponent:@"objects.xib"] : nil;
    NSData *data = xib ? [NSData dataWithContentsOfFile:xib] : nil;
    if (!data) {
        s32_debug("CreateNibReference: no Carbon nib named %s", [(NSString *)name UTF8String]);
        return kIBCarbonRuntimeCantFindNibFile;
    }
    NSXMLDocument *document = [[NSXMLDocument alloc] initWithData:parsable(data) options:0 error:nil];
    if (!document) return kIBCarbonRuntimeCantFindNibFile;
    NSMutableDictionary *names = [NSMutableDictionary dictionary];
    NSArray *tables = [document nodesForXPath:@"//dictionary[@name='nameTable']" error:nil];
    if ([tables count]) {
        NSArray *children = [[tables objectAtIndex:0] children];
        NSString *key = nil;
        for (NSXMLNode *node in children) {
            if ([node kind] != NSXMLElementKind) continue;
            NSXMLElement *e = (NSXMLElement *)node;
            if ([[e name] isEqualToString:@"string"]) key = [e stringValue];
            else if ([[e name] isEqualToString:@"reference"] && key) {
                [names setObject:[[e attributeForName:@"idRef"] stringValue] forKey:key];
                key = nil;
            }
        }
    }
    struct cnib *nib = calloc(1, sizeof(*nib));
    nib->document = document;
    nib->names = [names retain];
    if (out) gw32(out, handle_for_opaque(nib));
    return noErr;
}

BRIDGE(b_CreateNibReference)
{
    CFStringRef name = (CFStringRef)s32_cf_from_guest(A(c, 0));
    NSString *bundle = bundle_path();
    R32(c, (uint32_t)(name && bundle ? open_nib(bundle, name, A(c, 1)) : kIBCarbonRuntimeCantFindNibFile));
}

BRIDGE(b_CreateNibReferenceWithCFBundle)
{
    CFBundleRef bundle = (CFBundleRef)s32_cf_from_guest(A(c, 0));
    CFStringRef name = (CFStringRef)s32_cf_from_guest(A(c, 1));
    NSString *path = nil;
    if (bundle && CFGetTypeID(bundle) == CFBundleGetTypeID()) {
        CFURLRef url = CFBundleCopyBundleURL(bundle);
        path = [(NSURL *)url path];
        if (url) CFRelease(url);
    }
    R32(c, (uint32_t)(name && path ? open_nib(path, name, A(c, 2)) : kIBCarbonRuntimeCantFindNibFile));
}

BRIDGE(b_DisposeNibReference)
{
    struct cnib *nib = handle_host(A(c, 0));
    if (!nib) return;
    [nib->document release];
    [nib->names release];
    handle_drop(A(c, 0));
    free(nib);
}

static void add_nib_control(uint32_t window, struct cview *v)
{
    nib_controls = realloc(nib_controls, (size_t)(nib_control_count + 1) * sizeof(*nib_controls));
    nib_controls[nib_control_count++] = (struct nib_control){window, v->signature, v->id, v->ref};
}

static int nib_appkit(void)
{
    const char *value = getenv("S32_NIB_APPKIT");
    return value && *value && strcmp(value, "0") != 0;
}

static void created_from_archive(uint32_t target, uint32_t object);
static struct menu *decode_menu(struct cnib *nib, NSXMLElement *element, int depth);
static int bool_named(NSXMLElement *element, NSString *name);

/* The archive lists only what differs from Interface Builder's defaults: an absent `primary` or `indeterminate` is TRUE. */
static void nib_control_details(struct cnib *nib, NSXMLElement *e, struct ctl_nib *n)
{
    n->hidden = bool_named(e, @"hidden");
    n->disabled = child_named(e, @"enabled") && !bool_named(e, @"enabled");
    n->thickness = (int16_t)int_named(e, @"bevelThickness", kControlBevelButtonNormalBevel);
    n->text_align = (int16_t)int_named(e, @"textAlignment", kControlBevelButtonAlignTextCenter);
    n->text_offset = (int16_t)int_named(e, @"textOffset", 0);
    n->graphic_align = (int16_t)int_named(e, @"graphicAlignment", kControlBevelButtonAlignCenter);
    n->placement = (int16_t)int_named(e, @"textPlacement", kControlBevelButtonPlaceNormally);
    n->content_type = (int16_t)int_named(e, @"contentType", kControlContentTextOnly);
    n->content_id = (int16_t)int_named(e, @"contentResID", 0);
    n->minimum = int_named(e, @"minimumValue", 0);
    n->maximum = int_named(e, @"maximumValue", 100);
    n->value = child_named(e, @"selectedItem") ? int_named(e, @"selectedItem", 1) : int_named(e, @"initialValue", 0);
    n->ticks = int_named(e, @"numTickMarks", 0);
    n->icon_creator = (uint32_t)int_named(e, @"iconCreator", int_named(e, @"creator", 0));
    n->icon_type = (uint32_t)int_named(e, @"iconType", int_named(e, @"contentResID", 0));
    n->hilite = int_named(e, @"hiliteStyle", -1);
    n->selection = int_named(e, @"selectionFlags", -1);
    n->column_width = int_named(e, @"columnWidth", 0);
    n->fixed_widths = child_named(e, @"variableWidthColumns") && !bool_named(e, @"variableWidthColumns");
    n->direction = int_named(e, @"direction", 0);
    n->features = (uint32_t)int_named(e, @"featureBits", 0);
    n->title_kind = int_named(e, @"titleType", CTL_NIB_TITLE_TEXT);
    n->primary = !child_named(e, @"primary") || bool_named(e, @"primary");
    n->indeterminate = !child_named(e, @"indeterminate") || bool_named(e, @"indeterminate");
}

static struct ctl_nib_tab *nib_tabs(NSXMLElement *e, int *count)
{
    NSArray *items = [child_named(e, @"tabItems") elementsForName:@"dictionary"];
    struct ctl_nib_tab *tabs = calloc([items count] + 1, sizeof(*tabs));
    *count = (int)[items count];
    for (int k = 0; k < *count; ++k) {
        tabs[k].enabled = 1;
        NSArray *parts = [[items objectAtIndex:(NSUInteger)k] children];
        for (NSUInteger p = 0; p + 1 < [parts count]; p += 2) {
            NSString *key = [[parts objectAtIndex:p] stringValue], *value = [[parts objectAtIndex:p + 1] stringValue];
            if ([key isEqualToString:@"tabName"]) tabs[k].name = (CFStringRef)value;
            else if ([key isEqualToString:@"tabEnabled"]) tabs[k].enabled = [value intValue] != 0;
            else if ([key isEqualToString:@"contentResID"]) tabs[k].content_id = (int16_t)[value intValue];
        }
    }
    return tabs;
}

static struct ctl_nib_column *nib_columns(NSXMLElement *e, int *count)
{
    NSArray *items = [child_named(e, @"listViewColumns") elementsForName:@"object"];
    struct ctl_nib_column *columns = calloc([items count] + 1, sizeof(*columns));
    *count = (int)[items count];
    for (int k = 0; k < *count; ++k) {
        NSXMLElement *item = [items objectAtIndex:(NSUInteger)k];
        columns[k] = (struct ctl_nib_column){
            .property = ostype_named(item, @"propertyID"),
            .type = child_named(item, @"propertyType") ? ostype_named(item, @"propertyType") : 'text',
            .flags = (uint32_t)int_named(item, @"propertyFlags", 0),
            .minimum = (uint16_t)int_named(item, @"minWidth", 0),
            .maximum = (uint16_t)int_named(item, @"maxWidth", 0),
            .order = (uint16_t)int_named(item, @"sortOrder", 0),
            .title = (CFStringRef)string_named(item, @"titleString")};
    }
    return columns;
}

/* The radio buttons of a group, a row of titles at a time, in cells that share its bounds. */
static void add_radio_titles(struct cwindow *w, struct hiobject *group, NSXMLElement *e, const int16_t r[4])
{
    NSArray *rows = [child_named(e, @"radioTitles") elementsForName:@"array"];
    int nrows = (int)[rows count], n = 0;
    int down = int_named(e, @"intercellHeight", 0), across = int_named(e, @"intercellWidth", 0);
    int selected_row = int_named(e, @"selectedRow", 1), selected_column = int_named(e, @"selectedCol", 1), selected = 0;
    uint32_t ref = group->ref;
    for (int row = 0; row < nrows; ++row) {
        NSArray *titles = [[rows objectAtIndex:(NSUInteger)row] elementsForName:@"string"];
        int columns = (int)[titles count];
        double height = (r[2] - r[0] - (nrows - 1) * down) / (double)nrows;
        double width = columns ? (r[3] - r[1] - (columns - 1) * across) / (double)columns : 0;
        for (int column = 0; column < columns; ++column) {
            double top = r[0] + row * (height + down), left = r[1] + column * (width + across);
            int16_t cell[4] = {(int16_t)lround(top), (int16_t)lround(left), (int16_t)lround(top + height), (int16_t)lround(left + width)};
            struct ctl_nib more = {0};
            NSString *title = [[titles objectAtIndex:(NSUInteger)column] stringValue];
            if (!ctl_nib_view(w->ref, group, @"IBCarbonRadioButton", cell, (CFStringRef)title, 0, 0, 0,
                              int_named(e, @"controlSize", 0), 0, 0, 0, &more)) continue;
            ++n;
            if (row + 1 == selected_row && column + 1 == selected_column) selected = n;
        }
    }
    if (hiobject_live(ref)) ctl_set_range(group, selected, 0, n);
}

/* A nib gives bounds (top, left, bottom, right) from the window's corner. In a compositing window a view is placed in the one
   around it: its viewFrame (left, top, width, height) says where. */
static void nib_view_rect(struct cwindow *w, NSXMLElement *e, NSXMLElement *around, int16_t r[4])
{
    int16_t f[4], outer[4] = {0, 0, 0, 0};
    rect_named(e, @"bounds", r);
    if (!compositing(w)) return;
    if (rect_named(e, @"viewFrame", f)) {
        r[0] = f[1];
        r[1] = f[0];
        r[2] = (int16_t)(f[1] + f[3]);
        r[3] = (int16_t)(f[0] + f[2]);
    } else if (rect_named(around, @"bounds", outer)) {
        for (int k = 0; k < 4; ++k) r[k] = (int16_t)(r[k] - outer[k & 1]);
    }
}

/* What a view of the program's class is told when it starts: lists of names, types and values that belong together. */
static uint32_t nib_init_event(NSXMLElement *e)
{
    uint32_t event = carbon_event_create(kEventClassHIObject, kEventHIObjectInitialize, nil);
    NSArray *parts = [child_named(e, @"parameters") children], *lists[3] = {nil, nil, nil};
    for (NSUInteger p = 0; p + 1 < [parts count]; p += 2) {
        NSUInteger which = [@[@"names", @"types", @"values"] indexOfObject:[[parts objectAtIndex:p] stringValue]];
        if (which < 3) lists[which] = [[parts objectAtIndex:p + 1] children];
    }
    for (NSUInteger k = 0; k < [lists[0] count] && k < [lists[1] count] && k < [lists[2] count]; ++k) {
        uint32_t name = UTGetOSTypeFromString((CFStringRef)[[lists[0] objectAtIndex:k] stringValue]);
        uint32_t type = UTGetOSTypeFromString((CFStringRef)[[lists[1] objectAtIndex:k] stringValue]), size = 4;
        NSString *text = [[lists[2] objectAtIndex:k] stringValue];
        union {
            uint8_t flag;
            int16_t small;
            uint32_t word;
            int64_t big;
            float single;
            double full;
        } value = {.word = 0};
        switch (type) {
        case typeCFStringRef: value.word = s32_cf_to_guest((CFStringRef)text); break;
        case typeBoolean: value.flag = [text boolValue]; size = 1; break;
        case typeSInt16: case typeUInt16: value.small = (int16_t)[text intValue]; size = 2; break;
        case typeSInt64: case typeUInt64: value.big = [text longLongValue]; size = 8; break;
        case typeIEEE32BitFloatingPoint: value.single = [text floatValue]; break;
        case typeIEEE64BitFloatingPoint: value.full = [text doubleValue]; size = 8; break;
        case typeSInt32: case typeUInt32: value.word = (uint32_t)[text longLongValue]; break;
        case typeType: case typeEnumerated: value.word = UTGetOSTypeFromString((CFStringRef)text); break;
        default:
            carbon_event_set_param(event, name, type, (uint32_t)strlen([text UTF8String]), [text UTF8String]);
            continue;
        }
        carbon_event_set_param(event, name, type, size, &value);
    }
    return event;
}

static void add_hiviews(struct cnib *nib, struct cwindow *w, struct hiobject *container, NSXMLElement *element)
{
    NSXMLElement *subviews = child_named(element, @"subviews");
    for (NSXMLNode *node in [subviews children]) {
        if ([node kind] != NSXMLElementKind || !carbon_window(w->ref)) continue;
        NSXMLElement *e = (NSXMLElement *)node;
        if ([[e name] isEqualToString:@"reference"]) {
            NSString *identifier = [[e attributeForName:@"idRef"] stringValue];
            NSArray *found = identifier ? [[e rootDocument] nodesForXPath:[NSString stringWithFormat:@"//object[@id='%@']", identifier]
                                                                    error:nil]
                                        : nil;
            if (![found count]) continue;
            e = [found objectAtIndex:0];
        }
        NSString *cls = [[e attributeForName:@"class"] stringValue];
        int16_t r[4] = {0, 0, 0, 0};
        nib_view_rect(w, e, element, r);
        NSString *title = string_named(e, @"title");
        int nested = child_named(e, @"subviews") != nil;
        struct ctl_nib more = {0};
        nib_control_details(nib, e, &more);
        struct menu *menu = decode_menu(nib, child_named(e, @"menu"), 0);
        if (menu) more.menu = menu->ref;
        int is_tab = [cls isEqualToString:@"IBCarbonTab"];
        struct ctl_nib_tab *tabs = is_tab ? nib_tabs(e, &more.ntabs) : NULL;
        more.tabs = tabs;
        struct ctl_nib_column *columns = nib_columns(e, &more.ncolumns);
        more.columns = columns;
        if ([cls isEqualToString:@"IBCarbonHIView"]) more.class_id = (CFStringRef)string_named(e, @"classID");
        if (more.class_id) more.init_event = nib_init_event(e);
        struct hiobject *v = ctl_nib_view(w->ref, container, cls ? cls : @"", r, (CFStringRef)title,
                                          ostype_named(e, @"controlSignature"), int_named(e, @"controlID", 0),
                                          ostype_named(e, @"command"), int_named(e, is_tab ? @"size" : @"controlSize", 0),
                                          int_named(e, @"justification", 0), int_named(e, @"buttonType", 0) == 1, nested,
                                          &more);
        if (menu) menu_release(menu);
        if (more.init_event) carbon_event_release(more.init_event);
        free(tabs);
        free(columns);
        if (!v) continue;
        if ([cls isEqualToString:@"IBCarbonRadioGroup"]) {
            int16_t cells[4] = {0, 0, (int16_t)(r[2] - r[0]), (int16_t)(r[3] - r[1])};
            add_radio_titles(w, v, e, compositing(w) ? cells : r);
        }
        if (nested) add_hiviews(nib, w, v, e);
        if (hiobject_live(v->ref)) created_from_archive(v->target, v->ref);
    }
}

static void add_controls(struct cnib *nib, uint32_t window, NSXMLElement *root)
{
    if (!nib_appkit()) {
        struct cwindow *w = carbon_window(window);
        struct hiobject *container = compositing(w) ? w->content_view : ctl_root_control(w, 1);
        if (container) add_hiviews(nib, w, container, root);
        return;
    }
    struct cwindow *w = carbon_window(window);
    NSXMLElement *subviews = child_named(root, @"subviews");
    for (NSXMLNode *node in [subviews children]) {
        if ([node kind] != NSXMLElementKind) continue;
        NSXMLElement *e = (NSXMLElement *)node;
        NSString *cls = [[e attributeForName:@"class"] stringValue];
        int16_t r[4] = {0, 0, 0, 0};
        rect_named(e, @"bounds", r);
        NSRect frame = NSMakeRect(r[1], r[0], r[3] - r[1], r[2] - r[0]);
        NSView *view = nil;
        NSString *title = string_named(e, @"title");
        if ([cls isEqualToString:@"IBCarbonStaticText"]) {
            NSTextField *label = [[NSTextField alloc] initWithFrame:frame];
            [label setStringValue:title ? title : @""];
            [label setEditable:NO];
            [label setBordered:NO];
            [label setDrawsBackground:NO];
            int justification = int_named(e, @"justification", 0);
            [label setAlignment:justification == 1 ? NSTextAlignmentCenter : justification == -1 ? NSTextAlignmentRight
                                                                                                  : NSTextAlignmentLeft];
            if (int_named(e, @"controlSize", 0) == 1) [label setFont:[NSFont systemFontOfSize:[NSFont smallSystemFontSize]]];
            view = label;
        } else if ([cls isEqualToString:@"IBCarbonButton"]) {
            NSButton *button = [[NSButton alloc] initWithFrame:frame];
            [button setTitle:title ? title : @""];
            [button setBezelStyle:NSBezelStyleRounded];
            [button setTag:(NSInteger)ostype_named(e, @"command")];
            [button setTarget:command_target];
            [button setAction:@selector(fire:)];
            if (int_named(e, @"buttonType", 0) == 1) [button setKeyEquivalent:@"\r"];
            view = button;
        } else if ([cls isEqualToString:@"IBCarbonImageView"]) {
            NSImageView *image = [[NSImageView alloc] initWithFrame:frame];
            [image setImageScaling:NSImageScaleProportionallyUpOrDown];
            view = image;
        } else if ([cls isEqualToString:@"IBCarbonEditText"]) {
            NSTextField *field = [[NSTextField alloc] initWithFrame:frame];
            [field setStringValue:title ? title : @""];
            view = field;
        }
        if (view) {
            [w->content addSubview:view];
            [view release];
        }
        struct cview *v = calloc(1, sizeof(*v));
        v->window = window;
        v->ns = view;
        v->frame = frame;
        v->signature = ostype_named(e, @"controlSignature");
        v->id = int_named(e, @"controlID", 0);
        v->ref = handle_for_opaque(v);
        add_nib_control(window, v);
    }
}

static void created_from_archive(uint32_t target, uint32_t object)
{
    uint32_t event = carbon_event_create(kEventClassHIObject, kEventHIObjectCreatedFromArchive, nil);
    carbon_event_set_param(event, kEventParamDirectObject, typeHIObjectRef, 4, &object);
    carbon_send(event, target, kEventTargetDontPropagate);
    carbon_event_release(event);
}

static NSXMLElement *nib_resolve(struct cnib *nib, NSXMLElement *element);

static int32_t nib_missing(struct cnib *nib, NSXMLElement *element)
{
    return !nib ? paramErr : element ? kIBCarbonRuntimeObjectNotOfRequestedType : kIBCarbonRuntimeCantFindObject;
}

BRIDGE(b_CreateWindowFromNib)
{
    struct cnib *nib = handle_host(A(c, 0));
    CFStringRef name = (CFStringRef)s32_cf_from_guest(A(c, 1));
    NSXMLElement *element = nib && name ? nib_object(nib, (NSString *)name) : nil;
    if (!element || ![[[element attributeForName:@"class"] stringValue] isEqualToString:@"IBCarbonWindow"]) {
        if (A(c, 2)) gw32(A(c, 2), 0);
        R32(c, (uint32_t)nib_missing(nib, element));
        return;
    }
    int16_t r[4] = {100, 100, 400, 500};
    rect_named(element, @"windowRect", r);
    uint32_t window_class = (uint32_t)int_named(element, @"carbonWindowClass", kDocumentWindowClass);
    uint64_t attributes = (uint32_t)int_named(element, @"windowAttributes", 0);
    int auto_drag = 0;
    if (!nib_appkit()) {
        struct {
            NSString *key;
            uint64_t bits;
        } flags[] = {{@"hasCloseBox", kWindowCloseBoxAttribute},
                     {@"hasCollapseBox", kWindowCollapseBoxAttribute},
                     {@"hasHorizontalZoom", kWindowHorizontalZoomAttribute},
                     {@"hasVerticalZoom", kWindowVerticalZoomAttribute},
                     {@"isResizable", kWindowResizableAttribute},
                     {@"liveResize", kWindowLiveResizeAttribute},
                     {@"compositing", kWindowCompositingAttribute},
                     {@"doesNotHide", ATTR(kHIWindowBitDoesNotHide)},
                     {@"standardHandler", kWindowStandardHandlerAttribute}};
        attributes |= kWindowStandardHandlerAttribute;
        for (size_t k = 0; k < sizeof(flags) / sizeof(flags[0]); ++k) {
            NSString *value = string_named(element, flags[k].key);
            if (!value) continue;
            if ([[value uppercaseString] isEqualToString:@"TRUE"]) attributes |= flags[k].bits;
            else attributes &= ~flags[k].bits;
        }
        auto_drag = [[string_named(element, @"autoDragTracking") uppercaseString] isEqualToString:@"TRUE"];
    }
    if (int_named(element, @"windowPosition", 0)) {
        double width = 0, height = 0;
        guest_display_size(&width, &height);
        int16_t gw = (int16_t)(r[3] - r[1]), gh = (int16_t)(r[2] - r[0]);
        r[1] = (int16_t)((width - gw) / 2);
        r[0] = (int16_t)((height - gh) / 3);
        r[3] = (int16_t)(r[1] + gw);
        r[2] = (int16_t)(r[0] + gh);
    }
    struct cwindow *w = create_window(window_class, automatic_attributes(window_class, attributes), r);
    uint32_t ref = w->ref;
    w->auto_drag_tracking = auto_drag;
    NSString *title = string_named(element, @"title");
    if (title) set_title(w, (CFStringRef)title);
    NSXMLElement *root = nib_resolve(nib, child_named(element, @"rootControl"));
    if (root) {
        if (nib_appkit()) w->dialog = 1;
        add_controls(nib, ref, root);
        if (!carbon_window(ref)) {
            if (A(c, 2)) gw32(A(c, 2), 0);
            R32(c, (uint32_t)errInvalidWindowRef);
            return;
        }
    }
    created_from_archive(w->target, ref);
    if (w->root_view) created_from_archive(w->root_view->target, w->root_view->ref);
    if (w->content_view) created_from_archive(w->content_view->target, w->content_view->ref);
    if (A(c, 2)) gw32(A(c, 2), ref);
    R32(c, noErr);
}
static int bool_named(NSXMLElement *element, NSString *name)
{
    return [[string_named(element, name) uppercaseString] isEqualToString:@"TRUE"];
}

static NSXMLElement *nib_resolve(struct cnib *nib, NSXMLElement *element)
{
    if (!element || ![[element name] isEqualToString:@"reference"]) return element;
    NSString *identifier = [[element attributeForName:@"idRef"] stringValue];
    if (!identifier) return nil;
    NSArray *found = [nib->document nodesForXPath:[NSString stringWithFormat:@"//object[@id='%@']", identifier] error:nil];
    return [found count] ? [found objectAtIndex:0] : nil;
}

static uint8_t nib_menu_modifiers(NSXMLElement *e)
{
    NSString *text = string_named(e, @"keyEquivalentModifier");
    if (!text) return 0;
    long long mask = [text longLongValue];
    uint8_t m = 0;
    if (!(mask & NSEventModifierFlagCommand)) m |= kMenuNoCommandModifier;
    if (mask & NSEventModifierFlagShift) m |= kMenuShiftModifier;
    if (mask & NSEventModifierFlagOption) m |= kMenuOptionModifier;
    if (mask & NSEventModifierFlagControl) m |= kMenuControlModifier;
    return m;
}

static struct menu *decode_menu(struct cnib *nib, NSXMLElement *element, int depth)
{
    static const struct {
        NSString *key;
        uint32_t bit;
    } item_flags[] = {
        {@"disabled", kMenuItemAttrDisabled},
        {@"iconDisabled", kMenuItemAttrIconDisabled},
        {@"submenuParentChoosable", kMenuItemAttrSubmenuParentChoosable},
        {@"dynamic", kMenuItemAttrDynamic},
        {@"notPreviousAlternate", kMenuItemAttrNotPreviousAlternate},
        {@"hidden", kMenuItemAttrHidden},
        {@"separator", kMenuItemAttrSeparator},
        {@"sectionHeader", kMenuItemAttrSectionHeader},
        {@"ignoreMeta", kMenuItemAttrIgnoreMeta},
        {@"autoRepeat", kMenuItemAttrAutoRepeat},
        {@"customDraw", kMenuItemAttrCustomDraw},
        {@"includeInCmdKeyMatching", kMenuItemAttrIncludeInCmdKeyMatching},
        {@"autoDisable", kMenuItemAttrAutoDisable},
        {@"updateSingleItem", kMenuItemAttrUpdateSingleItem},
    }, menu_flags[] = {
        {@"excludesMarkColumn", kMenuAttrExcludesMarkColumn},
        {@"autoDisable", kMenuAttrAutoDisable},
        {@"usePencilGlyph", kMenuAttrUsePencilGlyph},
        {@"hidden", kMenuAttrHidden},
        {@"condenseSeparators", kMenuAttrCondenseSeparators},
        {@"doNotCacheImage", kMenuAttrDoNotCacheImage},
        {@"doNotUseUserCommandKeys", kMenuAttrDoNotUseUserCommandKeys},
    };
    element = nib_resolve(nib, element);
    if (!element || depth > 32 || ![[[element attributeForName:@"class"] stringValue] isEqualToString:@"IBCarbonMenu"])
        return NULL;
    uint32_t attributes = 0;
    for (size_t k = 0; k < sizeof(menu_flags) / sizeof(menu_flags[0]); ++k) {
        if (bool_named(element, menu_flags[k].key)) attributes |= menu_flags[k].bit;
    }
    struct menu *m = menu_new((int16_t)int_named(element, @"menuID", 0), attributes);
    NSString *title = string_named(element, @"title");
    if (title) menu_set_title(m, (CFStringRef)title);
    if (bool_named(element, @"disabled")) m->enabled = 0;
    m->from_nib = 1;
    m->window_menu = [string_named(element, @"name") isEqualToString:@"_NSWindowsMenu"];
    for (NSXMLNode *node in [child_named(element, @"items") children]) {
        if ([node kind] != NSXMLElementKind) continue;
        NSXMLElement *e = nib_resolve(nib, (NSXMLElement *)node);
        if (!e) continue;
        uint32_t item_attributes = 0;
        for (size_t k = 0; k < sizeof(item_flags) / sizeof(item_flags[0]); ++k) {
            if (bool_named(e, item_flags[k].key)) item_attributes |= item_flags[k].bit;
        }
        NSString *item_title = string_named(e, @"title");
        int index = menu_append(m, (CFStringRef)(item_title ? item_title : @""), item_attributes, ostype_named(e, @"command"));
        struct mitem *it = menu_item(m, (uint32_t)index);
        NSString *key = [string_named(e, @"keyEquivalent") uppercaseString];
        if ([key length]) menu_set_key(it, [key characterAtIndex:0]);
        it->modifiers = nib_menu_modifiers(e);
        if (bool_named(e, @"checked")) it->mark = 0x12;
        it->indent = (uint32_t)int_named(e, @"indent", 0);
        NSXMLElement *sub = child_named(e, @"submenu");
        if (sub) {
            struct menu *child = decode_menu(nib, sub, depth + 1);
            if (child) {
                menu_set_submenu(m, it, child);
                menu_release(child);
            }
        }
    }
    created_from_archive(m->obj->target, m->ref);
    return m;
}

static int32_t nib_menu_bar(struct cnib *nib, CFStringRef name, uint32_t *out)
{
    NSXMLElement *element = nib && name ? nib_object(nib, (NSString *)name) : nil;
    struct menu *bar = element ? decode_menu(nib, element, 0) : NULL;
    if (!bar) return nib_missing(nib, element);
    struct menu **menus = calloc((size_t)bar->nitems + 1, sizeof(*menus));
    int n = 0;
    for (int k = 0; k < bar->nitems; ++k) {
        struct menu *sub = bar->items[k].sub;
        if (!sub) continue;
        menu_retain(sub);
        sub->from_nib = 2;
        menus[n++] = sub;
    }
    *out = menu_bar_handle(menus, n);
    free(menus);
    menu_release(bar);
    return *out ? noErr : memFullErr;
}

BRIDGE(b_CreateMenuBarFromNib)
{
    uint32_t bar = 0;
    int32_t status = nib_menu_bar(handle_host(A(c, 0)), (CFStringRef)s32_cf_from_guest(A(c, 1)), &bar);
    if (A(c, 2)) gw32(A(c, 2), status == noErr ? bar : 0);
    R32(c, (uint32_t)status);
}

BRIDGE(b_CreateMenuFromNib)
{
    struct cnib *nib = handle_host(A(c, 0));
    CFStringRef name = (CFStringRef)s32_cf_from_guest(A(c, 1));
    NSXMLElement *element = nib && name ? nib_object(nib, (NSString *)name) : nil;
    struct menu *m = element ? decode_menu(nib, element, 0) : NULL;
    if (A(c, 2)) gw32(A(c, 2), m ? m->ref : 0);
    R32(c, m ? noErr : (uint32_t)nib_missing(nib, element));
}

BRIDGE(b_SetMenuBarFromNib)
{
    carbon_ui_ensure_app();
    uint32_t bar = 0;
    int32_t status = nib_menu_bar(handle_host(A(c, 0)), (CFStringRef)s32_cf_from_guest(A(c, 1)), &bar);
    if (status == noErr) {
        menu_set_bar(bar);
        menu_dispose_bar_handle(bar);
        carbon_menu_draw_bar();
    }
    R32(c, (uint32_t)status);
}

static uint32_t ui_mode, ui_options;

uint32_t carbon_ui_mode(void) { return ui_mode; }

void carbon_set_ui_mode(uint32_t mode, uint32_t options)
{
    if (mode == ui_mode && options == ui_options) return;
    int changed = mode != ui_mode || mode != kUIModeNormal, visible = menu_bar_visible();
    ui_mode = mode;
    ui_options = options;
    if (!s32_headless()) {
        carbon_ui_ensure_app();
        NSApplicationPresentationOptions presentation = NSApplicationPresentationDefault;
        switch (ui_mode) {
        case kUIModeContentSuppressed:
        case kUIModeContentHidden: presentation = NSApplicationPresentationAutoHideDock; break;
        case kUIModeAllSuppressed: presentation = NSApplicationPresentationAutoHideDock | NSApplicationPresentationAutoHideMenuBar; break;
        case kUIModeAllHidden: presentation = NSApplicationPresentationHideDock | NSApplicationPresentationHideMenuBar; break;
        default: break;
        }
        [NSApp setPresentationOptions:presentation];
    }
    if (changed) {
        uint32_t event = carbon_event_create(kEventClassApplication, kEventAppSystemUIModeChanged, nil);
        carbon_event_set_param(event, kEventParamSystemUIMode, typeUInt32, 4, &ui_mode);
        carbon_event_post(event);
        carbon_event_release(event);
    }
    if (visible == menu_bar_visible()) return;
    uint32_t event = carbon_event_create(kEventClassMenu, visible ? kMenuBarHiddenEvent : kMenuBarShownEvent, nil);
    carbon_event_post(event);
    carbon_event_release(event);
}

BRIDGE(b_SetSystemUIMode)
{
    if (A(c, 0) > kUIModeAllSuppressed) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    carbon_set_ui_mode(A(c, 0), A(c, 1));
    R32(c, noErr);
}

BRIDGE(b_GetSystemUIMode)
{
    if (A(c, 0)) gw32(A(c, 0), ui_mode);
    if (A(c, 1)) gw32(A(c, 1), ui_options);
}

static NSCursor *cursor_from_bits(uint32_t cursor);
uint32_t qd_arrow_cursor(void);
int qd_cursor_is_arrow(const uint8_t *cursor);
void qd_cursor_rows(const uint8_t *cursor, uint16_t data[16], uint16_t mask[16]);
void qd_cursor_noted(uint32_t cursor);

BRIDGE(b_InitCursor)
{
    uint32_t arrow = qd_arrow_cursor();
    qd_cursor_noted(arrow);
    s32_cursor_show(1);
    if (s32_headless()) return;
    @autoreleasepool {
        [cursor_from_bits(arrow) set];
    }
}
BRIDGE(b_HideCursor) { s32_cursor_hide(1); }
BRIDGE(b_ShowCursor) { s32_cursor_show(0); }
BRIDGE(b_ObscureCursor) { s32_cursor_obscure(); }

BRIDGE(b_SetThemeCursor)
{
    if (s32_headless()) {
        R32(c, noErr);
        return;
    }
    NSCursor *cursor;
    switch (A(c, 0)) {
    case kThemeIBeamCursor: cursor = [NSCursor IBeamCursor]; break;
    case kThemeCrossCursor: cursor = [NSCursor crosshairCursor]; break;
    case kThemeClosedHandCursor: cursor = [NSCursor closedHandCursor]; break;
    case kThemeOpenHandCursor: cursor = [NSCursor openHandCursor]; break;
    case kThemePointingHandCursor: cursor = [NSCursor pointingHandCursor]; break;
    default: cursor = [NSCursor arrowCursor]; break;
    }
    [cursor set];
    R32(c, noErr);
}

static NSCursor *cursor_from_bits(uint32_t cursor)
{
    if (qd_cursor_is_arrow(g2h(cursor))) return [NSCursor arrowCursor];
    uint16_t data[16], mask[16];
    qd_cursor_rows(g2h(cursor), data, mask);
    NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL pixelsWide:16 pixelsHigh:16
        bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace
        bytesPerRow:64 bitsPerPixel:32];
    uint8_t *pixels = [rep bitmapData];
    for (int row = 0; row < 16; ++row) {
        for (int col = 0; col < 16; ++col) {
            int black = (data[row] >> (15 - col)) & 1, opaque = ((mask[row] >> (15 - col)) & 1) || black;
            uint8_t *p = pixels + row * 64 + col * 4;
            uint8_t value = black ? 0 : 255;
            p[0] = p[1] = p[2] = opaque ? value : 0;
            p[3] = opaque ? 255 : 0;
        }
    }
    NSImage *image = [[NSImage alloc] initWithSize:NSMakeSize(16, 16)];
    [image addRepresentation:rep];
    [rep release];
    int16_t hot_v = (int16_t)gr16(cursor + 64), hot_h = (int16_t)gr16(cursor + 66);
    NSCursor *result = [[NSCursor alloc] initWithImage:image hotSpot:NSMakePoint(hot_h, hot_v)];
    [image release];
    return [result autorelease];
}

enum { iBeamCursor = 1, crossCursor = 2, plusCursor = 3, watchCursor = 4 };

struct standard_cursor {
    uint16_t data[16], mask[16];
    int16_t hot_v, hot_h;
};

static const struct standard_cursor standard_bits[] = {
    [iBeamCursor] = {{0x0c60, 0x0280, 0x0100, 0x0100, 0x0100, 0x0100, 0x0100, 0x0100, 0x0100, 0x0100, 0x0100, 0x0100, 0x0100,
                      0x0100, 0x0280, 0x0c60}, {0x0c60, 0x0280, 0x0100, 0x0100, 0x0100, 0x0100, 0x0100, 0x0100, 0x0100, 0x0100,
                      0x0100, 0x0100, 0x0100, 0x0100, 0x0280, 0x0c60}, 7, 7},
    [crossCursor] = {{0x0100, 0x0100, 0x0100, 0x0100, 0x0100, 0x0100, 0x0100, 0xfffe, 0x0100, 0x0100, 0x0100, 0x0100, 0x0100,
                      0x0100, 0x0100, 0x0000}, {0x0100, 0x0100, 0x0100, 0x0100, 0x0100, 0x0100, 0x0100, 0xfffe, 0x0100, 0x0100,
                      0x0100, 0x0100, 0x0100, 0x0100, 0x0100, 0x0000}, 7, 7},
    [plusCursor] = {{0x0000, 0x07c0, 0x0440, 0x0440, 0x0440, 0x7c7c, 0x4004, 0x4004, 0x4004, 0x7c7c, 0x0440, 0x0440, 0x0440,
                     0x07c0, 0x0000, 0x0000}, {0x0000, 0x07c0, 0x07c0, 0x07c0, 0x07c0, 0x7ffc, 0x7ffc, 0x7ffc, 0x7ffc, 0x7ffc,
                     0x07c0, 0x07c0, 0x07c0, 0x07c0, 0x0000, 0x0000}, 7, 7},
    [watchCursor] = {{0x1f80, 0x1f80, 0x3fc0, 0x4020, 0x8110, 0x8110, 0x8118, 0x8718, 0x8010, 0x8010, 0x8010, 0x4020, 0x3fc0,
                      0x1f80, 0x1f80, 0x0000}, {0x1f80, 0x1f80, 0x3fc0, 0x7fe0, 0xfff0, 0xfff0, 0xfff8, 0xfff8, 0xfff0, 0xfff0,
                      0xfff0, 0x7fe0, 0x3fc0, 0x1f80, 0x1f80, 0x0000}, 8, 8},
};

static void standard_cursor_bytes(int id, uint8_t out[68])
{
    const struct standard_cursor *s = &standard_bits[id];
    for (int k = 0; k < 32; ++k) {
        uint16_t row = k < 16 ? s->data[k] : s->mask[k - 16];
        out[2 * k] = (uint8_t)(row >> 8);
        out[2 * k + 1] = (uint8_t)row;
    }
    memcpy(out + 64, &s->hot_v, 4);
}

static uint32_t standard_cursors[5];

static uint32_t standard_cursor(int16_t id)
{
    if (!standard_cursors[id]) {
        uint32_t h = s32_handle_new(68, 1);
        standard_cursor_bytes(id, g2h(gr32(h)));
        s32_handle_set_resource_bit(h, 1);
        standard_cursors[id] = h;
    }
    return standard_cursors[id];
}

static NSCursor *standard_ns_cursor(uint32_t cursor)
{
    for (int id = iBeamCursor; id <= watchCursor; ++id) {
        uint8_t bytes[68];
        standard_cursor_bytes(id, bytes);
        if (memcmp(bytes, g2h(cursor), sizeof(bytes))) continue;
        switch (id) {
        case iBeamCursor: return [NSCursor IBeamCursor];
        case crossCursor:
        case plusCursor: return [NSCursor crosshairCursor];
        default: return [NSCursor arrowCursor];
        }
    }
    return nil;
}

BRIDGE(b_SetCursor)
{
    qd_cursor_noted(A(c, 0));
    if (s32_headless() || !A(c, 0)) return;
    @autoreleasepool {
        NSCursor *cursor = standard_ns_cursor(A(c, 0));
        [(cursor ? cursor : cursor_from_bits(A(c, 0))) set];
    }
}

BRIDGE(b_GetCursor)
{
    int16_t id = (int16_t)A(c, 0);
    uint32_t h = carbon_get_resource('CURS', id);
    if (!h && id >= iBeamCursor && id <= watchCursor) h = standard_cursor(id);
    if (!h) s32_debug("carbon: no CURS %d", id);
    R32(c, h);
}

struct named_cursor {
    char name[128];
    NSCursor *cursor;
};
static struct named_cursor named_cursors[256];
uint8_t *qd_pixmap_with_mask(uint32_t image, uint32_t mask, int *width, int *height);

static NSCursor *cursor_from_pixmap(uint32_t image_handle, uint32_t mask_handle, uint32_t hot)
{
    int width, height;
    uint8_t *pixels = qd_pixmap_with_mask(image_handle, mask_handle, &width, &height);
    if (!pixels) return nil;
    NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL pixelsWide:width pixelsHigh:height
        bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace
        bytesPerRow:width * 4 bitsPerPixel:32];
    memcpy([rep bitmapData], pixels, (size_t)width * (size_t)height * 4);
    free(pixels);
    NSImage *image = [[NSImage alloc] initWithSize:NSMakeSize(width, height)];
    [image addRepresentation:rep];
    [rep release];
    int16_t v = (int16_t)(hot & 0xffff), h = (int16_t)(hot >> 16);
    NSCursor *cursor = [[NSCursor alloc] initWithImage:image hotSpot:NSMakePoint(h, v)];
    [image release];
    return cursor;
}

int s32_named_cursor_known(const char *name)
{
    for (int k = 0; name && k < 256; ++k) {
        if (named_cursors[k].name[0] && !strcmp(named_cursors[k].name, name)) return 1;
    }
    return 0;
}

BRIDGE(b_QDRegisterNamedPixMapCursor)
{
    const char *name = AS(c, 3);
    if (!name) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (s32_named_cursor_known(name)) {
        R32(c, (uint32_t)kQDCursorAlreadyRegistered);
        return;
    }
    for (int k = 0; k < 256; ++k) {
        if (!named_cursors[k].name[0]) {
            strlcpy(named_cursors[k].name, name, sizeof(named_cursors[k].name));
            [named_cursors[k].cursor release];
            named_cursors[k].cursor = s32_headless() ? nil : cursor_from_pixmap(A(c, 0), A(c, 1), A(c, 2));
            R32(c, noErr);
            return;
        }
    }
    R32(c, (uint32_t)memFullErr);
}

BRIDGE(b_QDSetNamedPixMapCursor)
{
    const char *name = AS(c, 0);
    for (int k = 0; name && k < 256; ++k) {
        if (!strcmp(named_cursors[k].name, name)) {
            if (named_cursors[k].cursor && !s32_headless()) [named_cursors[k].cursor set];
            R32(c, noErr);
            return;
        }
    }
    R32(c, (uint32_t)kQDCursorNotRegistered);
}

BRIDGE(b_QDUnregisterNamedPixMapCursor)
{
    const char *name = AS(c, 0);
    for (int k = 0; name && k < 256; ++k) {
        if (!strcmp(named_cursors[k].name, name)) {
            [named_cursors[k].cursor release];
            memset(&named_cursors[k], 0, sizeof(named_cursors[k]));
        }
    }
    R32(c, noErr);
}

struct scrap_flavor {
    uint32_t type;
    uint32_t flags;
    int32_t size;
    int promise;
    NSData *data;
};

struct scrap {
    CFStringRef name;
    uint32_t ref;
    uint32_t generation;
    uint32_t keeper;
    uint32_t keeper_data;
    struct scrap_flavor *flavors;
    int count;
    int capacity;
    NSInteger change_count;
    struct scrap *next;
};

static pthread_mutex_t scrap_lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
static struct scrap *scraps;

static void scrap_new_generation(struct scrap *s)
{
    for (int k = 0; k < s->count; ++k) [s->flavors[k].data release];
    s->count = 0;
    s->keeper = 0;
    s->keeper_data = 0;
    s->ref = gcalloc(1, 4);
    gw32(s->ref, ++s->generation);
}

static struct scrap *scrap_named(CFStringRef name)
{
    for (struct scrap *s = scraps; s; s = s->next) {
        if (CFStringCompare(s->name, name, 0) == kCFCompareEqualTo) return s;
    }
    struct scrap *s = calloc(1, sizeof(*s));
    s->name = CFStringCreateCopy(NULL, name);
    s->change_count = -1;
    scrap_new_generation(s);
    s->next = scraps;
    scraps = s;
    return s;
}

static struct scrap *clipboard_scrap(void)
{
    return scrap_named(CFSTR("com.apple.scrap.clipboard"));
}

static struct scrap *scrap_for_ref(uint32_t ref)
{
    for (struct scrap *s = scraps; ref && s; s = s->next) {
        if (s->ref == ref) return s;
    }
    return NULL;
}

static struct scrap_flavor *scrap_flavor(struct scrap *s, uint32_t type)
{
    for (int k = 0; k < s->count; ++k) {
        if (s->flavors[k].type == type) return &s->flavors[k];
    }
    return NULL;
}

static int is_clipboard(struct scrap *s)
{
    return CFStringCompare(s->name, CFSTR("com.apple.scrap.clipboard"), 0) == kCFCompareEqualTo;
}

static void scrap_add(struct scrap *s, uint32_t type, uint32_t flags, int32_t size, int promise, NSData *data)
{
    if (s->count == s->capacity) {
        s->capacity = s->capacity ? s->capacity * 2 : 8;
        s->flavors = realloc(s->flavors, sizeof(*s->flavors) * (size_t)s->capacity);
    }
    s->flavors[s->count++] = (struct scrap_flavor){type, flags, size, promise, data};
}

static void sync_clipboard(struct scrap *s)
{
    if (s32_headless()) return;
    NSPasteboard *board = [NSPasteboard generalPasteboard];
    if ([board changeCount] == s->change_count) return;
    scrap_new_generation(s);
    NSString *text = [board stringForType:NSPasteboardTypeString];
    if (text) {
        NSData *unicode = [text dataUsingEncoding:NSUTF16LittleEndianStringEncoding];
        NSData *roman = [text dataUsingEncoding:NSMacOSRomanStringEncoding allowLossyConversion:YES];
        scrap_add(s, 'utxt', 0, (int32_t)[unicode length], 0, [unicode retain]);
        scrap_add(s, 'TEXT', 0, (int32_t)[roman length], 0, [roman retain]);
    }
    s->change_count = [board changeCount];
}

static void export_clipboard(struct scrap *s, uint32_t type, NSData *data)
{
    if (s32_headless() || !is_clipboard(s) || !data) return;
    NSString *text = nil;
    if (type == 'utxt') text = [[NSString alloc] initWithData:data encoding:NSUTF16LittleEndianStringEncoding];
    else if (type == 'TEXT' && !scrap_flavor(s, 'utxt'))
        text = [[NSString alloc] initWithData:data encoding:NSMacOSRomanStringEncoding];
    if (!text) return;
    NSPasteboard *board = [NSPasteboard generalPasteboard];
    [board clearContents];
    [board setString:text forType:NSPasteboardTypeString];
    [text release];
    s->change_count = [board changeCount];
}

static void scrap_clear(struct scrap *s)
{
    scrap_new_generation(s);
    if (!s32_headless() && is_clipboard(s)) {
        NSPasteboard *board = [NSPasteboard generalPasteboard];
        [board clearContents];
        s->change_count = [board changeCount];
    }
}

static void keep_promise(struct scrap *s, uint32_t type)
{
    if (!s->keeper) return;
    uint32_t args[3] = {s->ref, type, s->keeper_data};
    cpu_call(s->keeper, args, 3);
}

BRIDGE(b_LoadScrap) { R32(c, noErr); }

BRIDGE(b_GetCurrentScrap)
{
    pthread_mutex_lock(&scrap_lock);
    struct scrap *s = clipboard_scrap();
    sync_clipboard(s);
    if (A(c, 0)) gw32(A(c, 0), s->ref);
    pthread_mutex_unlock(&scrap_lock);
    R32(c, noErr);
}

BRIDGE(b_GetScrapByName)
{
    CFStringRef name = (CFStringRef)s32_cf_from_guest(A(c, 0));
    if (!name || CFGetTypeID(name) != CFStringGetTypeID() || !A(c, 2)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    pthread_mutex_lock(&scrap_lock);
    struct scrap *s = scrap_named(name);
    if (is_clipboard(s)) sync_clipboard(s);
    if (A(c, 1) & kScrapClearNamedScrap) scrap_clear(s);
    gw32(A(c, 2), s->ref);
    pthread_mutex_unlock(&scrap_lock);
    R32(c, noErr);
}

BRIDGE(b_ClearCurrentScrap)
{
    pthread_mutex_lock(&scrap_lock);
    scrap_clear(clipboard_scrap());
    pthread_mutex_unlock(&scrap_lock);
    R32(c, noErr);
}

BRIDGE(b_ClearScrap)
{
    if (!A(c, 0)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    pthread_mutex_lock(&scrap_lock);
    struct scrap *s = scrap_for_ref(gr32(A(c, 0)));
    if (s) {
        scrap_clear(s);
        gw32(A(c, 0), s->ref);
    }
    pthread_mutex_unlock(&scrap_lock);
    R32(c, s ? noErr : (uint32_t)badScrapRefErr);
}

BRIDGE(b_PutScrapFlavor)
{
    uint32_t type = A(c, 1), flags = A(c, 2), data = A(c, 4);
    int32_t size = (int32_t)A(c, 3);
    pthread_mutex_lock(&scrap_lock);
    struct scrap *s = scrap_for_ref(A(c, 0));
    int32_t status = noErr;
    if (!s) status = badScrapRefErr;
    else if (type == kScrapReservedFlavorType) status = illegalScrapFlavorTypeErr;
    else if (flags & ~(uint32_t)(kScrapFlavorMaskSenderOnly | kScrapFlavorMaskTranslated)) status = illegalScrapFlavorFlagsErr;
    else if (size < kScrapFlavorSizeUnknown) status = illegalScrapFlavorSizeErr;
    if (status) {
        pthread_mutex_unlock(&scrap_lock);
        R32(c, (uint32_t)status);
        return;
    }
    int promise = size == kScrapFlavorSizeUnknown || (size > 0 && !data);
    NSData *bytes = !promise && size > 0 ? [[NSData alloc] initWithBytes:g2h(data) length:(NSUInteger)size] : nil;
    struct scrap_flavor *f = scrap_flavor(s, type);
    if (f) {
        if (!f->promise || promise) status = duplicateScrapFlavorErr;
        else if (f->size >= 0 && f->size != size) status = scrapFlavorSizeMismatchErr;
        else {
            f->promise = 0;
            f->size = size;
            f->data = bytes;
            bytes = nil;
            export_clipboard(s, type, f->data);
        }
    } else {
        scrap_add(s, type, flags, size, promise, bytes);
        export_clipboard(s, type, bytes);
        bytes = nil;
    }
    [bytes release];
    pthread_mutex_unlock(&scrap_lock);
    R32(c, (uint32_t)status);
}

static int32_t lookup_flavor(uint32_t ref, uint32_t type, int keep, struct scrap_flavor *out)
{
    struct scrap *s = scrap_for_ref(ref);
    if (!s) return badScrapRefErr;
    struct scrap_flavor *f = scrap_flavor(s, type);
    if (!f) return noTypeErr;
    if (keep && f->promise) {
        keep_promise(s, type);
        s = scrap_for_ref(ref);
        f = s ? scrap_flavor(s, type) : NULL;
        if (!f) return s ? noTypeErr : badScrapRefErr;
        if (f->promise) return noTypeErr;
    }
    *out = *f;
    return noErr;
}

BRIDGE(b_GetScrapFlavorFlags)
{
    pthread_mutex_lock(&scrap_lock);
    struct scrap_flavor f;
    int32_t status = lookup_flavor(A(c, 0), A(c, 1), 0, &f);
    if (!status && A(c, 2)) gw32(A(c, 2), f.flags);
    pthread_mutex_unlock(&scrap_lock);
    R32(c, (uint32_t)status);
}

BRIDGE(b_GetScrapFlavorSize)
{
    pthread_mutex_lock(&scrap_lock);
    struct scrap_flavor f;
    int32_t status = lookup_flavor(A(c, 0), A(c, 1), 1, &f);
    if (!status && A(c, 2)) gw32(A(c, 2), (uint32_t)(f.size > 0 ? f.size : 0));
    pthread_mutex_unlock(&scrap_lock);
    R32(c, (uint32_t)status);
}

BRIDGE(b_GetScrapFlavorData)
{
    pthread_mutex_lock(&scrap_lock);
    struct scrap_flavor f;
    int32_t status = lookup_flavor(A(c, 0), A(c, 1), 1, &f);
    if (!status) {
        int32_t asked = A(c, 2) ? (int32_t)gr32(A(c, 2)) : 0;
        uint32_t full = f.data ? (uint32_t)[f.data length] : 0;
        uint32_t n = asked < 0 ? 0 : (uint32_t)asked < full ? (uint32_t)asked : full;
        if (A(c, 3) && n) memcpy(AP(c, 3), [f.data bytes], n);
        if (A(c, 2)) gw32(A(c, 2), full);
    }
    pthread_mutex_unlock(&scrap_lock);
    R32(c, (uint32_t)status);
}

BRIDGE(b_GetScrapFlavorCount)
{
    pthread_mutex_lock(&scrap_lock);
    struct scrap *s = scrap_for_ref(A(c, 0));
    if (s && A(c, 1)) gw32(A(c, 1), (uint32_t)s->count);
    pthread_mutex_unlock(&scrap_lock);
    R32(c, s ? noErr : (uint32_t)badScrapRefErr);
}

BRIDGE(b_GetScrapFlavorInfoList)
{
    pthread_mutex_lock(&scrap_lock);
    struct scrap *s = scrap_for_ref(A(c, 0));
    if (s && A(c, 1)) {
        uint32_t asked = gr32(A(c, 1)), n = 0;
        for (; A(c, 2) && n < asked && n < (uint32_t)s->count; ++n) {
            gw32(A(c, 2) + 8 * n, s->flavors[n].type);
            gw32(A(c, 2) + 8 * n + 4, s->flavors[n].flags);
        }
        gw32(A(c, 1), n);
    }
    pthread_mutex_unlock(&scrap_lock);
    R32(c, s ? noErr : (uint32_t)badScrapRefErr);
}

BRIDGE(b_SetScrapPromiseKeeper)
{
    pthread_mutex_lock(&scrap_lock);
    struct scrap *s = scrap_for_ref(A(c, 0));
    if (s) {
        s->keeper = A(c, 1);
        s->keeper_data = A(c, 1) ? A(c, 2) : 0;
    }
    pthread_mutex_unlock(&scrap_lock);
    R32(c, s ? noErr : (uint32_t)badScrapRefErr);
}

BRIDGE(b_CallInScrapPromises)
{
    pthread_mutex_lock(&scrap_lock);
    struct scrap *s = clipboard_scrap();
    uint32_t ref = s->ref;
    int count = s->count;
    uint32_t *types = calloc((size_t)count + 1, sizeof(uint32_t));
    int n = 0;
    for (int k = 0; k < count; ++k) {
        if (s->flavors[k].promise) types[n++] = s->flavors[k].type;
    }
    for (int k = 0; k < n; ++k) {
        s = scrap_for_ref(ref);
        if (!s) break;
        struct scrap_flavor *f = scrap_flavor(s, types[k]);
        if (f && f->promise) keep_promise(s, types[k]);
    }
    free(types);
    pthread_mutex_unlock(&scrap_lock);
    R32(c, noErr);
}

static int app_hidden;

static int process_is_mine(uint32_t psn) { return psn && !gr32(psn) && gr32(psn + 4) == kCurrentProcess; }

static uint32_t other_process(uint32_t psn)
{
    return psn && !gr32(psn) && s32_opened_app(gr32(psn + 4), NULL) ? gr32(psn + 4) : 0;
}

static OSStatus process_status(uint32_t psn)
{
    if (!psn || (!gr32(psn) && !gr32(psn + 4))) return paramErr;
    return process_is_mine(psn) ? noErr : procNotFound;
}

/* Until the program is active for the first time it counts as the one in front, as on real macOS,
   where the Finder brings a program to the front before it runs. */
static int app_in_front(void)
{
    static int was_active;
    if (s32_headless()) return !app_suspended;
    if ([NSApp isActive]) was_active = 1;
    return !was_active || [NSApp isActive];
}

static void post_front_switched(int mine)
{
    uint32_t psn[2] = {0, mine ? kCurrentProcess : kSystemProcess};
    uint32_t event = carbon_event_create(kEventClassApplication, kEventAppFrontSwitched, nil);
    carbon_event_set_param(event, kEventParamProcessID, typeProcessSerialNumber, 8, psn);
    carbon_event_post(event);
    carbon_event_release(event);
}

static void bring_forward(void)
{
    if (!s32_headless()) {
        carbon_ui_ensure_app();
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        s32_request_activation();
        return;
    }
    int front = app_in_front(), hidden = app_hidden;
    app_hidden = 0;
    if (!front) post_front_switched(1);
    if (hidden) carbon_post_application_event(kEventAppShown);
    if (!front) {
        suspend_active(0);
        carbon_app_activated();
    }
    if (!hidden) carbon_post_application_event(kEventAppShown);
}

void carbon_show_application(int show)
{
    if (!s32_headless()) {
        if (show) [NSApp unhide:nil];
        else [NSApp hide:nil];
        return;
    }
    if (app_hidden == !show) return;
    app_hidden = !show;
    carbon_post_application_event(show ? kEventAppShown : kEventAppHidden);
    if (show || !app_in_front()) return;
    suspend_active(1);
    carbon_post_application_event(kEventAppDeactivated);
    post_front_switched(0);
}

BRIDGE(b_GetCurrentProcess)
{
    if (A(c, 0)) {
        gw32(A(c, 0), 0);
        gw32(A(c, 0) + 4, kCurrentProcess);
    }
    R32(c, A(c, 0) ? noErr : (uint32_t)paramErr);
}

BRIDGE(b_GetFrontProcess)
{
    if (A(c, 0)) {
        gw32(A(c, 0), 0);
        gw32(A(c, 0) + 4, app_in_front() ? kCurrentProcess : kSystemProcess);
    }
    R32(c, A(c, 0) ? noErr : (uint32_t)paramErr);
}

BRIDGE(b_SameProcess)
{
    if (!A(c, 0) || !A(c, 1) || !A(c, 2)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    gw8(A(c, 2), gr32(A(c, 0)) == gr32(A(c, 1)) && gr32(A(c, 0) + 4) == gr32(A(c, 1) + 4));
    R32(c, noErr);
}

BRIDGE(b_GetNextProcess)
{
    uint32_t psn = A(c, 0), next = 0;
    if (psn && !gr32(psn)) next = !gr32(psn + 4) ? kCurrentProcess : s32_next_opened(process_is_mine(psn) ? 0 : gr32(psn + 4));
    if (psn) {
        gw32(psn, 0);
        gw32(psn + 4, next);
    }
    R32(c, next ? noErr : (uint32_t)procNotFound);
}

static uint32_t info_code(NSString *bundle, NSString *key, uint32_t fallback)
{
    id value = [[NSBundle bundleWithPath:bundle] objectForInfoDictionaryKey:key];
    NSData *code = [value isKindOfClass:[NSString class]] ? [value dataUsingEncoding:NSMacOSRomanStringEncoding] : nil;
    return [code length] == 4 ? CFSwapInt32BigToHost(*(const uint32_t *)[code bytes]) : fallback;
}

enum { PROCESS_MODE = modeCanBackground | modeGetFrontClicks | mode32BitCompatible | modeHighLevelEventAware |
                      modeLocalAndRemoteHLEvents };

BRIDGE(b_GetProcessInformation)
{
    uint32_t info = A(c, 1), other = other_process(A(c, 0));
    if (!info || (!other && !process_is_mine(A(c, 0)))) {
        R32(c, (uint32_t)(info ? procNotFound : paramErr));
        return;
    }
    uint32_t name = gr32(info + 4), spec = gr32(info) >= 60 ? gr32(info + 56) : 0;
    char app[PATH_MAX], opened[PATH_MAX];
    const char *program = loader_process.executable_path;
    if (other) program = s32_opened_app(other, app) && s32_opened_program(other, opened) ? opened : NULL;
    if (name) {
        uint8_t mac[32];
        s32_program_mac_name(program, mac);
        memcpy(g2h(name), mac, (size_t)mac[0] + 1);
    }
    gw32(info + 8, 0);
    gw32(info + 12, other ? other : kCurrentProcess);
    @autoreleasepool {
        NSString *bundle = other ? program ? [NSString stringWithUTF8String:app] : nil : bundle_path();
        gw32(info + 16, info_code(bundle, @"CFBundlePackageType", bundle ? 'APPL' : 0x3f3f3f3f));
        gw32(info + 20, info_code(bundle, @"CFBundleSignature", 0x3f3f3f3f));
    }
    gw32(info + 24, PROCESS_MODE);
    memset(g2h(info + 28), 0, 12);
    gw32(info + 40, 0);
    gw32(info + 44, other ? kCurrentProcess : kSystemProcess);
    static uint32_t launched;
    if (!launched) launched = DG0("_TickCount");
    gw32(info + 48, launched);
    gw32(info + 52, 0);
    if (spec && program) {
        uint32_t ref = gcalloc(1, 80);
        s32_fsref_store(ref, program);
        DG("_FSGetCatalogInfo", ref, 0, 0, 0, spec, 0);
        gfree(ref);
    }
    R32(c, noErr);
}

BRIDGE(b_GetProcessForPID)
{
    pid_t pid = (pid_t)A(c, 0);
    uint32_t number = pid == getpid() ? kCurrentProcess : s32_opened_number(pid);
    if (A(c, 1) && number) {
        gw32(A(c, 1), 0);
        gw32(A(c, 1) + 4, number);
    }
    R32(c, number ? noErr : (uint32_t)procNotFound);
}

BRIDGE(b_GetProcessPID)
{
    pid_t pid = process_is_mine(A(c, 0)) ? getpid() : s32_opened_process(A(c, 0), 0);
    if (A(c, 1) && pid) gw32(A(c, 1), (uint32_t)pid);
    R32(c, pid ? noErr : (uint32_t)procNotFound);
}

BRIDGE(b_GetProcessBundleLocation)
{
    NSString *bundle = bundle_path();
    const char *path = bundle ? [bundle fileSystemRepresentation] : loader_process.executable_path;
    char app[PATH_MAX];
    uint32_t other = other_process(A(c, 0));
    if (other) path = s32_opened_app(other, app) ? app : NULL;
    if ((!other && !process_is_mine(A(c, 0))) || !path) {
        R32(c, (uint32_t)procNotFound);
        return;
    }
    s32_fsref_store(A(c, 1), path);
    R32(c, noErr);
}

BRIDGE(b_IsProcessVisible)
{
    R32(c, process_is_mine(A(c, 0)) && !(s32_headless() ? app_hidden : [NSApp isHidden]));
}

static void bring_other_forward(pid_t pid)
{
    NSRunningApplication *other = pid && !s32_headless() ? [NSRunningApplication runningApplicationWithProcessIdentifier:pid] : nil;
    if (!other) return;
    if (@available(macOS 14.0, *)) [NSApp yieldActivationToApplication:other];
    [other activateWithOptions:NSApplicationActivateIgnoringOtherApps];
}

BRIDGE(b_SetFrontProcess)
{
    if (other_process(A(c, 0))) {
        bring_other_forward(s32_opened_process(A(c, 0), 0));
        R32(c, noErr);
        return;
    }
    OSStatus status = process_status(A(c, 0));
    if (status == noErr) bring_forward();
    R32(c, (uint32_t)status);
}

BRIDGE(b_ShowHideProcess)
{
    OSStatus status = process_status(A(c, 0));
    if (status == noErr) carbon_show_application((uint8_t)A(c, 1));
    R32(c, (uint32_t)status);
}

BRIDGE(b_TransformProcessType)
{
    uint32_t type = A(c, 1);
    OSStatus status = process_status(A(c, 0));
    if (status == noErr && type != kProcessTransformToForegroundApplication &&
        type != kProcessTransformToBackgroundApplication && type != kProcessTransformToUIElementApplication)
        status = paramErr;
    if (status == noErr && type == kProcessTransformToForegroundApplication && !s32_headless()) {
        carbon_ui_ensure_app();
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    }
    R32(c, (uint32_t)status);
}

BRIDGE(b_CPSEnableForegroundOperation)
{
    if (!s32_headless()) {
        carbon_ui_ensure_app();
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    }
    R32(c, noErr);
}

BRIDGE(b_CPSSetFrontProcess)
{
    bring_forward();
    R32(c, noErr);
}

BRIDGE(b_ExitToShell) { bridge_guest_exit_from(0, c->ret); }

NSURL *s32_own_application(NSString *identifier, NSString *name);

static OSStatus give_application(NSURL *app, uint32_t ref, uint32_t url)
{
    if (!app) return kLSApplicationNotFoundErr;
    if (ref) s32_fsref_store(ref, [[app path] fileSystemRepresentation]);
    if (url) gw32(url, cf_give(CFRetain((CFURLRef)app)));
    return noErr;
}

BRIDGE(b_LSGetApplicationForURL)
{
    NSURL *url = (NSURL *)s32_cf_from_guest(A(c, 0));
    NSURL *app = url ? [[NSWorkspace sharedWorkspace] URLForApplicationToOpenURL:url] : nil;
    R32(c, (uint32_t)give_application(app, A(c, 2), A(c, 3)));
}

BRIDGE(b_LSFindApplicationForInfo)
{
    NSString *bundle = (NSString *)s32_cf_from_guest(A(c, 1));
    NSString *name = (NSString *)s32_cf_from_guest(A(c, 2));
    NSURL *app = s32_own_application(bundle, name);
    if (!app && bundle) app = [[NSWorkspace sharedWorkspace] URLForApplicationWithBundleIdentifier:bundle];
    if (!app && [name length]) {
        NSString *file = [[name pathExtension] length] ? name : [name stringByAppendingPathExtension:@"app"];
        NSArray *folders = @[ @"/Applications", @"/System/Applications", [NSHomeDirectory() stringByAppendingPathComponent:@"Applications"] ];
        for (NSString *folder in folders) {
            NSString *path = [folder stringByAppendingPathComponent:file];
            if ([[NSFileManager defaultManager] fileExistsAtPath:path]) {
                app = [NSURL fileURLWithPath:path];
                break;
            }
        }
    }
    R32(c, (uint32_t)give_application(app, A(c, 3), A(c, 4)));
}

BRIDGE(b_LSGetApplicationForInfo)
{
    CFURLRef found = NULL;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    OSStatus err = LSGetApplicationForInfo(A(c, 0), A(c, 1), (CFStringRef)s32_cf_from_guest(A(c, 2)), A(c, 3), NULL,
                                           &found);
#pragma clang diagnostic pop
    NSURL *app = err == noErr ? [(NSURL *)found autorelease] : nil;
    R32(c, (uint32_t)give_application(app, A(c, 4), A(c, 5)));
}

struct alert {
    NSString *message;
    NSString *detail;
    NSString *buttons[3];
};

static NSString *cf_text(uint32_t value)
{
    const void *s = s32_cf_from_guest(value);
    return s && CFGetTypeID(s) == CFStringGetTypeID() ? (NSString *)s : nil;
}

static int run_alert(struct alert *a)
{
    s32_record_alert(a->message ? [a->message UTF8String] : "", a->detail ? [a->detail UTF8String] : "");
    if (s32_headless()) {
        s32_warn("alert: %s%s%s", a->message ? [a->message UTF8String] : "", a->detail ? " -- " : "",
                 a->detail ? [a->detail UTF8String] : "");
        return 1;
    }
    if (!pthread_main_np()) {
        NSMutableArray *names = [NSMutableArray array];
        int items[3] = {1};
        for (int k = 0; k < 3; ++k) {
            if (!a->buttons[k]) continue;
            items[names.count] = k + 1;
            [names addObject:a->buttons[k]];
        }
        return items[s32_thread_alert(a->message, a->detail, names, NSAlertStyleWarning)];
    }
    carbon_ui_ensure_app();
    NSAlert *alert = [[NSAlert alloc] init];
    [alert setMessageText:a->message ? a->message : @""];
    if (a->detail) [alert setInformativeText:a->detail];
    for (int k = 0; k < 3; ++k) {
        if (a->buttons[k]) [alert addButtonWithTitle:a->buttons[k]];
    }
    NSModalResponse response = [alert runModal];
    [alert release];
    return (int)(response - NSAlertFirstButtonReturn) + 1;
}

BRIDGE(b_GetStandardAlertDefaultParams)
{
    uint8_t *p = AP(c, 0);
    if (!p) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint32_t version = A(c, 1), default_text = (uint32_t)-1;
    memset(p, 0, version >= 2 ? 32 : 28);
    memcpy(p, &version, 4);
    p[4] = 1;
    memcpy(p + 6, &default_text, 4);
    int16_t default_button = 1;
    memcpy(p + 18, &default_button, 2);
    R32(c, noErr);
}

BRIDGE(b_CFUserNotificationDisplayAlert)
{
    struct alert a = {cf_text(A(c, 6)), cf_text(A(c, 7)), {cf_text(A(c, 8)), cf_text(A(c, 9)), cf_text(A(c, 10))}};
    if (!a.buttons[0]) a.buttons[0] = @"OK";
    int item = run_alert(&a);
    if (A(c, 11)) gw32(A(c, 11), (uint32_t)(item - 1));
    R32(c, 0);
}

struct notice {
    struct notice *next;
    uint32_t rec;
    NSInteger attention;
};
static struct notice *notices;
static pthread_mutex_t notice_lock = PTHREAD_MUTEX_INITIALIZER;

static struct notice *notice_take(uint32_t rec)
{
    pthread_mutex_lock(&notice_lock);
    struct notice **at = &notices;
    while (*at && (*at)->rec != rec) at = &(*at)->next;
    struct notice *n = *at;
    if (n) *at = n->next;
    pthread_mutex_unlock(&notice_lock);
    return n;
}

static void notice_end(struct notice *n)
{
    NSInteger attention = n->attention;
    free(n);
    if (attention) s32_main_turn(^{ [NSApp cancelUserAttentionRequest:attention]; });
}

static void notice_show(uint32_t rec)
{
    pthread_mutex_lock(&notice_lock);
    struct notice *n = notices;
    while (n && n->rec != rec) n = n->next;
    pthread_mutex_unlock(&notice_lock);
    if (!n) return;
    uint32_t sound = gr32(rec + 20), text = gr32(rec + 24), response = gr32(rec + 28);
    if (gr16(rec + 14) && !s32_headless()) {
        carbon_ui_ensure_app();
        n->attention = [NSApp requestUserAttention:NSCriticalRequest];
    }
    int ok = 0;
    if (sound == 0xffffffffu) ctl_guest_call("_SysBeep", (uint32_t[]){30}, 1, &ok);
    else if (sound) ctl_guest_call("_SndPlay", (uint32_t[]){0, sound, 0}, 3, &ok);
    if (text && gr8(text) && !s32_headless()) {
        CFStringRef message = CFStringCreateWithPascalString(NULL, g2h(text), kCFStringEncodingMacRoman);
        if (message) {
            NSString *name = [[NSProcessInfo processInfo] processName];
            CFUserNotificationDisplayNotice(0, kCFUserNotificationNoteAlertLevel, NULL, NULL, NULL, (CFStringRef)name, message, NULL);
            CFRelease(message);
        }
    }
    if (response == 0xffffffffu) {
        struct notice *done = notice_take(rec);
        if (done) free(done);
    } else if (response) {
        cpu_call(response, &rec, 1);
    }
}

BRIDGE(b_NMInstall)
{
    uint32_t rec = A(c, 0);
    if (!rec || gr16(rec + 4) != 8) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    struct notice *n = calloc(1, sizeof(*n));
    n->rec = rec;
    pthread_mutex_lock(&notice_lock);
    n->next = notices;
    notices = n;
    pthread_mutex_unlock(&notice_lock);
    CFRunLoopPerformBlock(CFRunLoopGetMain(), kCFRunLoopCommonModes, ^{ notice_show(rec); });
    CFRunLoopWakeUp(CFRunLoopGetMain());
    R32(c, noErr);
}

BRIDGE(b_NMRemove)
{
    uint32_t rec = A(c, 0);
    if (!rec || gr16(rec + 4) != 8) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    struct notice *n = notice_take(rec);
    if (n) notice_end(n);
    R32(c, n ? noErr : (uint32_t)qErr);
}

@implementation S32CarbonView
- (BOOL)isFlipped { return YES; }
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent *)event { (void)event; return YES; }
- (void)keyDown:(NSEvent *)event { (void)event; }
- (void)keyUp:(NSEvent *)event { (void)event; }
- (void)flagsChanged:(NSEvent *)event { (void)event; }
/* The pixels go to the layer as they are. Through drawRect: macOS would draw them once more, and the program would wait for it.
   With two pixels per point that drawing gives a sharper picture, so there they only do while the window changes its size. */
- (BOOL)wantsUpdateLayer
{
    static int mode = -1;
    if (mode < 0) mode = getenv("S32_WINDOW_SURFACE") ? atoi(getenv("S32_WINDOW_SURFACE")) : 1;
    struct cwindow *w = carbon_window(self.windowRef);
    struct cport *port = w && !w->dialog && mode ? port_for(w->port) : NULL;
    if (!port || !port->context) return NO;
    return (mode == 1 && [[self window] backingScaleFactor] <= 1) || CACurrentMediaTime() - port->resized_at < RESIZE_REST;
}
- (void)drawSharp { [self setNeedsDisplay:YES]; }
- (void)updateLayer
{
    struct cwindow *w = carbon_window(self.windowRef);
    struct cport *port = w ? port_for(w->port) : NULL;
    if (!port || !port->context) return;
    size_t width = CGBitmapContextGetWidth(port->context), height = CGBitmapContextGetHeight(port->context);
    IOSurfaceRef *slot = NULL;
    for (int k = 0; k < 3; ++k)
        if (!surfaces[k] || !IOSurfaceIsInUse(surfaces[k])) slot = &surfaces[k];
    if (!slot) slot = &surfaces[0];
    IOSurfaceRef surface = *slot;
    size_t sw = surface ? IOSurfaceGetWidth(surface) : 0, sh = surface ? IOSurfaceGetHeight(surface) : 0;
    if (!surface || IOSurfaceIsInUse(surface) || sw < width || sh < height || sw * sh > 2 * width * height + (1 << 18)) {
        size_t spare = surface ? 256 : 0;
        sw = width + spare;
        sh = height + spare;
        NSDictionary *about = @{(id)kIOSurfaceWidth: @(sw), (id)kIOSurfaceHeight: @(sh), (id)kIOSurfaceBytesPerElement: @4,
                                (id)kIOSurfacePixelFormat: @((uint32_t)'BGRA')};
        if (surface) CFRelease(surface);
        surface = *slot = IOSurfaceCreate((CFDictionaryRef)about);
        if (!surface) {
            [[self layer] setContentsRect:CGRectMake(0, 0, 1, 1)];
            [[self layer] setContents:(id)port_image(port)];
            return;
        }
        CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        CFPropertyListRef space = CGColorSpaceCopyPropertyList(srgb);
        IOSurfaceSetValue(surface, kIOSurfaceColorSpace, space);
        CFRelease(space);
        CGColorSpaceRelease(srgb);
    }
    const uint8_t *from = CGBitmapContextGetData(port->context);
    size_t from_row = CGBitmapContextGetBytesPerRow(port->context), row = IOSurfaceGetBytesPerRow(surface);
    IOSurfaceLock(surface, 0, NULL);
    uint8_t *to = IOSurfaceGetBaseAddress(surface);
    for (size_t y = 0; y < height; ++y) {
        memcpy(to + y * row, from + y * from_row, width * 4);
        /* the edge once more: a display with two pixels per point mixes neighbours */
        if (sw > width) memcpy(to + y * row + width * 4, from + y * from_row + width * 4 - 4, 4);
    }
    if (sh > height) memcpy(to + height * row, to + (height - 1) * row, (sw > width ? width + 1 : width) * 4);
    IOSurfaceUnlock(surface, 0, NULL);
    CALayer *layer = [self layer];
    [layer setContentsRect:CGRectMake(0, 0, (double)width / sw, (double)height / sh)];
    [layer setMagnificationFilter:s32_display_sharp() ? kCAFilterNearest : kCAFilterLinear];
    [layer setContents:(id)surface];
    if (CACurrentMediaTime() - port->resized_at >= RESIZE_REST) return;
    [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(drawSharp) object:nil];
    [self performSelector:@selector(drawSharp) withObject:nil afterDelay:RESIZE_REST inModes:@[NSRunLoopCommonModes]];
}
- (void)viewWillMoveToWindow:(NSWindow *)window
{
    if (!window) [NSObject cancelPreviousPerformRequestsWithTarget:self];
    [super viewWillMoveToWindow:window];
}
- (void)dealloc
{
    for (int k = 0; k < 3; ++k)
        if (surfaces[k]) CFRelease(surfaces[k]);
    [super dealloc];
}
- (void)drawRect:(NSRect)dirty
{
    struct cwindow *w = carbon_window(self.windowRef);
    if (!w) return;
    [[self layer] setContentsRect:CGRectMake(0, 0, 1, 1)];
    if (w->dialog) {
        [[NSColor windowBackgroundColor] setFill];
        NSRectFill(dirty);
    }
    CGContextRef cg = [[NSGraphicsContext currentContext] CGContext];
    struct cport *port = port_for(w->port);
    CGImageRef image = port ? port_image(port) : NULL;
    if (image) {
        CGContextSaveGState(cg);
        CGContextTranslateCTM(cg, 0, self.bounds.size.height);
        CGContextScaleCTM(cg, 1, -1);
        if (s32_display_sharp()) CGContextSetInterpolationQuality(cg, kCGInterpolationNone);
        CGContextDrawImage(cg, self.bounds, image);
        CGContextRestoreGState(cg);
    }
}
@end

@implementation S32CarbonContainer
- (BOOL)isOpaque
{
    struct cwindow *w = carbon_window(self.windowRef);
    return !w || !see_through(w);
}
- (void)drawRect:(NSRect)dirty
{
    if (![self isOpaque]) return;
    [[NSColor blackColor] setFill];
    NSRectFill(dirty);
}
- (void)resizeSubviewsWithOldSize:(NSSize)old
{
    (void)old;
    layout_content(carbon_window(self.windowRef));
}
@end

/* The delegate a program gives the Cocoa window of its Carbon window, beside ours, which keeps the Carbon side working. */
@interface S32DelegatePair : NSObject {
@public
    id theirs;
}
@end

@implementation S32DelegatePair
- (void)dealloc
{
    objc_storeWeak(&theirs, nil);
    [super dealloc];
}
- (BOOL)respondsToSelector:(SEL)sel
{
    return [super respondsToSelector:sel] || [delegate respondsToSelector:sel] || [objc_loadWeak(&theirs) respondsToSelector:sel];
}
- (NSMethodSignature *)methodSignatureForSelector:(SEL)sel
{
    id second = objc_loadWeak(&theirs);
    return [second respondsToSelector:sel] ? [second methodSignatureForSelector:sel] : [delegate methodSignatureForSelector:sel];
}
- (void)forwardInvocation:(NSInvocation *)call
{
    id second = objc_loadWeak(&theirs);
    if ([delegate respondsToSelector:[call selector]]) [call invokeWithTarget:delegate];
    if ([second respondsToSelector:[call selector]]) [call invokeWithTarget:second];
}
- (BOOL)windowShouldClose:(NSWindow *)window
{
    id second = objc_loadWeak(&theirs);
    if ([second respondsToSelector:_cmd] && ![second windowShouldClose:window]) return NO;
    return [delegate windowShouldClose:window];
}
@end

static char delegate_pair_key;

static NSWindow *clicked_window;

@implementation S32CarbonWindow
- (void)setDelegate:(id<NSWindowDelegate>)given
{
    S32DelegatePair *pair = nil;
    if (given && given != delegate) {
        pair = [[[S32DelegatePair alloc] init] autorelease];
        objc_storeWeak(&pair->theirs, given);
    }
    [super setDelegate:pair ? (id<NSWindowDelegate>)pair : self.windowRef ? delegate : given];
    objc_setAssociatedObject(self, &delegate_pair_key, pair, OBJC_ASSOCIATION_RETAIN);
}
- (id)s32_guestDelegate
{
    S32DelegatePair *pair = objc_getAssociatedObject(self, &delegate_pair_key);
    return pair ? objc_loadWeak(&pair->theirs) : nil;
}
/* "Never full screen" came after these programs: one that adds "full screen" to the window's behaviour means it. */
- (void)setCollectionBehavior:(NSWindowCollectionBehavior)behaviour
{
    if (behaviour & (NSWindowCollectionBehaviorFullScreenPrimary | NSWindowCollectionBehaviorFullScreenAuxiliary))
        behaviour &= ~NSWindowCollectionBehaviorFullScreenNone;
    else behaviour |= NSWindowCollectionBehaviorFullScreenNone;
    [super setCollectionBehavior:behaviour];
}
- (NSWindowCollectionBehavior)s32_guestCollectionBehavior
{
    return [self collectionBehavior] & ~NSWindowCollectionBehaviorFullScreenNone;
}
/* Current AppKit makes the window itself the first responder when its frame view changes, as in full screen. Keys that arrive there
   beep, and Esc ends full screen. Carbon windows did neither: the program has had its Carbon event by then. */
- (void)takeKeysBack
{
    struct cwindow *w = carbon_window_for_ns(self);
    if (w && w->content && [self firstResponder] == self) [self makeFirstResponder:w->content];
}
- (void)setStyleMask:(NSWindowStyleMask)mask
{
    [super setStyleMask:mask];
    [self takeKeysBack];
}
- (void)keyDown:(NSEvent *)event { (void)event; }
- (void)cancelOperation:(id)sender { (void)sender; }
/* A click alone does not activate a Carbon window: the program or the standard handler chooses it, once they have the event. */
- (void)sendEvent:(NSEvent *)event
{
    struct cwindow *w = [event type] == NSEventTypeLeftMouseDown ? carbon_window_for_ns(self) : NULL;
    NSWindow *key = w && [NSApp isActive] ? [NSApp keyWindow] : nil, *before = clicked_window;
    if (key && key != self && carbon_window_for_ns(key)) clicked_window = self;
    [super sendEvent:event];
    clicked_window = before;
    w = w ? carbon_window_for_ns(self) : NULL;
    if (!w || !w->visible || !layer_of(w)) return;
    host_syncing = 1; /* AppKit has raised it alone */
    host_order_layer(w, nil, 0);
    host_ordered();
}
- (BOOL)canBecomeKeyWindow
{
    struct cwindow *w = carbon_window_for_ns(self);
    return !w || (takes_activation(w) && clicked_window != self);
}
- (NSRect)constrainFrameRect:(NSRect)frame toScreen:(NSScreen *)screen
{
    struct cwindow *w = carbon_window(self.windowRef);
    if (w && (w->applying || (w->attributes & kWindowNoConstrainAttribute) || s32_display_mode_switched() || !menu_bar_visible())) return frame;
    return [super constrainFrameRect:frame toScreen:screen];
}
@end

/* macOS can push a window with a title bar down below the menu bar or the camera, also one that fills the program's display mode. */
static int put_back(struct cwindow *w)
{
    static int times;
    uint32_t width, height;
    s32_display_mode(&width, &height, NULL);
    if (!s32_display_mode_switched() || host_fullscreen(w) || [NSEvent pressedMouseButtons] || w->guest[0] > 0 || w->guest[1] > 0 ||
        w->guest[2] < (int)height || w->guest[3] < (int)width || times >= 50) return 0;
    ++times;
    s32_debug("carbon: window %08x fills the display and is put back", w->ref);
    apply_geometry(w);
    return 1;
}

static void host_bounds_changed(struct cwindow *w, uint32_t user)
{
    if (put_back(w)) return;
    int16_t old[4];
    memcpy(old, w->guest, 8);
    sync_from_host(w);
    if (!memcmp(old, w->guest, 8)) return;
    resize_port(w);
    move_others(w, old, followers_of(w));
    if (w->guest[2] - w->guest[0] > old[2] - old[0] || w->guest[3] - w->guest[1] > old[3] - old[1])
        carbon_invalidate_window(w);
    uint32_t attrs = bounds_attributes(old, w->guest, user);
    uint32_t ref = w->ref;
    tell_bounds_changed(w, old, old, w->guest, attrs);
    if (carbon_window(ref)) carbon_window_notify(w);
}

static void full_screen_step(NSWindow *window, uint32_t kind)
{
    struct cwindow *w = carbon_window_for_ns(window);
    if (w) carbon_send_window_event(w->ref, kind);
}

@implementation S32CarbonDelegate
- (NSMenu *)applicationDockMenu:(NSApplication *)sender
{
    return carbon_menu_dock_menu();
}
- (BOOL)windowShouldClose:(NSWindow *)sender
{
    struct cwindow *w = carbon_window_for_ns(sender);
    if (w) carbon_post_window_event(w->ref, kEventWindowClose);
    return NO;
}
- (NSSize)window:(NSWindow *)window willUseFullScreenContentSize:(NSSize)proposed
{
    struct cwindow *w = carbon_window_for_ns(window);
    if (!w) return proposed;
    float size[2] = {(float)proposed.width, (float)proposed.height};
    uint32_t event = carbon_event_create(kEventClassWindow, kEventWindowGetFullScreenContentSize, nil), ref = w->ref;
    carbon_event_set_param(event, kEventParamDirectObject, typeWindowRef, 4, &ref);
    carbon_event_set_param(event, kEventParamDimensions, typeHISize, 8, size);
    if (carbon_send(event, w->target, 0) == noErr) carbon_event_get_param(event, kEventParamDimensions, typeHISize, 8, size);
    carbon_event_release(event);
    return size[0] >= 1 && size[1] >= 1 ? NSMakeSize(size[0], size[1]) : proposed;
}
- (void)windowWillEnterFullScreen:(NSNotification *)note { full_screen_step([note object], kEventWindowFullScreenEnterStarted); }
- (void)windowWillExitFullScreen:(NSNotification *)note { full_screen_step([note object], kEventWindowFullScreenExitStarted); }
- (void)windowDidFailToEnterFullScreen:(NSWindow *)window { full_screen_step(window, kEventWindowFullScreenExitCompleted); }
- (void)windowDidEnterFullScreen:(NSNotification *)note
{
    if (!carbon_window_for_ns([note object])) return;
    [(S32CarbonWindow *)[note object] takeKeysBack];
    full_screen_step([note object], kEventWindowFullScreenEnterCompleted);
}
- (void)windowDidExitFullScreen:(NSNotification *)note
{
    if (!carbon_window_for_ns([note object])) return;
    [(S32CarbonWindow *)[note object] takeKeysBack];
    full_screen_step([note object], kEventWindowFullScreenExitCompleted);
}
- (void)windowDidBecomeKey:(NSNotification *)note
{
    struct cwindow *w = carbon_window_for_ns([note object]);
    if (!w || host_syncing) return;
    if (w->ref == carbon_active_window()) {
        suspend_active(0);
        return;
    }
    move_to_front(w);
    if (layer_of(w)) {
        host_syncing = 1;
        host_order_layer(w, nil, 0);
        host_ordered();
    }
    if (w->activation_scope == SCOPE_ALL) set_active(w);
}
- (void)windowDidResignKey:(NSNotification *)note
{
    struct cwindow *w = carbon_window_for_ns([note object]);
    if (!w || host_syncing || w->ref != carbon_active_window() || app_suspended) return;
    NSWindow *key = [NSApp keyWindow];
    if (key && (carbon_window_for_ns(key) || s32_cgl_is_fullscreen_window(key))) return;
    suspend_active(1);
}
- (void)windowDidResize:(NSNotification *)note
{
    struct cwindow *w = carbon_window_for_ns([note object]);
    if (!w || w->applying) return;
    if (w->scalable && !presented_natural(w)) {
        layout_content(w);
        carbon_window_notify(w);
        return;
    }
    host_bounds_changed(w, kWindowBoundsChangeUserResize);
}
- (void)windowDidMove:(NSNotification *)note
{
    struct cwindow *w = carbon_window_for_ns([note object]);
    if (!w || w->applying) return;
    if (w->scalable && !presented_natural(w)) return;
    host_bounds_changed(w, kWindowBoundsChangeUserDrag);
}
- (void)windowDidMiniaturize:(NSNotification *)note
{
    struct cwindow *w = carbon_window_for_ns([note object]);
    if (!w || host_syncing || w->collapsed) return;
    w->collapsed = 1;
    carbon_send_window_event(w->ref, kEventWindowCollapsed);
}
- (void)windowDidDeminiaturize:(NSNotification *)note
{
    struct cwindow *w = carbon_window_for_ns([note object]);
    if (!w || host_syncing || !w->collapsed) return;
    w->collapsed = 0;
    carbon_send_window_event(w->ref, kEventWindowExpanded);
}
- (void)windowDidChangeBackingProperties:(NSNotification *)note
{
    struct cwindow *w = carbon_window_for_ns([note object]);
    if (w) carbon_window_notify(w);
}
- (void)windowDidChangeScreen:(NSNotification *)note
{
    struct cwindow *w = carbon_window_for_ns([note object]);
    if (w) carbon_window_notify(w);
}
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)sender
{
    (void)sender;
    if (carbon_cocoa_waits()) return NSTerminateNow;
    carbon_post_application_event(kEventAppQuit);
    return NSTerminateCancel;
}
- (void)applicationDidBecomeActive:(NSNotification *)note
{
    (void)note;
    host_inactive = 0;
    suspend_floaters(0);
    host_raise_dialogs();
    post_front_switched(1);
    carbon_app_activated();
    if (!s32_headless()) expand_kept_windows();
}
- (void)applicationDidResignActive:(NSNotification *)note
{
    (void)note;
    host_inactive = 1;
    host_raise_dialogs();
    suspend_floaters(1);
    carbon_post_application_event(kEventAppDeactivated);
    post_front_switched(0);
}
- (void)applicationDidHide:(NSNotification *)note
{
    (void)note;
    carbon_post_application_event(kEventAppHidden);
}
- (void)applicationDidUnhide:(NSNotification *)note
{
    (void)note;
    carbon_post_application_event(kEventAppShown);
}
@end

@implementation S32CommandTarget
- (void)fire:(id)sender
{
    uint32_t command = (uint32_t)[sender tag];
    if ([sender isKindOfClass:[NSMenuItem class]]) {
        NSMenuItem *item = sender;
        carbon_post_command(command, 0, (uint16_t)([[item menu] indexOfItem:item] + 1));
    } else {
        uint32_t control = control_for_ns(sender);
        uint32_t window = control ? carbon_control_window(control) : 0;
        if (window) ctl_nib_appkit_click(control, command, window);
        else carbon_post_command(command, 0, 0);
    }
}
- (BOOL)validateMenuItem:(NSMenuItem *)item
{
    (void)item;
    return YES;
}
@end

static int valid_class(uint32_t window_class)
{
    switch (window_class) {
    case kAlertWindowClass:
    case kMovableAlertWindowClass:
    case kModalWindowClass:
    case kMovableModalWindowClass:
    case kFloatingWindowClass:
    case kDocumentWindowClass:
    case kUtilityWindowClass:
    case kHelpWindowClass:
    case kSheetWindowClass:
    case kToolbarWindowClass:
    case kPlainWindowClass:
    case kOverlayWindowClass:
    case kSheetAlertWindowClass:
    case kAltPlainWindowClass:
    case kSimpleWindowClass:
    case kDrawerWindowClass:
        return 1;
    default:
        return 0;
    }
}

enum { BIT_FULL_SCREEN_PRIMARY = 45, BIT_FULL_SCREEN_AUXILIARY = 46 }; /* Mac OS X 10.7 */

static const int general_bits[] = {13, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 29, 30, 32, 33, 34, 36};
static const int defined_bits[] = {1, 2, 4, 5, 6, 7, 8, 9, 10, 11, 12, 28};

static uint64_t available_attributes(uint32_t window_class)
{
    uint64_t a = 0;
    for (size_t k = 0; k < sizeof(general_bits) / sizeof(general_bits[0]); ++k) a |= ATTR(general_bits[k]);
    int doc = window_class == kDocumentWindowClass, floating = window_class == kFloatingWindowClass,
        utility = window_class == kUtilityWindowClass, movable_modal = window_class == kMovableModalWindowClass;
    if (doc || floating || utility || movable_modal) a |= ATTR(kHIWindowBitCloseBox) | kWindowFullZoomAttribute;
    if (doc) a |= ATTR(kHIWindowBitCollapseBox);
    if (doc || movable_modal || floating || utility || window_class == kSheetWindowClass || window_class == kDrawerWindowClass)
        a |= ATTR(kHIWindowBitResizable);
    if (floating || utility) a |= ATTR(kHIWindowBitSideTitlebar);
    if (doc) a |= ATTR(kHIWindowBitUnifiedTitleAndToolbar) | ATTR(kHIWindowBitInWindowMenu) | ATTR(BIT_FULL_SCREEN_PRIMARY);
    if (floating || utility) a |= ATTR(BIT_FULL_SCREEN_AUXILIARY);
    if (doc || floating || utility) a |= ATTR(kHIWindowBitToolbarButton);
    if (doc || floating || utility || movable_modal)
        a |= ATTR(kHIWindowBitTextured) | ATTR(kHIWindowBitTexturedSquareCorners) | ATTR(kHIWindowBitNoTexturedContentSeparator);
    if (doc || floating || utility) a |= ATTR(kHIWindowBitNoTitleBar);
    return a;
}

static uint64_t defined_attributes(void)
{
    uint64_t a = 0;
    for (size_t k = 0; k < sizeof(general_bits) / sizeof(general_bits[0]); ++k) a |= ATTR(general_bits[k]);
    for (size_t k = 0; k < sizeof(defined_bits) / sizeof(defined_bits[0]); ++k) a |= ATTR(defined_bits[k]);
    return a | ATTR(3);
}

int32_t carbon_check_window_class(uint32_t window_class, uint64_t attributes)
{
    if (!valid_class(window_class)) return errUnrecognizedWindowClass;
    uint64_t unavailable = attributes & defined_attributes() & ~available_attributes(window_class);
    if (window_class == kFloatingWindowClass || window_class == kUtilityWindowClass)
        unavailable &= ~(uint64_t)kWindowCollapseBoxAttribute;
    if (unavailable) return errUnsupportedWindowAttributesForClass;
    if ((attributes & kWindowMetalAttribute) && (attributes & kWindowUnifiedTitleAndToolbarAttribute))
        return windowAttributesConflictErr;
    return noErr;
}

static uint32_t features_for(struct cwindow *w)
{
    uint32_t f = kWindowDefSupportsColorGrafPort | kWindowCanGetWindowRegion;
    switch (w->window_class) {
    case kDocumentWindowClass:
        f |= kWindowHasTitleBar | 0x20000;
        break;
    case kMovableAlertWindowClass:
    case kMovableModalWindowClass:
        f |= kWindowHasTitleBar | kWindowIsModal | 0x20000;
        break;
    case kFloatingWindowClass:
    case kUtilityWindowClass:
        f |= kWindowHasTitleBar | kWindowIsOpaque | 0x20000;
        break;
    case kAlertWindowClass:
        f |= kWindowIsAlert;
    case kModalWindowClass:
        f |= kWindowIsModal | kWindowIsOpaque | kWindowSupportsGetGrowImageRegion | kWindowCanMeasureTitle |
             kWindowCanDrawInCurrentPort | 0x8000;
        break;
    case kSheetWindowClass:
    case kSheetAlertWindowClass:
    case kOverlayWindowClass:
    case kDrawerWindowClass:
        break;
    default:
        f |= kWindowIsOpaque;
        break;
    }
    return f;
}

static void restyle(struct cwindow *w)
{
    if (!w->ns || w->custom_def || w->framed) return;
    NSWindowStyleMask style = style_for(w->frame_class, w->attributes);
    int frameless = style == NSWindowStyleMaskBorderless;
    int16_t widths[4];
    memcpy(widths, w->frame_widths, sizeof(widths));
    if (frameless) frameless_widths(w);
    else memset(w->frame_widths, 0, sizeof(w->frame_widths));
    int same_widths = !memcmp(widths, w->frame_widths, sizeof(widths));
    NSWindowStyleMask full = [w->ns styleMask] & NSWindowStyleMaskFullScreen;
    int same_style = (style | full) == [w->ns styleMask];
    if (frameless == w->frameless && same_widths && same_style) return;
    w->frameless = frameless;
    if (!same_style) {
        w->applying = 1;
        [w->ns setStyleMask:style | full];
        w->applying = 0;
    }
    apply_geometry(w);
}

int32_t carbon_change_attributes(struct cwindow *w, uint64_t set, uint64_t clear)
{
    uint64_t immutable = kWindowCompositingAttribute | kWindowFrameworkScaledAttribute;
    if (((set & ~w->attributes) | (clear & w->attributes)) & immutable) return windowAttributeImmutableErr;
    uint64_t before = w->attributes;
    w->attributes = (w->attributes | set) & ~clear;
    if (w->attributes == before) return noErr;
    if ((set & kWindowStandardHandlerAttribute) && !(before & kWindowStandardHandlerAttribute)) w->standard = 1;
    if ((clear & kWindowStandardHandlerAttribute) && (before & kWindowStandardHandlerAttribute)) w->standard = 0;
    restyle(w);
    if ((w->attributes ^ before) & (ATTR(BIT_FULL_SCREEN_PRIMARY) | ATTR(BIT_FULL_SCREEN_AUXILIARY))) allow_full_screen(w);
    if (!s32_headless()) [w->ns setIgnoresMouseEvents:(w->attributes & kWindowIgnoreClicksAttribute) != 0];
    w->features = features_for(w) | (w->features & ~features_for(w));
    carbon_send_window_event(w->ref, kEventWindowAttributesChanged);
    return noErr;
}

static uint64_t bits_to_attributes(uint32_t list)
{
    uint64_t a = 0;
    for (uint32_t at = list; at; at += 4) {
        int32_t bit = (int32_t)gr32(at);
        if (!bit) break;
        if (bit > 0 && bit <= 64) a |= ATTR(bit);
    }
    return a;
}

BRIDGE(b_IsValidWindowClass) { R32(c, valid_class(A(c, 0))); }

BRIDGE(b_GetAvailableWindowAttributes) { R32(c, valid_class(A(c, 0)) ? (uint32_t)available_attributes(A(c, 0)) : 0); }

BRIDGE(b_HIWindowIsAttributeAvailable)
{
    int32_t bit = (int32_t)A(c, 1);
    R32(c, valid_class(A(c, 0)) && bit > 0 && bit <= 64 && (available_attributes(A(c, 0)) & ATTR(bit)) != 0);
}

BRIDGE(b_HIWindowChangeAttributes)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    R32(c, (uint32_t)carbon_change_attributes(w, bits_to_attributes(A(c, 1)), bits_to_attributes(A(c, 2))));
}

BRIDGE(b_HIWindowTestAttribute)
{
    struct cwindow *w = carbon_window(A(c, 0));
    int32_t bit = (int32_t)A(c, 1);
    R32(c, w && bit > 0 && bit <= 64 && (w->attributes & ATTR(bit)) != 0);
}

BRIDGE(b_HIWindowToggleFullScreen)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w || !w->ns) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    if (!host_fullscreen(w) && !(w->attributes & ATTR(BIT_FULL_SCREEN_PRIMARY))) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    [w->ns toggleFullScreen:nil];
    R32(c, noErr);
}

BRIDGE(b_HIWindowIsFullScreen)
{
    struct cwindow *w = carbon_window(A(c, 0));
    R32(c, w && w->ns && host_fullscreen(w));
}

BRIDGE(b_GetWindowFeatures)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (A(c, 1)) gw32(A(c, 1), w ? w->features : 0);
    R32(c, w ? noErr : (uint32_t)errInvalidWindowRef);
}

BRIDGE(b_HIWindowChangeFeatures)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    uint64_t set = (uint64_t)A(c, 1) | (uint64_t)A(c, 2) << 32, clear = (uint64_t)A(c, 3) | (uint64_t)A(c, 4) << 32;
    w->features = (uint32_t)((w->features | set) & ~clear);
    int clears = (clear & kWindowIsOpaque) != 0;
    if (w->ns && compositing(w) && clears != w->see_through && ((set | clear) & kWindowIsOpaque)) {
        w->see_through = clears;
        [w->ns setOpaque:!clears];
        [w->ns setBackgroundColor:clears ? [NSColor clearColor] : [NSColor windowBackgroundColor]];
        if (ctl_canvas(w)) mark_view_all(ctl_canvas(w));
    }
    R32(c, noErr);
}

BRIDGE(b_RetainWindow)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (w) hiobject_retain(w->obj);
    R32(c, w ? noErr : (uint32_t)errInvalidWindowRef);
}

BRIDGE(b_ReleaseWindow)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (w) hiobject_release(w->obj);
    R32(c, w ? noErr : (uint32_t)errInvalidWindowRef);
}

BRIDGE(b_CloneWindow)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (w) hiobject_retain(w->obj);
    R32(c, w ? noErr : (uint32_t)errInvalidWindowRef);
}

BRIDGE(b_GetWindowRetainCount)
{
    struct cwindow *w = carbon_window(A(c, 0));
    R32(c, w ? (uint32_t)hiobject_retain_count(w->obj) : 0);
}

BRIDGE(b_GetWindowOwnerCount)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (A(c, 1)) gw32(A(c, 1), w ? (uint32_t)hiobject_retain_count(w->obj) : 0);
    R32(c, w ? noErr : (uint32_t)errInvalidWindowRef);
}

BRIDGE(b_GetWindowKind)
{
    struct cwindow *w = carbon_window(A(c, 0));
    R32(c, w ? (uint32_t)(int32_t)w->kind : 0);
}

BRIDGE(b_SetWindowKind)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (w) w->kind = (int16_t)A(c, 1);
}

static int16_t theme_proc_for(uint32_t window_class)
{
    switch (window_class) {
    case kAlertWindowClass: return kWindowAlertProc;
    case kMovableAlertWindowClass: return kWindowMovableAlertProc;
    case kModalWindowClass: return kWindowModalDialogProc;
    case kMovableModalWindowClass: return kWindowMovableModalDialogProc;
    case kFloatingWindowClass: return kWindowFloatProc;
    case kUtilityWindowClass: return kWindowFloatProc;
    case kHelpWindowClass: return 0;
    case kSheetWindowClass: return kWindowSheetProc;
    case kToolbarWindowClass: return 0;
    case kPlainWindowClass: return kWindowPlainDialogProc;
    case kOverlayWindowClass: return kWindowOverlayProc;
    case kSheetAlertWindowClass: return kWindowSheetAlertProc;
    case kAltPlainWindowClass: return kWindowShadowDialogProc;
    case kSimpleWindowClass: return kWindowSimpleProc;
    case kDrawerWindowClass: return 0;
    default: return kWindowDocumentProc;
    }
}

static int theme_variant(struct cwindow *w)
{
    uint64_t a = w->attributes;
    int grow = (a & kWindowResizableAttribute) != 0, across = (a & kWindowHorizontalZoomAttribute) != 0,
        down = (a & kWindowVerticalZoomAttribute) != 0;
    switch (w->window_class) {
    case kDocumentWindowClass: return grow + 2 * down + 4 * across;
    case kFloatingWindowClass:
    case kUtilityWindowClass: return 1 + 2 * grow + 4 * down + 8 * across;
    case kMovableModalWindowClass: return grow ? 6 : 3;
    default: return theme_proc_for(w->window_class) & 15;
    }
}

BRIDGE(b_GetWVariant)
{
    struct cwindow *w = carbon_window(A(c, 0));
    R32(c, (uint32_t)(!w || w->def_proc ? 0 : theme_variant(w)));
}

BRIDGE(b_HIWindowGetScaleMode)
{
    if (A(c, 1)) gw32(A(c, 1), kHIWindowScaleModeUnscaled);
    if (A(c, 2)) {
        float one = 1;
        memcpy(AP(c, 2), &one, 4);
    }
    R32(c, carbon_window(A(c, 0)) ? noErr : (uint32_t)errInvalidWindowRef);
}

static int grow_box_transparent_default(struct cwindow *w)
{
    return (w->attributes & kWindowMetalAttribute) && !(w->attributes & kWindowTexturedSquareCornersAttribute);
}

BRIDGE(b_HIGrowBoxViewIsTransparent)
{
    struct cwindow *w = carbon_window(view_window(A(c, 0)));
    R32(c, w ? (uint32_t)(w->grow_box_state ? w->grow_box_state == 1 : grow_box_transparent_default(w)) : 0);
}

BRIDGE(b_HIGrowBoxViewSetTransparent)
{
    struct cwindow *w = carbon_window(view_window(A(c, 0)));
    if (w) w->grow_box_state = (uint8_t)A(c, 1) ? 1 : 2;
    R32(c, w ? noErr : (uint32_t)paramErr);
}

static struct cwindow *window_at_index(struct cwindow **order, int n, struct cwindow *w, int offset)
{
    for (int k = 0; k < n; ++k) {
        if (order[k] == w) return k + offset >= 0 && k + offset < n ? order[k + offset] : NULL;
    }
    return NULL;
}

BRIDGE(b_GetWindowList)
{
    struct cwindow **order;
    int n = window_order(&order);
    R32(c, n ? order[0]->ref : 0);
    free(order);
}

BRIDGE(b_GetNextWindow)
{
    struct cwindow **order;
    int n = window_order(&order);
    struct cwindow *next = window_at_index(order, n, carbon_window(A(c, 0)), 1);
    R32(c, next ? next->ref : 0);
    free(order);
}

BRIDGE(b_GetPreviousWindow)
{
    struct cwindow **order;
    int n = window_order(&order);
    struct cwindow *prev = window_at_index(order, n, carbon_window(A(c, 0)), -1);
    R32(c, prev ? prev->ref : 0);
    free(order);
}

static uint32_t next_of_class(struct cwindow *after, uint32_t window_class, int visible)
{
    struct cwindow **order;
    int n = window_order(&order);
    int start = 0;
    if (after) {
        start = n;
        for (int k = 0; k < n; ++k) {
            if (order[k] == after) start = k + 1;
        }
    }
    uint32_t found = 0;
    for (int k = start; k < n && !found; ++k) {
        struct cwindow *w = order[k];
        if ((window_class == kAllWindowClasses || w->window_class == window_class) && (!visible || w->visible)) found = w->ref;
    }
    free(order);
    return found;
}

BRIDGE(b_GetFrontWindowOfClass) { R32(c, next_of_class(NULL, A(c, 0), (uint8_t)A(c, 1))); }

BRIDGE(b_GetNextWindowOfClass)
{
    struct cwindow *w = carbon_window(A(c, 0));
    R32(c, w ? next_of_class(w, A(c, 1), (uint8_t)A(c, 2)) : 0);
}

static uint32_t hit_from(struct cwindow *start, uint32_t window_class, double h, double v, int *part)
{
    struct cwindow **order;
    int n = window_order(&order);
    int begin = 0;
    if (start) {
        begin = n;
        for (int k = 0; k < n; ++k) {
            if (order[k] == start) begin = k;
        }
    }
    uint32_t found = 0;
    *part = inDesk;
    for (int k = begin; k < n && !found; ++k) {
        struct cwindow *w = order[k];
        if (!w->visible || (w->attributes & kWindowIgnoreClicksAttribute)) continue;
        if (window_class != kAllWindowClasses && w->window_class != window_class) continue;
        int p = carbon_window_part(w, h, v);
        if (p != inDesk) {
            found = w->ref;
            *part = p;
        }
    }
    free(order);
    return found;
}

BRIDGE(b_FindWindowOfClass)
{
    int16_t v = (int16_t)gr16(A(c, 0)), h = (int16_t)gr16(A(c, 0) + 2);
    int part = inDesk;
    uint32_t found = hit_from(NULL, A(c, 1), h, v, &part);
    if (A(c, 2)) gw32(A(c, 2), found);
    if (A(c, 3)) gw16(A(c, 3), (uint16_t)(found ? part : inDesk));
    R32(c, found ? noErr : (uint32_t)errWindowNotFound);
}

BRIDGE(b_HIWindowFindAtLocation)
{
    float p[2];
    memcpy(p, AP(c, 0), 8);
    uint32_t start = A(c, 2);
    int part = inDesk;
    struct cwindow *from = !start || start == 0xFFFFFFFFu ? NULL : carbon_window(start);
    if (start && start != 0xFFFFFFFFu && !from) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    uint32_t found = hit_from(from, kAllWindowClasses, p[0], p[1], &part);
    if (A(c, 4)) gw32(A(c, 4), found);
    if (A(c, 5)) gw16(A(c, 5), (uint16_t)(found ? part : inDesk));
    if (A(c, 6) && found) {
        double left, top;
        carbon_window_structure_origin(carbon_window(found), &left, &top);
        float local[2] = {(float)(p[0] - left), (float)(p[1] - top)};
        memcpy(AP(c, 6), local, 8);
    }
    R32(c, noErr);
}

static void group_windows(struct cgroup *g, int recurse, int visible, struct cwindow ***out, int *n, int *cap)
{
    for (int k = 0; k < g->nitems; ++k) {
        if (g->items[k].is_group) {
            if (recurse) group_windows(g->items[k].p, recurse, visible, out, n, cap);
            continue;
        }
        struct cwindow *w = g->items[k].p;
        if (visible && !w->visible) continue;
        if (*n == *cap) {
            *cap = *cap ? *cap * 2 : 16;
            *out = realloc(*out, (size_t)*cap * sizeof(**out));
        }
        (*out)[(*n)++] = w;
    }
}

BRIDGE(b_GetIndexedWindow)
{
    struct cgroup *g = carbon_group(A(c, 0));
    uint32_t index = A(c, 1), options = A(c, 2);
    if (!g) {
        R32(c, (uint32_t)windowGroupInvalidErr);
        return;
    }
    struct cwindow **list = NULL;
    int n = 0, cap = 0;
    group_windows(g, 1, (options & kWindowGroupContentsVisible) != 0, &list, &n, &cap);
    int ok = index >= 1 && (int)index <= n;
    if (A(c, 3)) gw32(A(c, 3), ok ? list[index - 1]->ref : 0);
    free(list);
    R32(c, ok ? noErr : (uint32_t)paramErr);
}

BRIDGE(b_GetWindowIndex)
{
    struct cwindow *w = carbon_window(A(c, 0));
    struct cgroup *g = A(c, 1) ? carbon_group(A(c, 1)) : root_group;
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    if (!g) {
        R32(c, (uint32_t)windowGroupInvalidErr);
        return;
    }
    ensure_groups();
    if (!A(c, 1)) g = root_group;
    struct cwindow **list = NULL;
    int n = 0, cap = 0;
    group_windows(g, 1, (A(c, 2) & kWindowGroupContentsVisible) != 0, &list, &n, &cap);
    uint32_t index = 0;
    for (int k = 0; k < n && !index; ++k) {
        if (list[k] == w) index = (uint32_t)k + 1;
    }
    free(list);
    if (A(c, 3)) gw32(A(c, 3), index);
    R32(c, index ? noErr : (uint32_t)errWindowNotFound);
}

BRIDGE(b_HiliteWindow)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (w) w->hilited = (uint8_t)A(c, 1) != 0;
    R32(c, w ? noErr : (uint32_t)errInvalidWindowRef);
}

BRIDGE(b_IsWindowHilited)
{
    struct cwindow *w = carbon_window(A(c, 0));
    R32(c, w && w->hilited);
}

BRIDGE(b_IsWindowCollapsable)
{
    struct cwindow *w = carbon_window(A(c, 0));
    R32(c, w && (w->attributes & kWindowCollapseBoxAttribute) != 0);
}

static int window_region(struct cwindow *w, uint32_t code, struct qrgn *out)
{
    if (code == kWindowUpdateRgn) {
        wm_rgn_copy(out, w->update);
        wm_rgn_offset(out, w->guest[1], w->guest[0]);
        return noErr;
    }
    int16_t r[4];
    int16_t status = region_rect(w, code, r);
    if (status != noErr) return status;
    wm_rgn_rect(out, r);
    if (code == kWindowDragRgn && !w->collapsed) {
        for (int edge = 0; edge < 2; ++edge) {
            int thickness = (int)w->border[edge];
            if (thickness <= 0) continue;
            int16_t strip[4] = {edge ? (int16_t)(w->guest[2] - thickness) : w->guest[0], w->guest[1],
                                edge ? w->guest[2] : (int16_t)(w->guest[0] + thickness), w->guest[3]};
            struct qrgn *extra = wm_rgn_new();
            wm_rgn_rect(extra, strip);
            wm_rgn_union(out, extra);
            wm_rgn_free(extra);
        }
    }
    return noErr;
}

int carbon_window_region(struct cwindow *w, uint32_t code, struct qrgn *out);

BRIDGE(b_GetWindowRegion)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    if (!A(c, 2)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    struct qrgn *r = wm_rgn_new();
    int status = carbon_window_region(w, (uint16_t)A(c, 1), r);
    if (status == noErr) wm_rgn_write(A(c, 2), r);
    wm_rgn_free(r);
    R32(c, (uint32_t)status);
}

static HIShapeRef shape_of(const struct qrgn *r, double dh, double dv)
{
    HIMutableShapeRef shape = HIShapeCreateMutable();
    int16_t (*rects)[4] = NULL;
    int n = wm_rgn_rects(r, &rects);
    for (int k = 0; k < n; ++k) {
        CGRect cr = CGRectMake(rects[k][1] + dh, rects[k][0] + dv, rects[k][3] - rects[k][1], rects[k][2] - rects[k][0]);
        HIShapeUnionWithRect(shape, &cr);
    }
    free(rects);
    return shape;
}

BRIDGE(b_HIWindowCopyShape)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    uint32_t space = A(c, 2);
    struct qrgn *r = wm_rgn_new();
    int status = carbon_window_region(w, (uint16_t)A(c, 1), r);
    if (status == noErr) {
        double dh = 0, dv = 0;
        if (space == kHICoordSpaceWindow) {
            double left, top;
            carbon_window_structure_origin(w, &left, &top);
            dh = -left;
            dv = -top;
        } else if (space != kHICoordSpaceScreenPixel && space != kHICoordSpace72DPIGlobal) {
            status = paramErr;
        }
        if (status == noErr && A(c, 3)) gw32(A(c, 3), s32_cf_to_guest(shape_of(r, dh, dv)));
    }
    wm_rgn_free(r);
    R32(c, (uint32_t)status);
}

BRIDGE(b_GetWindowStructureWidths)
{
    struct cwindow *w = carbon_window(A(c, 0));
    struct cocoa_window *cocoa = w ? NULL : cocoa_window(A(c, 0));
    if (cocoa) {
        int16_t r[4], s[4];
        cocoa_rects(cocoa, r, s);
        int16_t widths[4] = {(int16_t)(r[0] - s[0]), (int16_t)(r[1] - s[1]), (int16_t)(s[2] - r[2]), (int16_t)(s[3] - r[3])};
        write_rect(A(c, 1), widths);
        R32(c, noErr);
        return;
    }
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    int16_t wd[4];
    structure_widths(w, wd);
    write_rect(A(c, 1), wd);
    R32(c, noErr);
}

static void hi_rect_out(uint32_t out, double x, double y, double width, double height)
{
    float f[4] = {(float)x, (float)y, (float)width, (float)height};
    if (out) memcpy(g2h(out), f, 16);
}

BRIDGE(b_HIWindowGetBounds)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    uint32_t space = A(c, 2);
    int16_t r[4];
    int16_t status = region_rect(w, (uint16_t)A(c, 1), r);
    if (status != noErr) {
        R32(c, (uint32_t)(int32_t)status);
        return;
    }
    if (space != kHICoordSpaceWindow) seen_before(w, r);
    double dh = 0, dv = 0;
    if (space == kHICoordSpaceWindow) {
        double left, top;
        carbon_window_structure_origin(w, &left, &top);
        dh = -left;
        dv = -top;
    } else if (space != kHICoordSpaceScreenPixel && space != kHICoordSpace72DPIGlobal) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    hi_rect_out(A(c, 3), r[1] + dh, r[0] + dv, r[3] - r[1], r[2] - r[0]);
    R32(c, noErr);
}

BRIDGE(b_HIWindowSetBounds)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    uint32_t region = (uint16_t)A(c, 1), space = A(c, 2);
    float f[4];
    memcpy(f, AP(c, 3), 16);
    if (region != kWindowStructureRgn && region != kWindowContentRgn) {
        R32(c, (uint32_t)errWindowRegionCodeInvalid);
        return;
    }
    if (!usable_size(f[2], f[3])) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    double x = f[0], y = f[1];
    if (space == kHICoordSpaceWindow) {
        double left, top;
        carbon_window_structure_origin(w, &left, &top);
        x += left;
        y += top;
    } else if (space != kHICoordSpaceScreenPixel && space != kHICoordSpace72DPIGlobal) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    int16_t r[4] = {(int16_t)lround(y), (int16_t)lround(x), (int16_t)floor(y + f[3]), (int16_t)floor(x + f[2])};
    if (region == kWindowStructureRgn) {
        int16_t wd[4];
        structure_widths(w, wd);
        r[0] = (int16_t)(r[0] + wd[0]);
        r[1] = (int16_t)(r[1] + wd[1]);
        r[2] = (int16_t)(r[2] - wd[2]);
        r[3] = (int16_t)(r[3] - wd[3]);
    }
    set_content_bounds(w, r, 0);
    R32(c, noErr);
}

BRIDGE(b_MoveWindowStructure)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, cocoa_status(A(c, 0)));
        return;
    }
    int16_t s[4];
    structure_rect(w, s);
    int16_t dh = (int16_t)((int16_t)A(c, 1) - s[1]), dv = (int16_t)((int16_t)A(c, 2) - s[0]);
    int16_t r[4] = {(int16_t)(w->guest[0] + dv), (int16_t)(w->guest[1] + dh), (int16_t)(w->guest[2] + dv),
                    (int16_t)(w->guest[3] + dh)};
    set_content_bounds(w, r, 0);
    R32(c, noErr);
}

enum { PARTLY_SEEN = 7 };

static int moved_inside(int low, int high, int first, int last)
{
    if (high - low > last - first) return low < first && high > last ? 0 : first - low;
    return high > last ? last - high : low < first ? first - low : 0;
}

static int32_t constrain(struct cwindow *w, uint32_t region, uint32_t options, const int16_t *screen, int16_t out_structure[4])
{
    int16_t a[4];
    if (screen) memcpy(a, screen, 8);
    else available_bounds(a);
    int16_t r[4];
    if (region_rect(w, region, r) != noErr || rect_empty(r)) structure_rect(w, r);
    int height = r[2] - r[0], width = r[3] - r[1], dh = 0, dv = 0;
    int seen_v = MIN(r[2], a[2]) - MAX(r[0], a[0]), seen_h = MIN(r[3], a[3]) - MAX(r[1], a[1]);
    int32_t err = noErr;
    int16_t content[4], widths[4];
    memcpy(content, w->guest, 8);
    structure_widths(w, widths);
    if (!(options & kWindowConstrainAllowPartial) || seen_v < PARTLY_SEEN || seen_h < PARTLY_SEEN) {
        int room_v = a[2] - a[0], room_h = a[3] - a[1];
        int fits = height <= room_v && width <= room_h;
        if (!fits && (options & kWindowConstrainMayResize)) {
            if (height > room_v) content[2] = (int16_t)(content[2] - (height - room_v));
            if (width > room_h) content[3] = (int16_t)(content[3] - (width - room_h));
            r[2] = (int16_t)(r[0] + MIN(height, room_v));
            r[3] = (int16_t)(r[1] + MIN(width, room_h));
            fits = 1;
        }
        if (fits || (options & kWindowConstrainMoveRegardlessOfFit)) {
            dv = moved_inside(r[0], r[2], a[0], a[2]);
            dh = moved_inside(r[1], r[3], a[1], a[3]);
        } else {
            err = errWindowDoesNotFitOnscreen;
        }
    }
    content[0] = (int16_t)(content[0] + dv);
    content[2] = (int16_t)(content[2] + dv);
    content[1] = (int16_t)(content[1] + dh);
    content[3] = (int16_t)(content[3] + dh);
    if (options & kWindowConstrainCalcOnly) {
        for (int k = 0; !err && k < 4; ++k) out_structure[k] = (int16_t)(content[k] + (k < 2 ? -widths[k] : widths[k]));
        return err;
    }
    if (memcmp(content, w->guest, 8)) set_content_bounds(w, content, 0);
    if (out_structure) structure_rect(w, out_structure);
    return err;
}

BRIDGE(b_ConstrainWindowToScreen)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    int16_t screen[4], s[4];
    if (A(c, 3)) read_rect(A(c, 3), screen);
    structure_rect(w, s);
    int32_t status = constrain(w, (uint16_t)A(c, 1), A(c, 2), A(c, 3) ? screen : NULL, s);
    if (A(c, 4) && (!status || !(A(c, 2) & kWindowConstrainCalcOnly))) write_rect(A(c, 4), s);
    R32(c, (uint32_t)status);
}

BRIDGE(b_HIWindowConstrain)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    int16_t screen[4], s[4];
    if (A(c, 4)) {
        float f[4];
        memcpy(f, AP(c, 4), 16);
        screen[0] = (int16_t)lround(f[1]);
        screen[1] = (int16_t)lround(f[0]);
        screen[2] = (int16_t)lround(f[1] + f[3]);
        screen[3] = (int16_t)lround(f[0] + f[2]);
    }
    int32_t status = constrain(w, (uint16_t)A(c, 1), A(c, 2), A(c, 4) ? screen : NULL, s);
    if (A(c, 6)) {
        double dh = 0, dv = 0;
        if (A(c, 3) == kHICoordSpaceWindow) {
            dh = -s[1];
            dv = -s[0];
        }
        hi_rect_out(A(c, 6), s[1] + dh, s[0] + dv, s[3] - s[1], s[2] - s[0]);
    }
    R32(c, (uint32_t)status);
}

BRIDGE(b_GetAvailableWindowPositioningBounds)
{
    int16_t a[4];
    available_bounds(a);
    write_rect(A(c, 1), a);
    R32(c, noErr);
}

BRIDGE(b_GetAvailableWindowPositioningRegion)
{
    int16_t a[4];
    available_bounds(a);
    struct qrgn *r = wm_rgn_new();
    wm_rgn_rect(r, a);
    wm_rgn_write(A(c, 1), r);
    wm_rgn_free(r);
    R32(c, noErr);
}

BRIDGE(b_HIWindowGetAvailablePositioningBounds)
{
    int16_t a[4];
    available_bounds(a);
    hi_rect_out(A(c, 2), a[1], a[0], a[3] - a[1], a[2] - a[0]);
    R32(c, noErr);
}

BRIDGE(b_HIWindowCopyAvailablePositioningShape)
{
    int16_t a[4];
    available_bounds(a);
    struct qrgn *r = wm_rgn_new();
    wm_rgn_rect(r, a);
    if (A(c, 2)) gw32(A(c, 2), s32_cf_to_guest(shape_of(r, 0, 0)));
    wm_rgn_free(r);
    R32(c, noErr);
}

BRIDGE(b_GetWindowGreatestAreaDevice)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    if (A(c, 2)) gw32(A(c, 2), carbon_main_device());
    if (A(c, 3)) {
        int16_t a[4];
        available_bounds(a);
        write_rect(A(c, 3), a);
    }
    R32(c, noErr);
}

BRIDGE(b_HIWindowGetGreatestAreaDisplay)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    if (A(c, 3)) gw32(A(c, 3), s32_shown_main_display());
    if (A(c, 4)) {
        int16_t a[4];
        available_bounds(a);
        hi_rect_out(A(c, 4), a[1], a[0], a[3] - a[1], a[2] - a[0]);
    }
    R32(c, noErr);
}

BRIDGE(b_GetGrayRgn)
{
    static uint32_t gray;
    double width = 0, height = 0;
    guest_display_size(&width, &height);
    if (!gray) gray = qt_new_region();
    int16_t r[4] = {(int16_t)carbon_menu_bar_height(), 0, (int16_t)height, (int16_t)width};
    struct qrgn *q = wm_rgn_new();
    wm_rgn_rect(q, r);
    wm_rgn_write(gray, q);
    wm_rgn_free(q);
    R32(c, gray);
}

BRIDGE(b_SetWindowResizeLimits)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    if (A(c, 1)) memcpy(w->min_size, AP(c, 1), 8);
    if (A(c, 2)) memcpy(w->max_size, AP(c, 2), 8);
    R32(c, noErr);
}

BRIDGE(b_GetWTitle)
{
    struct cwindow *w = carbon_window(A(c, 0));
    uint8_t *out = AP(c, 1);
    if (!out) return;
    out[0] = 0;
    if (!w || !w->title) return;
    CFIndex used = 0;
    CFStringGetBytes(w->title, CFRangeMake(0, CFStringGetLength(w->title)), kCFStringEncodingMacRoman, '?', false,
                     out + 1, 255, &used);
    out[0] = (uint8_t)used;
}

BRIDGE(b_SetWindowAlternateTitle)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    CFStringRef title = (CFStringRef)s32_cf_from_guest(A(c, 1));
    if (w->alternate_title) CFRelease(w->alternate_title);
    w->alternate_title = title && CFGetTypeID(title) == CFStringGetTypeID() ? CFStringCreateCopy(NULL, title) : NULL;
    R32(c, noErr);
}

BRIDGE(b_CopyWindowAlternateTitle)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    if (A(c, 1)) gw32(A(c, 1), w->alternate_title ? s32_cf_to_guest(CFStringCreateCopy(NULL, w->alternate_title)) : 0);
    R32(c, noErr);
}

BRIDGE(b_GetWindowPropertyAttributes)
{
    struct cwindow *w = carbon_window(A(c, 0));
    struct property *p = w ? find_property(w, A(c, 1), A(c, 2)) : NULL;
    if (!p) {
        R32(c, (uint32_t)(w ? errWindowPropertyNotFound : errInvalidWindowRef));
        return;
    }
    if (A(c, 3)) gw32(A(c, 3), p->attributes);
    R32(c, noErr);
}

BRIDGE(b_ChangeWindowPropertyAttributes)
{
    struct cwindow *w = carbon_window(A(c, 0));
    struct property *p = w ? find_property(w, A(c, 1), A(c, 2)) : NULL;
    if (!p) {
        R32(c, (uint32_t)(w ? errWindowPropertyNotFound : errInvalidWindowRef));
        return;
    }
    p->attributes = (p->attributes | A(c, 3)) & ~A(c, 4);
    R32(c, noErr);
}

BRIDGE(b_SetWindowGroupName)
{
    struct cgroup *g = carbon_group(A(c, 0));
    if (!g) {
        R32(c, (uint32_t)windowGroupInvalidErr);
        return;
    }
    CFStringRef name = (CFStringRef)s32_cf_from_guest(A(c, 1));
    if (g->name) CFRelease(g->name);
    g->name = name && CFGetTypeID(name) == CFStringGetTypeID() ? CFStringCreateCopy(NULL, name) : NULL;
    R32(c, noErr);
}

BRIDGE(b_CopyWindowGroupName)
{
    struct cgroup *g = carbon_group(A(c, 0));
    if (!g) {
        R32(c, (uint32_t)windowGroupInvalidErr);
        return;
    }
    if (A(c, 1)) gw32(A(c, 1), g->name ? s32_cf_to_guest(CFStringCreateCopy(NULL, g->name)) : 0);
    R32(c, noErr);
}

static void group_items(struct cgroup *g, uint32_t options, uint32_t *out, uint32_t max, uint32_t *n)
{
    int windows = (options & kWindowGroupContentsReturnWindows) != 0, recurse = (options & kWindowGroupContentsRecurse) != 0,
        visible = (options & kWindowGroupContentsVisible) != 0;
    for (int k = 0; k < g->nitems; ++k) {
        struct gitem *item = &g->items[k];
        if (item->is_group) {
            struct cgroup *child = item->p;
            if (!windows) {
                if (out && *n < max) out[*n] = child->ref;
                ++*n;
            }
            if (recurse) group_items(child, options, out, max, n);
        } else if (windows) {
            struct cwindow *w = item->p;
            if (visible && !w->visible) continue;
            if (out && *n < max) out[*n] = w->ref;
            ++*n;
        }
    }
}

BRIDGE(b_CountWindowGroupContents)
{
    struct cgroup *g = carbon_group(A(c, 0));
    uint32_t n = 0;
    if (g) group_items(g, A(c, 1), NULL, 0, &n);
    R32(c, n);
}

BRIDGE(b_GetWindowGroupContents)
{
    struct cgroup *g = carbon_group(A(c, 0));
    if (!g) {
        R32(c, (uint32_t)windowGroupInvalidErr);
        return;
    }
    uint32_t max = A(c, 2), n = 0;
    uint32_t *items = calloc(max ? max : 1, 4);
    group_items(g, A(c, 1), items, max, &n);
    uint32_t stored = n < max ? n : max;
    for (uint32_t k = 0; k < stored && A(c, 4); ++k) gw32(A(c, 4) + 4 * k, items[k]);
    if (A(c, 3)) gw32(A(c, 3), stored);
    free(items);
    R32(c, noErr);
}

BRIDGE(b_GetWindowGroupAttributes)
{
    struct cgroup *g = carbon_group(A(c, 0));
    if (A(c, 1)) gw32(A(c, 1), g ? g->attributes : 0);
    R32(c, g ? noErr : (uint32_t)windowGroupInvalidErr);
}

BRIDGE(b_GetWindowGroupLevelOfType)
{
    struct cgroup *g = carbon_group(A(c, 0));
    uint32_t type = A(c, 1);
    if (!g || type < 1 || type > 3) {
        R32(c, (uint32_t)(g ? paramErr : windowGroupInvalidErr));
        return;
    }
    int32_t level = type == kWindowGroupLevelPromoted ? promoted_level(g) : g->level[type - 1];
    if (A(c, 2)) gw32(A(c, 2), (uint32_t)level);
    R32(c, noErr);
}

BRIDGE(b_SetWindowGroupLevelOfType)
{
    struct cgroup *g = carbon_group(A(c, 0));
    uint32_t type = A(c, 1);
    if (!g || type < 1 || type > 3) {
        R32(c, (uint32_t)(g ? paramErr : windowGroupInvalidErr));
        return;
    }
    if (g->parent && g->parent != root_group) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    g->level[type - 1] = (int32_t)A(c, 2);
    g->has_level = 1;
    if (type == kWindowGroupLevelPromoted) g->has_promoted = 1;
    apply_levels();
    R32(c, noErr);
}

BRIDGE(b_GetWindowGroupOwner)
{
    struct cgroup *g = carbon_group(A(c, 0));
    R32(c, g && g->owner && carbon_window(g->owner->ref) ? g->owner->ref : 0);
}

BRIDGE(b_SetWindowGroupOwner)
{
    struct cgroup *g = carbon_group(A(c, 0));
    struct cwindow *w = carbon_window(A(c, 1));
    if (!g || g->class_group || (A(c, 1) && !w) || group_has_windows(g) || (w && w->group != g->parent)) {
        R32(c, (uint32_t)(g ? paramErr : windowGroupInvalidErr));
        return;
    }
    g->owner = w;
    R32(c, noErr);
}

BRIDGE(b_GetWindowGroupRetainCount)
{
    struct cgroup *g = carbon_group(A(c, 0));
    R32(c, g ? (uint32_t)(g->class_group ? 1 : g->refs) : 0);
}

BRIDGE(b_GetWindowGroupSibling)
{
    struct cgroup *g = carbon_group(A(c, 0));
    if (!g || !g->parent) {
        R32(c, 0);
        return;
    }
    int k = group_index_of(g->parent, g), step = (uint8_t)A(c, 1) ? 1 : -1;
    for (int j = k + step; j >= 0 && j < g->parent->nitems; j += step) {
        if (g->parent->items[j].is_group) {
            R32(c, ((struct cgroup *)g->parent->items[j].p)->ref);
            return;
        }
    }
    R32(c, 0);
}

BRIDGE(b_GetWindowGroupParent)
{
    struct cgroup *g = carbon_group(A(c, 0));
    R32(c, g && g->parent ? g->parent->ref : 0);
}

BRIDGE(b_SendWindowGroupBehind)
{
    struct cgroup *g = carbon_group(A(c, 0)), *behind = carbon_group(A(c, 1));
    if (!g || !behind || !g->parent || g->parent != behind->parent || g == behind) {
        R32(c, (uint32_t)windowGroupInvalidErr);
        return;
    }
    group_remove(g->parent, g);
    group_insert(g->parent, group_index_of(g->parent, behind) + 1, 1, g);
    R32(c, noErr);
}

BRIDGE(b_IsWindowContainedInGroup)
{
    struct cwindow *w = carbon_window(A(c, 0));
    struct cgroup *g = carbon_group(A(c, 1));
    int in = 0;
    for (struct cgroup *k = w ? w->group : NULL; k && g && !in; k = k->parent) in = k == g;
    R32(c, in);
}

BRIDGE(b_HIWindowGetCGWindowID)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        struct cocoa_window *cocoa = cocoa_window(A(c, 0));
        R32(c, cocoa && [cocoa->ns windowNumber] > 0 ? (uint32_t)[cocoa->ns windowNumber] : 0);
        return;
    }
    if (!s32_headless() && [w->ns windowNumber] > 0) w->cg_id = (uint32_t)[w->ns windowNumber];
    if (!w->cg_id) w->cg_id = next_cg_id++;
    R32(c, w->cg_id);
}

BRIDGE(b_HIWindowFromCGWindowID)
{
    for (struct cwindow *w = window_list; w; w = w->next) {
        if (!w->disposed && w->cg_id && w->cg_id == A(c, 0)) {
            R32(c, w->ref);
            return;
        }
    }
    R32(c, 0);
}

static void change_class(struct cwindow *w, uint32_t window_class, int adjust)
{
    w->window_class = window_class;
    if (adjust) w->frame_class = window_class;
    place_in_group(w, carbon_class_group(window_class), 0);
    w->activation_scope = activation_scope_for(window_class);
    if (adjust) w->attributes &= available_attributes(window_class) | ~defined_attributes();
    w->scalable = scalable_for(window_class, w->attributes);
    if (!s32_headless() && w->ns) {
        if (window_class == kFloatingWindowClass || window_class == kUtilityWindowClass) [w->ns setLevel:NSFloatingWindowLevel];
        else [w->ns setLevel:NSNormalWindowLevel];
    }
    restyle(w);
    w->features = features_for(w);
}

BRIDGE(b_HIWindowChangeClass)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    uint32_t to = A(c, 1);
    int ok_from = w->window_class == kDocumentWindowClass || w->window_class == kFloatingWindowClass ||
                  w->window_class == kUtilityWindowClass || w->window_class == kMovableModalWindowClass;
    int ok_to = to == kDocumentWindowClass || to == kFloatingWindowClass || to == kUtilityWindowClass ||
                to == kMovableModalWindowClass;
    if (!ok_from || !ok_to) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    change_class(w, to, 1);
    R32(c, noErr);
}

BRIDGE(b_SetWindowClass)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    if (!valid_class(A(c, 1))) {
        R32(c, (uint32_t)errUnrecognizedWindowClass);
        return;
    }
    change_class(w, A(c, 1), 0);
    R32(c, noErr);
}

struct procid_map {
    uint32_t window_class;
    uint64_t attributes;
};

static int map_procid(int16_t proc, struct procid_map *out)
{
    int variant = proc & 15, wdef = proc >> 4;
    out->attributes = 0;
    switch (proc) {
    case documentProc: *out = (struct procid_map){kDocumentWindowClass, kWindowResizableAttribute | kWindowCollapseBoxAttribute}; return 1;
    case dBoxProc: *out = (struct procid_map){kModalWindowClass, 0}; return 1;
    case plainDBox: *out = (struct procid_map){kPlainWindowClass, 0}; return 1;
    case altDBoxProc: *out = (struct procid_map){kAltPlainWindowClass, 0}; return 1;
    case noGrowDocProc: *out = (struct procid_map){kDocumentWindowClass, kWindowCollapseBoxAttribute}; return 1;
    case movableDBoxProc: *out = (struct procid_map){kMovableModalWindowClass, 0}; return 1;
    case zoomDocProc:
        *out = (struct procid_map){kDocumentWindowClass, kWindowFullZoomAttribute | kWindowResizableAttribute | kWindowCollapseBoxAttribute};
        return 1;
    case zoomNoGrow: *out = (struct procid_map){kDocumentWindowClass, kWindowFullZoomAttribute | kWindowCollapseBoxAttribute}; return 1;
    case 16:
    case 18:
    case 20:
    case 22:
        *out = (struct procid_map){kDocumentWindowClass, kWindowCollapseBoxAttribute};
        return 1;
    case kWindowPlainDialogProc: *out = (struct procid_map){kPlainWindowClass, 0}; return 1;
    case kWindowShadowDialogProc: *out = (struct procid_map){kAltPlainWindowClass, 0}; return 1;
    case kWindowModalDialogProc: *out = (struct procid_map){kModalWindowClass, 0}; return 1;
    case kWindowMovableModalDialogProc: *out = (struct procid_map){kMovableModalWindowClass, 0}; return 1;
    case kWindowAlertProc: *out = (struct procid_map){kAlertWindowClass, 0}; return 1;
    case kWindowMovableAlertProc: *out = (struct procid_map){kMovableAlertWindowClass, 0}; return 1;
    case kWindowMovableModalGrowProc: *out = (struct procid_map){kMovableModalWindowClass, kWindowResizableAttribute}; return 1;
    case kWindowSheetProc: *out = (struct procid_map){kSheetWindowClass, 0}; return 1;
    case kWindowSimpleProc: *out = (struct procid_map){kSimpleWindowClass, 0}; return 1;
    case kWindowSimpleFrameProc: *out = (struct procid_map){kPlainWindowClass, 0}; return 1;
    case kWindowSheetAlertProc: *out = (struct procid_map){kSheetAlertWindowClass, 0}; return 1;
    case kWindowOverlayProc: *out = (struct procid_map){kOverlayWindowClass, 0}; return 1;
    }
    if (wdef == 124 && variant >= 1) {
        out->window_class = kFloatingWindowClass;
        if (variant & 2) out->attributes |= kWindowResizableAttribute;
        if (variant & 4) out->attributes |= kWindowFullZoomAttribute;
        if (variant & 8) out->attributes |= kWindowSideTitlebarAttribute;
        return 1;
    }
    if (wdef == 64 && variant <= 7) {
        out->window_class = kDocumentWindowClass;
        out->attributes = kWindowCollapseBoxAttribute;
        if (variant & 1) out->attributes |= kWindowResizableAttribute;
        int zoom = variant & 6;
        if (zoom == 2) out->attributes |= kWindowVerticalZoomAttribute;
        else if (zoom == 4) out->attributes |= kWindowHorizontalZoomAttribute;
        else if (zoom == 6) out->attributes |= kWindowFullZoomAttribute;
        return 1;
    }
    if ((wdef == 66 || wdef == 67) && variant >= 1) {
        out->window_class = kFloatingWindowClass;
        if (wdef == 67) out->attributes |= kWindowSideTitlebarAttribute;
        if (variant & 2) out->attributes |= kWindowResizableAttribute;
        int zoom = variant & 12;
        if (zoom == 4) out->attributes |= kWindowVerticalZoomAttribute;
        else if (zoom == 8) out->attributes |= kWindowHorizontalZoomAttribute;
        else if (zoom == 12) out->attributes |= kWindowFullZoomAttribute;
        return 1;
    }
    return 0;
}

uint32_t carbon_custom_window_for_procid(int16_t proc, uint32_t window_class, const int16_t bounds[4]);


static void place_behind(struct cwindow *w, uint32_t behind)
{
    if (behind == 0xFFFFFFFFu) return;
    if (!behind) {
        group_remove(w->group, w);
        group_insert(w->group, -1, 0, w);
        return;
    }
    struct cwindow *other = carbon_window(behind);
    if (other && other->group == w->group) {
        group_remove(w->group, w);
        group_insert(w->group, group_index_of(w->group, other) + 1, 0, w);
    }
}

uint32_t carbon_new_window(const int16_t bounds[4], const uint8_t *title, int visible, int16_t proc, uint32_t behind,
                           int go_away, uint32_t refcon)
{
    struct procid_map map;
    uint32_t ref = 0;
    if (map_procid(proc, &map)) {
        uint64_t attributes = map.attributes;
        if (go_away && map.window_class != kMovableModalWindowClass && (available_attributes(map.window_class) & kWindowCloseBoxAttribute)) attributes |= kWindowCloseBoxAttribute;
        struct cwindow *w = create_window(map.window_class, automatic_attributes(map.window_class, attributes), bounds);
        ref = w->ref;
    } else {
        ref = carbon_custom_window_for_procid(proc, kDocumentWindowClass, bounds);
        if (!ref) return 0;
    }
    struct cwindow *w = carbon_window(ref);
    w->proc_id = proc;
    w->refcon = refcon;
    if (go_away && w->custom_def) w->attributes |= kWindowCloseBoxAttribute;
    if (title) {
        CFStringRef t = CFStringCreateWithBytes(NULL, title + 1, title[0], kCFStringEncodingMacRoman, false);
        set_title(w, t ? t : CFSTR(""));
        if (t) CFRelease(t);
    }
    place_behind(w, behind);
    if (visible) show_window(w, 1);
    return ref;
}

BRIDGE(b_NewWindow)
{
    int16_t r[4];
    read_rect(A(c, 1), r);
    R32(c, carbon_new_window(r, AP(c, 2), (uint8_t)A(c, 3), (int16_t)A(c, 4), A(c, 5), (uint8_t)A(c, 6), A(c, 7)));
}

BRIDGE(b_HIWindowCreate)
{
    uint32_t window_class = A(c, 0), space = A(c, 3);
    uint64_t attributes = bits_to_attributes(A(c, 1));
    if (A(c, 5)) gw32(A(c, 5), 0);
    if (space != kHICoordSpaceScreenPixel && space != kHICoordSpace72DPIGlobal) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    float f[4];
    memcpy(f, AP(c, 4), 16);
    int16_t r[4] = {(int16_t)lround(f[1]), (int16_t)lround(f[0]), (int16_t)lround(f[1] + f[3]), (int16_t)lround(f[0] + f[2])};
    uint32_t spec = A(c, 2), ref = 0;
    int32_t status;
    if (spec && gr32(spec) == kWindowDefProcID) {
        int16_t proc = (int16_t)gr16(spec + 4);
        struct procid_map map;
        if (map_procid(proc, &map)) {
            status = carbon_create_window(map.window_class, attributes | map.attributes, r, &ref);
        } else {
            ref = carbon_custom_window_for_procid(proc, window_class, r);
            status = ref ? noErr : errUnrecognizedWindowClass;
        }
        struct cwindow *w = carbon_window(ref);
        if (w) w->proc_id = proc;
    } else if (spec) {
        extern int32_t carbon_create_custom_window(uint32_t spec, uint32_t window_class, uint64_t attributes,
                                                   const int16_t bounds[4], uint32_t *out);
        status = carbon_create_custom_window(spec, window_class, attributes, r, &ref);
    } else {
        status = carbon_create_window(window_class, attributes, r, &ref);
    }
    if (A(c, 5)) gw32(A(c, 5), ref);
    R32(c, (uint32_t)status);
}


static int cascade_spot_taken(struct cwindow *w, int top, int left)
{
    int16_t wd[4];
    structure_widths(w, wd);
    struct cwindow **order;
    int n = window_order(&order), taken = 0, behind = 0;
    for (int k = 0; k < n && !taken; ++k) {
        if (behind) taken = abs(order[k]->guest[0] - (top + wd[0])) < 10 && abs(order[k]->guest[1] - (left + wd[1])) < 10;
        if (order[k] == w) behind = 1;
    }
    free(order);
    return taken;
}

int32_t carbon_reposition_window(struct cwindow *w, struct cwindow *parent, uint32_t method)
{
    int16_t screen[4], area[4], s[4], wd[4];
    available_bounds(screen);
    structure_rect(w, s);
    structure_widths(w, wd);
    if (!parent && method != kWindowCenterOnMainScreen && method != kWindowCascadeOnMainScreen &&
        method != kWindowAlertPositionOnMainScreen)
        return paramErr;
    int on_parent = method == kWindowCenterOnParentWindow || method == kWindowAlertPositionOnParentWindow ||
                    method == kWindowCascadeOnParentWindow || method == kWindowCascadeOnParentWindowScreen ||
                    method == kWindowCascadeStartAtParentWindowScreen;
    if (on_parent && parent->visible) structure_rect(parent, area);
    else memcpy(area, screen, 8);
    int width = s[3] - s[1], height = s[2] - s[0];
    int left = area[1] + ((area[3] - area[1]) - width) / 2, top;
    switch (method) {
    case kWindowCenterOnMainScreen:
    case kWindowCenterOnParentWindow:
    case kWindowCenterOnParentWindowScreen:
        top = area[0] + ((area[2] - area[0]) - height) / 2;
        break;
    case kWindowAlertPositionOnMainScreen:
    case kWindowAlertPositionOnParentWindow:
    case kWindowAlertPositionOnParentWindowScreen:
        top = area[0] + ((area[2] - area[0]) - height) / 5;
        break;
    case kWindowCascadeOnMainScreen:
    case kWindowCascadeOnParentWindow:
    case kWindowCascadeOnParentWindowScreen:
    case kWindowCascadeStartAtParentWindowScreen: {
        int column = area[1];
        top = area[0];
        left = column;
        while (cascade_spot_taken(w, top, left)) {
            top += wd[0] + 10;
            left += 10;
            if (top + height / 2 <= screen[2]) continue;
            column += width + 10;
            if (column + width > screen[3]) break;
            top = screen[0];
            left = column;
        }
        break;
    }
    default:
        return paramErr;
    }
    if (top < screen[0]) top = screen[0];
    int16_t r[4] = {(int16_t)(top + wd[0]), (int16_t)(left + wd[1]), (int16_t)(top + wd[0] + (w->guest[2] - w->guest[0])),
                    (int16_t)(left + wd[1] + (w->guest[3] - w->guest[1]))};
    set_content_bounds(w, r, 0);
    return noErr;
}


BRIDGE(b_IsWindowUpdatePending)
{
    struct cwindow *w = carbon_window(A(c, 0));
    R32(c, w && !wm_rgn_empty(w->update));
}

static void draw_window_picture(struct cwindow *w)
{
    int16_t r[4];
    content_local_rect(w, r);
    if (!begin_context(w->port)) wm_draw_picture(w->port, w->picture, r, w->update);
    wm_rgn_clear(w->update);
    w->update_armed = 0;
    w->dirty = 1;
}

int carbon_update_picture(struct cwindow *w)
{
    if (!w->picture || wm_rgn_empty(w->update)) return 0;
    draw_window_picture(w);
    return 1;
}

void carbon_classic_null(uint8_t record[16]);

BRIDGE(b_CheckUpdate)
{
    struct cwindow **order;
    int n = window_order(&order);
    int found = 0;
    for (int k = 0; k < n && !found; ++k) {
        struct cwindow *w = order[k];
        if (!w->visible || wm_rgn_empty(w->update)) continue;
        if (w->picture) {
            draw_window_picture(w);
            continue;
        }
        if (A(c, 0)) {
            uint8_t record[16];
            carbon_classic_null(record);
            uint16_t what = updateEvt;
            memcpy(record, &what, 2);
            memcpy(record + 2, &w->ref, 4);
            memcpy(AP(c, 0), record, 16);
        }
        found = 1;
    }
    free(order);
    R32(c, found);
}

static void paint_one(struct cwindow *w, uint32_t clobbered)
{
    struct qrgn *local = wm_rgn_new();
    int16_t r[4];
    content_local_rect(w, r);
    if (clobbered) {
        wm_rgn_read(clobbered, local);
        wm_rgn_offset(local, -w->guest[1], -w->guest[0]);
        wm_rgn_sect_rect(local, r);
    } else {
        wm_rgn_rect(local, r);
    }
    expose(w, local);
    wm_rgn_free(local);
}

BRIDGE(b_PaintOne)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (w && w->visible) paint_one(w, A(c, 1));
}

BRIDGE(b_PaintBehind)
{
    struct cwindow **order;
    int n = window_order(&order);
    struct cwindow *start = carbon_window(A(c, 0));
    int on = !start;
    for (int k = 0; k < n; ++k) {
        if (order[k] == start) on = 1;
        if (on && order[k]->visible) paint_one(order[k], A(c, 1));
    }
    free(order);
}

BRIDGE(b_DrawGrowIcon)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (w) carbon_send_window_event(w->ref, kEventWindowDrawGrowBox);
}

static void read_rgb(uint32_t address, uint16_t out[3])
{
    for (int k = 0; k < 3; ++k) out[k] = gr16(address + 2 * (uint32_t)k);
}

static void write_rgb(uint32_t address, const uint16_t in[3])
{
    for (int k = 0; k < 3; ++k) gw16(address + 2 * (uint32_t)k, in[k]);
}

static void clear_background(struct cwindow *w)
{
    if (w->content_pattern) wm_dispose_pixpat(w->content_pattern);
    w->content_pattern = 0;
    w->paint_proc = 0;
}

BRIDGE(b_GetWindowContentColor)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    if (A(c, 1)) write_rgb(A(c, 1), w->content_color);
    R32(c, noErr);
}

BRIDGE(b_SetWindowContentColor)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    if (A(c, 1)) read_rgb(A(c, 1), w->content_color);
    clear_background(w);
    w->bg_kind = BG_COLOR;
    R32(c, noErr);
}

BRIDGE(b_GetWindowContentPattern)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    if (w->bg_kind != BG_PATTERN || !w->content_pattern || !A(c, 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    wm_pixpat_to(w->content_pattern, A(c, 1));
    R32(c, noErr);
}

BRIDGE(b_SetWindowContentPattern)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    uint32_t copy = wm_copy_pixpat(A(c, 1));
    if (!copy) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    clear_background(w);
    w->content_pattern = copy;
    w->bg_kind = BG_PATTERN;
    R32(c, noErr);
}

BRIDGE(b_InstallWindowContentPaintProc)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    clear_background(w);
    w->paint_proc = A(c, 1);
    w->paint_options = A(c, 2);
    w->paint_refcon = A(c, 3);
    w->bg_kind = w->paint_proc ? BG_PROC : BG_CLASS;
    R32(c, noErr);
}

BRIDGE(b_SetThemeWindowBackground)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    if (!ctl_theme_brush_exists((int16_t)A(c, 1))) {
        R32(c, (uint32_t)-30560);
        return;
    }
    clear_background(w);
    w->theme_brush = (int16_t)A(c, 1);
    w->bg_kind = BG_BRUSH;
    if ((uint8_t)A(c, 2) && w->visible) expose_all(w);
    R32(c, noErr);
}

static int16_t window_brush(struct cwindow *w)
{
    return w->bg_kind == BG_BRUSH ? w->theme_brush : class_brush(w);
}

BRIDGE(b_HIWindowGetThemeBackground)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    if (w->bg_kind != BG_BRUSH) {
        R32(c, (uint32_t)themeNoAppropriateBrushErr);
        return;
    }
    if (A(c, 1)) gw16(A(c, 1), (uint16_t)window_brush(w));
    R32(c, noErr);
}

BRIDGE(b_SetThemeTextColorForWindow)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    int16_t brush = window_brush(w);
    int text = w->bg_kind != BG_COLOR && w->bg_kind != BG_PATTERN && w->bg_kind != BG_PROC &&
               (brush == kThemeBrushAlertBackgroundActive || brush == kThemeBrushAlertBackgroundInactive ||
                brush == kThemeBrushDialogBackgroundActive || brush == kThemeBrushDialogBackgroundInactive ||
                brush == kThemeBrushModelessDialogBackgroundActive || brush == kThemeBrushModelessDialogBackgroundInactive ||
                brush == kThemeBrushNotificationWindowBackground);
    if (!text) {
        R32(c, (uint32_t)errWindowPropertyNotFound);
        return;
    }
    uint16_t rgb[3] = {0, 0, 0};
    if (!(uint8_t)A(c, 1)) rgb[0] = rgb[1] = rgb[2] = 0x7FFF;
    wm_port_fg_rgb(qt_raw_port() ? qt_raw_port() : w->port, rgb);
    R32(c, noErr);
}

static int32_t scroll_window(struct cwindow *w, struct qrgn *area, int dh, int dv, uint32_t options, uint32_t exposed_out)
{
    if (compositing(w)) return paramErr;
    if (!dh && !dv) return noErr;
    if (begin_context(w->port)) return memFullErr;
    int16_t box[4];
    wm_rgn_bounds(area, box);
    struct qrgn *exposed = wm_rgn_new();
    wm_scroll(w->port, box, dh, dv, exposed);
    wm_rgn_sect(exposed, area);
    struct qrgn *inside = wm_rgn_new(), *rest = wm_rgn_new();
    wm_rgn_copy(inside, w->update);
    wm_rgn_sect(inside, area);
    wm_rgn_copy(rest, w->update);
    wm_rgn_diff(rest, area);
    wm_rgn_offset(inside, dh, dv);
    wm_rgn_sect(inside, area);
    wm_rgn_union(rest, inside);
    wm_rgn_copy(w->update, rest);
    wm_rgn_free(inside);
    wm_rgn_free(rest);
    if (options & kScrollWindowEraseToPortBackground) {
        uint32_t rec = wm_port_rec(w->port);
        uint16_t bk[3] = {0xFFFF, 0xFFFF, 0xFFFF};
        if (rec) for (int k = 0; k < 3; ++k) bk[k] = gr16(rec + 42 + 2 * (uint32_t)k);
        wm_fill_rgb(w->port, exposed, bk);
    }
    if (options & kScrollWindowInvalidate) invalidate_local(w, exposed);
    if (exposed_out) wm_rgn_write(exposed_out, exposed);
    wm_rgn_free(exposed);
    w->dirty = 1;
    return noErr;
}

BRIDGE(b_ScrollWindowRect)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    int16_t r[4];
    read_rect(A(c, 1), r);
    struct qrgn *area = wm_rgn_new();
    wm_rgn_rect(area, r);
    R32(c, (uint32_t)scroll_window(w, area, (int16_t)A(c, 2), (int16_t)A(c, 3), A(c, 4), A(c, 5)));
    wm_rgn_free(area);
}

BRIDGE(b_ScrollWindowRegion)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    struct qrgn *area = wm_rgn_new();
    wm_rgn_read(A(c, 1), area);
    R32(c, (uint32_t)scroll_window(w, area, (int16_t)A(c, 2), (int16_t)A(c, 3), A(c, 4), A(c, 5)));
    wm_rgn_free(area);
}

BRIDGE(b_HIWindowFlush)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    render_window(w);
    struct cport *port = port_for(w->port);
    if (port && !updates_held()) {
        port_flush(port);
        display_now(w);
    }
    R32(c, noErr);
}

BRIDGE(b_DisableScreenUpdates)
{
    carbon_screen_updates(1);
    R32(c, noErr);
}

BRIDGE(b_EnableScreenUpdates)
{
    carbon_screen_updates(0);
    R32(c, noErr);
}

BRIDGE(b_SetWindowPic)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (w) w->picture = A(c, 1);
}

BRIDGE(b_GetWindowPic)
{
    struct cwindow *w = carbon_window(A(c, 0));
    R32(c, w ? w->picture : 0);
}

BRIDGE(b_RemoveStandardEventHandler) { R32(c, (uint32_t)carbon_remove_standard_handler(A(c, 0))); }

uint32_t carbon_view_window_origin(uint32_t view, double *left, double *top)
{
    struct hiobject *o = hiobject_live(view);
    struct cview *cv = view_of(o);
    struct cwindow *w = cv ? carbon_window(cv->window) : NULL;
    if (!w) return 0;
    double x = 0, y = 0;
    for (struct cview *k = cv; k; k = view_of(k->superview)) {
        x += k->frame.origin.x;
        y += k->frame.origin.y;
    }
    carbon_window_structure_origin(w, left, top);
    *left += x;
    *top += y;
    return 1;
}

BRIDGE(b_CalcVis) { (void)c; }


static void point_arg(uint32_t value, double *h, double *v)
{
    *v = (int16_t)(value & 0xFFFF);
    *h = (int16_t)(value >> 16);
}

static void send_simple(struct cwindow *w, uint32_t kind)
{
    if (carbon_window(w->ref)) carbon_send_window_event(w->ref, kind);
}

static void drag_window(struct cwindow *w, double sh, double sv, const int16_t *limit)
{
    uint32_t ref = w->ref;
    if (!(carbon_input_state()->modifiers & cmdKey)) carbon_window_select(w);
    send_simple(w, kEventWindowDragStarted);
    int16_t start[4];
    memcpy(start, w->guest, 8);
    memcpy(w->original, w->guest, 8);
    struct track_event t;
    int16_t title[4];
    int titled = region_rect(w, kWindowTitleBarRgn, title) == noErr && !rect_empty(title);
    int bounded = limit && limit[1] < limit[3] && limit[0] < limit[2];
    int menu_bar = carbon_menu_bar_visible() ? carbon_menu_bar_height() : INT16_MIN, top = titled ? title[0] : start[0];
    for (;;) {
        int kind = carbon_track_next(1, -1, 0, 0, &t);
        if (!carbon_window(ref)) return;
        int16_t dh = (int16_t)lround(t.h - sh), dv = (int16_t)lround(t.v - sv);
        if (bounded) {
            dh = (int16_t)(MIN(MAX(sh + dh, limit[1]), limit[3] - 1) - sh);
            if (titled) dv = (int16_t)MAX(MIN(dv, limit[2] - title[2]), limit[0] - title[0]);
            else dv = (int16_t)(MIN(MAX(sv + dv, limit[0]), limit[2] - 1) - sv);
        }
        if (top >= menu_bar && top + dv < menu_bar) dv = (int16_t)(menu_bar - top);
        int16_t r[4] = {(int16_t)(start[0] + dv), (int16_t)(start[1] + dh), (int16_t)(start[2] + dv), (int16_t)(start[3] + dh)};
        int done = kind == TRACK_UP || kind == TRACK_RELEASED;
        set_content_bounds(w, r, kWindowBoundsChangeUserDrag);
        if (done || !carbon_window(ref)) break;
    }
    send_simple(w, kEventWindowDragCompleted);
    send_simple(w, kEventWindowConstrain);
}

BRIDGE(b_DragWindow)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) return;
    double sh, sv;
    point_arg(A(c, 1), &sh, &sv);
    int16_t limit[4];
    if (A(c, 2)) read_rect(A(c, 2), limit);
    drag_window(w, sh, sv, A(c, 2) ? limit : NULL);
}

static void clamp_size(int *width, int *height, const int16_t *size, const struct cwindow *w)
{
    int min_w = (int)w->min_size[0], min_h = (int)w->min_size[1], max_w = (int)w->max_size[0], max_h = (int)w->max_size[1];
    if (size) {
        min_h = size[0];
        min_w = size[1];
        max_h = size[2];
        max_w = size[3];
    }
    if (*width < min_w) *width = min_w;
    if (*height < min_h) *height = min_h;
    if (*width > max_w) *width = max_w;
    if (*height > max_h) *height = max_h;
}

BRIDGE(b_GrowWindow)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, 0);
        return;
    }
    double sh, sv;
    point_arg(A(c, 1), &sh, &sv);
    int16_t size[4];
    if (A(c, 2)) read_rect(A(c, 2), size);
    int width = w->guest[3] - w->guest[1], height = w->guest[2] - w->guest[0];
    struct track_event t;
    int kind;
    do {
        kind = carbon_track_next(1, -1, 0, 0, &t);
    } while (kind != TRACK_UP && kind != TRACK_RELEASED);
    int nw = width + (int)lround(t.h - sh), nh = height + (int)lround(t.v - sv);
    if (nw != width || nh != height) clamp_size(&nw, &nh, A(c, 2) ? size : NULL, w);
    R32(c, (uint32_t)((nh & 0xFFFF) << 16 | (nw & 0xFFFF)));
}

static int resize_window(struct cwindow *w, double sh, double sv, const int16_t *size)
{
    uint32_t ref = w->ref;
    int16_t start[4];
    memcpy(start, w->guest, 8);
    memcpy(w->original, w->guest, 8);
    send_simple(w, kEventWindowResizeStarted);
    struct track_event t;
    for (;;) {
        int kind = carbon_track_next(1, -1, 0, 0, &t);
        if (!carbon_window(ref)) return 0;
        int nw = start[3] - start[1] + (int)lround(t.h - sh), nh = start[2] - start[0] + (int)lround(t.v - sv);
        clamp_size(&nw, &nh, size, w);
        int16_t r[4] = {start[0], start[1], (int16_t)(start[0] + nh), (int16_t)(start[1] + nw)};
        set_content_bounds(w, r, kWindowBoundsChangeUserResize);
        if (kind == TRACK_UP || kind == TRACK_RELEASED || !carbon_window(ref)) break;
    }
    send_simple(w, kEventWindowResizeCompleted);
    return carbon_window(ref) && memcmp(start, w->guest, 8) != 0;
}

BRIDGE(b_ResizeWindow)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, 0);
        return;
    }
    double sh, sv;
    point_arg(A(c, 1), &sh, &sv);
    int16_t size[4];
    if (A(c, 2)) read_rect(A(c, 2), size);
    uint32_t ref = w->ref;
    int changed = resize_window(w, sh, sv, A(c, 2) ? size : NULL);
    if (A(c, 3) && carbon_window(ref)) write_rect(A(c, 3), w->guest);
    R32(c, (uint32_t)changed);
}

static int track_widget(struct cwindow *w, double sh, double sv, int part)
{
    int16_t r[4];
    uint32_t code = part == inGoAway ? kWindowCloseBoxRgn : part == inCollapseBox ? kWindowCollapseBoxRgn
                  : part == inToolbarButton ? kWindowToolbarButtonRgn : kWindowZoomBoxRgn;
    region_rect(w, code, r);
    (void)sh;
    (void)sv;
    struct track_event t;
    w->widget_hilite = (int16_t)part;
    for (;;) {
        int kind = carbon_track_next(1, -1, 0, 0, &t);
        if (kind == TRACK_UP || kind == TRACK_RELEASED) break;
    }
    w->widget_hilite = 0;
    return pt_in(r, t.h, t.v);
}

BRIDGE(b_TrackGoAway)
{
    struct cwindow *w = carbon_window(A(c, 0));
    double h, v;
    point_arg(A(c, 1), &h, &v);
    R32(c, w ? (uint32_t)track_widget(w, h, v, inGoAway) : 0);
}

BRIDGE(b_TrackBox)
{
    struct cwindow *w = carbon_window(A(c, 0));
    double h, v;
    point_arg(A(c, 1), &h, &v);
    R32(c, w ? (uint32_t)track_widget(w, h, v, (int16_t)A(c, 2)) : 0);
}

static void zoom_to(struct cwindow *w, int part, int front, const int16_t *standard)
{
    uint32_t ref = w->ref;
    if (front) carbon_window_select(w);
    int16_t target[4];
    if (part == inZoomOut) {
        memcpy(w->user_state, w->guest, 8);
        if (standard) memcpy(target, standard, 8);
        else standard_state(w, target);
    } else if (part == inZoomIn) {
        memcpy(target, w->user_state, 8);
    } else {
        return;
    }
    set_content_bounds(w, target, kWindowBoundsChangeZoom);
    if (carbon_window(ref)) carbon_send_window_event(ref, kEventWindowZoomed);
}

BRIDGE(b_ZoomWindow)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (w) zoom_to(w, (int16_t)A(c, 1), (uint8_t)A(c, 2), NULL);
}

static void ideal_standard(struct cwindow *w, int width, int height, int16_t out[4])
{
    int16_t a[4], wd[4];
    available_bounds(a);
    structure_widths(w, wd);
    int max_w = (a[3] - a[1]) - wd[1] - wd[3], max_h = (a[2] - a[0]) - wd[0] - wd[2];
    if (width > max_w) width = max_w;
    if (height > max_h) height = max_h;
    int top = w->guest[0], left = w->guest[1];
    int min_top = a[0] + wd[0], min_left = a[1] + wd[1];
    if (top + height + wd[2] > a[2]) top = a[2] - wd[2] - height;
    if (left + width + wd[3] > a[3]) left = a[3] - wd[3] - width;
    if (top < min_top) top = min_top;
    if (left < min_left) left = min_left;
    out[0] = (int16_t)top;
    out[1] = (int16_t)left;
    out[2] = (int16_t)(top + height);
    out[3] = (int16_t)(left + width);
}

static void ideal_state(struct cwindow *w, int width, int height, int16_t out[4])
{
    uint32_t event = carbon_event_create(kEventClassWindow, kEventWindowGetIdealStandardState, nil);
    float size[2] = {width, height}, rect[4];
    carbon_event_set_param(event, kEventParamDirectObject, typeWindowRef, 4, &w->ref);
    carbon_event_set_param(event, kEventParamDimensions, typeHISize, sizeof(size), size);
    if (carbon_send(event, w->target, 0) == noErr && carbon_event_get_param(event, kEventParamBounds, typeHIRect, sizeof(rect), rect)) {
        out[0] = (int16_t)lroundf(rect[1]);
        out[1] = (int16_t)lroundf(rect[0]);
        out[2] = (int16_t)lroundf(rect[1] + rect[3]);
        out[3] = (int16_t)lroundf(rect[0] + rect[2]);
    } else {
        ideal_standard(w, width, height, out);
    }
    carbon_event_release(event);
}

static void zoom_ideal(struct cwindow *w, int part, int width, int height)
{
    if (part == inZoomOut) {
        int16_t standard[4];
        ideal_state(w, width, height, standard);
        memcpy(w->ideal_user_state, w->guest, 8);
        w->has_ideal_user_state = 1;
        memcpy(w->standard_state, standard, 8);
        w->has_standard_state = 1;
        zoom_to(w, part, 0, standard);
    } else {
        if (w->has_ideal_user_state) memcpy(w->user_state, w->ideal_user_state, 8);
        zoom_to(w, part, 0, NULL);
    }
}

BRIDGE(b_ZoomWindowIdeal)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (w) zoom_ideal(w, (int16_t)A(c, 1), (int16_t)gr16(A(c, 2) + 2), (int16_t)gr16(A(c, 2)));
    R32(c, w ? noErr : (uint32_t)errInvalidWindowRef);
}

BRIDGE(b_GetWindowStandardState)
{
    struct cwindow *w = carbon_window(A(c, 0));
    int16_t r[4] = {0, 0, 0, 0};
    if (w) standard_state(w, r);
    write_rect(A(c, 1), r);
    R32(c, A(c, 1));
}

BRIDGE(b_SetWindowStandardState)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w || !A(c, 1)) return;
    read_rect(A(c, 1), w->standard_state);
    w->has_standard_state = 1;
}

BRIDGE(b_GetWindowUserState)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (w) write_rect(A(c, 1), w->user_state);
    R32(c, A(c, 1));
}

BRIDGE(b_SetWindowUserState)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (w && A(c, 1)) read_rect(A(c, 1), w->user_state);
}

BRIDGE(b_GetWindowIdealUserState)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    write_rect(A(c, 1), w->has_ideal_user_state ? w->ideal_user_state : w->guest);
    R32(c, noErr);
}

BRIDGE(b_SetWindowIdealUserState)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    if (A(c, 1)) {
        read_rect(A(c, 1), w->ideal_user_state);
        w->has_ideal_user_state = 1;
    }
    R32(c, noErr);
}

static void space_offset(struct cwindow *w, uint32_t space, double *dh, double *dv)
{
    *dh = *dv = 0;
    if (space == kHICoordSpaceWindow) {
        double left, top;
        carbon_window_structure_origin(w, &left, &top);
        *dh = -left;
        *dv = -top;
    }
}

BRIDGE(b_HIWindowGetIdealUserState)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    const int16_t *r = w->has_ideal_user_state ? w->ideal_user_state : w->guest;
    double dh, dv;
    space_offset(w, A(c, 1), &dh, &dv);
    hi_rect_out(A(c, 2), r[1] + dh, r[0] + dv, r[3] - r[1], r[2] - r[0]);
    R32(c, noErr);
}

BRIDGE(b_HIWindowSetIdealUserState)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    float f[4];
    memcpy(f, AP(c, 2), 16);
    double dh, dv;
    space_offset(w, A(c, 1), &dh, &dv);
    w->ideal_user_state[0] = (int16_t)lround(f[1] - dv);
    w->ideal_user_state[1] = (int16_t)lround(f[0] - dh);
    w->ideal_user_state[2] = (int16_t)lround(f[1] - dv + f[3]);
    w->ideal_user_state[3] = (int16_t)lround(f[0] - dh + f[2]);
    w->has_ideal_user_state = 1;
    R32(c, noErr);
}

BRIDGE(b_IsWindowInStandardState)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, 0);
        return;
    }
    int16_t r[4];
    if (A(c, 1)) ideal_state(w, (int16_t)gr16(A(c, 1) + 2), (int16_t)gr16(A(c, 1)), r);
    else standard_state(w, r);
    if (A(c, 2)) write_rect(A(c, 2), r);
    R32(c, !memcmp(r, w->guest, 8));
}

BRIDGE(b_HIWindowIsInStandardState)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, 0);
        return;
    }
    int16_t r[4];
    if (A(c, 1)) {
        float f[2];
        memcpy(f, AP(c, 1), 8);
        ideal_state(w, (int16_t)lround(f[0]), (int16_t)lround(f[1]), r);
    } else {
        standard_state(w, r);
    }
    double dh, dv;
    space_offset(w, A(c, 2), &dh, &dv);
    hi_rect_out(A(c, 3), r[1] + dh, r[0] + dv, r[3] - r[1], r[2] - r[0]);
    R32(c, !memcmp(r, w->guest, 8));
}

static void port_local(uint32_t port, double *h, double *v);

static long drag_region(double sh, double sv, uint32_t limit_rect, uint32_t slop_rect, int16_t axis, uint32_t action)
{
    int16_t limit[4], slop[4];
    if (limit_rect) read_rect(limit_rect, limit);
    if (slop_rect) read_rect(slop_rect, slop);
    struct track_event t;
    int dh = 0, dv = 0;
    for (;;) {
        if (action) cpu_call(action, NULL, 0);
        int kind = carbon_track_next(1, -1, 0, 0, &t);
        port_local(0, &t.h, &t.v);
        double ph = t.h, pv = t.v;
        if (limit_rect) {
            ph = MAX(MIN(ph, limit[3] - 1), limit[1]);
            pv = MAX(MIN(pv, limit[2] - 1), limit[0]);
        }
        dh = axis == vAxisOnly ? 0 : (int)lround(ph - sh);
        dv = axis == hAxisOnly ? 0 : (int)lround(pv - sv);
        if (kind == TRACK_UP || kind == TRACK_RELEASED) break;
    }
    if (slop_rect && !pt_in(slop, t.h, t.v) && !(limit_rect && pt_in(limit, t.h, t.v))) return (long)0x80008000u;
    return (long)((uint32_t)(uint16_t)(int16_t)dv << 16 | (uint16_t)(int16_t)dh);
}

BRIDGE(b_DragGrayRgn)
{
    double h, v;
    point_arg(A(c, 1), &h, &v);
    R32(c, (uint32_t)drag_region(h, v, A(c, 2), A(c, 3), (int16_t)A(c, 4), A(c, 5)));
}

BRIDGE(b_PinRect)
{
    int16_t r[4];
    read_rect(A(c, 0), r);
    double h, v;
    point_arg(A(c, 1), &h, &v);
    int ph = (int)h, pv = (int)v;
    if (ph < r[1]) ph = r[1];
    else if (ph > r[3]) ph = r[3] - 1;
    if (pv < r[0]) pv = r[0];
    else if (pv > r[2]) pv = r[2] - 1;
    R32(c, (uint32_t)((uint16_t)(int16_t)pv) << 16 | (uint16_t)(int16_t)ph);
}

static void port_local(uint32_t port, double *h, double *v)
{
    if (port == 0xFFFFFFFFu) return;
    if (!port) port = qt_raw_port();
    int dh = 0, dv = 0;
    extern void qd_global_offset(uint32_t port, int *dh, int *dv);
    qd_global_offset(port, &dh, &dv);
    *h -= dh;
    *v -= dv;
}

static uint32_t tracking_result(int kind)
{
    switch (kind) {
    case TRACK_DOWN: return kMouseTrackingMouseDown;
    case TRACK_UP: return kMouseTrackingMouseUp;
    case TRACK_DRAGGED: return kMouseTrackingMouseDragged;
    case TRACK_MOVED: return kMouseTrackingMouseMoved;
    case TRACK_MODIFIERS: return kMouseTrackingKeyModifiersChanged;
    case TRACK_CANCEL: return kMouseTrackingUserCancelled;
    default: return kMouseTrackingTimedOut;
    }
}

static void store_point(uint32_t out, uint32_t port, double h, double v)
{
    port_local(port, &h, &v);
    if (out) {
        gw16(out, (uint16_t)(int16_t)lround(v));
        gw16(out + 2, (uint16_t)(int16_t)lround(h));
    }
}

BRIDGE(b_TrackMouseLocation)
{
    struct track_event t;
    carbon_track_next(0, -1, 0, 1, &t);
    store_point(A(c, 1), A(c, 0), t.h, t.v);
    if (A(c, 2)) gw16(A(c, 2), (uint16_t)tracking_result(t.kind));
    R32(c, noErr);
}

BRIDGE(b_TrackMouseLocationWithOptions)
{
    struct track_event t;
    double timeout = AD(c, 2);
    int keep = (A(c, 1) & kTrackMouseLocationOptionDontConsumeMouseUp) != 0;
    carbon_track_next(0, timeout >= kEventDurationForever && timeout > 0 ? timeout : (timeout < 0 ? -1 : timeout), keep, 1, &t);
    store_point(A(c, 4), A(c, 0), t.h, t.v);
    if (A(c, 5)) gw32(A(c, 5), t.modifiers);
    if (A(c, 6)) gw16(A(c, 6), (uint16_t)tracking_result(t.kind));
    R32(c, noErr);
}

BRIDGE(b_TrackMouseRegion)
{
    struct qrgn *area = wm_rgn_new();
    wm_rgn_read(A(c, 1), area);
    int was_in = A(c, 2) ? gr8(A(c, 2)) != 0 : 0;
    uint32_t result = kMouseTrackingTimedOut;
    struct track_event t = {0};
    for (int first = 1;; first = 0) {
        int kind = first ? TRACK_MOVED : carbon_track_next(0, -1, 0, 1, &t);
        double h = first ? carbon_input_state()->h : t.h, v = first ? carbon_input_state()->v : t.v;
        port_local(A(c, 0), &h, &v);
        int in = wm_rgn_contains(area, (int)floor(v), (int)floor(h));
        if (kind == TRACK_DOWN || kind == TRACK_UP || kind == TRACK_CANCEL || kind == TRACK_MODIFIERS) {
            result = tracking_result(kind);
            was_in = in;
            break;
        }
        if (in != was_in) {
            result = in ? kMouseTrackingMouseEntered : kMouseTrackingMouseExited;
            was_in = in;
            break;
        }
    }
    wm_rgn_free(area);
    if (A(c, 2)) gw8(A(c, 2), (uint8_t)was_in);
    if (A(c, 3)) gw16(A(c, 3), (uint16_t)result);
    R32(c, noErr);
}

BRIDGE(b_HIMouseTrackingGetParameters)
{
    int sticky = A(c, 0) == kMouseParamsSticky;
    if (!sticky && A(c, 0) != kMouseParamsDragInitiation) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (A(c, 1)) {
        double t = sticky ? 20.0 / 60.0 : 0;
        memcpy(AP(c, 1), &t, 8);
    }
    if (A(c, 2)) {
        float size[2] = {sticky ? 6 : 4, sticky ? 6 : 4};
        memcpy(AP(c, 2), size, 8);
    }
    R32(c, noErr);
}

struct tracking_region {
    uint32_t magic;
    uint32_t ref;
    uint32_t window;
    struct qrgn *area;
    int global;
    uint32_t signature;
    int32_t id;
    uint32_t refcon;
    uint32_t target;
    int refs;
    int enabled;
    int inside;
    struct tracking_region *next;
};

static struct tracking_region *tracking_regions;

static struct tracking_region *tracking_for(uint32_t ref)
{
    if (!handle_is(ref)) return NULL;
    struct tracking_region *r = handle_host(ref);
    if (!r || cf_is_tagged(r) || r->magic != 0x54524b52) return NULL;
    return r->refs > 0 ? r : NULL;
}

static void tracking_clip(struct cwindow *w, struct tracking_region *r, uint32_t clip)
{
    if (clip) {
        struct qrgn *k = wm_rgn_new();
        wm_rgn_read(clip, k);
        wm_rgn_sect(r->area, k);
        wm_rgn_free(k);
    }
    int16_t bound[4];
    if (r->global) structure_rect(w, bound);
    else content_local_rect(w, bound);
    wm_rgn_sect_rect(r->area, bound);
}

static void release_tracking(struct tracking_region *r)
{
    if (--r->refs > 0) return;
    r->refs = 0;
    wm_rgn_free(r->area);
    r->area = NULL;
    for (struct tracking_region **link = &tracking_regions; *link; link = &(*link)->next) {
        if (*link == r) {
            *link = r->next;
            break;
        }
    }
}

BRIDGE(b_CreateMouseTrackingRegion)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w || !A(c, 1)) {
        R32(c, (uint32_t)(w ? paramErr : errInvalidWindowRef));
        return;
    }
    struct tracking_region *r = calloc(1, sizeof(*r));
    r->magic = 0x54524b52;
    r->window = w->ref;
    r->area = wm_rgn_new();
    wm_rgn_read(A(c, 1), r->area);
    r->global = A(c, 3) == 1;
    tracking_clip(w, r, A(c, 2));
    r->signature = A(c, 4);
    r->id = (int32_t)A(c, 5);
    r->refcon = A(c, 6);
    r->target = A(c, 7);
    r->refs = 1;
    r->enabled = 1;
    r->ref = handle_for_opaque(r);
    r->next = tracking_regions;
    tracking_regions = r;
    if (A(c, 8)) gw32(A(c, 8), r->ref);
    R32(c, noErr);
}

#define TRACKING_ARG(name)                                    \
    struct tracking_region *name = tracking_for(A(c, 0));     \
    if (!name) {                                              \
        R32(c, (uint32_t)paramErr);                           \
        return;                                               \
    }

BRIDGE(b_ReleaseMouseTrackingRegion)
{
    TRACKING_ARG(r);
    release_tracking(r);
    R32(c, noErr);
}

BRIDGE(b_RetainMouseTrackingRegion)
{
    TRACKING_ARG(r);
    ++r->refs;
    R32(c, noErr);
}

BRIDGE(b_ChangeMouseTrackingRegion)
{
    TRACKING_ARG(r);
    struct cwindow *w = carbon_window(r->window);
    wm_rgn_read(A(c, 1), r->area);
    if (w) tracking_clip(w, r, A(c, 2));
    R32(c, noErr);
}

BRIDGE(b_ClipMouseTrackingRegion)
{
    TRACKING_ARG(r);
    struct qrgn *k = wm_rgn_new();
    wm_rgn_read(A(c, 1), k);
    wm_rgn_sect(r->area, k);
    wm_rgn_free(k);
    R32(c, noErr);
}

BRIDGE(b_GetMouseTrackingRegionID)
{
    TRACKING_ARG(r);
    if (A(c, 1)) {
        gw32(A(c, 1), r->signature);
        gw32(A(c, 1) + 4, (uint32_t)r->id);
    }
    R32(c, noErr);
}

BRIDGE(b_GetMouseTrackingRegionRefCon)
{
    TRACKING_ARG(r);
    if (A(c, 1)) gw32(A(c, 1), r->refcon);
    R32(c, noErr);
}

BRIDGE(b_MoveMouseTrackingRegion)
{
    TRACKING_ARG(r);
    wm_rgn_offset(r->area, (int16_t)A(c, 1), (int16_t)A(c, 2));
    struct cwindow *w = carbon_window(r->window);
    if (w) tracking_clip(w, r, A(c, 3));
    R32(c, noErr);
}

BRIDGE(b_SetMouseTrackingRegionEnabled)
{
    TRACKING_ARG(r);
    r->enabled = (uint8_t)A(c, 1) != 0;
    if (!r->enabled) r->inside = 0;
    R32(c, noErr);
}

static int each_window_region(uint32_t window, uint32_t signature, int op, int dh, int dv, uint32_t clip, int enable)
{
    struct cwindow *w = carbon_window(window);
    if (!w) return errInvalidWindowRef;
    for (struct tracking_region *r = tracking_regions, *next; r; r = next) {
        next = r->next;
        if (r->window != window || r->signature != signature) continue;
        if (op == 0) tracking_clip(w, r, clip);
        else if (op == 1) {
            wm_rgn_offset(r->area, dh, dv);
            tracking_clip(w, r, clip);
        } else if (op == 2) {
            r->enabled = enable;
        } else {
            r->refs = 1;
            release_tracking(r);
        }
    }
    return noErr;
}

BRIDGE(b_ClipWindowMouseTrackingRegions) { R32(c, (uint32_t)each_window_region(A(c, 0), A(c, 1), 0, 0, 0, A(c, 2), 0)); }
BRIDGE(b_MoveWindowMouseTrackingRegions)
{
    R32(c, (uint32_t)each_window_region(A(c, 0), A(c, 1), 1, (int16_t)A(c, 2), (int16_t)A(c, 3), A(c, 4), 0));
}
BRIDGE(b_SetWindowMouseTrackingRegionsEnabled)
{
    R32(c, (uint32_t)each_window_region(A(c, 0), A(c, 1), 2, 0, 0, 0, (uint8_t)A(c, 2) != 0));
}
BRIDGE(b_ReleaseWindowMouseTrackingRegions) { R32(c, (uint32_t)each_window_region(A(c, 0), A(c, 1), 3, 0, 0, 0, 0)); }

void carbon_track_regions(double h, double v)
{
    for (struct tracking_region *r = tracking_regions, *next; r; r = next) {
        next = r->next;
        struct cwindow *w = carbon_window(r->window);
        if (!w || !r->enabled || !r->area) continue;
        double lh = h, lv = v;
        if (!r->global) {
            lh -= w->guest[1];
            lv -= w->guest[0];
        }
        int in = w->visible && wm_rgn_contains(r->area, (int)floor(lv), (int)floor(lh));
        if (in == r->inside) continue;
        r->inside = in;
        uint32_t event = carbon_mouse_event(in ? kEventMouseEntered : kEventMouseExited, h, v, 0, carbon_input_state()->modifiers, 0);
        carbon_event_set_param(event, kEventParamMouseTrackingRef, typeMouseTrackingRef, 4, &r->ref);
        carbon_event_set_param(event, kEventParamWindowRef, typeWindowRef, 4, &w->ref);
        uint32_t target = r->target && carbon_target_valid(r->target) ? r->target : w->target;
        carbon_send(event, target, 0);
        carbon_event_release(event);
    }
}

static void release_definition(struct cwindow *w);

void carbon_window_release_extras(struct cwindow *w)
{
    release_definition(w);
    carbon_drag_toolbar_release_window(w);
    if (w->color_space) CGColorSpaceRelease(w->color_space);
    w->color_space = NULL;
    for (struct tracking_region *r = tracking_regions, *next; r; r = next) {
        next = r->next;
        if (r->window == w->ref) {
            r->refs = 1;
            release_tracking(r);
        }
    }
}

BRIDGE(b_GetWindowModality)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    uint32_t kind = modality_of(w);
    if (A(c, 1)) gw32(A(c, 1), kind);
    if (A(c, 2)) gw32(A(c, 2), kind == kWindowModalityWindowModal ? w->modal_parent : 0);
    R32(c, noErr);
}

BRIDGE(b_SetWindowModality)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    uint32_t kind = A(c, 1);
    if (kind > kWindowModalityWindowModal || (kind == kWindowModalityWindowModal && !carbon_window(A(c, 2)))) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    w->modality = kind == kWindowModalitySystemModal ? kWindowModalityAppModal : kind;
    w->modal_parent = kind == kWindowModalityWindowModal ? A(c, 2) : 0;
    R32(c, noErr);
}

BRIDGE(b_HIWindowIsDocumentModalTarget)
{
    struct cwindow *w = carbon_window(A(c, 0));
    uint32_t owner = 0;
    for (struct cwindow *k = window_list; w && k && !owner; k = k->next) {
        if (!k->disposed && k->modality == kWindowModalityWindowModal && k->modal_parent == w->ref) owner = k->ref;
    }
    if (A(c, 1)) gw32(A(c, 1), owner);
    R32(c, owner != 0);
}

static uint32_t modal_stack[64];
static int modal_depth;

BRIDGE(b_BeginAppModalStateForWindow)
{
    int32_t status = carbon_begin_app_modal(A(c, 0));
    if (status == noErr && modal_depth < 64) modal_stack[modal_depth++] = A(c, 0);
    R32(c, (uint32_t)status);
}

BRIDGE(b_EndAppModalStateForWindow)
{
    int32_t status = carbon_end_app_modal(A(c, 0));
    if (status == noErr) {
        for (int k = modal_depth - 1; k >= 0; --k) {
            if (modal_stack[k] == A(c, 0)) {
                memmove(modal_stack + k, modal_stack + k + 1, (size_t)(modal_depth - k - 1) * sizeof(*modal_stack));
                --modal_depth;
                break;
            }
        }
    }
    R32(c, (uint32_t)status);
}

BRIDGE(b_GetWindowActivationScope)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (A(c, 1)) gw32(A(c, 1), w ? w->activation_scope : 0);
    R32(c, w ? noErr : (uint32_t)errInvalidWindowRef);
}

BRIDGE(b_SetWindowActivationScope)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    if (A(c, 1) > kWindowActivationScopeAll) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    w->activation_scope = A(c, 1);
    R32(c, noErr);
}

/* not in any header: whether the toolbox may move the window among the others by itself */
BRIDGE(b_SetWindowCGOrderingEnabled) { R32(c, carbon_window(A(c, 0)) ? noErr : (uint32_t)errInvalidWindowRef); }

static uint32_t effective_focus(int modal)
{
    for (int k = modal_depth - 1; modal && k >= 0; --k) {
        if (carbon_window(modal_stack[k])) return modal_stack[k];
    }
    for (struct cwindow *s = window_list; modal && s; s = s->next) {
        if (!s->disposed && s->visible && s->sheet_shown && s->sheet_parent == carbon_focus_window()) return s->ref;
    }
    return carbon_focus_window();
}

BRIDGE(b_HIApplicationGetFocus) { R32(c, effective_focus((uint8_t)A(c, 0))); }

BRIDGE(b_HIWindowShowsFocus)
{
    struct cwindow *w = carbon_window(A(c, 0));
    R32(c, w && (w->ref == effective_focus(0) || w->ref == effective_focus(1)));
}

BRIDGE(b_GetWindowDefaultButton)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (A(c, 1)) gw32(A(c, 1), w ? w->default_button : 0);
    R32(c, w ? noErr : (uint32_t)errInvalidWindowRef);
}

BRIDGE(b_SetWindowDefaultButton)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (w) {
        if (w->default_button != A(c, 1)) ctl_show_default(w->default_button, 0);
        w->default_button = A(c, 1);
        ctl_show_default(w->default_button, 1);
    }
    R32(c, w ? noErr : (uint32_t)errInvalidWindowRef);
}

BRIDGE(b_GetWindowCancelButton)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (A(c, 1)) gw32(A(c, 1), w ? w->cancel_button : 0);
    R32(c, w ? noErr : (uint32_t)errInvalidWindowRef);
}

BRIDGE(b_SetWindowCancelButton)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (w) w->cancel_button = A(c, 1);
    R32(c, w ? noErr : (uint32_t)errInvalidWindowRef);
}

static void click_button(struct cwindow *w, uint32_t control)
{
    struct cview *nib = nib_view(control);
    if (nib) {
        if ([nib->ns isKindOfClass:[NSButton class]]) ctl_nib_appkit_click(control, (uint32_t)[(NSButton *)nib->ns tag], w->ref);
        return;
    }
    struct hiobject *o = ctl_live(control);
    if (!o) return;
    ctl_simulate_click(o, kControlButtonPart, 0, NULL);
}

int32_t carbon_standard_key(struct cwindow *w, uint32_t event)
{
    if (carbon_event_kind(event) != kEventRawKeyDown) return eventNotHandledErr;
    uint8_t ch = 0;
    uint32_t modifiers = 0;
    carbon_event_get_param(event, kEventParamKeyMacCharCodes, typeChar, 1, &ch);
    carbon_event_get_param(event, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
    if ((ch == '\r' || ch == 3) && w->default_button) {
        click_button(w, w->default_button);
        return noErr;
    }
    if ((ch == 0x1B || (ch == '.' && (modifiers & cmdKey))) && w->cancel_button) {
        click_button(w, w->cancel_button);
        return noErr;
    }
    if (ch == '\t' && w->root_view && !(modifiers & (cmdKey | optionKey | controlKey)) &&
        ctl_advance_focus(w->root_view, (modifiers & shiftKey) != 0, 0, 1) == noErr)
        return noErr;
    return eventNotHandledErr;
}

static int floaters_hidden;

static void set_latent(struct cwindow *w, int hidden)
{
    if (hidden && w->visible) {
        send_hiding(w);
        w->latent_hidden = 1;
    } else if (!hidden && w->latent_hidden) {
        w->latent_hidden = 0;
        show_window(w, 0);
    }
}

static void set_floaters(int hidden)
{
    floaters_hidden = hidden;
    for (struct cwindow *w = window_list; w; w = w->next) {
        if (!w->disposed && class_group_index(w->window_class) == GROUP_FLOATING) set_latent(w, hidden);
    }
}

static void suspend_floaters(int suspended)
{
    for (struct cwindow *w = window_list; w; w = w->next) {
        if (!w->disposed && (w->attributes & kWindowHideOnSuspendAttribute) && !floaters_hidden) set_latent(w, suspended);
    }
}

BRIDGE(b_HideFloatingWindows)
{
    set_floaters(1);
    R32(c, noErr);
}

BRIDGE(b_ShowFloatingWindows)
{
    set_floaters(0);
    R32(c, noErr);
}

BRIDGE(b_AreFloatingWindowsVisible) { R32(c, !floaters_hidden); }

BRIDGE(b_IsWindowLatentVisible)
{
    struct cwindow *w = carbon_window(A(c, 0));
    uint32_t flags = 0;
    if (w && !w->visible) {
        if (w->latent_hidden && floaters_hidden) flags |= kWindowLatentVisibleFloater;
        if (w->latent_hidden && !floaters_hidden) flags |= kWindowLatentVisibleSuspend;
    }
    if (w && w->collapsed) flags |= kWindowLatentVisibleCollapsedOwner;
    if (A(c, 1)) gw32(A(c, 1), flags);
    R32(c, w && w->visible && !w->collapsed);
}

static void collapse_all(int collapse, uint64_t having)
{
    struct cwindow **order;
    int n = window_order(&order), kept = 0;
    uint32_t *refs = calloc((size_t)n + 1, sizeof(*refs));
    for (int k = n - 1; k >= 0; --k) {
        struct cwindow *w = order[k];
        if (w->visible && w->collapsed != collapse && w->window_class == kDocumentWindowClass && (w->attributes & having) == having) refs[kept++] = w->ref;
    }
    free(order);
    for (int k = 0; k < kept; ++k) {
        struct cwindow *w = carbon_window(refs[k]);
        if (w && collapse) carbon_send_window_event(refs[k], kEventWindowCollapsing);
        else if (w) collapse_window(w, 0);
    }
    for (int k = 0; collapse && k < kept; ++k) {
        struct cwindow *w = carbon_window(refs[k]);
        if (!w) continue;
        w->collapsed = 1;
        host_collapse(w);
        carbon_send_window_event(refs[k], kEventWindowCollapsed);
    }
    struct cwindow *active = carbon_window(active_window);
    if (active && active->collapsed) collapsed_inactive(active);
    free(refs);
}

BRIDGE(b_CollapseAllWindows)
{
    collapse_all((uint8_t)A(c, 0) != 0, 0);
    R32(c, noErr);
}

static void zoom_by_command(struct cwindow *w)
{
    uint32_t event = carbon_event_create(kEventClassWindow, kEventWindowZoom, nil);
    int16_t code = in_standard_state(w) ? inZoomIn : inZoomOut;
    carbon_event_set_param(event, kEventParamDirectObject, typeWindowRef, 4, &w->ref);
    carbon_event_set_param(event, kEventParamWindowPartCode, typeWindowPartCode, 2, &code);
    carbon_send(event, w->target, 0);
    carbon_event_release(event);
}

static void rotate_windows(struct cwindow *from, int back)
{
    struct cwindow *before = NULL, *first = NULL, *last = NULL, *after = NULL;
    int passed = 0;
    for (struct cwindow *w = window_list; w; w = w->next) {
        if (w == from) {
            passed = 1;
            continue;
        }
        if (w->disposed || !activatable(w)) continue;
        if (!first) first = w;
        if (!passed) before = w;
        else if (!after) after = w;
        last = w;
    }
    struct cwindow *to = back ? before ? before : last : after ? after : first;
    if (to) carbon_window_select(to);
}

static void arrange_windows(void)
{
    struct cwindow **order;
    int16_t area[4];
    int n = window_order(&order), at = 0;
    uint32_t *refs = calloc((size_t)n + 1, sizeof(*refs));
    available_bounds(area);
    for (int k = n - 1; k >= 0; --k)
        if (order[k]->visible && order[k]->window_class == kDocumentWindowClass) refs[at++] = order[k]->ref;
    free(order);
    for (int k = 0; k < at; ++k) {
        struct cwindow *w = carbon_window(refs[k]);
        if (!w) continue;
        int16_t left = (int16_t)(area[1] + 10 * k), top = (int16_t)(area[0] + 22 + 32 * k);
        int16_t r[4] = {top, left, (int16_t)(top + w->guest[2] - w->guest[0]), (int16_t)(left + w->guest[3] - w->guest[1])};
        move_content_bounds(w, r, 0, 0);
    }
    free(refs);
}

/* The commands of the standard Window menu that go to one window. */
static int32_t window_command(struct cwindow *w, uint32_t command)
{
    if (!w) return eventNotHandledErr;
    switch (command) {
    case kHICommandZoomWindow:
        if (!(w->attributes & kWindowFullZoomAttribute)) return eventNotHandledErr;
        zoom_by_command(w);
        return noErr;
    case kHICommandMinimizeWindow:
        if (!(w->attributes & kWindowCollapseBoxAttribute)) return eventNotHandledErr;
        carbon_send_window_event(w->ref, kEventWindowCollapse);
        return noErr;
    case kHICommandRotateWindowsForward:
    case kHICommandRotateWindowsBackward:
        rotate_windows(w, command == kHICommandRotateWindowsBackward);
        return noErr;
    default:
        return eventNotHandledErr;
    }
}

int32_t carbon_window_menu_command(uint32_t command)
{
    switch (command) {
    case kHICommandMinimizeAll:
        collapse_all(1, kWindowCollapseBoxAttribute);
        return noErr;
    case kHICommandArrangeInFront:
        arrange_windows();
        return noErr;
    case kHICommandBringAllToFront:
        if (!s32_headless()) [NSApp arrangeInFront:nil];
        return noErr;
    default:
        return window_command(carbon_window(active_window), command);
    }
}

static int32_t send_three(uint32_t kind, struct cwindow *sheet, struct cwindow *parent)
{
    int32_t status = noErr;
    uint32_t targets[3] = {sheet->target, parent ? parent->target : 0, carbon_application_target()};
    for (int k = 0; k < 3; ++k) {
        if (!targets[k]) continue;
        uint32_t event = carbon_event_create(kEventClassWindow, kind, nil);
        carbon_event_set_param(event, kEventParamDirectObject, typeWindowRef, 4, &sheet->ref);
        int32_t result = carbon_send(event, targets[k], kEventTargetDontPropagate);
        carbon_event_release(event);
        if (result == userCanceledErr) status = userCanceledErr;
    }
    return status;
}

BRIDGE(b_ShowSheetWindow)
{
    struct cwindow *sheet = carbon_window(A(c, 0)), *parent = carbon_window(A(c, 1));
    if (!sheet || !parent || (sheet->window_class != kSheetWindowClass && sheet->window_class != kSheetAlertWindowClass) ||
        !parent->visible || parent->sheet || sheet->sheet_shown) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (send_three(kEventWindowSheetOpening, sheet, parent) == userCanceledErr) {
        R32(c, (uint32_t)userCanceledErr);
        return;
    }
    hiobject_retain(parent->obj);
    sheet->sheet_parent = parent->ref;
    sheet->sheet_shown = 1;
    parent->sheet = sheet->ref;
    int width = sheet->guest[3] - sheet->guest[1], height = sheet->guest[2] - sheet->guest[0];
    int left = parent->guest[1] + ((parent->guest[3] - parent->guest[1]) - width) / 2;
    int16_t r[4] = {parent->guest[0], (int16_t)left, (int16_t)(parent->guest[0] + height), (int16_t)(left + width)};
    set_content_bounds(sheet, r, 0);
    sheet->modality = kWindowModalityWindowModal;
    sheet->modal_parent = parent->ref;
    if (parent->group) place_in_group(sheet, parent->group, group_index_of(parent->group, parent));
    if (parent->ref == carbon_active_window()) send_activation(parent, 0);
    show_window(sheet, 1);
    if (!s32_headless() && parent->ns && sheet->ns) [parent->ns beginSheet:sheet->ns completionHandler:nil];
    send_three(kEventWindowSheetOpened, sheet, parent);
    R32(c, noErr);
}

static void detach_sheet(struct cwindow *sheet)
{
    struct cwindow *parent = carbon_window(sheet->sheet_parent);
    if (parent && parent->sheet == sheet->ref) parent->sheet = 0;
    sheet->sheet_shown = 0;
    sheet->modality = kWindowModalityNone;
    sheet->modal_parent = 0;
    place_in_group(sheet, carbon_class_group(sheet->window_class), 0);
    if (parent) hiobject_release(parent->obj);
}

BRIDGE(b_HideSheetWindow)
{
    struct cwindow *sheet = carbon_window(A(c, 0));
    if (!sheet || !sheet->sheet_shown) {
        int is_sheet = sheet && (sheet->window_class == kSheetWindowClass || sheet->window_class == kSheetAlertWindowClass);
        R32(c, (uint32_t)(!sheet ? errInvalidWindowRef : is_sheet ? paramErr : noErr));
        return;
    }
    struct cwindow *parent = carbon_window(sheet->sheet_parent);
    if (send_three(kEventWindowSheetClosing, sheet, parent) == userCanceledErr) {
        R32(c, (uint32_t)userCanceledErr);
        return;
    }
    if (!s32_headless() && parent && parent->ns && sheet->ns && [sheet->ns isSheet]) [parent->ns endSheet:sheet->ns];
    hide_window(sheet);
    send_three(kEventWindowSheetClosed, sheet, parent);
    detach_sheet(sheet);
    if (parent && parent->ref == carbon_active_window()) send_activation(parent, 1);
    R32(c, noErr);
}

BRIDGE(b_DetachSheetWindow)
{
    struct cwindow *sheet = carbon_window(A(c, 0));
    if (!sheet || !sheet->sheet_shown) {
        R32(c, (uint32_t)(sheet ? paramErr : errInvalidWindowRef));
        return;
    }
    detach_sheet(sheet);
    sheet->sheet_parent = 0;
    R32(c, noErr);
}

BRIDGE(b_GetSheetWindowParent)
{
    struct cwindow *sheet = carbon_window(A(c, 0));
    if (!sheet) {
        if (A(c, 1)) gw32(A(c, 1), 0);
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (A(c, 1)) gw32(A(c, 1), sheet->sheet_shown && carbon_window(sheet->sheet_parent) ? sheet->sheet_parent : 0);
    R32(c, noErr);
}

static int is_drawer(struct cwindow *w) { return w && w->window_class == kDrawerWindowClass; }

static int opposite_edge(int edge)
{
    switch (edge) {
    case kWindowEdgeLeft: return kWindowEdgeRight;
    case kWindowEdgeRight: return kWindowEdgeLeft;
    case kWindowEdgeTop: return kWindowEdgeBottom;
    default: return kWindowEdgeTop;
    }
}

static int drawer_depth(int depth, int along) { return MIN(MAX(depth + 2 * DRAWER_FRAME, along / 2), along); }

static int drawer_edge_fits(struct cwindow *d, struct cwindow *p, int edge)
{
    int16_t a[4], whole[4];
    available_bounds(a);
    structure_rect(p, whole);
    int width = drawer_depth(d->guest[3] - d->guest[1], p->guest[3] - p->guest[1]) - DRAWER_FRAME;
    int height = drawer_depth(d->guest[2] - d->guest[0], p->guest[2] - p->guest[0]) - DRAWER_FRAME;
    switch (edge) {
    case kWindowEdgeLeft: return p->guest[1] - width >= a[1];
    case kWindowEdgeRight: return p->guest[3] + width <= a[3];
    case kWindowEdgeTop: return whole[0] - height >= a[0];
    case kWindowEdgeBottom: return p->guest[2] + height <= a[2];
    default: return 0;
    }
}

static void place_drawer(struct cwindow *d, struct cwindow *p, int edge)
{
    int lead = (int)d->drawer_offsets[0], trail = (int)d->drawer_offsets[1];
    int width = drawer_depth(d->guest[3] - d->guest[1], p->guest[3] - p->guest[1]);
    int height = drawer_depth(d->guest[2] - d->guest[0], p->guest[2] - p->guest[0]);
    int s[4];
    if (edge == kWindowEdgeLeft || edge == kWindowEdgeRight) {
        s[0] = p->guest[0] + lead;
        s[2] = p->guest[2] - trail;
        s[1] = edge == kWindowEdgeLeft ? p->guest[1] - width + DRAWER_FRAME : p->guest[3] - DRAWER_FRAME;
        s[3] = s[1] + width;
    } else {
        s[1] = p->guest[1] + lead;
        s[3] = p->guest[3] - trail;
        int16_t whole[4];
        structure_rect(p, whole);
        s[0] = edge == kWindowEdgeTop ? whole[0] - height + DRAWER_FRAME : p->guest[2] - DRAWER_FRAME;
        s[2] = s[0] + height;
    }
    int16_t r[4] = {(int16_t)(s[0] + DRAWER_FRAME), (int16_t)(s[1] + DRAWER_FRAME), (int16_t)(s[2] - DRAWER_FRAME),
                    (int16_t)(s[3] - DRAWER_FRAME)};
    set_content_bounds(d, r, 0);
}

static int32_t drawer_open_now(struct cwindow *d, int edge)
{
    struct cwindow *p = carbon_window(d->drawer_parent);
    if (!p) return paramErr;
    if (send_three(kEventWindowDrawerOpening, d, p) == userCanceledErr) return userCanceledErr;
    d->drawer_state = kWindowDrawerOpening;
    if (edge == kWindowEdgeDefault) edge = d->drawer_preferred_edge ? d->drawer_preferred_edge : kWindowEdgeRight;
    if (!drawer_edge_fits(d, p, edge) && drawer_edge_fits(d, p, opposite_edge(edge))) edge = opposite_edge(edge);
    d->drawer_edge = edge;
    place_drawer(d, p, edge);
    show_window(d, 0);
    d->drawer_state = kWindowDrawerOpen;
    send_three(kEventWindowDrawerOpened, d, p);
    return noErr;
}

static int32_t drawer_close_now(struct cwindow *d)
{
    struct cwindow *p = carbon_window(d->drawer_parent);
    if (send_three(kEventWindowDrawerClosing, d, p) == userCanceledErr) return userCanceledErr;
    d->drawer_state = kWindowDrawerClosing;
    hide_window(d);
    d->drawer_state = kWindowDrawerClosed;
    send_three(kEventWindowDrawerClosed, d, p);
    return noErr;
}

static void later(void (^block)(void))
{
    CFRunLoopTimerRef timer = CFRunLoopTimerCreateWithHandler(NULL, CFAbsoluteTimeGetCurrent(), 0, 0, 0, ^(CFRunLoopTimerRef t) {
        block();
        CFRunLoopTimerInvalidate(t);
    });
    CFRunLoopAddTimer(CFRunLoopGetMain(), timer, kCFRunLoopCommonModes);
    CFRelease(timer);
}

BRIDGE(b_OpenDrawer)
{
    struct cwindow *d = carbon_window(A(c, 0));
    if (!is_drawer(d) || !carbon_window(d->drawer_parent)) {
        R32(c, (uint32_t)(is_drawer(d) ? paramErr : errInvalidWindowRef));
        return;
    }
    int edge = (int)A(c, 1);
    if ((uint8_t)A(c, 2)) {
        uint32_t ref = d->ref;
        d->drawer_state = kWindowDrawerOpening;
        later(^{
            struct cwindow *now = carbon_window(ref);
            if (now) drawer_open_now(now, edge);
        });
        R32(c, noErr);
        return;
    }
    R32(c, (uint32_t)drawer_open_now(d, edge));
}

BRIDGE(b_CloseDrawer)
{
    struct cwindow *d = carbon_window(A(c, 0));
    if (!is_drawer(d) || !carbon_window(d->drawer_parent)) {
        R32(c, (uint32_t)(is_drawer(d) ? paramErr : errInvalidWindowRef));
        return;
    }
    if ((uint8_t)A(c, 1)) {
        uint32_t ref = d->ref;
        d->drawer_state = kWindowDrawerClosing;
        later(^{
            struct cwindow *now = carbon_window(ref);
            if (now) drawer_close_now(now);
        });
        R32(c, noErr);
        return;
    }
    R32(c, (uint32_t)drawer_close_now(d));
}

BRIDGE(b_ToggleDrawer)
{
    struct cwindow *d = carbon_window(A(c, 0));
    if (!is_drawer(d) || !carbon_window(d->drawer_parent)) {
        R32(c, (uint32_t)(is_drawer(d) ? paramErr : errInvalidWindowRef));
        return;
    }
    uint32_t ref = d->ref;
    int open = d->drawer_state == kWindowDrawerOpen || d->drawer_state == kWindowDrawerOpening;
    d->drawer_state = open ? kWindowDrawerClosing : kWindowDrawerOpening;
    later(^{
        struct cwindow *now = carbon_window(ref);
        if (!now) return;
        if (open) drawer_close_now(now);
        else drawer_open_now(now, kWindowEdgeDefault);
    });
    R32(c, noErr);
}

BRIDGE(b_GetDrawerState)
{
    struct cwindow *d = carbon_window(A(c, 0));
    R32(c, is_drawer(d) ? (uint32_t)(d->drawer_state ? d->drawer_state : kWindowDrawerClosed) : 0);
}

BRIDGE(b_GetDrawerParent)
{
    struct cwindow *d = carbon_window(A(c, 0));
    R32(c, is_drawer(d) && carbon_window(d->drawer_parent) ? d->drawer_parent : 0);
}

BRIDGE(b_SetDrawerParent)
{
    struct cwindow *d = carbon_window(A(c, 0));
    if (!is_drawer(d) || (A(c, 1) && !carbon_window(A(c, 1)))) {
        R32(c, (uint32_t)(is_drawer(d) ? paramErr : errInvalidWindowRef));
        return;
    }
    d->drawer_parent = A(c, 1);
    R32(c, noErr);
}

BRIDGE(b_GetDrawerPreferredEdge)
{
    struct cwindow *d = carbon_window(A(c, 0));
    R32(c, is_drawer(d) ? (uint32_t)d->drawer_preferred_edge : 0);
}

BRIDGE(b_SetDrawerPreferredEdge)
{
    struct cwindow *d = carbon_window(A(c, 0));
    if (!is_drawer(d)) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    d->drawer_preferred_edge = (int)A(c, 1);
    R32(c, noErr);
}

BRIDGE(b_GetDrawerCurrentEdge)
{
    struct cwindow *d = carbon_window(A(c, 0));
    R32(c, is_drawer(d) ? (uint32_t)(d->drawer_edge ? d->drawer_edge : d->drawer_preferred_edge) : 0);
}

BRIDGE(b_GetDrawerOffsets)
{
    struct cwindow *d = carbon_window(A(c, 0));
    if (!is_drawer(d)) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    if (A(c, 1)) memcpy(AP(c, 1), &d->drawer_offsets[0], 4);
    if (A(c, 2)) memcpy(AP(c, 2), &d->drawer_offsets[1], 4);
    R32(c, noErr);
}

BRIDGE(b_SetDrawerOffsets)
{
    struct cwindow *d = carbon_window(A(c, 0));
    if (!is_drawer(d)) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    d->drawer_offsets[0] = AF(c, 1);
    d->drawer_offsets[1] = AF(c, 2);
    R32(c, noErr);
}

BRIDGE(b_HIWindowCopyDrawers)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    CFMutableArrayRef list = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    for (struct cwindow *d = window_list; d; d = d->next) {
        if (!d->disposed && is_drawer(d) && d->drawer_parent == w->ref) CFArrayAppendValue(list, d->obj->ns);
    }
    if (A(c, 1)) gw32(A(c, 1), s32_cf_to_guest(list));
    R32(c, noErr);
}

static void send_transition(uint32_t kind, struct cwindow *w, uint32_t effect, uint32_t action, uint32_t user_data)
{
    uint32_t event = carbon_event_create(kEventClassWindow, kind, nil);
    carbon_event_set_param(event, kEventParamDirectObject, typeWindowRef, 4, &w->ref);
    carbon_event_set_param(event, kEventParamUserData, typeVoidPtr, 4, &user_data);
    carbon_event_set_param(event, kEventParamWindowTransitionAction, typeWindowTransitionAction, 4, &action);
    carbon_event_set_param(event, kEventParamWindowTransitionEffect, typeWindowTransitionEffect, 4, &effect);
    carbon_send(event, w->target, 0);
    carbon_event_release(event);
}

static int32_t transition(struct cwindow *w, struct cwindow *parent, uint32_t effect, uint32_t action, const int16_t *rect,
                          uint32_t user_data)
{
    if (effect != kWindowZoomTransitionEffect && effect != kWindowSheetTransitionEffect &&
        effect != kWindowSlideTransitionEffect && effect != kWindowFadeTransitionEffect &&
        effect != kWindowGenieTransitionEffect)
        return paramErr;
    if (action < kWindowShowTransitionAction || action > kWindowResizeTransitionAction) return paramErr;
    if (effect == kWindowSheetTransitionEffect) {
        if (!parent && action == kWindowShowTransitionAction) return errInvalidWindowRef;
        uint32_t fn = bridge_lookup(action == kWindowShowTransitionAction ? "_ShowSheetWindow" : "_HideSheetWindow");
        uint32_t args[2] = {w->ref, parent ? parent->ref : 0};
        return fn ? (int32_t)(uint32_t)cpu_call(fn, args, 2) : paramErr;
    }
    int fades = effect == kWindowFadeTransitionEffect || effect == kWindowGenieTransitionEffect;
    if (action == kWindowResizeTransitionAction && fades) return paramErr;
    uint32_t ref = w->ref;
    send_transition(kEventWindowTransitionStarted, w, effect, action, user_data);
    if (!carbon_window(ref)) return noErr;
    switch (action) {
    case kWindowShowTransitionAction:
        show_window(w, 1);
        break;
    case kWindowHideTransitionAction:
        hide_window(w);
        break;
    case kWindowMoveTransitionAction:
    case kWindowResizeTransitionAction:
        if (rect && (effect == kWindowSlideTransitionEffect || (action == kWindowResizeTransitionAction && !fades))) {
            int16_t wd[4], r[4];
            structure_widths(w, wd);
            for (int k = 0; k < 4; ++k) r[k] = (int16_t)(rect[k] + (k < 2 ? wd[k] : -wd[k]));
            set_content_bounds(w, r, 0);
        }
        break;
    }
    if (!carbon_window(ref)) return noErr;
    send_transition(kEventWindowTransitionCompleted, w, effect, action, user_data);
    return noErr;
}

BRIDGE(b_TransitionWindow)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    int16_t r[4];
    if (A(c, 3)) read_rect(A(c, 3), r);
    R32(c, (uint32_t)transition(w, NULL, A(c, 1), A(c, 2), A(c, 3) ? r : NULL, 0));
}

BRIDGE(b_TransitionWindowAndParent)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    int16_t r[4];
    if (A(c, 4)) read_rect(A(c, 4), r);
    R32(c, (uint32_t)transition(w, carbon_window(A(c, 1)), A(c, 2), A(c, 3), A(c, 4) ? r : NULL, 0));
}

BRIDGE(b_TransitionWindowWithOptions)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    uint32_t effect = A(c, 1), action = A(c, 2), options = A(c, 5);
    int16_t r[4] = {0, 0, 0, 0};
    int has_rect = A(c, 3) != 0;
    if (has_rect) {
        float f[4];
        memcpy(f, AP(c, 3), 16);
        r[0] = (int16_t)lround(f[1]);
        r[1] = (int16_t)lround(f[0]);
        r[2] = (int16_t)lround(f[1] + f[3]);
        r[3] = (int16_t)lround(f[0] + f[2]);
    }
    uint32_t parent = options ? gr32(options + 12) : 0, user = options ? gr32(options + 16) : 0;
    if ((uint8_t)A(c, 4)) {
        uint32_t ref = w->ref;
        int16_t r0 = r[0], r1 = r[1], r2 = r[2], r3 = r[3];
        later(^{
            struct cwindow *now = carbon_window(ref);
            int16_t copy[4] = {r0, r1, r2, r3};
            if (now) transition(now, carbon_window(parent), effect, action, has_rect ? copy : NULL, user);
        });
        R32(c, noErr);
        return;
    }
    R32(c, (uint32_t)transition(w, carbon_window(parent), effect, action, has_rect ? r : NULL, user));
}

int32_t carbon_standard_click(struct cwindow *w, uint32_t click, uint32_t kind)
{
    double h = 0, v = 0;
    carbon_event_get_point(click, kEventParamMouseLocation, &h, &v);
    uint32_t ref = w->ref;
    switch (kind) {
    case kEventWindowClickDragRgn:
        drag_window(w, h, v, NULL);
        return noErr;
    case kEventWindowClickResizeRgn:
        resize_window(w, h, v, NULL);
        return noErr;
    case kEventWindowClickCloseRgn:
        if (track_widget(w, h, v, inGoAway) && carbon_window(ref)) carbon_send_window_event(ref, kEventWindowClose);
        return noErr;
    case kEventWindowClickZoomRgn: {
        int part = in_standard_state(w) ? inZoomIn : inZoomOut;
        if (track_widget(w, h, v, part) && carbon_window(ref)) {
            uint32_t event = carbon_event_create(kEventClassWindow, kEventWindowZoom, nil);
            carbon_event_set_param(event, kEventParamDirectObject, typeWindowRef, 4, &ref);
            int16_t code = (int16_t)part;
            carbon_event_set_param(event, kEventParamWindowPartCode, typeWindowPartCode, 2, &code);
            carbon_send(event, w->target, 0);
            carbon_event_release(event);
        }
        return noErr;
    }
    case kEventWindowClickCollapseRgn:
        if (track_widget(w, h, v, inCollapseBox) && carbon_window(ref)) carbon_send_window_event(ref, kEventWindowCollapse);
        return noErr;
    case kEventWindowClickContentRgn: {
        int clicked = 0;
        int32_t click_status = ctl_window_content_click(w, click, &clicked);
        if (clicked) return click_status == eventNotHandledErr ? noErr : click_status;
        if (!carbon_window(ref)) return noErr;
        uint32_t handle = carbon_event_create(kEventClassWindow, kEventWindowHandleContentClick, nil);
        struct { uint32_t name, type, size; } names[] = {
            {kEventParamMouseLocation, typeHIPoint, 8}, {kEventParamWindowMouseLocation, typeHIPoint, 8},
            {kEventParamWindowPartCode, typeWindowPartCode, 2}, {kEventParamKeyModifiers, typeUInt32, 4},
            {kEventParamMouseButton, typeMouseButton, 2}, {kEventParamClickCount, typeUInt32, 4}};
        for (size_t k = 0; k < sizeof(names) / sizeof(names[0]); ++k) {
            uint8_t bytes[8];
            if (carbon_event_get_param(click, names[k].name, names[k].type, names[k].size, bytes))
                carbon_event_set_param(handle, names[k].name, names[k].type, names[k].size, bytes);
        }
        carbon_event_set_param(handle, kEventParamDirectObject, typeWindowRef, 4, &ref);
        carbon_event_set_param(handle, kEventParamWindowRef, typeWindowRef, 4, &ref);
        int32_t status = carbon_send(handle, w->target, 0);
        carbon_event_release(handle);
        return status;
    }
    default:
        return eventNotHandledErr;
    }
}

int32_t carbon_basic_zoom(struct cwindow *w)
{
    int16_t size[2], area[4], ideal[4];
    uint32_t ref = w->ref, event = carbon_event_create(kEventClassWindow, kEventWindowGetIdealSize, nil);
    carbon_event_set_param(event, kEventParamDirectObject, typeWindowRef, 4, &ref);
    if (carbon_send(event, w->target, 0) != noErr || !carbon_event_get_param(event, kEventParamDimensions, typeQDPoint, 4, size)) {
        available_bounds(area);
        size[0] = (int16_t)(area[2] - area[0]);
        size[1] = (int16_t)(area[3] - area[1]);
    }
    carbon_event_release(event);
    if (!carbon_window(ref)) return noErr;
    ideal_state(w, size[1], size[0], ideal);
    if (carbon_window(ref)) zoom_ideal(w, memcmp(ideal, w->guest, 8) ? inZoomOut : inZoomIn, size[1], size[0]);
    return noErr;
}


struct tclass {
    uint32_t magic;
    uint32_t ref;
    CFStringRef id;
    struct tclass *base;
    uint32_t handler;
    uint32_t *events;
    uint32_t nevents;
    uint32_t data;
    int uses;
    int registered;
};

static struct tclass *tclass_for(uint32_t ref)
{
    if (!handle_is(ref)) return NULL;
    struct tclass *t = handle_host(ref);
    return t && !cf_is_tagged(t) && t->magic == 0x54434c53 && t->registered ? t : NULL;
}

BRIDGE(b_RegisterToolboxObjectClass)
{
    if (A(c, 6)) gw32(A(c, 6), 0);
    CFTypeRef id = s32_cf_from_guest(A(c, 0));
    struct tclass *base = A(c, 1) ? tclass_for(A(c, 1)) : NULL;
    if (!id || CFGetTypeID(id) != CFStringGetTypeID() || (A(c, 1) && !base)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    struct tclass *t = calloc(1, sizeof(*t));
    t->magic = 0x54434c53;
    t->id = CFStringCreateCopy(NULL, id);
    t->base = base;
    t->nevents = A(c, 2);
    t->events = calloc(t->nevents ? t->nevents * 2 : 1, 4);
    for (uint32_t k = 0; k < 2 * t->nevents; ++k) t->events[k] = gr32(A(c, 3) + 4 * k);
    t->handler = A(c, 4);
    t->data = A(c, 5);
    t->registered = 1;
    t->ref = handle_for_opaque(t);
    if (A(c, 6)) gw32(A(c, 6), t->ref);
    R32(c, noErr);
}

BRIDGE(b_UnregisterToolboxObjectClass)
{
    struct tclass *t = tclass_for(A(c, 0));
    if (!t || t->uses > 0) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    t->registered = 0;
    R32(c, noErr);
}

struct wdef_registration {
    int16_t res_id;
    uint32_t type;
    uint32_t value;
};
static struct wdef_registration *wdefs;
static int nwdefs;

BRIDGE(b_RegisterWindowDefinition)
{
    int16_t id = (int16_t)A(c, 0);
    for (int k = 0; k < nwdefs; ++k) {
        if (wdefs[k].res_id == id) {
            wdefs[k] = wdefs[--nwdefs];
            break;
        }
    }
    if (A(c, 1)) {
        wdefs = realloc(wdefs, (size_t)(nwdefs + 1) * sizeof(*wdefs));
        wdefs[nwdefs++] = (struct wdef_registration){id, gr32(A(c, 1)), gr32(A(c, 1) + 4)};
    }
    R32(c, noErr);
}

static int32_t wdef_call(struct cwindow *w, int16_t message, uint32_t param)
{
    uint32_t args[4] = {(uint32_t)(int32_t)(w->proc_id & 15), w->ref, (uint32_t)(int32_t)message, param};
    return (int32_t)(uint32_t)cpu_call(w->def_proc, args, 4);
}

static int custom_region(struct cwindow *w, uint32_t code, struct qrgn *out)
{
    uint32_t new_rgn = bridge_lookup("_NewRgn"), dispose = bridge_lookup("_DisposeRgn");
    uint32_t rgn = new_rgn ? (uint32_t)cpu_call(new_rgn, NULL, 0) : 0;
    if (!rgn) return errWindowRegionCodeInvalid;
    int32_t status;
    if (w->def_proc) {
        uint32_t rec = gcalloc(1, 8);
        gw32(rec, rgn);
        gw16(rec + 4, (uint16_t)code);
        status = wdef_call(w, kWindowMsgGetRegion, rec);
        gfree(rec);
    } else {
        uint32_t event = carbon_event_create(kEventClassWindow, kEventWindowGetRegion, nil);
        carbon_event_set_param(event, kEventParamDirectObject, typeWindowRef, 4, &w->ref);
        uint16_t c16 = (uint16_t)code;
        carbon_event_set_param(event, kEventParamWindowRegionCode, typeWindowRegionCode, 2, &c16);
        carbon_event_set_param(event, kEventParamRgnHandle, typeQDRgnHandle, 4, &rgn);
        status = carbon_send(event, w->target, kEventTargetDontPropagate);
        carbon_event_release(event);
        if (status == eventNotHandledErr) status = errWindowRegionCodeInvalid;
    }
    if (status == noErr) wm_rgn_read(rgn, out);
    if (dispose) cpu_call(dispose, &rgn, 1);
    return status;
}

static void custom_widths(struct cwindow *w)
{
    struct qrgn *s = wm_rgn_new(), *content = wm_rgn_new();
    int16_t sb[4], cb[4];
    memcpy(cb, w->guest, 8);
    if (custom_region(w, kWindowContentRgn, content) == noErr && !wm_rgn_empty(content)) wm_rgn_bounds(content, cb);
    if (custom_region(w, kWindowStructureRgn, s) == noErr && !wm_rgn_empty(s)) {
        wm_rgn_bounds(s, sb);
        w->frame_widths[0] = (int16_t)(cb[0] - sb[0]);
        w->frame_widths[1] = (int16_t)(cb[1] - sb[1]);
        w->frame_widths[2] = (int16_t)(sb[2] - cb[2]);
        w->frame_widths[3] = (int16_t)(sb[3] - cb[3]);
    }
    wm_rgn_free(s);
    wm_rgn_free(content);
}

int carbon_window_region(struct cwindow *w, uint32_t code, struct qrgn *out)
{
    if (w->custom_def && code != kWindowGlobalPortRgn && code != kWindowUpdateRgn &&
        custom_region(w, code, out) == noErr)
        return noErr;
    if (w->custom_def && code != kWindowGlobalPortRgn && code != kWindowUpdateRgn && code != kWindowStructureRgn &&
        code != kWindowContentRgn)
        return errWindowRegionCodeInvalid;
    return window_region(w, code, out);
}

static int part_from_def(int32_t def)
{
    switch (def) {
    case wInContent: return inContent;
    case wInDrag: return inDrag;
    case wInGrow: return inGrow;
    case wInGoAway: return inGoAway;
    case wInZoomIn: return inZoomIn;
    case wInZoomOut: return inZoomOut;
    case wInCollapseBox: return inCollapseBox;
    case wInProxyIcon: return inProxyIcon;
    case wInToolbarButton: return inToolbarButton;
    case wInStructure: return inStructure;
    default: return inDesk;
    }
}

static int custom_part(struct cwindow *w, double h, double v)
{
    int16_t ph = (int16_t)lround(h), pv = (int16_t)lround(v);
    if (w->def_proc) return part_from_def(wdef_call(w, kWindowMsgHitTest, (uint32_t)(uint16_t)pv << 16 | (uint16_t)ph));
    uint32_t event = carbon_event_create(kEventClassWindow, kEventWindowHitTest, nil);
    carbon_event_set_param(event, kEventParamDirectObject, typeWindowRef, 4, &w->ref);
    int16_t q[2] = {pv, ph};
    carbon_event_set_param(event, kEventParamMouseLocation, typeQDPoint, 4, q);
    int16_t part = wNoHit;
    if (carbon_send(event, w->target, kEventTargetDontPropagate) == noErr)
        carbon_event_get_param(event, kEventParamWindowDefPart, typeWindowDefPartCode, 2, &part);
    carbon_event_release(event);
    return part_from_def(part);
}

int carbon_custom_hit(struct cwindow *w, double h, double v, int *part)
{
    if (!w->custom_def) return 0;
    *part = custom_part(w, h, v);
    return 1;
}


static void install_tclass(struct cwindow *w, struct tclass *t)
{
    if (!t) return;
    install_tclass(w, t->base);
    carbon_install_handler(w->target, t->handler, t->nevents, t->events, t->data, 1, NULL);
    ++t->uses;
}

static void install_tclass_target(uint32_t target, struct tclass *t)
{
    if (!t) return;
    install_tclass_target(target, t->base);
    carbon_install_handler(target, t->handler, t->nevents, t->events, t->data, 1, NULL);
    ++t->uses;
}

int carbon_toolbox_class_install(uint32_t class_ref, uint32_t target)
{
    struct tclass *t = tclass_for(class_ref);
    if (!t) return 0;
    install_tclass_target(target, t);
    return 1;
}

void carbon_toolbox_class_release(uint32_t class_ref)
{
    for (struct tclass *t = tclass_for(class_ref); t; t = t->base) --t->uses;
}

static uint32_t make_custom_window(uint32_t proc, struct tclass *t, int16_t proc_id, uint32_t window_class, uint64_t attributes,
                                   const int16_t bounds[4])
{
    creating_custom = 1;
    struct cwindow *w = create_window(valid_class(window_class) ? window_class : kDocumentWindowClass,
                                      automatic_attributes(window_class, attributes), bounds);
    creating_custom = 0;
    w->custom_def = 1;
    w->def_proc = proc;
    w->def_class = t ? t->ref : 0;
    w->proc_id = proc_id;
    install_tclass(w, t);
    if (proc) wdef_call(w, kWindowMsgInitialize, 0);
    else carbon_send_window_event(w->ref, kEventWindowInit);
    custom_widths(w);
    apply_geometry(w);
    update_views_geometry(w);
    return w->ref;
}

/* The program's view is the whole window: macOS draws no frame. The view says how much of it surrounds the content. */
static int32_t make_framed_window(uint32_t view, uint32_t window_class, uint64_t attributes, const int16_t bounds[4], uint32_t *out)
{
    struct hiobject *frame = ctl_live(view);
    if (!frame) return paramErr;
    float metrics[4] = {0};
    uint32_t event = carbon_event_create(kEventClassControl, kEventControlGetFrameMetrics, nil);
    carbon_event_set_param(event, kEventParamDirectObject, typeControlRef, 4, &view);
    if (carbon_send(event, frame->target, kEventTargetDontPropagate) == noErr)
        carbon_event_get_param(event, kEventParamControlFrameMetrics, typeControlFrameMetrics, 16, metrics);
    carbon_event_release(event);
    const int16_t whole[4] = {(int16_t)(bounds[0] - lroundf(metrics[0])), (int16_t)(bounds[1] - lroundf(metrics[1])),
                              (int16_t)(bounds[2] + lroundf(metrics[2])), (int16_t)(bounds[3] + lroundf(metrics[3]))};
    creating_custom = 1;
    struct cwindow *w = create_window(valid_class(window_class) ? window_class : kDocumentWindowClass,
                                      automatic_attributes(window_class, attributes | kWindowCompositingAttribute), whole);
    creating_custom = 0;
    memset(w->frame_widths, 0, sizeof(w->frame_widths));
    if (!carbon_views_adopt(w, frame)) {
        hiobject_release(w->obj);
        return paramErr;
    }
    apply_geometry(w);
    *out = w->ref;
    return noErr;
}

uint32_t carbon_custom_window_for_procid(int16_t proc, uint32_t window_class, const int16_t bounds[4])
{
    int16_t res = (int16_t)(proc >> 4);
    for (int k = 0; k < nwdefs; ++k) {
        if (wdefs[k].res_id != res) continue;
        if (wdefs[k].type == kWindowDefProcPtr) return make_custom_window(wdefs[k].value, NULL, proc, window_class, 0, bounds);
        if (wdefs[k].type == kWindowDefObjectClass) {
            struct tclass *t = tclass_for(wdefs[k].value);
            if (t) return make_custom_window(0, t, proc, window_class, 0, bounds);
        }
    }
    return 0;
}

int32_t carbon_create_custom_window(uint32_t spec, uint32_t window_class, uint64_t attributes, const int16_t bounds[4],
                                    uint32_t *out)
{
    *out = 0;
    if (!spec) return paramErr;
    uint32_t type = gr32(spec), value = gr32(spec + 4);
    switch (type) {
    case kWindowDefProcPtr:
        if (!value) return paramErr;
        *out = make_custom_window(value, NULL, 0, window_class, attributes, bounds);
        return noErr;
    case kWindowDefObjectClass: {
        struct tclass *t = tclass_for(value);
        if (!t) return paramErr;
        *out = make_custom_window(0, t, 0, window_class, attributes, bounds);
        return noErr;
    }
    case kWindowDefProcID: {
        int16_t proc = (int16_t)gr16(spec + 4);
        struct procid_map map;
        if (map_procid(proc, &map)) return carbon_create_window(map.window_class, attributes | map.attributes, bounds, out);
        *out = carbon_custom_window_for_procid(proc, window_class, bounds);
        return *out ? noErr : errUnrecognizedWindowClass;
    }
    case kWindowDefHIView:
        return make_framed_window(value, window_class, attributes, bounds, out);
    default:
        return paramErr;
    }
}

BRIDGE(b_CreateCustomWindow)
{
    int16_t r[4];
    read_rect(A(c, 3), r);
    uint32_t ref = 0;
    int32_t status = carbon_create_custom_window(A(c, 0), A(c, 1), A(c, 2), r, &ref);
    if (A(c, 4)) gw32(A(c, 4), ref);
    R32(c, (uint32_t)status);
}

BRIDGE(b_ReshapeCustomWindow)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    if (w->custom_def) {
        custom_widths(w);
        apply_geometry(w);
    }
    R32(c, noErr);
}

uint32_t carbon_offscreen_port(int width, int height)
{
    uint32_t rect = gcalloc(1, 8), out = gcalloc(1, 4), port = 0;
    int16_t local[4] = {0, 0, (int16_t)height, (int16_t)width};
    write_rect(rect, local);
    if ((int16_t)DG("_NewGWorld", out, 32, rect, 0, 0, 0) == noErr) port = gr32(out);
    gfree(rect);
    gfree(out);
    return port;
}

BRIDGE(b_GetWindowStructurePort)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, 0);
        return;
    }
    if (!w->structure_port) {
        int16_t s[4];
        structure_rect(w, s);
        w->structure_port = carbon_offscreen_port(s[3] - s[1], s[2] - s[0]);
    }
    R32(c, w->structure_port);
}

BRIDGE(b_GetWindowWidgetHilite)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    int16_t part = wNoHit;
    switch (w->widget_hilite) {
    case inGoAway: part = wInGoAway; break;
    case inZoomIn: part = wInZoomIn; break;
    case inZoomOut: part = wInZoomOut; break;
    case inCollapseBox: part = wInCollapseBox; break;
    case inToolbarButton: part = wInToolbarButton; break;
    }
    if (A(c, 1)) gw16(A(c, 1), (uint16_t)part);
    R32(c, noErr);
}

void s32_res_error_set(int16_t err);

static uint32_t positioning_method(uint16_t word)
{
    switch (word) {
    case 0x280A: return kWindowCenterOnMainScreen;
    case 0x300A: return kWindowAlertPositionOnMainScreen;
    case 0x380A: return kWindowCascadeOnMainScreen;
    case 0xA80A: return kWindowCenterOnParentWindow;
    case 0xB00A: return kWindowAlertPositionOnParentWindow;
    case 0xB80A: return kWindowCascadeOnParentWindow;
    case 0x680A: return kWindowCenterOnParentWindowScreen;
    case 0x700A: return kWindowAlertPositionOnParentWindowScreen;
    case 0x780A: return kWindowCascadeOnParentWindowScreen;
    default: return 0;
    }
}

static void apply_color_table(struct cwindow *w, int16_t id)
{
    uint32_t h = carbon_get_resource('wctb', id);
    uint32_t p = h ? gr32(h) : 0;
    uint32_t size = h ? s32_handle_size(h) : 0;
    if (!p || size < 8) return;
    int n = (int16_t)gr16(p + 6) + 1;
    if (8 + 8 * (uint32_t)n > size) return;
    for (int k = 0; k < n; ++k) {
        uint32_t e = p + 8 + 8 * (uint32_t)k;
        if ((int16_t)gr16(e) != wContentColor) continue;
        read_rgb(e + 2, w->content_color);
        clear_background(w);
        w->bg_kind = BG_COLOR;
    }
}

static uint32_t get_new_window(int16_t id, uint32_t behind)
{
    uint32_t h = carbon_get_resource('WIND', id);
    uint32_t p = h ? gr32(h) : 0;
    uint32_t size = h ? s32_handle_size(h) : 0;
    if (!p || size < 19) {
        s32_res_error_set(resNotFound);
        return 0;
    }
    int16_t r[4];
    read_rect(p, r);
    int16_t proc = (int16_t)gr16(p + 8);
    int visible = gr8(p + 10) != 0, go_away = gr8(p + 12) != 0;
    uint32_t refcon = gr32(p + 14);
    uint8_t title[256];
    uint8_t len = gr8(p + 18);
    if (19 + (uint32_t)len > size) len = (uint8_t)(size - 19);
    title[0] = len;
    memcpy(title + 1, g2h(p + 19), len);
    uint32_t at = 19 + len;
    if (at & 1) ++at;
    uint16_t positioning = at + 2 <= size ? gr16(p + at) : 0;
    uint32_t ref = carbon_new_window(r, title, 0, proc, behind, go_away, refcon);
    struct cwindow *w = carbon_window(ref);
    if (!w) return 0;
    uint32_t method = positioning_method(positioning);
    if (method) carbon_reposition_window(w, carbon_window(carbon_active_window()), method);
    apply_color_table(w, id);
    if (visible) show_window(w, 1);
    return ref;
}

BRIDGE(b_GetNewWindow) { R32(c, get_new_window((int16_t)A(c, 0), A(c, 2))); }

static void release_definition(struct cwindow *w)
{
    if (!w->custom_def) return;
    if (w->def_proc) wdef_call(w, kWindowMsgCleanUp, 0);
    for (struct tclass *t = tclass_for(w->def_class); t; t = t->base) --t->uses;
    w->custom_def = 0;
}

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
Collection s32_collection_host(uint32_t ref);

enum {
    STORED_TAG = 'appl',
    STORED_BASIC = 'sbas',
    STORED_PASCAL_TITLE = 's255',
    STORED_TITLE = 'cfst',
};

struct stored_window {
    uint32_t size;
    int16_t content[4], zoom[4];
    uint32_t refcon, flags, position, version;
    union {
        struct {
            int16_t proc;
            uint8_t close_box, pad;
        } one;
        struct {
            uint32_t window_class, attributes;
        } two;
    } definition;
} __attribute__((packed, aligned(2)));

_Static_assert(sizeof(struct stored_window) == 44, "BasicWindowDescription");

static CFStringRef stored_title(Collection stored, int swapped)
{
    SInt32 size = 0;
    if (GetCollectionItem(stored, STORED_TAG, STORED_TITLE, &size, NULL) == noErr && size > 0) {
        UInt8 *text = malloc((size_t)size);
        GetCollectionItem(stored, STORED_TAG, STORED_TITLE, &size, text);
        CFStringRef title = CFStringCreateWithBytes(NULL, text, size, swapped ? kCFStringEncodingUTF16BE : kCFStringEncodingUTF16LE, false);
        free(text);
        return title;
    }
    UInt8 narrow[256] = {0};
    size = sizeof(narrow);
    if (GetCollectionItem(stored, STORED_TAG, STORED_PASCAL_TITLE, &size, narrow) != noErr) return NULL;
    return CFStringCreateWithBytes(NULL, narrow, size, kCFStringEncodingMacRoman, false);
}

static int32_t window_from_collection(Collection stored, uint32_t *out)
{
    struct stored_window d = {0};
    SInt32 size = sizeof(d);
    OSErr err = GetCollectionItem(stored, STORED_TAG, STORED_BASIC, &size, &d);
    if (err) return err;
    int swapped = d.version > 0xFFFF;
    if (swapped) {
        for (int k = 0; k < 4; ++k) {
            d.content[k] = (int16_t)CFSwapInt16((uint16_t)d.content[k]);
            d.zoom[k] = (int16_t)CFSwapInt16((uint16_t)d.zoom[k]);
        }
        d.refcon = CFSwapInt32(d.refcon);
        d.flags = CFSwapInt32(d.flags);
        d.position = CFSwapInt32(d.position);
        d.version = CFSwapInt32(d.version);
        if (d.version == kWindowDefinitionVersionOne) {
            d.definition.one.proc = (int16_t)CFSwapInt16((uint16_t)d.definition.one.proc);
        } else {
            d.definition.two.window_class = CFSwapInt32(d.definition.two.window_class);
            d.definition.two.attributes = CFSwapInt32(d.definition.two.attributes);
        }
    }
    if (d.version == kWindowDefinitionVersionOne) {
        *out = carbon_new_window(d.content, (const uint8_t *)"", 0, d.definition.one.proc, 0xFFFFFFFFu, d.definition.one.close_box, 0);
        if (!*out) return errUnrecognizedWindowClass;
    } else if (d.version == kWindowDefinitionVersionTwo) {
        int32_t status = carbon_create_window(d.definition.two.window_class, d.definition.two.attributes, d.content, out);
        if (status) return status;
    } else {
        return errCorruptWindowDescription;
    }
    struct cwindow *w = carbon_window(*out);
    if (!w) return errCorruptWindowDescription;
    w->refcon = d.refcon;
    memcpy(w->user_state, d.zoom, 8);
    CFStringRef title = stored_title(stored, swapped);
    if (title) {
        set_title(w, title);
        CFRelease(title);
    }
    if (d.position) carbon_reposition_window(w, carbon_window(carbon_active_window()), d.position);
    return noErr;
}

BRIDGE(b_CreateWindowFromResource)
{
    if (A(c, 1)) gw32(A(c, 1), 0);
    uint32_t h = carbon_get_resource('wind', (int16_t)A(c, 0));
    uint32_t size = h ? s32_handle_size(h) : 0;
    if (!size) {
        R32(c, (uint32_t)resNotFound);
        return;
    }
    Handle flat = NULL;
    PtrToHand(g2h(gr32(h)), &flat, size);
    Collection stored = NewCollection();
    uint32_t ref = 0;
    int32_t err = UnflattenCollectionFromHdl(stored, flat);
    if (!err) err = window_from_collection(stored, &ref);
    DisposeCollection(stored);
    DisposeHandle(flat);
    if (A(c, 1)) gw32(A(c, 1), ref);
    R32(c, (uint32_t)err);
}

BRIDGE(b_CreateWindowFromCollection)
{
    Collection stored = s32_collection_host(A(c, 0));
    uint32_t ref = 0;
    int32_t err = stored ? window_from_collection(stored, &ref) : paramErr;
    if (A(c, 1)) gw32(A(c, 1), ref);
    R32(c, (uint32_t)err);
}

BRIDGE(b_StoreWindowIntoCollection)
{
    struct cwindow *w = carbon_window(A(c, 0));
    Collection stored = s32_collection_host(A(c, 1));
    if (!w || !stored) {
        R32(c, (uint32_t)(w ? paramErr : errInvalidWindowRef));
        return;
    }
    struct stored_window d = {.size = sizeof(d), .refcon = w->refcon, .version = kWindowDefinitionVersionTwo};
    memcpy(d.content, w->guest, 8);
    memcpy(d.zoom, w->guest, 8);
    d.flags = w->collapsed ? kWindowIsCollapsedState : 0;
    d.definition.two.window_class = w->window_class;
    d.definition.two.attributes = (uint32_t)w->attributes;
    CFIndex length = w->title ? CFStringGetLength(w->title) : 0;
    if (length) {
        UniChar *text = malloc((size_t)length * sizeof(*text));
        CFStringGetCharacters(w->title, CFRangeMake(0, length), text);
        AddCollectionItem(stored, STORED_TAG, STORED_TITLE, (SInt32)(length * 2), text);
        free(text);
    }
    UInt8 narrow[255] = {0};
    CFIndex used = 0;
    if (length) CFStringGetBytes(w->title, CFRangeMake(0, length), kCFStringEncodingMacRoman, '?', false, narrow, 255, &used);
    AddCollectionItem(stored, STORED_TAG, STORED_PASCAL_TITLE, (SInt32)(used ? used : 1), narrow);
    R32(c, (uint32_t)(int32_t)AddCollectionItem(stored, STORED_TAG, STORED_BASIC, sizeof(d), &d));
}

#pragma clang diagnostic pop

int carbon_window_set_bounds(struct cwindow *w, const int16_t r[4], uint32_t extra) { return set_content_bounds(w, r, extra); }

int carbon_window_region_rect(struct cwindow *w, uint32_t code, int16_t out[4]) { return region_rect(w, code, out); }

void carbon_window_apply_geometry(struct cwindow *w) { apply_geometry(w); }

static char cocoa_window_key;

@interface S32CocoaWindowRef : NSObject {
@public
    struct cocoa_window *record;
}
@end

@implementation S32CocoaWindowRef
- (void)dealloc
{
    struct cocoa_window *w = record;
    if (w->resize_observer) [[NSNotificationCenter defaultCenter] removeObserver:w->resize_observer];
    [w->resize_observer release];
    qt_forget_port(w->port_ref);
    w->ns = nil;
    w->magic = 0;
    w->port.magic = 0;
    handle_drop(w->port_ref);
    handle_drop(w->ref);
    free(w);
    [super dealloc];
}
@end

static void cocoa_window_changed(struct cocoa_window *w)
{
    for (int k = 0; k < w->nobservers; ++k) w->observers[k].fn(w->ref, w->observers[k].context);
}

@implementation NSWindow (S32GuestWindowRef)
- (id)s32_guestInitWithWindowRef:(uint32_t)ref
{
    NSWindow *window = [self class] == [NSWindow class] ? s32_window_host(ref) : nil;
    [window retain];
    [self release];
    return window;
}
- (uint32_t)s32_guestWindowRef
{
    if ([self isKindOfClass:[S32CarbonWindow class]]) return [(S32CarbonWindow *)self windowRef];
    S32CocoaWindowRef *holder = objc_getAssociatedObject(self, &cocoa_window_key);
    if (holder) return holder->record->ref;
    struct cocoa_window *w = calloc(1, sizeof(*w));
    w->magic = COCOA_WINDOW_MAGIC;
    w->ns = self;
    w->port.magic = COCOA_PORT_MAGIC;
    w->port.window = w;
    w->ref = handle_for_opaque(w);
    w->port_ref = handle_for_opaque(&w->port);
    int16_t r[4];
    cocoa_port_rect(w, r);
    qd_window_record_new(w->port_ref, r[3], r[2]);
    w->resize_observer = [[[NSNotificationCenter defaultCenter]
        addObserverForName:NSWindowDidResizeNotification object:self queue:nil
                usingBlock:^(NSNotification *note) { cocoa_window_changed(w); }] retain];
    holder = [[S32CocoaWindowRef alloc] init];
    holder->record = w;
    objc_setAssociatedObject(self, &cocoa_window_key, holder, OBJC_ASSOCIATION_RETAIN);
    [holder release];
    s32_debug("carbon: window ref %08x stands for cocoa window %p", w->ref, (void *)self);
    return w->ref;
}
@end

NSWindow *s32_window_host(uint32_t window_ref)
{
    struct cwindow *w = carbon_window(window_ref);
    if (w) return w->ns;
    struct cocoa_window *cocoa = cocoa_window(window_ref);
    return cocoa ? cocoa->ns : nil;
}

NSView *s32_window_content_view(uint32_t window_ref)
{
    struct cwindow *w = carbon_window(window_ref);
    if (w) return w->content;
    struct cocoa_window *cocoa = cocoa_window(window_ref);
    return cocoa ? [cocoa->ns contentView] : nil;
}

uint32_t s32_window_for_port(uint32_t port_ref)
{
    struct cport *port = port_for(port_ref);
    if (port && carbon_window(port->window)) return port->window;
    struct cocoa_window *cocoa = cocoa_window_for_port(port_ref);
    if (cocoa) return cocoa->ref;
    return carbon_window(port_ref) || cocoa_window(port_ref) ? port_ref : 0;
}

uint32_t s32_window_port(uint32_t window_ref)
{
    struct cwindow *w = carbon_window(window_ref);
    if (w) return w->port;
    struct cocoa_window *cocoa = cocoa_window(window_ref);
    return cocoa ? cocoa->port_ref : 0;
}

int s32_window_content_size(uint32_t window_ref, int *width, int *height)
{
    NSView *content = s32_window_content_view(window_ref);
    if (!content) {
        *width = *height = 0;
        return -1;
    }
    NSSize size = [content bounds].size;
    *width = (int)size.width;
    *height = (int)size.height;
    return 0;
}

static int observers_of(uint32_t window_ref, struct observer **observers, int **count)
{
    struct cwindow *w = carbon_window(window_ref);
    if (w) {
        *observers = w->observers;
        *count = &w->nobservers;
        return 1;
    }
    struct cocoa_window *cocoa = cocoa_window(window_ref);
    if (!cocoa) return 0;
    *observers = cocoa->observers;
    *count = &cocoa->nobservers;
    return 1;
}

void s32_window_register_drawable_observer(uint32_t window_ref, void (*changed)(uint32_t window_ref, void *context),
                                           void *context)
{
    struct observer *observers;
    int *count;
    if (!observers_of(window_ref, &observers, &count)) return;
    for (int k = 0; k < *count; ++k) {
        if (observers[k].fn == changed && observers[k].context == context) return;
    }
    if (*count >= 8) {
        s32_warn("window %08x: too many drawable observers", window_ref);
        return;
    }
    observers[*count].fn = changed;
    observers[*count].context = context;
    ++*count;
}

static void remove_observer(struct observer *observers, int *count, void (*changed)(uint32_t window_ref, void *context),
                            void *context)
{
    for (int k = 0; k < *count; ++k) {
        if (observers[k].fn == changed && observers[k].context == context) {
            observers[k] = observers[--*count];
            --k;
        }
    }
}

void s32_window_unregister_drawable_observer(uint32_t window_ref, void (*changed)(uint32_t window_ref, void *context),
                                             void *context)
{
    for (struct cwindow *w = window_list; w; w = w->next) {
        if (w->ref == window_ref) remove_observer(w->observers, &w->nobservers, changed, context);
    }
    struct cocoa_window *cocoa = cocoa_window(window_ref);
    if (cocoa) remove_observer(cocoa->observers, &cocoa->nobservers, changed, context);
}

/* macOS stops a program that changes a window on another thread, which Carbon used to let pass */
ON_MAIN(b_ActivateWindow)
ON_MAIN(b_BringToFront)
ON_MAIN(b_ChangeWindowAttributes)
ON_MAIN(b_CollapseAllWindows)
ON_MAIN(b_CollapseWindow)
ON_MAIN(b_ConstrainWindowToScreen)
ON_MAIN(b_CreateCustomWindow)
ON_MAIN(b_CreateNewWindow)
ON_MAIN(b_CreateWindowFromCollection)
ON_MAIN(b_CreateWindowFromNib)
ON_MAIN(b_CreateWindowFromResource)
ON_MAIN(b_DetachSheetWindow)
ON_MAIN(b_DisposeWindow)
ON_MAIN(b_HIWindowChangeAttributes)
ON_MAIN(b_HIWindowChangeClass)
ON_MAIN(b_HIWindowConstrain)
ON_MAIN(b_HIWindowCreate)
ON_MAIN(b_HIWindowSetBounds)
ON_MAIN(b_HIWindowToggleFullScreen)
ON_MAIN(b_HideFloatingWindows)
ON_MAIN(b_HideSheetWindow)
ON_MAIN(b_HideWindow)
ON_MAIN(b_MoveWindow)
ON_MAIN(b_MoveWindowStructure)
ON_MAIN(b_NewWindow)
ON_MAIN(b_ReleaseWindow)
ON_MAIN(b_RepositionWindow)
ON_MAIN(b_ReshapeCustomWindow)
ON_MAIN(b_ResizeWindow)
ON_MAIN(b_SelectWindow)
ON_MAIN(b_SendBehind)
ON_MAIN(b_SetWindowBounds)
ON_MAIN(b_SetWindowClass)
ON_MAIN(b_SetWindowGroup)
ON_MAIN(b_SetWindowGroupLevel)
ON_MAIN(b_SetWindowGroupLevelOfType)
ON_MAIN(b_SetWindowGroupParent)
ON_MAIN(b_ShowFloatingWindows)
ON_MAIN(b_ShowHide)
ON_MAIN(b_ShowSheetWindow)
ON_MAIN(b_ShowWindow)
ON_MAIN(b_SizeWindow)
ON_MAIN(b_TransitionWindow)
ON_MAIN(b_TransitionWindowAndParent)
ON_MAIN(b_TransitionWindowWithOptions)
ON_MAIN(b_ZoomWindow)
ON_MAIN(b_ZoomWindowIdeal)

static const struct bridge_def defs[] = {
    BFN("_RegisterToolboxObjectClass", b_RegisterToolboxObjectClass),
    BFN("_UnregisterToolboxObjectClass", b_UnregisterToolboxObjectClass),
    BFN("_CreateCustomWindow", b_CreateCustomWindow_main),
    BFN("_RegisterWindowDefinition", b_RegisterWindowDefinition),
    BFN("_ReshapeCustomWindow", b_ReshapeCustomWindow_main),
    BFN("_GetWindowStructurePort", b_GetWindowStructurePort),
    BFN("_GetWindowWidgetHilite", b_GetWindowWidgetHilite),
    BFN("_GetNewWindow", b_GetNewWindow),
    BFN("_CreateWindowFromResource", b_CreateWindowFromResource_main),
    BFN("_CreateWindowFromCollection", b_CreateWindowFromCollection_main),
    BFN("_StoreWindowIntoCollection", b_StoreWindowIntoCollection),
    BFN("_GetNewCWindow", b_GetNewWindow),
    BFN("_NewWindowDefUPP", bridge_upp_new),
    BFN("_DisposeWindowDefUPP", bridge_upp_dispose),
    BFN("_InvokeWindowDefUPP", bridge_upp_invoke4),
    BFN("_DragWindow", b_DragWindow),
    BFN("_GrowWindow", b_GrowWindow),
    BFN("_ResizeWindow", b_ResizeWindow_main),
    BFN("_TrackGoAway", b_TrackGoAway),
    BFN("_TrackBox", b_TrackBox),
    BFN("_ZoomWindow", b_ZoomWindow_main),
    BFN("_ZoomWindowIdeal", b_ZoomWindowIdeal_main),
    BFN("_GetWindowStandardState", b_GetWindowStandardState),
    BFN("_SetWindowStandardState", b_SetWindowStandardState),
    BFN("_GetWindowUserState", b_GetWindowUserState),
    BFN("_SetWindowUserState", b_SetWindowUserState),
    BFN("_GetWindowIdealUserState", b_GetWindowIdealUserState),
    BFN("_SetWindowIdealUserState", b_SetWindowIdealUserState),
    BFN("_HIWindowGetIdealUserState", b_HIWindowGetIdealUserState),
    BFN("_HIWindowSetIdealUserState", b_HIWindowSetIdealUserState),
    BFN("_IsWindowInStandardState", b_IsWindowInStandardState),
    BFN("_HIWindowIsInStandardState", b_HIWindowIsInStandardState),
    BFN("_DragGrayRgn", b_DragGrayRgn),
    BFN("_PinRect", b_PinRect),
    BFN("_TrackMouseLocation", b_TrackMouseLocation),
    BFN("_TrackMouseLocationWithOptions", b_TrackMouseLocationWithOptions),
    BFN("_TrackMouseRegion", b_TrackMouseRegion),
    BFN("_HIMouseTrackingGetParameters", b_HIMouseTrackingGetParameters),
    BFN("_CreateMouseTrackingRegion", b_CreateMouseTrackingRegion),
    BFN("_ReleaseMouseTrackingRegion", b_ReleaseMouseTrackingRegion),
    BFN("_RetainMouseTrackingRegion", b_RetainMouseTrackingRegion),
    BFN("_ChangeMouseTrackingRegion", b_ChangeMouseTrackingRegion),
    BFN("_ClipMouseTrackingRegion", b_ClipMouseTrackingRegion),
    BFN("_GetMouseTrackingRegionID", b_GetMouseTrackingRegionID),
    BFN("_GetMouseTrackingRegionRefCon", b_GetMouseTrackingRegionRefCon),
    BFN("_MoveMouseTrackingRegion", b_MoveMouseTrackingRegion),
    BFN("_SetMouseTrackingRegionEnabled", b_SetMouseTrackingRegionEnabled),
    BFN("_ClipWindowMouseTrackingRegions", b_ClipWindowMouseTrackingRegions),
    BFN("_MoveWindowMouseTrackingRegions", b_MoveWindowMouseTrackingRegions),
    BFN("_ReleaseWindowMouseTrackingRegions", b_ReleaseWindowMouseTrackingRegions),
    BFN("_SetWindowMouseTrackingRegionsEnabled", b_SetWindowMouseTrackingRegionsEnabled),
    BFN("_GetWindowModality", b_GetWindowModality),
    BFN("_SetWindowModality", b_SetWindowModality),
    BFN("_HIWindowIsDocumentModalTarget", b_HIWindowIsDocumentModalTarget),
    BFN("_BeginAppModalStateForWindow", b_BeginAppModalStateForWindow),
    BFN("_EndAppModalStateForWindow", b_EndAppModalStateForWindow),
    BFN("_GetWindowActivationScope", b_GetWindowActivationScope),
    BFN("_SetWindowActivationScope", b_SetWindowActivationScope),
    BFN("__SetWindowCGOrderingEnabled", b_SetWindowCGOrderingEnabled),
    BFN("_HIWindowShowsFocus", b_HIWindowShowsFocus),
    BFN("_HIApplicationGetFocus", b_HIApplicationGetFocus),
    BFN("_GetWindowDefaultButton", b_GetWindowDefaultButton),
    BFN("_SetWindowDefaultButton", b_SetWindowDefaultButton),
    BFN("_GetWindowCancelButton", b_GetWindowCancelButton),
    BFN("_SetWindowCancelButton", b_SetWindowCancelButton),
    BFN("_HideFloatingWindows", b_HideFloatingWindows_main),
    BFN("_ShowFloatingWindows", b_ShowFloatingWindows_main),
    BFN("_AreFloatingWindowsVisible", b_AreFloatingWindowsVisible),
    BFN("_IsWindowLatentVisible", b_IsWindowLatentVisible),
    BFN("_CollapseAllWindows", b_CollapseAllWindows_main),
    BFN("_ShowSheetWindow", b_ShowSheetWindow_main),
    BFN("_HideSheetWindow", b_HideSheetWindow_main),
    BFN("_DetachSheetWindow", b_DetachSheetWindow_main),
    BFN("_GetSheetWindowParent", b_GetSheetWindowParent),
    BFN("_OpenDrawer", b_OpenDrawer),
    BFN("_CloseDrawer", b_CloseDrawer),
    BFN("_ToggleDrawer", b_ToggleDrawer),
    BFN("_GetDrawerState", b_GetDrawerState),
    BFN("_GetDrawerParent", b_GetDrawerParent),
    BFN("_SetDrawerParent", b_SetDrawerParent),
    BFN("_GetDrawerPreferredEdge", b_GetDrawerPreferredEdge),
    BFN("_SetDrawerPreferredEdge", b_SetDrawerPreferredEdge),
    BFN("_GetDrawerCurrentEdge", b_GetDrawerCurrentEdge),
    BFN("_GetDrawerOffsets", b_GetDrawerOffsets),
    BFN("_SetDrawerOffsets", b_SetDrawerOffsets),
    BFN("_HIWindowCopyDrawers", b_HIWindowCopyDrawers),
    BFN("_TransitionWindow", b_TransitionWindow_main),
    BFN("_TransitionWindowAndParent", b_TransitionWindowAndParent_main),
    BFN("_TransitionWindowWithOptions", b_TransitionWindowWithOptions_main),
    BFN("_DragTheRgn", b_DragGrayRgn),
    BFN("_IsWindowUpdatePending", b_IsWindowUpdatePending),
    BFN("_CheckUpdate", b_CheckUpdate),
    BFN("_PaintOne", b_PaintOne),
    BFN("_PaintBehind", b_PaintBehind),
    BFN("_DrawGrowIcon", b_DrawGrowIcon),
    BFN("_GetWindowContentColor", b_GetWindowContentColor),
    BFN("_SetWindowContentColor", b_SetWindowContentColor),
    BFN("_GetWindowContentPattern", b_GetWindowContentPattern),
    BFN("_SetWindowContentPattern", b_SetWindowContentPattern),
    BFN("_InstallWindowContentPaintProc", b_InstallWindowContentPaintProc),
    BFN("_SetThemeWindowBackground", b_SetThemeWindowBackground),
    BFN("_HIWindowGetThemeBackground", b_HIWindowGetThemeBackground),
    BFN("_SetThemeTextColorForWindow", b_SetThemeTextColorForWindow),
    BFN("_ScrollWindowRect", b_ScrollWindowRect),
    BFN("_ScrollWindowRegion", b_ScrollWindowRegion),
    BFN("_HIWindowFlush", b_HIWindowFlush),
    BFN("_HIWindowIsFullScreen", b_HIWindowIsFullScreen),
    BFN("_HIWindowToggleFullScreen", b_HIWindowToggleFullScreen_main),
    BFN("_DisableScreenUpdates", b_DisableScreenUpdates),
    BFN("_EnableScreenUpdates", b_EnableScreenUpdates),
    BFN("_SetWindowPic", b_SetWindowPic),
    BFN("_GetWindowPic", b_GetWindowPic),
    BFN("_RemoveStandardEventHandler", b_RemoveStandardEventHandler),
    BFN("_CalcVis", b_CalcVis),
    BFN("_CalcVisBehind", b_CalcVis),
    BFN("_ClipAbove", b_CalcVis),
    BFN("_NewWindowPaintUPP", bridge_upp_new),
    BFN("_DisposeWindowPaintUPP", bridge_upp_dispose),
    BFN("_InvokeWindowPaintUPP", bridge_upp_invoke6),
    BFN("_NewWindow", b_NewWindow_main),
    BFN("_NewCWindow", b_NewWindow_main),
    BFN("_GetWTitle", b_GetWTitle),
    BFN("_SetWindowClass", b_SetWindowClass_main),
    BFN("_HIWindowChangeClass", b_HIWindowChangeClass_main),
    BFN("_HIWindowCreate", b_HIWindowCreate_main),
    BFN("_IsValidWindowClass", b_IsValidWindowClass),
    BFN("_GetAvailableWindowAttributes", b_GetAvailableWindowAttributes),
    BFN("_HIWindowIsAttributeAvailable", b_HIWindowIsAttributeAvailable),
    BFN("_HIWindowChangeAttributes", b_HIWindowChangeAttributes_main),
    BFN("_HIWindowTestAttribute", b_HIWindowTestAttribute),
    BFN("_HIWindowChangeFeatures", b_HIWindowChangeFeatures),
    BFN("_GetWindowFeatures", b_GetWindowFeatures),
    BFN("_ReleaseWindow", b_ReleaseWindow_main),
    BFN("_RetainWindow", b_RetainWindow),
    BFN("_GetWindowList", b_GetWindowList),
    BFN("_GetNextWindow", b_GetNextWindow),
    BFN("_GetPreviousWindow", b_GetPreviousWindow),
    BFN("_GetFrontWindowOfClass", b_GetFrontWindowOfClass),
    BFN("_GetNextWindowOfClass", b_GetNextWindowOfClass),
    BFN("_FindWindowOfClass", b_FindWindowOfClass),
    BFN("_HIWindowFindAtLocation", b_HIWindowFindAtLocation),
    BFN("_GetIndexedWindow", b_GetIndexedWindow),
    BFN("_GetWindowIndex", b_GetWindowIndex),
    BFN("_HiliteWindow", b_HiliteWindow),
    BFN("_IsWindowHilited", b_IsWindowHilited),
    BFN("_IsWindowCollapsable", b_IsWindowCollapsable),
    BFN("_GetWindowRegion", b_GetWindowRegion),
    BFN("_HIWindowCopyShape", b_HIWindowCopyShape),
    BFN("_GetWindowStructureWidths", b_GetWindowStructureWidths),
    BFN("_HIWindowGetBounds", b_HIWindowGetBounds),
    BFN("_HIWindowSetBounds", b_HIWindowSetBounds_main),
    BFN("_MoveWindowStructure", b_MoveWindowStructure_main),
    BFN("_ConstrainWindowToScreen", b_ConstrainWindowToScreen_main),
    BFN("_HIWindowConstrain", b_HIWindowConstrain_main),
    BFN("_GetAvailableWindowPositioningBounds", b_GetAvailableWindowPositioningBounds),
    BFN("_GetAvailableWindowPositioningRegion", b_GetAvailableWindowPositioningRegion),
    BFN("_HIWindowGetAvailablePositioningBounds", b_HIWindowGetAvailablePositioningBounds),
    BFN("_HIWindowCopyAvailablePositioningShape", b_HIWindowCopyAvailablePositioningShape),
    BFN("_GetWindowGreatestAreaDevice", b_GetWindowGreatestAreaDevice),
    BFN("_HIWindowGetGreatestAreaDisplay", b_HIWindowGetGreatestAreaDisplay),
    BFN("_GetGrayRgn", b_GetGrayRgn),
    BFN("_SetWindowResizeLimits", b_SetWindowResizeLimits),
    BFN("_SetWindowAlternateTitle", b_SetWindowAlternateTitle),
    BFN("_CopyWindowAlternateTitle", b_CopyWindowAlternateTitle),
    BFN("_GetWindowPropertyAttributes", b_GetWindowPropertyAttributes),
    BFN("_ChangeWindowPropertyAttributes", b_ChangeWindowPropertyAttributes),
    BFN("_CopyWindowGroupName", b_CopyWindowGroupName),
    BFN("_SetWindowGroupName", b_SetWindowGroupName),
    BFN("_CountWindowGroupContents", b_CountWindowGroupContents),
    BFN("_GetWindowGroupContents", b_GetWindowGroupContents),
    BFN("_GetWindowGroupAttributes", b_GetWindowGroupAttributes),
    BFN("_GetWindowGroupLevelOfType", b_GetWindowGroupLevelOfType),
    BFN("_SetWindowGroupLevelOfType", b_SetWindowGroupLevelOfType_main),
    BFN("_GetWindowGroupOwner", b_GetWindowGroupOwner),
    BFN("_SetWindowGroupOwner", b_SetWindowGroupOwner),
    BFN("_GetWindowGroupRetainCount", b_GetWindowGroupRetainCount),
    BFN("_GetWindowGroupSibling", b_GetWindowGroupSibling),
    BFN("_GetWindowGroupParent", b_GetWindowGroupParent),
    BFN("_SendWindowGroupBehind", b_SendWindowGroupBehind),
    BFN("_IsWindowContainedInGroup", b_IsWindowContainedInGroup),
    BFN("_HIWindowGetCGWindowID", b_HIWindowGetCGWindowID),
    BFN("_HIWindowFromCGWindowID", b_HIWindowFromCGWindowID),
    BFN("_CloneWindow", b_CloneWindow),
    BFN("_GetWindowRetainCount", b_GetWindowRetainCount),
    BFN("_GetWindowOwnerCount", b_GetWindowOwnerCount),
    BFN("_GetWindowKind", b_GetWindowKind),
    BFN("_SetWindowKind", b_SetWindowKind),
    BFN("_GetWVariant", b_GetWVariant),
    BFN("_HIWindowGetScaleMode", b_HIWindowGetScaleMode),
    BFN("_HIGrowBoxViewIsTransparent", b_HIGrowBoxViewIsTransparent),
    BFN("_HIGrowBoxViewSetTransparent", b_HIGrowBoxViewSetTransparent),
    BFN("_CreateNewWindow", b_CreateNewWindow_main),
    BFN("_DisposeWindow", b_DisposeWindow_main),
    BFN("_ShowWindow", b_ShowWindow_main),
    BFN("_HideWindow", b_HideWindow_main),
    BFN("_ShowHide", b_ShowHide_main),
    BFN("_SelectWindow", b_SelectWindow_main),
    BFN("_BringToFront", b_BringToFront_main),
    BFN("_SendBehind", b_SendBehind_main),
    BFN("_ActivateWindow", b_ActivateWindow_main),
    BFN("_FrontWindow", b_FrontWindow),
    BFN("_FrontNonFloatingWindow", b_FrontNonFloatingWindow),
    BFN("_ActiveNonFloatingWindow", b_ActiveNonFloatingWindow),
    BFN("_GetUserFocusWindow", b_GetUserFocusWindow),
    BFN("_SetUserFocusWindow", b_SetUserFocusWindow),
    BFN("_IsWindowVisible", b_IsWindowVisible),
    BFN("_IsWindowActive", b_IsWindowActive),
    BFN("_IsValidWindowPtr", b_IsValidWindowPtr),
    BFN("_IsWindowCollapsed", b_IsWindowCollapsed),
    BFN("_CollapseWindow", b_CollapseWindow_main),
    BFN("_GetWindowClass", b_GetWindowClass),
    BFN("_GetWindowAttributes", b_GetWindowAttributes),
    BFN("_ChangeWindowAttributes", b_ChangeWindowAttributes_main),
    BFN("_GetWindowBounds", b_GetWindowBounds),
    BFN("_SetWindowBounds", b_SetWindowBounds_main),
    BFN("_GetWindowPortBounds", b_GetWindowPortBounds),
    BFN("_SizeWindow", b_SizeWindow_main),
    BFN("_MoveWindow", b_MoveWindow_main),
    BFN("_RepositionWindow", b_RepositionWindow_main),
    BFN("_SetWindowTitleWithCFString", b_SetWindowTitleWithCFString),
    BFN("_CopyWindowTitleAsCFString", b_CopyWindowTitleAsCFString),
    BFN("_SetWTitle", b_SetWTitle),
    BFN("_SetWRefCon", b_SetWRefCon),
    BFN("_GetWRefCon", b_GetWRefCon),
    BFN("_SetWindowProperty", b_SetWindowProperty),
    BFN("_GetWindowProperty", b_GetWindowProperty),
    BFN("_GetWindowPropertySize", b_GetWindowPropertySize),
    BFN("_RemoveWindowProperty", b_RemoveWindowProperty),
    BFN("_SetWindowAlpha", b_SetWindowAlpha),
    BFN("_GetWindowAlpha", b_GetWindowAlpha),
    BFN("_GetWindowResizeLimits", b_GetWindowResizeLimits),
    BFN("_CreateWindowGroup", b_CreateWindowGroup),
    BFN("_ReleaseWindowGroup", b_ReleaseWindowGroup),
    BFN("_RetainWindowGroup", b_RetainWindowGroup),
    BFN("_GetWindowGroupOfClass", b_GetWindowGroupOfClass),
    BFN("_SetWindowGroupParent", b_SetWindowGroupParent_main),
    BFN("_ChangeWindowGroupAttributes", b_ChangeWindowGroupAttributes),
    BFN("_SetWindowGroup", b_SetWindowGroup_main),
    BFN("_GetWindowGroup", b_GetWindowGroup),
    BFN("_SetWindowGroupLevel", b_SetWindowGroupLevel_main),
    BFN("_GetWindowGroupLevel", b_GetWindowGroupLevel),
    BFN("_FindWindow", b_FindWindow),
    BFN("_GetWindowPort", b_GetWindowPort),
    BFN("_GetWindowFromPort", b_GetWindowFromPort),
    BFN("_SetPort", b_SetPort),
    BFN("_GetPort", b_GetPort),
    BFN("_SetPortWindowPort", b_SetPortWindowPort),
    BFN("_GetQDGlobalsThePort", b_GetQDGlobalsThePort),
    BFN("_GetMouse", b_GetMouse),
    BFN("_BeginUpdate", b_BeginUpdate),
    BFN("_EndUpdate", b_EndUpdate),
    BFN("_InvalWindowRect", b_InvalWindowRect),
    BFN("_InvalWindowRgn", b_InvalWindowRgn),
    BFN("_ValidWindowRect", b_ValidWindowRect),
    BFN("_ValidWindowRgn", b_ValidWindowRgn),
    BFN("_QDFlushPortBuffer", b_QDFlushPortBuffer),
    BFN("_SetRect", b_SetRect),
    BFN("_OffsetRect", b_OffsetRect),
    BFN("_InsetRect", b_InsetRect),
    BFN("_EqualRect", b_EqualRect),
    BFN("_EmptyRect", b_EmptyRect),
    BFN("_PtInRect", b_PtInRect),
    BFN("_SectRect", b_SectRect),
    BFN("_UnionRect", b_UnionRect),
    BFN("_GetMainDevice", b_GetMainDevice),
    BFN("_GetDeviceList", b_GetDeviceList),
    BFN("_HIViewFindByID", b_HIViewFindByID),
    BFN("_CreateNibReference", b_CreateNibReference),
    BFN("_CreateNibReferenceWithCFBundle", b_CreateNibReferenceWithCFBundle),
    BFN("_DisposeNibReference", b_DisposeNibReference),
    BFN("_CreateWindowFromNib", b_CreateWindowFromNib_main),
    BFN("_SetMenuBarFromNib", b_SetMenuBarFromNib),
    BFN("_CreateMenuBarFromNib", b_CreateMenuBarFromNib),
    BFN("_CreateMenuFromNib", b_CreateMenuFromNib),
    BFN("_SetSystemUIMode", b_SetSystemUIMode),
    BFN("_GetSystemUIMode", b_GetSystemUIMode),
    BFN("_InitCursor", b_InitCursor),
    BFN("_HideCursor", b_HideCursor),
    BFN("_ShowCursor", b_ShowCursor),
    BFN("_ObscureCursor", b_ObscureCursor),
    BFN("_SetThemeCursor", b_SetThemeCursor),
    BFN("_SetCursor", b_SetCursor),
    BFN("_GetCursor", b_GetCursor),
    BFN("_QDRegisterNamedPixMapCursor", b_QDRegisterNamedPixMapCursor),
    BFN("_QDSetNamedPixMapCursor", b_QDSetNamedPixMapCursor),
    BFN("_QDUnregisterNamedPixMapCursor", b_QDUnregisterNamedPixMapCursor),
    BFN("_GetCurrentScrap", b_GetCurrentScrap),
    BFN("_ClearCurrentScrap", b_ClearCurrentScrap),
    BFN("_PutScrapFlavor", b_PutScrapFlavor),
    BFN("_GetScrapFlavorSize", b_GetScrapFlavorSize),
    BFN("_GetScrapFlavorData", b_GetScrapFlavorData),
    BFN("_GetScrapFlavorFlags", b_GetScrapFlavorFlags),
    BFN("_GetScrapByName", b_GetScrapByName),
    BFN("_ClearScrap", b_ClearScrap),
    BFN("_GetScrapFlavorCount", b_GetScrapFlavorCount),
    BFN("_GetScrapFlavorInfoList", b_GetScrapFlavorInfoList),
    BFN("_SetScrapPromiseKeeper", b_SetScrapPromiseKeeper),
    BFN("_CallInScrapPromises", b_CallInScrapPromises),
    BFN("_LoadScrap", b_LoadScrap),
    BFN("_UnloadScrap", b_LoadScrap),
    BFN("_NewScrapPromiseKeeperUPP", bridge_upp_new),
    BFN("_DisposeScrapPromiseKeeperUPP", bridge_upp_dispose),
    BFN("_InvokeScrapPromiseKeeperUPP", bridge_upp_invoke3),
    BFN("_GetCurrentProcess", b_GetCurrentProcess),
    BFN("_GetFrontProcess", b_GetFrontProcess),
    BFN("_IsProcessVisible", b_IsProcessVisible),
    BFN("_SameProcess", b_SameProcess),
    BFN("_GetNextProcess", b_GetNextProcess),
    BFN("_GetProcessInformation", b_GetProcessInformation),
    BFN("_GetProcessForPID", b_GetProcessForPID),
    BFN("_GetProcessPID", b_GetProcessPID),
    BFN("_GetProcessBundleLocation", b_GetProcessBundleLocation),
    BFN("_SetFrontProcess", b_SetFrontProcess),
    BFN("_SetFrontProcessWithOptions", b_SetFrontProcess),
    BFN("_ShowHideProcess", b_ShowHideProcess),
    BFN("_TransformProcessType", b_TransformProcessType),
    BFN("_CPSGetCurrentProcess", b_GetCurrentProcess),
    BFN("_CPSEnableForegroundOperation", b_CPSEnableForegroundOperation),
    BFN("_CPSSetFrontProcess", b_CPSSetFrontProcess),
    BFN("_ExitToShell", b_ExitToShell),
    BFN("_LSGetApplicationForURL", b_LSGetApplicationForURL),
    BFN("_LSFindApplicationForInfo", b_LSFindApplicationForInfo),
    BFN("_LSGetApplicationForInfo", b_LSGetApplicationForInfo),
    BFN("_GetStandardAlertDefaultParams", b_GetStandardAlertDefaultParams),
    BFN("_CFUserNotificationDisplayAlert", b_CFUserNotificationDisplayAlert),
    BFN("_NMInstall", b_NMInstall),
    BFN("_NMRemove", b_NMRemove),
};

void bridge_carbon_windows_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
