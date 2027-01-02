#import <AppKit/AppKit.h>

#include <math.h>
#include <unistd.h>

#include "bridge.h"
#include "cf.h"
#include "cgdisplay.h"
#include "cocoa_display.h"
#include "glcontext.h"
#include "glut_draw.h"
#include "surface_texture.h"
#include "../cpu/cpu.h"
#include "../gmem.h"
#include "../log.h"

void bridge_guest_exit(int status) __attribute__((noreturn));
void carbon_ui_ensure_app(void);

enum { MODE_INDEX = 1, MODE_DOUBLE = 2, MODE_ACCUM = 4, MODE_ALPHA = 8, MODE_DEPTH = 16, MODE_STENCIL = 32, MODE_MULTISAMPLE = 128,
       MODE_STEREO = 256 };
enum { ACTIVE_SHIFT = 1, ACTIVE_CTRL = 2, ACTIVE_ALT = 4 };
enum { CURSOR_INHERIT = 100, CURSOR_NONE = 101, CURSOR_CROSS = 102 };
enum { KEY_LEFT = 100, KEY_UP, KEY_RIGHT, KEY_DOWN, KEY_PAGE_UP, KEY_PAGE_DOWN, KEY_HOME, KEY_END, KEY_INSERT };

struct pixel_choice { int index, twice, accum, depth, stencil, samples, stereo, possible; };

struct callbacks {
    uint32_t display, reshape, keyboard, keyboard_up, special, special_up, mouse, motion, passive, entry, visibility, status, close;
};

struct glut_window;

@interface S32GlutView : NSView
{
@public
    struct glut_window *owner;
}
@end

@interface S32GlutWindow : NSWindow
@end

struct glut_window {
    int number, destroyed;
    struct glut_window *next, *parent;
    NSWindow *window;
    S32GlutView *view;
    struct cgl_ctx *context;
    struct cgl_pf *format;
    struct callbacks call;
    int x, y, width, height, placed;
    int want_display, want_reshape, shown, want_shown, reported_shown;
    int has_place, has_size, want_x, want_y, want_width, want_height, want_full, full, iconify;
    int cursor, menus[3], game, larger;
    NSRect windowed;
};

struct glut_menu { int number, destroyed, count; uint32_t call; struct glut_menu *next; struct menu_item *items; };
struct menu_item { char *title; int value, submenu; };
struct glut_timer { struct glut_timer *next; double due; uint32_t call, value; };

static struct glut_window *windows, *current;
static struct glut_menu *menus, *current_menu;
static struct glut_timer *timers;
static int window_count, init_x = -1, init_y = -1, init_width = 300, init_height = 300, init_mode = MODE_DEPTH, init_iconic, initialized;
static int in_input, modifiers, ignore_repeat, key_repeat = 1, menu_open;
static uint32_t idle_call, menu_state_call, menu_status_call;
static char *init_string;
static double started;
static int game_width, game_height, game_depth, game_rate, game_changed;
static struct glut_window *game_window;

static void warn(const char *format, ...) __attribute__((format(printf, 1, 2)));
static void warn(const char *format, ...)
{
    va_list list;
    va_start(list, format);
    fprintf(stderr, "GLUT Warning: ");
    vfprintf(stderr, format, list);
    fputc('\n', stderr);
    va_end(list);
}

static double now(void) { return [[NSProcessInfo processInfo] systemUptime]; }

static const char *text_at(uint32_t address) { return address ? g2h(address) : ""; }

static void make_current(struct glut_window *w)
{
    current = w;
    if (w && w->context) s32_cgl_make_current(w->context);
}

static void call_in(struct glut_window *w, uint32_t function, const uint32_t *args, unsigned count)
{
    if (!function || w->destroyed) return;
    make_current(w);
    cpu_call(function, args, count);
}

static struct glut_window *find_window(int number)
{
    for (struct glut_window *w = windows; w; w = w->next)
        if (w->number == number && !w->destroyed) return w;
    return NULL;
}

static struct glut_menu *find_menu(int number)
{
    for (struct glut_menu *m = menus; m; m = m->next)
        if (m->number == number && !m->destroyed) return m;
    return NULL;
}

static void screen_size(int *width, int *height)
{
    uint32_t w, h;
    s32_display_mode(&w, &h, NULL);
    *width = (int)w, *height = (int)h;
}

/* what a display mode or a display string asks for */

static struct pixel_choice choice_from_mode(int mode)
{
    return (struct pixel_choice){.index = mode & MODE_INDEX, .twice = !!(mode & MODE_DOUBLE), .accum = !!(mode & MODE_ACCUM),
                                 .depth = mode & MODE_DEPTH ? 24 : 0, .stencil = mode & MODE_STENCIL ? 8 : 0,
                                 .samples = mode & MODE_MULTISAMPLE ? 4 : 0, .stereo = !!(mode & MODE_STEREO), .possible = 1};
}

static struct pixel_choice choice_from_string(const char *text)
{
    struct pixel_choice p = {.possible = 1, .twice = 0};
    char *copy = strdup(text), *rest = copy, *word;
    while ((word = strsep(&rest, " \t"))) {
        size_t length = strcspn(word, "=<>!~");
        if (!length) continue;
        const char *compare = word + length;
        int has_value = *compare != 0, value = 1;
        char relation[3] = {compare[0], compare[0] && strchr("=<>~", compare[1]) && compare[1] ? compare[1] : 0, 0};
        if (has_value) value = atoi(compare + strlen(relation));
        word[length] = 0;
        int least = !strcmp(relation, "<") ? value - 1 : !strcmp(relation, ">") ? value + 1 : !strcmp(relation, "!=") ? (value ? 0 : 1) : value;
        if (!strcmp(word, "double")) p.twice = least > 0;
        else if (!strcmp(word, "single")) p.twice = least <= 0;
        else if (!strcmp(word, "depth")) p.depth = has_value ? least : 16;
        else if (!strcmp(word, "stencil")) p.stencil = least;
        else if (!strcmp(word, "samples")) p.samples = has_value ? least : 4;
        else if (!strcmp(word, "stereo")) p.stereo = least > 0;
        else if (!strcmp(word, "index")) p.index = least > 0;
        else if (!strncmp(word, "acc", 3)) p.accum = least > 0;
    }
    free(copy);
    if (p.depth > 32 || p.stencil > 8 || p.samples > 16) p.possible = 0;
    if (p.depth) p.depth = p.depth > 24 ? 32 : 24;
    if (p.stencil > 0) p.stencil = 8;
    return p;
}

static struct pixel_choice wanted(void) { return init_string ? choice_from_string(init_string) : choice_from_mode(init_mode); }

static struct cgl_pf *choose_format(const struct pixel_choice *want)
{
    int32_t list[32];
    int n = 0;
    list[n++] = kCGLPFAColorSize, list[n++] = 24;
    list[n++] = kCGLPFAAlphaSize, list[n++] = 8;
    list[n++] = kCGLPFAAccelerated;
    if (want->twice) list[n++] = kCGLPFADoubleBuffer;
    if (want->depth) list[n++] = kCGLPFADepthSize, list[n++] = want->depth;
    if (want->stencil) list[n++] = kCGLPFAStencilSize, list[n++] = want->stencil;
    if (want->accum) list[n++] = kCGLPFAAccumSize, list[n++] = 32;
    if (want->samples > 1) {
        list[n++] = kCGLPFASampleBuffers, list[n++] = 1;
        list[n++] = kCGLPFASamples, list[n++] = want->samples;
    }
    list[n] = 0;
    CGLError error = kCGLNoError;
    return s32_cgl_choose_list(list, &error);
}

static int mode_possible(void)
{
    struct pixel_choice want = wanted();
    if (want.index || want.stereo || !want.possible) return 0;
    struct cgl_pf *format = choose_format(&want);
    if (format) s32_cgl_pf_release(format);
    return format != NULL;
}

/* windows */

static void attach(struct glut_window *w)
{
    if (s32_headless()) s32_cgl_attach_offscreen(w->context, w->width, w->height);
    else s32_cgl_attach_view(w->context, w->view, NULL);
    if (!w->game || s32_headless()) return;
    uint32_t size = gcalloc(2, 4), context = s32_cgl_guest(w->context);
    gw32(size, (uint32_t)w->width);
    gw32(size + 4, (uint32_t)w->height);
    GUEST_GL(CGLSetParameter, context, kCGLCPSurfaceBackingSize, size);
    GUEST_GL(CGLEnable, context, kCGLCESurfaceBackingSize);
    gfree(size);
}

static int is_shown(const struct glut_window *w)
{
    for (; w; w = w->parent)
        if (!w->shown) return 0;
    return 1;
}

static void size_changed(struct glut_window *w)
{
    if (w->game || w->destroyed) return;
    NSSize size = [w->view bounds].size;
    int width = (int)fmax(1, lround(size.width)), height = (int)fmax(1, lround(size.height));
    if (width == w->width && height == w->height) return;
    w->width = width, w->height = height;
    w->want_reshape = w->want_display = 1;
    for (struct glut_window *child = windows; child; child = child->next)
        if (child->parent == w) child->want_display = 1;
    if (w->context) attach(w);
}

static void place_child(struct glut_window *w)
{
    [w->view setFrame:NSMakeRect(w->x, w->y, w->width, w->height)];
    if (w->context) attach(w);
    w->parent->want_display = 1;
}

static NSRect content_frame(int x, int y, int width, int height)
{
    CGFloat top = NSMaxY(s32_screen_area([[NSScreen screens] firstObject]));
    return NSMakeRect(x, top - y - height, width, height);
}

static void leave_full_screen(struct glut_window *w)
{
    if (!w->full) return;
    w->full = 0;
    [NSApp setPresentationOptions:NSApplicationPresentationDefault];
    [w->window setStyleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable];
    [[w->window standardWindowButton:NSWindowCloseButton] setEnabled:w->call.close != 0];
    if (w->larger) [w->view setBoundsSize:[w->view frame].size];
    w->larger = 0;
    [w->window setFrame:w->windowed display:YES];
    [w->window makeFirstResponder:w->view];
}

static void enter_full_screen(struct glut_window *w)
{
    if (w->full) return;
    w->full = 1;
    w->windowed = [w->window frame];
    [NSApp setPresentationOptions:NSApplicationPresentationHideDock | NSApplicationPresentationHideMenuBar];
    [w->window setStyleMask:NSWindowStyleMaskBorderless];
    [w->window setFrame:s32_screen_area([w->window screen] ?: [[NSScreen screens] firstObject]) display:YES];
    if (s32_display_lift() && [[w->window screen] isEqual:[[NSScreen screens] firstObject]]) {
        int width, height;
        screen_size(&width, &height);
        w->larger = 1;
        [w->view setBoundsSize:NSMakeSize(width, height)];
        size_changed(w);
    }
    [w->window makeFirstResponder:w->view];
}

/* carries out what the program asked of a window since the last time */
static void settle(struct glut_window *w)
{
    if (w->want_full) {
        w->want_full = 0;
        enter_full_screen(w);
    }
    if (w->has_place || w->has_size) {
        if (w->parent) {
            if (w->has_place) w->x = w->want_x, w->y = w->want_y;
            if (w->has_size && (w->want_width != w->width || w->want_height != w->height)) {
                w->width = w->want_width, w->height = w->want_height;
                w->want_reshape = 1;
            }
            w->want_display = 1;
            place_child(w);
        } else if (!w->game) {
            leave_full_screen(w);
            NSRect at = [w->window contentRectForFrameRect:[w->window frame]];
            CGFloat top = NSMaxY(s32_screen_area([[NSScreen screens] firstObject]));
            int x = w->has_place ? w->want_x : (int)at.origin.x, y = w->has_place ? w->want_y : (int)(top - NSMaxY(at));
            int width = w->has_size ? w->want_width : (int)at.size.width, height = w->has_size ? w->want_height : (int)at.size.height;
            [w->window setFrame:[w->window frameRectForContentRect:content_frame(x, y, width, height)] display:YES];
            size_changed(w);
        }
        w->has_place = w->has_size = 0;
    }
    if (w->want_shown != w->shown) {
        w->shown = w->want_shown;
        if (w->parent) {
            [w->view setHidden:!w->shown];
            w->parent->want_display = 1;
        } else if (w->shown) {
            if ([w->window isMiniaturized]) [w->window deminiaturize:nil];
            [w->window makeKeyAndOrderFront:nil];
        } else [w->window orderOut:nil];
        if (w->shown) w->want_display = 1;
    }
    if (w->iconify) {
        w->iconify = 0;
        if (!w->parent && !w->game) [w->window miniaturize:nil];
    }
}

static void report_shown(struct glut_window *w)
{
    int shown = is_shown(w) && !(w->window && [w->window isMiniaturized]);
    if (shown == w->reported_shown) return;
    w->reported_shown = shown;
    call_in(w, w->call.visibility, (uint32_t[]){(uint32_t)shown}, 1);
    call_in(w, w->call.status, (uint32_t[]){(uint32_t)shown}, 1);
}

static void redraw(struct glut_window *w)
{
    if (w->destroyed || !is_shown(w)) return;
    if (w->want_reshape) {
        w->want_reshape = 0;
        w->want_display = 1;
        if (w->call.reshape) call_in(w, w->call.reshape, (uint32_t[]){(uint32_t)w->width, (uint32_t)w->height}, 2);
        else {
            make_current(w);
            GUEST_GL(glViewport, 0, 0, (uint32_t)w->width, (uint32_t)w->height);
        }
    }
    if (w->want_display && !w->destroyed) {
        w->want_display = 0;
        call_in(w, w->call.display, NULL, 0);
    }
}

static int busy(void)
{
    for (struct glut_window *w = windows; w; w = w->next) {
        if (w->destroyed) return 1;
        if (w->want_full || w->has_place || w->has_size || w->want_shown != w->shown || w->iconify) return 1;
        if (is_shown(w) && (w->want_display || w->want_reshape)) return 1;
    }
    return 0;
}

static void sweep(void)
{
    for (struct glut_window **at = &windows; *at;) {
        struct glut_window *w = *at;
        int used = !w->destroyed;
        for (struct glut_window *other = windows; other && !used; other = other->next) used = other->parent == w;
        if (used) {
            at = &w->next;
            continue;
        }
        *at = w->next;
        free(w);
    }
}

static void update_windows(void)
{
    for (struct glut_window *w = windows; w; w = w->next)
        if (!w->destroyed) settle(w);
    for (struct glut_window *w = windows; w; w = w->next) {
        if (w->destroyed) continue;
        if (w->parent) report_shown(w);
        redraw(w);
        if (!w->parent && !w->destroyed) report_shown(w);
    }
}

@implementation S32GlutWindow
- (BOOL)canBecomeKeyWindow { return YES; }
- (BOOL)canBecomeMainWindow { return YES; }
@end

static int key_modifiers(NSEvent *event)
{
    NSEventModifierFlags flags = [event modifierFlags];
    return (flags & NSEventModifierFlagShift ? ACTIVE_SHIFT : 0) | (flags & NSEventModifierFlagControl ? ACTIVE_CTRL : 0) |
           (flags & NSEventModifierFlagOption ? ACTIVE_ALT : 0);
}

static void call_input(struct glut_window *w, uint32_t function, NSEvent *event, const uint32_t *args, unsigned count)
{
    if (!function) return;
    int before = in_input;
    modifiers = key_modifiers(event);
    in_input = 1;
    call_in(w, function, args, count);
    in_input = before;
}

static void point_in(struct glut_window *w, NSPoint in_window, int *x, int *y)
{
    NSPoint p = [w->view convertPoint:in_window fromView:nil];
    NSSize size = [w->view bounds].size;
    double sx = w->game && size.width > 0 ? w->width / size.width : 1, sy = w->game && size.height > 0 ? w->height / size.height : 1;
    *x = (int)floor(p.x * sx), *y = (int)floor(p.y * sy);
}

static int special_key(unichar character)
{
    if (character >= NSF1FunctionKey && character <= NSF12FunctionKey) return character - NSF1FunctionKey + 1;
    switch (character) {
    case NSLeftArrowFunctionKey: return KEY_LEFT;
    case NSUpArrowFunctionKey: return KEY_UP;
    case NSRightArrowFunctionKey: return KEY_RIGHT;
    case NSDownArrowFunctionKey: return KEY_DOWN;
    case NSPageUpFunctionKey: return KEY_PAGE_UP;
    case NSPageDownFunctionKey: return KEY_PAGE_DOWN;
    case NSHomeFunctionKey: return KEY_HOME;
    case NSEndFunctionKey: return KEY_END;
    case NSInsertFunctionKey:
    case NSHelpFunctionKey: return KEY_INSERT;
    default: return 0;
    }
}

static void pop_up_menu(struct glut_window *w, int number, NSEvent *event);

@implementation S32GlutView
- (BOOL)isFlipped { return YES; }
- (BOOL)isOpaque { return YES; }
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent *)event { (void)event; return YES; }
- (void)drawRect:(NSRect)rect
{
    [[NSColor blackColor] set];
    NSRectFill(rect);
}
- (void)setFrameSize:(NSSize)size
{
    [super setFrameSize:size];
    if (!owner || owner->parent) return;
    size_changed(owner);
    if ([self inLiveResize]) redraw(owner);
}
- (struct glut_window *)target:(NSEvent *)event
{
    BOOL key = [event type] == NSEventTypeKeyDown || [event type] == NSEventTypeKeyUp;
    NSPoint p = key ? [[self window] convertPointFromScreen:[NSEvent mouseLocation]] : [event locationInWindow];
    struct glut_window *found = owner;
    for (struct glut_window *w = windows; w; w = w->next) {
        if (w->destroyed || w->window != owner->window || !is_shown(w) || !w->parent) continue;
        if (NSPointInRect([w->view convertPoint:p fromView:nil], [w->view bounds])) found = w;
    }
    return found;
}
- (void)key:(NSEvent *)event down:(BOOL)down
{
    if (!owner || owner->destroyed) return;
    if ([event isARepeat] && (ignore_repeat || !key_repeat)) return;
    struct glut_window *w = [self target:event];
    uint32_t plain = down ? w->call.keyboard : w->call.keyboard_up, other = down ? w->call.special : w->call.special_up;
    if (!plain && !other) {
        w = owner;
        plain = down ? w->call.keyboard : w->call.keyboard_up, other = down ? w->call.special : w->call.special_up;
    }
    int x, y;
    point_in(w, [[self window] convertPointFromScreen:[NSEvent mouseLocation]], &x, &y);
    NSString *text = [event characters];
    for (NSUInteger k = 0; k < [text length]; ++k) {
        unichar character = [text characterAtIndex:k];
        int key = special_key(character);
        if (key) {
            call_input(w, other, event, (uint32_t[]){(uint32_t)key, (uint32_t)x, (uint32_t)y}, 3);
            continue;
        }
        if (character == NSDeleteFunctionKey) character = 8;
        if (character >= 0xf700 && character <= 0xf8ff) continue;
        const char *bytes = [[NSString stringWithCharacters:&character length:1] UTF8String];
        for (; bytes && (*bytes || !character); ++bytes) {
            call_input(w, plain, event, (uint32_t[]){(uint8_t)*bytes, (uint32_t)x, (uint32_t)y}, 3);
            if (!character) break;
        }
    }
}
- (void)keyDown:(NSEvent *)event { [self key:event down:YES]; }
- (void)keyUp:(NSEvent *)event { [self key:event down:NO]; }
- (void)button:(int)button down:(BOOL)down event:(NSEvent *)event
{
    if (!owner || owner->destroyed) return;
    if (down && owner->menus[button]) {
        pop_up_menu(owner, owner->menus[button], event);
        return;
    }
    int x, y;
    point_in(owner, [event locationInWindow], &x, &y);
    call_input(owner, owner->call.mouse, event, (uint32_t[]){(uint32_t)button, !down, (uint32_t)x, (uint32_t)y}, 4);
}
- (void)moved:(NSEvent *)event dragged:(BOOL)dragged
{
    if (!owner || owner->destroyed) return;
    int x, y;
    point_in(owner, [event locationInWindow], &x, &y);
    if (!dragged && (x < 0 || y < 0 || x >= owner->width || y >= owner->height)) return;
    call_input(owner, dragged ? owner->call.motion : owner->call.passive, event, (uint32_t[]){(uint32_t)x, (uint32_t)y}, 2);
}
- (void)mouseDown:(NSEvent *)event { [self button:0 down:YES event:event]; }
- (void)mouseUp:(NSEvent *)event { [self button:0 down:NO event:event]; }
- (void)mouseDragged:(NSEvent *)event { [self moved:event dragged:YES]; }
- (void)rightMouseDown:(NSEvent *)event { [self button:2 down:YES event:event]; }
- (void)rightMouseUp:(NSEvent *)event { [self button:2 down:NO event:event]; }
- (void)rightMouseDragged:(NSEvent *)event { [self moved:event dragged:YES]; }
- (void)otherMouseDown:(NSEvent *)event { if ([event buttonNumber] <= 2) [self button:1 down:YES event:event]; }
- (void)otherMouseUp:(NSEvent *)event { if ([event buttonNumber] <= 2) [self button:1 down:NO event:event]; }
- (void)otherMouseDragged:(NSEvent *)event { [self moved:event dragged:YES]; }
- (void)mouseMoved:(NSEvent *)event
{
    S32GlutView *view = [self target:event]->view;
    [view moved:event dragged:NO];
}
- (void)updateTrackingAreas
{
    [super updateTrackingAreas];
    for (NSTrackingArea *area in [[[self trackingAreas] copy] autorelease]) [self removeTrackingArea:area];
    NSTrackingArea *area = [[NSTrackingArea alloc] initWithRect:NSZeroRect
                                                        options:NSTrackingMouseEnteredAndExited | NSTrackingInVisibleRect | NSTrackingActiveInKeyWindow
                                                          owner:self userInfo:nil];
    [self addTrackingArea:area];
    [area release];
}
- (void)mouseEntered:(NSEvent *)event { if (owner && !owner->destroyed) call_input(owner, owner->call.entry, event, (uint32_t[]){1}, 1); }
- (void)mouseExited:(NSEvent *)event { if (owner && !owner->destroyed) call_input(owner, owner->call.entry, event, (uint32_t[]){0}, 1); }
- (void)resetCursorRects
{
    if (!owner) return;
    int kind = owner->cursor;
    for (struct glut_window *w = owner->parent; w && kind == CURSOR_INHERIT; w = w->parent) kind = w->cursor;
    NSCursor *cursor;
    switch (kind) {
    case 0: case 1: case CURSOR_INHERIT: return;
    case 2: cursor = [NSCursor pointingHandCursor]; break;
    case 3: cursor = [NSCursor disappearingItemCursor]; break;
    case 6: case 9: case CURSOR_CROSS: cursor = [NSCursor crosshairCursor]; break;
    case 8: cursor = [NSCursor IBeamCursor]; break;
    case 10: cursor = [NSCursor resizeUpDownCursor]; break;
    case 12: cursor = [NSCursor resizeUpCursor]; break;
    case 13: cursor = [NSCursor resizeDownCursor]; break;
    case 11: cursor = [NSCursor resizeLeftRightCursor]; break;
    case 14: case 16: case 19: cursor = [NSCursor resizeLeftCursor]; break;
    case 15: case 17: case 18: cursor = [NSCursor resizeRightCursor]; break;
    case CURSOR_NONE: {
        NSImage *empty = [[[NSImage alloc] initWithSize:NSMakeSize(16, 16)] autorelease];
        cursor = [[[NSCursor alloc] initWithImage:empty hotSpot:NSZeroPoint] autorelease];
        break;
    }
    default: return;
    }
    [self addCursorRect:[self bounds] cursor:cursor];
}
- (BOOL)windowShouldClose:(id)sender
{
    (void)sender;
    if (owner && !owner->destroyed) call_in(owner, owner->call.close, NULL, 0);
    return NO;
}
- (void)windowDidMiniaturize:(NSNotification *)note { (void)note; if (owner) report_shown(owner); }
- (void)windowDidDeminiaturize:(NSNotification *)note
{
    (void)note;
    if (!owner) return;
    owner->want_display = 1;
    report_shown(owner);
}
- (void)closeWindow:(id)sender { [[NSApp keyWindow] performClose:sender]; }
- (void)quit:(id)sender
{
    (void)sender;
    bridge_guest_exit(0);
}
@end

static void add_item(NSMenu *menu, NSString *title, SEL action, NSString *key, id target)
{
    NSMenuItem *item = [[NSMenuItem alloc] initWithTitle:title action:action keyEquivalent:key];
    [item setTarget:target];
    [menu addItem:item];
    [item release];
}

static void ensure_app(void)
{
    static int done;
    if (done++) return;
    carbon_ui_ensure_app();
    if ([NSApp mainMenu] && [[NSApp mainMenu] numberOfItems] > 1) return;
    static S32GlutView *target;
    target = [[S32GlutView alloc] initWithFrame:NSZeroRect];
    NSString *name = [[NSProcessInfo processInfo] processName];
    CFStringRef title = CFBundleGetValueForInfoDictionaryKey(cf_main_bundle(), kCFBundleNameKey);
    if (title && CFGetTypeID(title) == CFStringGetTypeID() && CFStringGetLength(title)) name = (NSString *)title;
    NSMenu *bar = [[NSMenu alloc] initWithTitle:@""], *app = [[NSMenu alloc] initWithTitle:name], *window = [[NSMenu alloc] initWithTitle:@"Window"];
    add_item(app, [@"Hide " stringByAppendingString:name], @selector(hide:), @"h", NSApp);
    add_item(app, @"Hide Others", @selector(hideOtherApplications:), @"", NSApp);
    add_item(app, @"Show All", @selector(unhideAllApplications:), @"", NSApp);
    [app addItem:[NSMenuItem separatorItem]];
    add_item(app, [@"Quit " stringByAppendingString:name], @selector(quit:), @"q", target);
    add_item(window, @"Close Window", @selector(closeWindow:), @"w", target);
    add_item(window, @"Minimize Window", @selector(performMiniaturize:), @"m", nil);
    for (NSMenu *menu in @[ app, window ]) {
        NSMenuItem *item = [bar addItemWithTitle:[menu title] action:NULL keyEquivalent:@""];
        [item setSubmenu:menu];
        [menu release];
    }
    [NSApp setMainMenu:bar];
    [bar release];
}

static struct glut_window *new_window(struct glut_window *parent, const char *title, NSRect frame, int width, int height, int game)
{
    struct pixel_choice want = wanted();
    struct cgl_pf *format = want.index ? NULL : choose_format(&want);
    if (!format) {
        warn("visual with necessary capabilities not found.");
        want = choice_from_mode(MODE_DEPTH | (want.twice ? MODE_DOUBLE : 0));
        format = choose_format(&want);
    }
    CGLError error = kCGLNoError;
    struct cgl_ctx *context = format ? s32_cgl_create(format, NULL, &error) : NULL;
    if (!context) {
        fprintf(stderr, "GLUT Fatal Error: could not create an OpenGL context.\n");
        bridge_guest_exit(1);
    }
    ensure_app();
    struct glut_window *w = calloc(1, sizeof(*w)), **end = &windows;
    while (*end) end = &(*end)->next;
    *end = w;
    *w = (struct glut_window){.number = ++window_count, .parent = parent, .format = format, .context = context, .width = width, .height = height,
                              .cursor = CURSOR_INHERIT, .want_reshape = 1, .want_display = 1, .want_shown = 1, .game = game, .iconify = init_iconic && !parent && !game};
    if (parent) {
        w->x = (int)frame.origin.x, w->y = (int)frame.origin.y;
        w->window = parent->window;
        w->view = [[S32GlutView alloc] initWithFrame:frame];
        [w->view setHidden:YES];
        [parent->view addSubview:w->view];
    } else if (game) {
        NSRect screen = [[[NSScreen screens] firstObject] frame];
        w->window = [[S32GlutWindow alloc] initWithContentRect:screen styleMask:NSWindowStyleMaskBorderless backing:NSBackingStoreBuffered defer:NO];
        [w->window setLevel:NSMainMenuWindowLevel + 1];
        [w->window setHidesOnDeactivate:YES];
        double f[4];
        s32_display_picture_in(screen.size.width, screen.size.height - s32_display_strip(), f);
        NSView *black = [[NSView alloc] initWithFrame:screen];
        [w->window setContentView:black];
        [black release];
        w->view = [[S32GlutView alloc] initWithFrame:NSMakeRect(floor(f[0]), floor(f[1]), floor(f[2]), floor(f[3]))];
        [black addSubview:w->view];
    } else {
        NSUInteger style = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable;
        w->window = [[S32GlutWindow alloc] initWithContentRect:frame styleMask:style backing:NSBackingStoreBuffered defer:NO];
        w->view = [[S32GlutView alloc] initWithFrame:NSMakeRect(0, 0, width, height)];
        [w->window setContentView:w->view];
        [[w->window standardWindowButton:NSWindowCloseButton] setEnabled:NO];
        [w->window setCollectionBehavior:NSWindowCollectionBehaviorFullScreenNone];
    }
    w->view->owner = w;
    if (!parent) {
        [w->window setBackgroundColor:[NSColor blackColor]];
        [w->window setReleasedWhenClosed:NO];
        [w->window setAcceptsMouseMovedEvents:YES];
        [w->window setDelegate:(id<NSWindowDelegate>)w->view];
        [w->window setTitle:[NSString stringWithUTF8String:title] ?: @""];
        [w->window makeFirstResponder:w->view];
    }
    attach(w);
    make_current(w);
    GUEST_GL(glViewport, 0, 0, (uint32_t)w->width, (uint32_t)w->height);
    if (!want.twice) {
        GUEST_GL(glDrawBuffer, GL_FRONT);
        GUEST_GL(glReadBuffer, GL_FRONT);
    }
    return w;
}

static void destroy_window(struct glut_window *w)
{
    if (!w || w->destroyed) return;
    for (struct glut_window *child = windows; child; child = child->next)
        if (child->parent == w) destroy_window(child);
    w->destroyed = 1;
    if (current == w) {
        current = NULL;
        s32_cgl_make_current(NULL);
    }
    if (game_window == w) game_window = NULL;
    w->view->owner = NULL;
    s32_cgl_detach(w->context);
    s32_cgl_release(w->context);
    s32_cgl_pf_release(w->format);
    w->context = NULL;
    [w->view removeFromSuperview];
    if (!w->parent) {
        if (w->full) [NSApp setPresentationOptions:NSApplicationPresentationDefault];
        [w->window setDelegate:nil];
        [w->window orderOut:nil];
        [w->window autorelease];
    } else w->parent->want_display = 1;
    [w->view release];
    w->view = nil;
    w->window = nil;
}

/* the loop */

static int run_timers(void)
{
    double at = now();
    int ran = 0;
    struct glut_timer *due = NULL, **end = &due;
    while (timers && timers->due <= at) {
        struct glut_timer *t = timers;
        timers = t->next;
        t->next = NULL;
        *end = t;
        end = &t->next;
    }
    while (due) {
        struct glut_timer *t = due;
        due = t->next;
        uint32_t call = t->call, value = t->value;
        free(t);
        if (call) cpu_call(call, &value, 1);
        ran = 1;
    }
    return ran;
}

/* a window that is not on the screen gets no events from AppKit */
static int send_unseen(NSEvent *event)
{
    NSWindow *window = [event window];
    if (![window isKindOfClass:[S32GlutWindow class]]) return 0;
    NSView *content = [window contentView], *view = [content hitTest:[event locationInWindow]] ?: content;
    if (![view isKindOfClass:[S32GlutView class]]) return 0;
    switch ([event type]) {
    case NSEventTypeKeyDown: [view keyDown:event]; return 1;
    case NSEventTypeKeyUp: [view keyUp:event]; return 1;
    case NSEventTypeLeftMouseDown: [view mouseDown:event]; return 1;
    case NSEventTypeLeftMouseUp: [view mouseUp:event]; return 1;
    case NSEventTypeLeftMouseDragged: [view mouseDragged:event]; return 1;
    case NSEventTypeRightMouseDown: [view rightMouseDown:event]; return 1;
    case NSEventTypeRightMouseUp: [view rightMouseUp:event]; return 1;
    case NSEventTypeOtherMouseDown: [view otherMouseDown:event]; return 1;
    case NSEventTypeOtherMouseUp: [view otherMouseUp:event]; return 1;
    case NSEventTypeMouseMoved: [view mouseMoved:event]; return 1;
    default: return 0;
    }
}

static int pump_events(double wait)
{
    int handled = 0;
    for (;;) {
        @autoreleasepool {
            if (wait <= 0 && (s32_event_poll_skip(UINT32_MAX, kCFRunLoopDefaultMode) || s32_event_poll_empty(kCFRunLoopDefaultMode))) return handled;
            NSDate *until = handled || wait <= 0 ? [NSDate distantPast] : wait > 1e6 ? [NSDate distantFuture] : [NSDate dateWithTimeIntervalSinceNow:wait];
            NSEvent *event = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:until inMode:NSDefaultRunLoopMode dequeue:YES];
            if (event) s32_event_peek_found(event);
            s32_event_poll_done(event != nil, UINT32_MAX);
            if (!event) return handled;
            handled = 1;
            if (!s32_headless() || !send_unseen(event)) [NSApp sendEvent:event];
            [NSApp updateWindows];
            if (busy()) return 1;
        }
    }
}

static void one_pass(int may_wait)
{
    @autoreleasepool {
        update_windows();
        sweep();
        int ran = run_timers();
        double wait = 0;
        if (may_wait && !ran && !idle_call && !busy()) wait = timers ? fmax(0, timers->due - now()) : 1e9;
        int handled = pump_events(wait);
        if (idle_call && !handled && !busy()) cpu_call(idle_call, NULL, 0);
    }
}

static void start_loop(void)
{
    static int activated;
    ensure_app();
    if (!activated++) [NSApp activateIgnoringOtherApps:YES];
}

BRIDGE(b_glutMainLoop)
{
    (void)c;
    if (!windows) {
        fprintf(stderr, "GLUT Fatal Error: main loop entered with no windows created.\n");
        bridge_guest_exit(1);
    }
    start_loop();
    for (;;) one_pass(1);
}

BRIDGE(b_glutCheckLoop)
{
    (void)c;
    start_loop();
    one_pass(0);
}

/* setting up */

static void parse_geometry(const char *text)
{
    int width, height, x, y, used = 0;
    if (sscanf(text, "%dx%d%n", &width, &height, &used) == 2) {
        if (width > 0 && height > 0) init_width = width, init_height = height;
        text += used;
    }
    if (*text == '=') ++text;
    if (sscanf(text, "%d%d", &x, &y) == 2) {
        int screen_width, screen_height;
        screen_size(&screen_width, &screen_height);
        const char *second = strpbrk(text + 1, "+-");
        init_x = *text == '-' ? screen_width - init_width + x : x;
        init_y = second && *second == '-' ? screen_height - init_height + y : y;
    }
}

static void to_resources(void)
{
    CFBundleRef bundle = cf_main_bundle();
    CFURLRef url = bundle ? CFBundleCopyResourcesDirectoryURL(bundle) : NULL;
    char path[1024];
    if (url && CFURLGetFileSystemRepresentation(url, true, (UInt8 *)path, sizeof(path)) && strstr(path, "/Contents/Resources")) chdir(path);
    if (url) CFRelease(url);
}

BRIDGE(b_glutInit)
{
    if (initialized++) {
        warn("glutInit being called a second time.");
        return;
    }
    started = now();
    uint32_t count_at = A(c, 0), list = A(c, 1);
    int32_t count = count_at ? (int32_t)gr32(count_at) : 0, used = 1;
    int stay = 0;
    for (; used < count && gr32(list + 4 * (uint32_t)used); ++used) {
        const char *word = text_at(gr32(list + 4 * (uint32_t)used));
        const char *next = used + 1 < count ? text_at(gr32(list + 4 * (uint32_t)(used + 1))) : NULL;
        if (!strcmp(word, "-geometry") && next) parse_geometry(next), ++used;
        else if (!strcmp(word, "-display") && next) ++used;
        else if (!strcmp(word, "-iconic")) init_iconic = 1;
        else if (!strcmp(word, "-useWorkingDir")) stay = 1;
        else if (strcmp(word, "-direct") && strcmp(word, "-indirect") && strcmp(word, "-gldebug") && strcmp(word, "-sync")) break;
    }
    if (used > 1 && count > 0) {
        for (int32_t k = used; k <= count; ++k) gw32(list + 4 * (uint32_t)(k - used + 1), k < count ? gr32(list + 4 * (uint32_t)k) : 0);
        gw32(count_at, (uint32_t)(count - used + 1));
    }
    if (!stay) to_resources();
    ensure_app();
}

BRIDGE(b_glutInitDisplayMode)
{
    init_mode = (int)A(c, 0);
    free(init_string);
    init_string = NULL;
}

BRIDGE(b_glutInitDisplayString)
{
    free(init_string);
    init_string = A(c, 0) ? strdup(text_at(A(c, 0))) : NULL;
}

BRIDGE(b_glutInitWindowPosition) { init_x = (int)A(c, 0), init_y = (int)A(c, 1); }

BRIDGE(b_glutInitWindowSize)
{
    if ((int32_t)A(c, 0) > 0) init_width = (int)A(c, 0);
    if ((int32_t)A(c, 1) > 0) init_height = (int)A(c, 1);
}

BRIDGE(b_glutCreateWindow)
{
    static int made;
    int x = init_x, y = init_y;
    if (x < 0 || y < 0) x = 60 + 22 * (made % 10), y = 80 + 22 * (made % 10), ++made;
    struct glut_window *w = new_window(NULL, text_at(A(c, 0)), content_frame(x, y, init_width, init_height), init_width, init_height, 0);
    w->x = x, w->y = y;
    R32(c, w->number);
}

BRIDGE(b_glutCreateSubWindow)
{
    struct glut_window *parent = find_window((int)A(c, 0));
    if (!parent) {
        warn("glutCreateSubWindow attempted on bogus window.");
        R32(c, 0);
        return;
    }
    int x = (int)A(c, 1), y = (int)A(c, 2), width = (int)A(c, 3), height = (int)A(c, 4);
    if (x < 0) x += parent->width;
    if (y < 0) y += parent->height;
    if (width <= 0) width += parent->width;
    if (height <= 0) height += parent->height;
    R32(c, new_window(parent, "", NSMakeRect(x, y, width < 1 ? 1 : width, height < 1 ? 1 : height), width < 1 ? 1 : width, height < 1 ? 1 : height, 0)->number);
}

BRIDGE(b_glutDestroyWindow)
{
    struct glut_window *w = find_window((int)A(c, 0));
    if (w) destroy_window(w);
    else warn("glutDestroyWindow attempted on bogus window.");
}

BRIDGE(b_glutSetWindow)
{
    struct glut_window *w = find_window((int)A(c, 0));
    if (w) make_current(w);
    else warn("glutSetWindow attempted on bogus window.");
}

BRIDGE(b_glutGetWindow) { R32(c, current ? current->number : 0); }

static struct glut_window *here(const char *what, int top)
{
    if (!current) {
        warn("%s attempted with no current window.", what);
        return NULL;
    }
    if (top && current->parent) {
        warn("%s attempted on subwindow %d", what, current->number);
        return NULL;
    }
    return current;
}

BRIDGE(b_glutSetWindowTitle)
{
    struct glut_window *w = here("glutSetWindowTitle", 1);
    if (w) [w->window setTitle:[NSString stringWithUTF8String:text_at(A(c, 0))] ?: @""];
}

BRIDGE(b_glutSetIconTitle)
{
    struct glut_window *w = here("glutSetIconTitle", 1);
    if (w) [w->window setMiniwindowTitle:[NSString stringWithUTF8String:text_at(A(c, 0))] ?: @""];
}

BRIDGE(b_glutPositionWindow)
{
    struct glut_window *w = here("glutPositionWindow", 0);
    if (w) w->has_place = 1, w->want_x = (int)A(c, 0), w->want_y = (int)A(c, 1), w->want_full = 0;
}

BRIDGE(b_glutReshapeWindow)
{
    struct glut_window *w = here("glutReshapeWindow", 0);
    if (!w) return;
    if ((int32_t)A(c, 0) <= 0 || (int32_t)A(c, 1) <= 0) {
        warn("glutReshapeWindow: non-positive window size.");
        return;
    }
    w->has_size = 1, w->want_width = (int)A(c, 0), w->want_height = (int)A(c, 1), w->want_full = 0;
}

BRIDGE(b_glutFullScreen)
{
    struct glut_window *w = here("glutFullScreen", 1);
    if (w && !w->game) w->want_full = 1, w->has_place = w->has_size = 0;
}

BRIDGE(b_glutShowWindow)
{
    struct glut_window *w = here("glutShowWindow", 0);
    (void)c;
    if (!w) return;
    w->want_shown = 1;
    if (!w->parent && w->shown && [w->window isMiniaturized]) w->shown = 0;
}

BRIDGE(b_glutHideWindow)
{
    struct glut_window *w = here("glutHideWindow", 0);
    (void)c;
    if (w) w->want_shown = 0;
}

BRIDGE(b_glutIconifyWindow)
{
    struct glut_window *w = here("glutIconifyWindow", 1);
    (void)c;
    if (w) w->iconify = 1;
}

static void restack(int front)
{
    struct glut_window *w = here(front ? "glutPopWindow" : "glutPushWindow", 0);
    if (!w) return;
    if (!w->parent) {
        if (front) [w->window orderFront:nil];
        else [w->window orderBack:nil];
        return;
    }
    NSView *other = nil;
    for (NSView *view in [w->parent->view subviews])
        if (view != w->view && [view isKindOfClass:[S32GlutView class]] && (front || !other)) other = view;
    if (!other) return;
    [w->view retain];
    [w->parent->view addSubview:w->view positioned:front ? NSWindowAbove : NSWindowBelow relativeTo:other];
    [w->view release];
    w->want_display = 1;
}

BRIDGE(b_glutPopWindow) { (void)c; restack(1); }
BRIDGE(b_glutPushWindow) { (void)c; restack(0); }

BRIDGE(b_glutSetCursor)
{
    struct glut_window *w = here("glutSetCursor", 0);
    if (!w) return;
    w->cursor = (int)A(c, 0);
    [w->window invalidateCursorRectsForView:w->view];
    for (struct glut_window *child = windows; child; child = child->next)
        if (!child->destroyed && child->parent && child->window == w->window) [w->window invalidateCursorRectsForView:child->view];
}

static void screen_place(const struct glut_window *w, int *x, int *y)
{
    *x = *y = 0;
    if (w->game) return;
    NSRect r = [w->view convertRect:[w->view bounds] toView:nil];
    r = [w->window convertRectToScreen:r];
    *x = (int)lround(r.origin.x), *y = (int)lround(NSMaxY(s32_screen_area([[NSScreen screens] firstObject])) - NSMaxY(r));
}

BRIDGE(b_glutWarpPointer)
{
    struct glut_window *w = here("glutWarpPointer", 0);
    if (!w) return;
    int x, y;
    screen_place(w, &x, &y);
    GUEST_GL(CGWarpMouseCursorPosition, glut_word(x + (int32_t)A(c, 0)), glut_word(y + (int32_t)A(c, 1)));
}

BRIDGE(b_glutPostRedisplay) { (void)c; if (current) current->want_display = 1; }

BRIDGE(b_glutPostWindowRedisplay)
{
    struct glut_window *w = find_window((int)A(c, 0));
    if (w) w->want_display = 1;
}

BRIDGE(b_glutSwapBuffers) { (void)c; if (current) s32_cgl_flush(current->context); }

/* callbacks */

#define WINDOW_CALLBACK(name, field) BRIDGE(b_##name) { if (here(#name, 0)) current->call.field = A(c, 0); }
WINDOW_CALLBACK(glutDisplayFunc, display)
WINDOW_CALLBACK(glutReshapeFunc, reshape)
WINDOW_CALLBACK(glutKeyboardFunc, keyboard)
WINDOW_CALLBACK(glutKeyboardUpFunc, keyboard_up)
WINDOW_CALLBACK(glutSpecialFunc, special)
WINDOW_CALLBACK(glutSpecialUpFunc, special_up)
WINDOW_CALLBACK(glutMouseFunc, mouse)
WINDOW_CALLBACK(glutMotionFunc, motion)
WINDOW_CALLBACK(glutPassiveMotionFunc, passive)
WINDOW_CALLBACK(glutEntryFunc, entry)
WINDOW_CALLBACK(glutVisibilityFunc, visibility)
WINDOW_CALLBACK(glutWindowStatusFunc, status)

BRIDGE(b_glutWMCloseFunc)
{
    struct glut_window *w = here("glutWMCloseFunc", 1);
    if (!w) return;
    w->call.close = A(c, 0);
    [[w->window standardWindowButton:NSWindowCloseButton] setEnabled:w->call.close != 0];
}

BRIDGE(b_glutIdleFunc) { idle_call = A(c, 0); }
BRIDGE(b_glutMenuStateFunc) { menu_state_call = A(c, 0); }
BRIDGE(b_glutMenuStatusFunc) { menu_status_call = A(c, 0); }

BRIDGE(b_glutTimerFunc)
{
    if (!A(c, 1)) return;
    struct glut_timer *t = malloc(sizeof(*t)), **at = &timers;
    *t = (struct glut_timer){.due = now() + ((int32_t)A(c, 0) > 0 ? A(c, 0) / 1000.0 : 0), .call = A(c, 1), .value = A(c, 2)};
    while (*at && (*at)->due <= t->due) at = &(*at)->next;
    t->next = *at;
    *at = t;
}

BRIDGE(b_nothing) { (void)c; }

BRIDGE(b_glutGetModifiers)
{
    if (!in_input) warn("glutCurrentModifiers: do not call outside core input callback.");
    R32(c, in_input ? modifiers : 0);
}

BRIDGE(b_glutIgnoreKeyRepeat) { ignore_repeat = A(c, 0) != 0; }
BRIDGE(b_glutSetKeyRepeat) { key_repeat = A(c, 0) == 2 ? 1 : (int)A(c, 0); }

/* menus */

@interface S32GlutMenuTarget : NSObject
@end

static struct glut_window *menu_window;
static struct glut_menu *chosen_menu;
static int chosen_value;

@implementation S32GlutMenuTarget
- (void)choose:(NSMenuItem *)item
{
    struct glut_menu *m = find_menu((int)[[item representedObject] intValue]);
    chosen_menu = m;
    chosen_value = (int)[item tag];
}
@end

static NSMenu *host_menu(int number, int depth)
{
    static S32GlutMenuTarget *target;
    if (!target) target = [[S32GlutMenuTarget alloc] init];
    struct glut_menu *m = find_menu(number);
    NSMenu *menu = [[[NSMenu alloc] initWithTitle:@""] autorelease];
    [menu setAutoenablesItems:NO];
    for (int k = 0; m && k < m->count && depth < 16; ++k) {
        NSString *title = [NSString stringWithUTF8String:m->items[k].title] ?: [NSString stringWithCString:m->items[k].title encoding:NSISOLatin1StringEncoding];
        NSMenuItem *item = [menu addItemWithTitle:title ?: @"" action:@selector(choose:) keyEquivalent:@""];
        [item setTag:m->items[k].value];
        [item setRepresentedObject:@(m->number)];
        [item setTarget:target];
        if (m->items[k].submenu) [item setSubmenu:host_menu(m->items[k].submenu, depth + 1)];
    }
    return menu;
}

static void report_menu(struct glut_window *w, int open, int x, int y)
{
    menu_open = open;
    call_in(w, menu_state_call, (uint32_t[]){(uint32_t)open}, 1);
    call_in(w, menu_status_call, (uint32_t[]){(uint32_t)open, (uint32_t)x, (uint32_t)y}, 3);
}

static void pop_up_menu(struct glut_window *w, int number, NSEvent *event)
{
    int x, y;
    point_in(w, [event locationInWindow], &x, &y);
    menu_window = w;
    chosen_menu = NULL;
    report_menu(w, 1, x, y);
    if (!s32_headless()) [NSMenu popUpContextMenu:host_menu(number, 0) withEvent:event forView:w->view];
    if (w->destroyed) return;
    if (!s32_headless()) point_in(w, [[w->window contentView] window] ? [w->window mouseLocationOutsideOfEventStream] : NSZeroPoint, &x, &y);
    report_menu(w, 0, x, y);
    if (!chosen_menu) return;
    current_menu = chosen_menu;
    call_in(w, chosen_menu->call, (uint32_t[]){(uint32_t)chosen_value}, 1);
}

BRIDGE(b_glutCreateMenu)
{
    int number = 1;
    while (find_menu(number)) ++number;
    struct glut_menu *m = calloc(1, sizeof(*m));
    *m = (struct glut_menu){.number = number, .call = A(c, 0), .next = menus};
    menus = current_menu = m;
    R32(c, number);
}

BRIDGE(b_glutDestroyMenu)
{
    struct glut_menu *m = find_menu((int)A(c, 0));
    if (!m) {
        warn("glutDestroyMenu attempted on bogus menu.");
        return;
    }
    m->destroyed = 1;
    if (current_menu == m) current_menu = NULL;
}

BRIDGE(b_glutGetMenu) { R32(c, current_menu ? current_menu->number : 0); }

BRIDGE(b_glutSetMenu)
{
    struct glut_menu *m = find_menu((int)A(c, 0));
    if (m) current_menu = m;
    else warn("glutSetMenu attempted on bogus menu.");
}

static void set_item(struct menu_item *item, uint32_t title, int value, int submenu)
{
    free(item->title);
    *item = (struct menu_item){strdup(text_at(title)), value, submenu};
}

static void append_item(uint32_t title, int value, int submenu)
{
    struct glut_menu *m = current_menu;
    if (!m) return;
    m->items = realloc(m->items, sizeof(*m->items) * (size_t)(m->count + 1));
    m->items[m->count].title = NULL;
    set_item(&m->items[m->count++], title, value, submenu);
}

static struct menu_item *item_at(int entry)
{
    if (current_menu && entry >= 1 && entry <= current_menu->count) return &current_menu->items[entry - 1];
    warn("Current menu has no %d item.", entry);
    return NULL;
}

BRIDGE(b_glutAddMenuEntry) { append_item(A(c, 0), (int)A(c, 1), 0); }
BRIDGE(b_glutAddSubMenu) { append_item(A(c, 0), 0, (int)A(c, 1)); }

BRIDGE(b_glutChangeToMenuEntry)
{
    struct menu_item *item = item_at((int)A(c, 0));
    if (item) set_item(item, A(c, 1), (int)A(c, 2), 0);
}

BRIDGE(b_glutChangeToSubMenu)
{
    struct menu_item *item = item_at((int)A(c, 0));
    if (item) set_item(item, A(c, 1), 0, (int)A(c, 2));
}

BRIDGE(b_glutRemoveMenuItem)
{
    struct menu_item *item = item_at((int)A(c, 0));
    if (!item) return;
    free(item->title);
    memmove(item, item + 1, (size_t)((char *)(current_menu->items + current_menu->count) - (char *)(item + 1)));
    current_menu->count--;
}

BRIDGE(b_glutAttachMenu)
{
    if (current && current_menu && A(c, 0) < 3) current->menus[A(c, 0)] = current_menu->number;
}

BRIDGE(b_glutDetachMenu)
{
    if (current && current_menu && A(c, 0) < 3 && current->menus[A(c, 0)] == current_menu->number) current->menus[A(c, 0)] = 0;
}

/* asking */

static int format_value(int32_t attribute)
{
    if (!current) return 0;
    CGLError error = kCGLNoError;
    return s32_cgl_describe(current->format, 0, attribute, &error);
}

static int gl_integer(GLenum name)
{
    if (!current) return 0;
    uint32_t at = gcalloc(4, 4);
    GUEST_GL(glGetIntegerv, name, at);
    int value = (int)gr32(at);
    gfree(at);
    return value;
}

BRIDGE(b_glutGet)
{
    int value = -1, width, height;
    struct glut_window *w = current;
    uint32_t what = A(c, 0);
    if (!w && what >= 100 && what <= 123) {
        R32(c, 0);
        return;
    }
    switch (what) {
    case 100:
    case 101: {
        int x = 0, y = 0;
        if (w->shown || !w->parent) screen_place(w, &x, &y);
        value = what == 100 ? x : y;
        break;
    }
    case 102: value = w->width; break;
    case 103: value = w->height; break;
    case 104: value = gl_integer(GL_RED_BITS) + gl_integer(GL_GREEN_BITS) + gl_integer(GL_BLUE_BITS) + gl_integer(GL_ALPHA_BITS); break;
    case 105: value = gl_integer(GL_STENCIL_BITS); break;
    case 106: value = gl_integer(GL_DEPTH_BITS); break;
    case 107: value = gl_integer(GL_RED_BITS); break;
    case 108: value = gl_integer(GL_GREEN_BITS); break;
    case 109: value = gl_integer(GL_BLUE_BITS); break;
    case 110: value = gl_integer(GL_ALPHA_BITS); break;
    case 111: value = gl_integer(GL_ACCUM_RED_BITS); break;
    case 112: value = gl_integer(GL_ACCUM_GREEN_BITS); break;
    case 113: value = gl_integer(GL_ACCUM_BLUE_BITS); break;
    case 114: value = gl_integer(GL_ACCUM_ALPHA_BITS); break;
    case 115: value = !!format_value(kCGLPFADoubleBuffer); break;
    case 116: value = 1; break;
    case 117: value = w->parent ? w->parent->number : 0; break;
    case 118:
        value = 0;
        for (struct glut_window *child = windows; child; child = child->next) value += child->parent == w && !child->destroyed;
        break;
    case 119: value = 0; break;
    case 120: value = format_value(kCGLPFASamples); break;
    case 121: value = 0; break;
    case 122: value = w->cursor; break;
    case 123: value = 0; break;
    case 200:
    case 201:
        screen_size(&width, &height);
        value = what == 200 ? width : height;
        break;
    case 202:
    case 203: {
        CGSize size = CGDisplayScreenSize(CGMainDisplayID());
        value = (int)(what == 202 ? size.width : size.height);
        break;
    }
    case 300: value = current_menu ? current_menu->count : 0; break;
    case 400: value = mode_possible(); break;
    case 500: value = init_x; break;
    case 501: value = init_y; break;
    case 502: value = init_width; break;
    case 503: value = init_height; break;
    case 504: value = init_mode; break;
    case 700:
        if (!started) started = now();
        value = (int)((now() - started) * 1000);
        break;
    default: warn("invalid glutGet parameter: %d", (int)what); break;
    }
    R32(c, value);
}

BRIDGE(b_glutDeviceGet)
{
    static const int8_t answers[17] = {1, 1, 0, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0, -1, 0, 0, 0};
    uint32_t what = A(c, 0);
    int value = what >= 600 && what <= 616 ? answers[what - 600] : -1;
    if (what == 610) value = ignore_repeat;
    if (what == 611) value = key_repeat;
    if (value < 0) warn("invalid glutDeviceGet parameter: %d", (int)what);
    R32(c, value);
}

BRIDGE(b_glutLayerGet)
{
    uint32_t what = A(c, 0);
    R32(c, what == 800 || what == 801 || what == 802 || what == 804 ? 0 : -1);
}

BRIDGE(b_glutVideoResizeGet) { R32(c, A(c, 0) == 900 || A(c, 0) == 901 ? 0 : -1); }

BRIDGE(b_glutGetColor)
{
    warn("glutGetColor: current window is RGBA");
    RD(c, -1);
}

BRIDGE(b_glutSetColor) { (void)c; warn("glutSetColor: current window is RGBA"); }

BRIDGE(b_glutEstablishOverlay)
{
    (void)c;
    warn("glutEstablishOverlay: overlays are not possible.");
}

static uint32_t gl_result(const char *name, uint32_t argument)
{
    uint32_t id = 0;
    return glut_gl(name, &id, (uint32_t[]){argument, 0});
}

BRIDGE(b_glutExtensionSupported)
{
    const char *name = text_at(A(c, 0)), *list = current ? text_at(gl_result("_glGetString", GL_EXTENSIONS)) : "";
    size_t length = strlen(name);
    int found = 0;
    for (const char *at = list; length && !strchr(name, ' ') && (at = strstr(at, name)); at += length)
        if ((at == list || at[-1] == ' ') && (at[length] == ' ' || !at[length])) found = 1;
    R32(c, found);
}

BRIDGE(b_glutGetProcAddress)
{
    char name[256];
    snprintf(name, sizeof(name), "_%s", text_at(A(c, 0)));
    R32(c, bridge_function(name) ? bridge_lookup(name) : 0);
}

BRIDGE(b_glutReportErrors)
{
    (void)c;
    for (uint32_t error, k = 0; current && k < 32 && (error = gl_result("_glGetError", 0)); ++k)
        warn("GL error: %s", text_at(gl_result("_gluErrorString", error)));
}

/* game mode */

static void parse_game_mode(const char *text)
{
    uint32_t width, height, depth;
    s32_display_desktop(&width, &height);
    s32_display_mode(NULL, NULL, &depth);
    game_width = (int)width, game_height = (int)height, game_depth = (int)depth, game_rate = 60;
    int a, b, used = 0;
    if (sscanf(text, "%dx%d%n", &a, &b, &used) == 2) game_width = a, game_height = b, text += used;
    for (; *text; text += *text != 0) {
        if (*text == ':') game_depth = atoi(text + 1);
        else if (*text == '@') game_rate = atoi(text + 1);
        else if (isalpha((unsigned char)*text)) {
            size_t word = strcspn(text, "=<>~!");
            const char *number = text + word + strspn(text + word, "=<>~!");
            int value = atoi(number);
            if (!strncmp(text, "width", 5)) game_width = value;
            else if (!strncmp(text, "height", 6)) game_height = value;
            else if (!strncmp(text, "bpp", 3)) game_depth = value;
            else if (!strncmp(text, "hertz", 5)) game_rate = value;
            text = number + strcspn(number, " ");
            if (!*text) break;
        }
    }
}

static int game_mode_possible(void)
{
    uint32_t sizes[128][2], width, height;
    s32_display_desktop(&width, &height);
    if (!game_width) parse_game_mode("");
    if ((uint32_t)game_width == width && (uint32_t)game_height == height) return 1;
    int count = s32_display_sizes(sizes, 128);
    for (int k = 0; k < count && k < 128; ++k)
        if (sizes[k][0] == (uint32_t)game_width && sizes[k][1] == (uint32_t)game_height) return 1;
    return 0;
}

BRIDGE(b_glutGameModeString) { parse_game_mode(text_at(A(c, 0))); }

BRIDGE(b_glutEnterGameMode)
{
    uint32_t width, height;
    if (!game_mode_possible()) {
        s32_display_desktop(&width, &height);
        warn("glutEnterGameMode: %dx%d is not possible.", game_width, game_height);
        game_width = (int)width, game_height = (int)height;
    }
    struct glut_window *before = game_window;
    s32_display_mode(&width, &height, NULL);
    game_changed = width != (uint32_t)game_width || height != (uint32_t)game_height;
    s32_display_switch((uint32_t)game_width, (uint32_t)game_height, game_depth == 16 ? 16 : 32);
    if (before) destroy_window(before);
    game_window = new_window(NULL, "game mode", NSZeroRect, game_width, game_height, 1);
    R32(c, game_window->number);
}

BRIDGE(b_glutLeaveGameMode)
{
    (void)c;
    if (!game_window) {
        warn("not in game mode so cannot leave game mode");
        return;
    }
    uint32_t width, height;
    destroy_window(game_window);
    game_window = NULL;
    s32_display_desktop(&width, &height);
    s32_display_switch(width, height, 32);
}

BRIDGE(b_glutGameModeGet)
{
    int value = -1;
    switch (A(c, 0)) {
    case 0: value = game_window != NULL; break;
    case 1: value = game_mode_possible(); break;
    case 2: value = game_width ? game_width : -1; break;
    case 3: value = game_height ? game_height : -1; break;
    case 4: value = game_width ? game_depth : -1; break;
    case 5: value = game_width ? game_rate : -1; break;
    case 6: value = game_changed; break;
    }
    R32(c, value);
}

BRIDGE(b_glutSurfaceTexture)
{
    struct glut_window *w = here("glutSurfaceTexture", 0), *shown = find_window((int)A(c, 2));
    if (w && shown) s32_cgl_surface_texture(w->context, (GLenum)A(c, 0), (GLenum)A(c, 1), shown->context);
}

static const struct bridge_def defs[] = {
    BFN("_glutMainLoop", b_glutMainLoop),
    BFN("_glutCheckLoop", b_glutCheckLoop),
    BFN("_glutInit", b_glutInit),
    BFN("_glutInitDisplayMode", b_glutInitDisplayMode),
    BFN("_glutInitDisplayString", b_glutInitDisplayString),
    BFN("_glutInitWindowPosition", b_glutInitWindowPosition),
    BFN("_glutInitWindowSize", b_glutInitWindowSize),
    BFN("_glutCreateWindow", b_glutCreateWindow),
    BFN("_glutCreateSubWindow", b_glutCreateSubWindow),
    BFN("_glutDestroyWindow", b_glutDestroyWindow),
    BFN("_glutSetWindow", b_glutSetWindow),
    BFN("_glutGetWindow", b_glutGetWindow),
    BFN("_glutSetWindowTitle", b_glutSetWindowTitle),
    BFN("_glutSetIconTitle", b_glutSetIconTitle),
    BFN("_glutPositionWindow", b_glutPositionWindow),
    BFN("_glutReshapeWindow", b_glutReshapeWindow),
    BFN("_glutFullScreen", b_glutFullScreen),
    BFN("_glutShowWindow", b_glutShowWindow),
    BFN("_glutHideWindow", b_glutHideWindow),
    BFN("_glutIconifyWindow", b_glutIconifyWindow),
    BFN("_glutPopWindow", b_glutPopWindow),
    BFN("_glutPushWindow", b_glutPushWindow),
    BFN("_glutSetCursor", b_glutSetCursor),
    BFN("_glutWarpPointer", b_glutWarpPointer),
    BFN("_glutPostRedisplay", b_glutPostRedisplay),
    BFN("_glutPostWindowRedisplay", b_glutPostWindowRedisplay),
    BFN("_glutSwapBuffers", b_glutSwapBuffers),
    BFN("_glutWMCloseFunc", b_glutWMCloseFunc),
    BFN("_glutIdleFunc", b_glutIdleFunc),
    BFN("_glutMenuStateFunc", b_glutMenuStateFunc),
    BFN("_glutMenuStatusFunc", b_glutMenuStatusFunc),
    BFN("_glutTimerFunc", b_glutTimerFunc),
    BFN("_glutGetModifiers", b_glutGetModifiers),
    BFN("_glutIgnoreKeyRepeat", b_glutIgnoreKeyRepeat),
    BFN("_glutSetKeyRepeat", b_glutSetKeyRepeat),
    BFN("_glutCreateMenu", b_glutCreateMenu),
    BFN("_glutDestroyMenu", b_glutDestroyMenu),
    BFN("_glutGetMenu", b_glutGetMenu),
    BFN("_glutSetMenu", b_glutSetMenu),
    BFN("_glutAddMenuEntry", b_glutAddMenuEntry),
    BFN("_glutAddSubMenu", b_glutAddSubMenu),
    BFN("_glutChangeToMenuEntry", b_glutChangeToMenuEntry),
    BFN("_glutChangeToSubMenu", b_glutChangeToSubMenu),
    BFN("_glutRemoveMenuItem", b_glutRemoveMenuItem),
    BFN("_glutAttachMenu", b_glutAttachMenu),
    BFN("_glutDetachMenu", b_glutDetachMenu),
    BFN("_glutGet", b_glutGet),
    BFN("_glutDeviceGet", b_glutDeviceGet),
    BFN("_glutLayerGet", b_glutLayerGet),
    BFN("_glutVideoResizeGet", b_glutVideoResizeGet),
    BFN("_glutGetColor", b_glutGetColor),
    BFN("_glutSetColor", b_glutSetColor),
    BFN("_glutEstablishOverlay", b_glutEstablishOverlay),
    BFN("_glutExtensionSupported", b_glutExtensionSupported),
    BFN("_glutGetProcAddress", b_glutGetProcAddress),
    BFN("_glutReportErrors", b_glutReportErrors),
    BFN("_glutGameModeString", b_glutGameModeString),
    BFN("_glutEnterGameMode", b_glutEnterGameMode),
    BFN("_glutLeaveGameMode", b_glutLeaveGameMode),
    BFN("_glutGameModeGet", b_glutGameModeGet),
    BFN("_glutDisplayFunc", b_glutDisplayFunc),
    BFN("_glutReshapeFunc", b_glutReshapeFunc),
    BFN("_glutKeyboardFunc", b_glutKeyboardFunc),
    BFN("_glutKeyboardUpFunc", b_glutKeyboardUpFunc),
    BFN("_glutSpecialFunc", b_glutSpecialFunc),
    BFN("_glutSpecialUpFunc", b_glutSpecialUpFunc),
    BFN("_glutMouseFunc", b_glutMouseFunc),
    BFN("_glutMotionFunc", b_glutMotionFunc),
    BFN("_glutPassiveMotionFunc", b_glutPassiveMotionFunc),
    BFN("_glutEntryFunc", b_glutEntryFunc),
    BFN("_glutVisibilityFunc", b_glutVisibilityFunc),
    BFN("_glutWindowStatusFunc", b_glutWindowStatusFunc),
    BFN("_glutRemoveOverlay", b_nothing),
    BFN("_glutUseLayer", b_nothing),
    BFN("_glutPostOverlayRedisplay", b_nothing),
    BFN("_glutPostWindowOverlayRedisplay", b_nothing),
    BFN("_glutShowOverlay", b_nothing),
    BFN("_glutHideOverlay", b_nothing),
    BFN("_glutOverlayDisplayFunc", b_nothing),
    BFN("_glutCopyColormap", b_nothing),
    BFN("_glutSetupVideoResizing", b_nothing),
    BFN("_glutStopVideoResizing", b_nothing),
    BFN("_glutVideoResize", b_nothing),
    BFN("_glutVideoPan", b_nothing),
    BFN("_glutSurfaceTexture", b_glutSurfaceTexture),
    BFN("_glutForceJoystickFunc", b_nothing),
    BFN("_glutJoystickFunc", b_nothing),
    BFN("_glutSpaceballMotionFunc", b_nothing),
    BFN("_glutSpaceballRotateFunc", b_nothing),
    BFN("_glutSpaceballButtonFunc", b_nothing),
    BFN("_glutButtonBoxFunc", b_nothing),
    BFN("_glutDialsFunc", b_nothing),
    BFN("_glutTabletMotionFunc", b_nothing),
    BFN("_glutTabletButtonFunc", b_nothing),
};

void bridge_glut_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
    bridge_glut_draw_register();
    bridge_glut_tubes_register();
}
