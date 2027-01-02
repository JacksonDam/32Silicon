#define GL_SILENCE_DEPRECATION
#import <AppKit/AppKit.h>
#include <stdatomic.h>
#include <dlfcn.h>
#include <limits.h>
#include <ImageIO/ImageIO.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/CGLIOSurface.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>

#include "bridge.h"
#include "cgdisplay.h"
#include "cfm.h"
#include "cocoa_display.h"
#include "frame_pace.h"
#include "glcontext.h"
#include "../record.h"
#include "handles.h"
#include "saved_settings.h"
#include "surface_texture.h"
#include "window.h"
#include "window_surface.h"
#include "../log.h"

struct cwindow *carbon_window_for_ns(NSWindow *ns);
id objc_loadWeakRetained(id *location);
IMP objc_native_imp(id self, SEL sel);

#include <objc/runtime.h>
#include <pthread.h>
#include <stdlib.h>

#ifdef S32_MGL
#import <QuartzCore/CAMetalLayer.h>
#import <QuartzCore/CATransaction.h>
#endif

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

enum {
    PF_MAGIC = 0x53334c50,
    CTX_MAGIC = 0x53334c43,
};

enum drawable_kind {
    DRAWABLE_NONE,
    DRAWABLE_VIEW,
    DRAWABLE_VDF,
};

struct cgl_pf {
    uint32_t magic;
    CGLPixelFormatObj host;
    GLint screens;
    int fullscreen;
    int offscreen;
    int refs;
    uint32_t handle;
};

@interface S32GLView : NSView
@end

@implementation S32GLView
- (NSView *)hitTest:(NSPoint)point
{
    (void)point;
    return nil;
}
- (BOOL)mouseDownCanMoveWindow
{
    return [[self superview] mouseDownCanMoveWindow];
}
- (BOOL)isOpaque
{
    return YES;
}
@end

#ifdef S32_MGL
/* Steam's overlay remembers the layers it has drawn on without keeping them, and looks at one of them again when a game makes
   its window anew. So a layer is never freed: it waits here for the next window. */
static NSMutableArray *spare_layers;
static pthread_mutex_t spare_lock = PTHREAD_MUTEX_INITIALIZER;

static void give_layer_back(CAMetalLayer *layer)
{
    [layer removeFromSuperlayer];
    layer.drawableSize = CGSizeMake(1, 1);
    pthread_mutex_lock(&spare_lock);
    if (!spare_layers) spare_layers = [[NSMutableArray alloc] init];
    [spare_layers addObject:layer];
    pthread_mutex_unlock(&spare_lock);
    [layer release];
}

static CAMetalLayer *take_layer(void)
{
    pthread_mutex_lock(&spare_lock);
    CAMetalLayer *layer = [[spare_layers lastObject] retain];
    if (layer) [spare_layers removeLastObject];
    pthread_mutex_unlock(&spare_lock);
    return layer ? layer : [[CAMetalLayer alloc] init];
}

@interface S32MetalView : NSView {
    CAMetalLayer *metal;
}
- (id)initWithFrame:(NSRect)frame layer:(CAMetalLayer *)layer;
@end

/* Apple's performance HUD is drawn into the picture that macOS shows. With a small picture it would be enlarged and blurred
   with it, so with the HUD on the picture is enlarged first. */
static int hud_on(void)
{
    static int on = -1;
    if (on < 0) {
        const char *text = getenv("MTL_HUD_ENABLED");
        on = text && atoi(text);
    }
    return on;
}

/* Apple's performance HUD asks the view of a layer it has seen for its window a little later, on the main thread, and calls
   what -methodForSelector: gives for it. When the view has left its window by then, it calls nothing and the program ends. So
   it is told of this instead of no window. */
@interface S32NoWindow : NSObject
@end

@implementation S32NoWindow
- (NSRect)frame { return NSZeroRect; }
- (NSScreen *)screen { return [NSScreen mainScreen]; }
- (NSView *)contentView { return nil; }
@end

static id window_or_none(NSView *view, SEL selector)
{
    (void)selector;
    static S32NoWindow *none;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ none = [[S32NoWindow alloc] init]; });
    NSWindow *window = [view window];
    return window ? (id)window : none;
}

@implementation S32MetalView
- (IMP)methodForSelector:(SEL)selector
{
    return selector == @selector(window) && hud_on() ? (IMP)window_or_none : [super methodForSelector:selector];
}
- (id)initWithFrame:(NSRect)frame layer:(CAMetalLayer *)layer
{
    if ((self = [super initWithFrame:frame])) {
        metal = [layer retain];
        if (@available(macOS 14.0, *)) [self setClipsToBounds:NO];
        [self setWantsLayer:YES];
    }
    return self;
}
- (void)dealloc
{
    CAMetalLayer *layer = metal;
    [super dealloc];
    give_layer_back(layer);
}
- (NSView *)hitTest:(NSPoint)point
{
    (void)point;
    return nil;
}
- (BOOL)mouseDownCanMoveWindow
{
    return [[self superview] mouseDownCanMoveWindow];
}
- (BOOL)isOpaque
{
    return YES;
}
- (BOOL)wantsUpdateLayer
{
    return YES;
}
- (CALayer *)makeBackingLayer
{
    return metal;
}
@end

/* What a context shows itself with. Guests attach and detach views on threads the main thread may be
   waiting for, so only the view itself, made and moved by metal_place, belongs to the main thread. */
@interface S32MetalSurface : NSObject {
@public
    CAMetalLayer *layer;
    S32MetalView *view;
    NSView *parent;
    NSRect frame;
    int fill, placed;
}
@end

@implementation S32MetalSurface
- (void)dealloc
{
    /* a thread may have shown pictures in it before the main thread came to make the view, which gives it back otherwise */
    if (view) [layer release];
    else if (layer) give_layer_back(layer);
    [view release];
    [super dealloc];
}
@end
#endif

@interface S32FullScreenWindow : NSWindow {
@public
    NSInteger behind; /* the program's key window: a real full screen context leaves it the keyboard. This one takes it, or
                         AppKit would not send it the mouse's movement, and passes the keys on */
}
@end

@implementation S32FullScreenWindow
- (BOOL)canBecomeKeyWindow
{
    return YES;
}
- (BOOL)canBecomeMainWindow
{
    return YES;
}
- (void)keyDown:(NSEvent *)event { (void)event; }
- (void)sendEvent:(NSEvent *)event
{
    NSEventType type = [event type];
    if (type == NSEventTypeKeyDown || type == NSEventTypeKeyUp || type == NSEventTypeFlagsChanged) {
        NSWindow *window = behind > 0 ? [NSApp windowWithWindowNumber:behind] : nil;
        if (window && window != self && [window isVisible] && !carbon_window_for_ns(window)) {
            [window sendEvent:event];
            return;
        }
    }
    [super sendEvent:event];
}
@end

struct guest_lock {
    _Atomic uintptr_t owner;
    unsigned depth;
    _Atomic int waiting;
    pthread_mutex_t mutex;
    pthread_cond_t opened;
};

struct cgl_ctx {
    uint32_t guest, macros;
    CGLContextObj host;
    struct cgl_pf *pf;
    int refs;
    int gone, leaving; /* destroyed, but still in use; its window is being let go */
    int external;
    enum drawable_kind kind;
    int fullscreen;
    int in_pbuffer; /* drawn into a pixel buffer, which has a fixed size */
    int perspective;
    int picture_decided;
    double picture_aspect;
    int vdf_pending, vdf_counted;
    int sized_once;
    int scaled, want_backing, backing_off, scale_pending;
    GLint want_size[2], shown_size[2];
    int view_size[2];
    GLint mode_size[2]; /* of a view in a window shown larger than the program made it, or 0 */
    struct s32_vdf vdf;
    struct gmem_watch memory; /* that the program lets it draw into */
    NSOpenGLContext *ns;
    S32GLView *view;
    int view_live;
    int borrowed; /* ns is the program's object, not kept: its full screen ends when the program lets go of it */
    id program;   /* that object, weak */
    NSWindow *window;
    void *user;
    void *mgl;
    int mgl_single;
    struct guest_lock lock; /* CGLLockContext's; a context on Metal has no use for the host context's */
    id metal_surface;
    id shown_in; /* the view an NSOpenGLContext was given last, weak */
    int metal_best;
    int surface_size[2], pixel_size[2], covers_screen;
    int whole[2], whole_on;
    int swap_interval, refresh; /* the refresh rate of its screen, 0 while unknown */
    uint32_t surface_id;
    GLint depth_bits, stencil_bits, samples; /* what its pixel format asks for */
    struct s32_pace pace;
    struct cgl_ctx *next;
};

/* src/fixes/steady_frames.c: 60 frames a second on every display, whatever the settings for the frame limit and V-Sync say */
static int steady;

int s32_cgl_steady_frames(void)
{
    const char *text = getenv("S32_STEADY_FRAMES");
    return steady = text && *text ? atoi(text) != 0 : s32_saved_setting("SteadyFramesDoom3Prey", 0);
}

static double frame_rate(void) { return steady ? 60 : s32_frame_limit(); }
static int forced_sync(void) { return steady ? 1 : s32_vsync(); }

/* How many refreshes of the display each frame stays, or 0 if that many frames a second don't fit its rate, which is a whole
   number here: 59 also stands for 59.94 */
static int refreshes(const struct cgl_ctx *ctx, double rate)
{
    if (!ctx->refresh) return 1;
    int n = (int)lround(ctx->refresh / rate);
    double over = n * rate - ctx->refresh;
    return over >= 0 && over <= 1 ? n : 0;
}

/* Where the display keeps the time, the frames come a trace faster, so that never one is missing when it needs it. */
static uint64_t frame_period(const struct cgl_ctx *ctx, int synced)
{
    double rate = frame_rate();
    if (!rate) return 0;
    return (uint64_t)llround((synced && refreshes(ctx, rate) ? 0.9999e9 : 1e9) / rate);
}

#ifdef S32_MGL
extern int s32_mgl_enabled;
void *s32_mgl_create(void *share, int core);
void s32_mgl_destroy(void *ctx);
void s32_mgl_capture(int core);
void s32_mgl_attach_offscreen(void *ctx, int width, int height, int depth, int stencil, int samples);
void s32_mgl_present(void *ctx);
int s32_mgl_read_frame(void *ctx, int width, int height, uint8_t *rgba);
void s32_mgl_present_layer(void *ctx, void *layer, int width, int height, int sync);
void s32_mgl_threads(void *ctx);
int s32_mgl_front_drawn(void *ctx);
void s32_mgl_present_front(void *ctx, void *layer, int width, int height);
void s32_mgl_set_surface(void *ctx, int width, int height, int depth, int stencil, int samples);
void s32_mgl_set_pixels(void *ctx, int width, int height);
void s32_mgl_fill_view(void *ctx);
void s32_mgl_set_whole(void *ctx, int width, int height, int cut_height);
int s32_mgl_draws_whole(void *ctx);
void *s32_mgl_device(void *ctx);
void s32_mgl_single_buffered(void *ctx);
void s32_mgl_format(void *ctx, int depth, int stencil, int accumulation, int auxiliary);
void s32_mgl_copy_state(void *source, void *target, unsigned mask);
int s32_mgl_surface_texture(void *ctx, GLenum target, GLenum internal, void *surface);
void s32_mgl_show(void *ctx);
extern int mgl_ties;
#endif

static pthread_mutex_t lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
static struct cgl_ctx *contexts;
int s32_gl_vdf_live;
static int memory_live; /* contexts that draw into memory of the program */

static uint32_t object_size(void)
{
    return 4 + 4 * s32_gl_dispatch_slots() + 8;
}

static uint32_t magic_offset(void) { return object_size(); }
static uint32_t record_offset(void) { return object_size() + 8; }

static void run_on_main(void (^block)(void)) { s32_main_now(block); }

static uint16_t *slot_of_stub;
static uint32_t *slot_thunk;
static uint32_t *slot_target;

static uint32_t stub_id(uint32_t address)
{
    return (address - STUB_BASE) / STUB_SIZE;
}

static uint32_t resolve_slot(unsigned slot)
{
    const char *name = s32_gl_dispatch_name(slot);
    char fallback[32];
    if (!name) {
        snprintf(fallback, sizeof(fallback), "_gli_slot_%u", slot);
        name = fallback;
    }
    uint32_t target = bridge_lookup(name);
    if (!target) target = bridge_resolve(name, "OpenGL", 0);
    __atomic_store_n(&slot_target[slot], target, __ATOMIC_RELEASE);
    return target;
}

static __thread uint32_t thunk_rend;
static __thread CGLContextObj thunk_host;
static __thread unsigned thunk_generation;
static unsigned generation;

static void vdf_build(struct cgl_ctx *ctx);

static void gli_thunk(struct gcall *c)
{
    unsigned slot = slot_of_stub[c->id];
    uint32_t target = __atomic_load_n(&slot_target[slot], __ATOMIC_ACQUIRE);
    if (!target) target = resolve_slot(slot);
    uint32_t rend = A(c, 0);
    unsigned now = __atomic_load_n(&generation, __ATOMIC_RELAXED);
    if (rend != thunk_rend || now != thunk_generation) {
        thunk_rend = rend;
        thunk_generation = now;
        thunk_host = s32_cgl_host_context(rend);
    }
    CGLContextObj host = thunk_host;
    CGLContextObj previous = NULL;
    int swapped = 0;
    if (host) {
        CGLContextObj now = CGLGetCurrentContext();
        if (now != host) {
            previous = now;
            CGLSetCurrentContext(host);
            swapped = 1;
            struct cgl_ctx *ctx = s32_gl_vdf_live ? s32_cgl_from_guest(rend) : NULL;
            if (ctx && ctx->vdf_pending) vdf_build(ctx);
        }
    }
    struct gcall sub = *c;
    sub.args = c->args + 1;
    sub.id = stub_id(target);
    sub.pop = 0;
    bridge_dispatch(sub.id, &sub);
    if (swapped) CGLSetCurrentContext(previous);
    c->eax = sub.eax;
    c->edx = sub.edx;
    c->fp = sub.fp;
    c->fpv = sub.fpv;
}

static void make_thunks(void)
{
    if (slot_thunk) return;
    unsigned slots = s32_gl_dispatch_slots();
    slot_of_stub = calloc(STUB_CAPACITY, sizeof(*slot_of_stub));
    slot_target = calloc(slots, sizeof(*slot_target));
    uint32_t *thunks = calloc(slots, sizeof(*thunks));
    for (unsigned k = 0; k < slots; ++k) {
        const char *name = s32_gl_dispatch_name(k);
        char label[96];
        if (name) snprintf(label, sizeof(label), "_gli%s", name);
        else snprintf(label, sizeof(label), "_gli_slot_%u", k);
        thunks[k] = bridge_callback(gli_thunk, strdup(label));
        slot_of_stub[stub_id(thunks[k])] = (uint16_t)k;
    }
    slot_thunk = thunks;
}

static struct cgl_ctx *record_locked(CGLContextObj host)
{
    for (struct cgl_ctx *ctx = contexts; ctx; ctx = ctx->next) {
        if (ctx->host == host) return ctx;
    }
    return NULL;
}

static struct cgl_ctx *new_record(CGLContextObj host, struct cgl_pf *pf, int external)
{
    pthread_mutex_lock(&lock);
    make_thunks();
    struct cgl_ctx *ctx = calloc(1, sizeof(*ctx));
    s32_record_opengl();
    ctx->host = host;
    ctx->pf = pf;
    ctx->refs = 1;
    ctx->external = external;
    pthread_mutex_init(&ctx->lock.mutex, NULL);
    pthread_cond_init(&ctx->lock.opened, NULL);
    if (pf) ++pf->refs;
    unsigned slots = s32_gl_dispatch_slots();
    uint32_t guest = gcalloc(1, record_offset() + 8);
    gw32(guest, guest);
    for (unsigned k = 0; k < slots; ++k) gw32(guest + 4 + 4 * k, slot_thunk[k]);
    gw32(guest + magic_offset(), CTX_MAGIC);
    gw64(guest + record_offset(), (uint64_t)(uintptr_t)ctx);
    ctx->guest = guest;
    ctx->next = contexts;
    contexts = ctx;
    ++generation;
    pthread_mutex_unlock(&lock);
    if (getenv("S32_GL_MPENGINE")) CGLEnable(host, kCGLCEMPEngine);
    return ctx;
}

/* What the macros of aglMacro.h find behind an AGLContext */
uint32_t s32_cgl_new_macro_record(struct cgl_ctx *ctx)
{
    uint32_t size = 4 + 4 * s32_gl_dispatch_slots(), record = gcalloc(1, size + 4);
    memcpy(g2h(record), g2h(ctx->guest), size);
    return ctx->macros = record;
}

static __thread struct {
    uint32_t guest;
    unsigned generation;
    struct cgl_ctx *ctx;
} last;

struct cgl_ctx *s32_cgl_from_guest(uint32_t guest)
{
    typeof(last) *l = &last;
    if (guest && guest == l->guest && l->generation == __atomic_load_n(&generation, __ATOMIC_RELAXED)) return l->ctx;
    if (!guest || !gmem_is_mapped(guest, record_offset() + 8) || gr32(guest + magic_offset()) != CTX_MAGIC)
        return NULL;
    struct cgl_ctx *found = NULL;
    pthread_mutex_lock(&lock);
    for (struct cgl_ctx *ctx = contexts; ctx; ctx = ctx->next) {
        if (ctx->guest == guest) found = ctx;
    }
    l->guest = guest;
    l->ctx = found;
    l->generation = generation;
    pthread_mutex_unlock(&lock);
    return found;
}

struct cgl_ctx *s32_cgl_from_host(CGLContextObj host)
{
    pthread_mutex_lock(&lock);
    struct cgl_ctx *ctx = host ? record_locked(host) : NULL;
    pthread_mutex_unlock(&lock);
    return ctx;
}

uint32_t s32_cgl_guest_context(CGLContextObj host)
{
    if (!host) return 0;
    pthread_mutex_lock(&lock);
    struct cgl_ctx *ctx = record_locked(host);
    uint32_t guest = ctx ? ctx->guest : 0;
    pthread_mutex_unlock(&lock);
    if (guest) return guest;
    CGLRetainContext(host);
    pthread_mutex_lock(&lock);
    ctx = record_locked(host);
    int late = ctx != NULL;
    if (!ctx) ctx = new_record(host, NULL, 1);
    guest = ctx->guest;
    pthread_mutex_unlock(&lock);
    if (late) CGLReleaseContext(host);
    return guest;
}

unsigned s32_cgl_generation(void)
{
    return __atomic_load_n(&generation, __ATOMIC_RELAXED);
}

void *s32_cgl_mgl_for_host(CGLContextObj host)
{
    struct cgl_ctx *ctx = s32_cgl_from_host(host);
    return ctx ? ctx->mgl : NULL;
}

CGLContextObj s32_cgl_host_context(uint32_t guest)
{
    struct cgl_ctx *ctx = s32_cgl_from_guest(guest);
    return ctx ? ctx->host : NULL;
}

uint32_t s32_cgl_guest(struct cgl_ctx *ctx) { return ctx ? ctx->guest : 0; }
CGLContextObj s32_cgl_host(struct cgl_ctx *ctx) { return ctx ? ctx->host : NULL; }
void *s32_cgl_user(struct cgl_ctx *ctx) { return ctx ? ctx->user : NULL; }
void s32_cgl_set_user(struct cgl_ctx *ctx, void *user) { ctx->user = user; }

/* Which context each thread has current. Apple's CGL frees one that a program destroys while another thread still has it, and
   that thread's next call crashes. Mini Ninjas does so when it changes the resolution. Here such a context lives until the
   last thread has let go of it. */
struct user {
    _Atomic(CGLContextObj) now, next; /* and the one it is about to have */
    _Atomic int taken;
    struct user *after;
};

static _Atomic(struct user *) users;
static _Atomic int gone_contexts;
static __thread struct user *me;
static pthread_key_t thread_end;

static void bury(void);

static void thread_ends(void *user)
{
    struct user *u = user;
    me = NULL;
    if (gone_contexts && u->now) CGLSetCurrentContext(NULL);
    u->now = NULL;
    u->taken = 0;
    bury();
}

static void new_thread_end(void) { pthread_key_create(&thread_end, thread_ends); }

static struct user *this_user(void)
{
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    if (me) return me;
    pthread_once(&once, new_thread_end);
    struct user *u = users;
    for (int none = 0; u && !atomic_compare_exchange_strong(&u->taken, &none, 1); none = 0) u = u->after;
    if (!u) {
        u = calloc(1, sizeof(*u));
        u->taken = 1;
        u->after = users;
        while (!atomic_compare_exchange_weak(&users, &u->after, u)) {}
    }
    u->now = CGLGetCurrentContext();
    pthread_setspecific(thread_end, u);
    return me = u;
}

void s32_cgl_entering(CGLContextObj host)
{
    this_user()->next = host;
    s32_surface_texture_entering(host);
}

void s32_cgl_entered(void)
{
    struct user *u = this_user();
    u->now = CGLGetCurrentContext();
    u->next = NULL;
    s32_surface_texture_entered();
    bury();
}

static __thread CGLContextObj tls_host;
static __thread struct cgl_ctx *tls_ctx;
static __thread unsigned tls_generation;

static struct cgl_ctx *current_record(void)
{
    CGLContextObj host = CGLGetCurrentContext();
    if (!host) return NULL;
    unsigned now = __atomic_load_n(&generation, __ATOMIC_RELAXED);
    if (host != tls_host || now != tls_generation) {
        tls_host = host;
        tls_generation = now;
        tls_ctx = s32_cgl_from_host(host);
    }
    return tls_ctx;
}

static void vdf_build(struct cgl_ctx *ctx)
{
    if (ctx->mgl) {
        ctx->vdf_pending = 0;
        return;
    }
    struct s32_vdf *v = &ctx->vdf;
    ctx->vdf_pending = 0;
    GLint old_draw = 0, old_read = 0, old_rb = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING_EXT, &old_draw);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING_EXT, &old_read);
    glGetIntegerv(GL_RENDERBUFFER_BINDING_EXT, &old_rb);
    int first = !v->fbo;
    if (first) {
        glGenFramebuffersEXT(1, &v->fbo);
        glGenRenderbuffersEXT(1, &v->color);
        GLint depth = 24, stencil = 0;
        CGLPixelFormatObj format = CGLGetPixelFormat(ctx->host);
        if (format) {
            CGLDescribePixelFormat(format, 0, kCGLPFADepthSize, &depth);
            CGLDescribePixelFormat(format, 0, kCGLPFAStencilSize, &stencil);
            CGLDescribePixelFormat(format, 0, kCGLPFADoubleBuffer, &v->double_buffer);
        }
        if (depth || stencil) glGenRenderbuffersEXT(1, &v->depth);
        v->draw_mode = v->read_mode = v->double_buffer ? GL_BACK : GL_FRONT;
    }
    glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, v->color);
    glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_RGBA8, v->width, v->height);
    if (v->depth) {
        glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, v->depth);
        glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_DEPTH24_STENCIL8_EXT, v->width, v->height);
    }
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, v->fbo);
    if (first) {
        glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_RENDERBUFFER_EXT, v->color);
        if (v->depth) {
            glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_DEPTH_ATTACHMENT_EXT, GL_RENDERBUFFER_EXT, v->depth);
            glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_STENCIL_ATTACHMENT_EXT, GL_RENDERBUFFER_EXT, v->depth);
        }
    }
    GLenum status = glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT);
    if (status != GL_FRAMEBUFFER_COMPLETE_EXT)
        s32_warn("gl: offscreen drawable %dx%d is incomplete (0x%04x)", v->width, v->height, status);
    glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, (GLuint)old_rb);
    glBindFramebufferEXT(GL_DRAW_FRAMEBUFFER_EXT, old_draw && (GLuint)old_draw != v->fbo ? (GLuint)old_draw : v->fbo);
    glBindFramebufferEXT(GL_READ_FRAMEBUFFER_EXT, old_read && (GLuint)old_read != v->fbo ? (GLuint)old_read : v->fbo);
    s32_gl_forget_bindings();
    if (!ctx->sized_once) {
        GLint viewport[4] = {0, 0, 0, 0};
        ctx->sized_once = 1;
        glGetIntegerv(GL_VIEWPORT, viewport); /* set already when the context had a window before */
        if (!viewport[2] && !viewport[3]) {
            glViewport(0, 0, v->width, v->height);
            glScissor(0, 0, v->width, v->height);
        }
    }
    s32_debug("gl: context %08x renders offscreen at %dx%d", ctx->guest, v->width, v->height);
}

struct s32_vdf *s32_gl_vdf_current(void)
{
    struct cgl_ctx *ctx = current_record();
    if (!ctx || (ctx->kind != DRAWABLE_VDF && !ctx->scaled)) return NULL;
    if (ctx->mgl) return &ctx->vdf;
    if (ctx->vdf_pending) vdf_build(ctx);
    return &ctx->vdf;
}

static void with_current(struct cgl_ctx *ctx, void (^block)(void))
{
    CGLContextObj previous = CGLGetCurrentContext();
    if (previous != ctx->host) CGLSetCurrentContext(ctx->host);
    block();
    if (previous != ctx->host) CGLSetCurrentContext(previous);
}

/* drawn into through Apple's OpenGL, which knows nothing of it */
int s32_gl_offscreen_current(void)
{
    struct cgl_ctx *ctx = current_record();
    return ctx && ctx->kind == DRAWABLE_VDF && !ctx->mgl;
}

static void count_vdf(struct cgl_ctx *ctx)
{
    if (!ctx->vdf_counted) __atomic_add_fetch(&s32_gl_vdf_live, 1, __ATOMIC_RELAXED);
    ctx->vdf_counted = 1;
}

static void vdf_release(struct cgl_ctx *ctx)
{
    if (ctx->kind != DRAWABLE_VDF && !ctx->scaled) return;
    if (ctx->vdf_counted) __atomic_sub_fetch(&s32_gl_vdf_live, 1, __ATOMIC_RELAXED);
    ctx->vdf_counted = 0;
    if (ctx->kind == DRAWABLE_VDF) ctx->kind = DRAWABLE_NONE;
    ctx->scaled = 0;
    ctx->vdf_pending = 0;
    struct s32_vdf *v = &ctx->vdf;
    if (v->fbo) {
        with_current(ctx, ^{
            GLint draw = 0, read = 0;
            glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING_EXT, &draw);
            glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING_EXT, &read);
            glDeleteFramebuffersEXT(1, &v->fbo);
            glDeleteRenderbuffersEXT(1, &v->color);
            if (v->depth) glDeleteRenderbuffersEXT(1, &v->depth);
            if ((GLuint)draw != v->fbo) glBindFramebufferEXT(GL_DRAW_FRAMEBUFFER_EXT, (GLuint)draw);
            if ((GLuint)read != v->fbo) glBindFramebufferEXT(GL_READ_FRAMEBUFFER_EXT, (GLuint)read);
        });
        s32_gl_forget_bindings();
    }
    memset(v, 0, sizeof(*v));
}

static int scaled_present_enabled(void)
{
    static int enabled = -1;
    if (enabled < 0) {
        const char *text = getenv("S32_GL_SCALED_PRESENT");
        enabled = !text || atoi(text) != 0;
    }
    return enabled;
}

static int multisampled(struct cgl_ctx *ctx)
{
    GLint buffers = 0;
    CGLPixelFormatObj format = CGLGetPixelFormat(ctx->host);
    if (format) CGLDescribePixelFormat(format, 0, kCGLPFASampleBuffers, &buffers);
    return buffers > 0;
}

static void update_scaled(struct cgl_ctx *ctx)
{
    ctx->scale_pending = 0;
    if (ctx->kind == DRAWABLE_VDF || s32_headless() || ctx->mgl) return;
    int want = scaled_present_enabled() && ctx->want_backing && ctx->view_size[0] > 0 && ctx->view_size[1] > 0 &&
               (int64_t)ctx->want_size[0] * ctx->want_size[1] > (int64_t)ctx->view_size[0] * ctx->view_size[1] &&
               !multisampled(ctx);
    if (want) {
        if (!ctx->scaled) {
            ctx->scaled = 1;
            ctx->sized_once = 1;
            count_vdf(ctx);
            s32_debug("gl: context %08x draws %dx%d offscreen and presents it at %dx%d", ctx->guest, ctx->want_size[0],
                      ctx->want_size[1], ctx->view_size[0], ctx->view_size[1]);
        }
        if (!ctx->backing_off || ctx->shown_size[0] != ctx->view_size[0] || ctx->shown_size[1] != ctx->view_size[1]) {
            ctx->shown_size[0] = ctx->view_size[0];
            ctx->shown_size[1] = ctx->view_size[1];
            CGLSetParameter(ctx->host, kCGLCPSurfaceBackingSize, ctx->shown_size);
            CGLEnable(ctx->host, kCGLCESurfaceBackingSize);
            CGLUpdateContext(ctx->host);
            ctx->backing_off = 1;
        }
        if (ctx->vdf.width != ctx->want_size[0] || ctx->vdf.height != ctx->want_size[1]) {
            ctx->vdf.width = ctx->want_size[0];
            ctx->vdf.height = ctx->want_size[1];
            ctx->vdf_pending = 1;
        }
        if (ctx->vdf_pending && CGLGetCurrentContext() == ctx->host) vdf_build(ctx);
        return;
    }
    if (ctx->scaled) vdf_release(ctx);
    GLint now[2] = {0, 0}, enabled = 0;
    if (ctx->backing_off || ctx->mode_size[0] > 0) {
        CGLIsEnabled(ctx->host, kCGLCESurfaceBackingSize, &enabled);
        CGLGetParameter(ctx->host, kCGLCPSurfaceBackingSize, now);
    }
    if (!ctx->want_backing && ctx->mode_size[0] > 0) {
        ctx->backing_off = 1;
        memcpy(ctx->shown_size, ctx->mode_size, sizeof(ctx->shown_size));
        if (enabled && !memcmp(now, ctx->mode_size, sizeof(now))) return;
        CGLSetParameter(ctx->host, kCGLCPSurfaceBackingSize, ctx->mode_size);
        CGLEnable(ctx->host, kCGLCESurfaceBackingSize);
        CGLUpdateContext(ctx->host);
        return;
    }
    if (ctx->backing_off) {
        ctx->backing_off = 0;
        if (ctx->want_backing) {
            CGLSetParameter(ctx->host, kCGLCPSurfaceBackingSize, ctx->want_size);
        } else if (!memcmp(now, ctx->shown_size, sizeof(now))) {
            CGLDisable(ctx->host, kCGLCESurfaceBackingSize);
        }
        CGLUpdateContext(ctx->host);
    }
}

static int sized_for_mode(const struct cgl_ctx *ctx) { return ctx->backing_off && !ctx->scaled && !ctx->want_backing; }

int s32_gl_presents_scaled(CGLContextObj host)
{
    struct cgl_ctx *ctx = s32_cgl_from_host(host);
    return ctx && ctx->scaled;
}

void s32_gl_view_attached(CGLContextObj host, NSView *view, int width, int height, int mode_width, int mode_height)
{
    struct cgl_ctx *ctx = s32_cgl_from_host(host);
    if (!ctx) return;
    if (!ctx->mgl) objc_storeWeak(&ctx->shown_in, view);
    pthread_mutex_lock(&lock);
    ctx->view_size[0] = width;
    ctx->view_size[1] = height;
    ctx->mode_size[0] = mode_width;
    ctx->mode_size[1] = mode_height;
    ctx->scale_pending = 1;
    pthread_mutex_unlock(&lock);
}

static void settle_size(struct cgl_ctx *ctx)
{
    if (!ctx->scale_pending) return;
    CGLLockContext(ctx->host);
    pthread_mutex_lock(&lock);
    with_current(ctx, ^{ update_scaled(ctx); });
    pthread_mutex_unlock(&lock);
    CGLUnlockContext(ctx->host);
}

void s32_gl_view_entered(CGLContextObj host)
{
    struct cgl_ctx *ctx = s32_cgl_from_host(host);
    if (ctx && !ctx->mgl) settle_size(ctx);
}

static __thread int clearing_own_view;

/* past the program's addSubview:, which knows nothing of the view a surface needs here */
static void add_surface_view(NSView *parent, NSView *view)
{
    ((void (*)(id, SEL, id))objc_native_imp(parent, @selector(addSubview:)))(parent, @selector(addSubview:), view);
}

#ifdef S32_MGL
static void release_object(void *object)
{
    [(id)object release];
}

static NSAutoresizingMaskOptions filling(NSView *parent)
{
    return NSEqualRects(s32_shown_part(parent), [parent bounds]) ? NSViewWidthSizable | NSViewHeightSizable : NSViewNotSizable;
}

static void metal_place(S32MetalSurface *surface, NSView *parent)
{
    pthread_mutex_lock(&lock);
    int current = surface->parent == parent && !surface->placed, fill = surface->fill;
    NSRect frame = surface->frame;
    pthread_mutex_unlock(&lock);
    if (!current) return;
    if (parent) {
        if (fill) frame = s32_shown_part(parent);
        if (!surface->view) surface->view = [[S32MetalView alloc] initWithFrame:frame layer:surface->layer];
        [surface->view setAutoresizingMask:fill ? filling(parent) : NSViewNotSizable];
        if ([surface->view superview] != parent) {
            [surface->view removeFromSuperview];
            add_surface_view(parent, surface->view);
        }
        [surface->view setFrame:frame];
        s32_window_surface_opengl_changed([parent window]);
    } else {
        NSWindow *window = [surface->view window];
        [surface->view removeFromSuperview];
        s32_window_surface_opengl_changed(window);
    }
    pthread_mutex_lock(&lock);
    if (surface->parent == parent) surface->placed = 1;
    pthread_mutex_unlock(&lock);
}

static void metal_want(S32MetalSurface *surface, NSView *parent, NSRect frame, int fill)
{
    pthread_mutex_lock(&lock);
    surface->parent = parent;
    surface->frame = frame;
    surface->fill = fill;
    surface->placed = 0;
    pthread_mutex_unlock(&lock);
    if ([NSThread isMainThread]) metal_place(surface, parent);
    else s32_main_turn(^{ metal_place(surface, parent); });
}

static void metal_release(struct cgl_ctx *ctx)
{
    pthread_mutex_lock(&lock);
    S32MetalSurface *surface = ctx->metal_surface;
    ctx->metal_surface = nil;
    pthread_mutex_unlock(&lock);
    if (!surface) return;
    metal_want(surface, nil, NSZeroRect, 0);
    if ([NSThread isMainThread]) [surface release];
    else s32_main_turn(^{ release_object(surface); });
    if (ctx->kind == DRAWABLE_VIEW) ctx->kind = DRAWABLE_NONE;
}

/* CGL is asked before our lock is taken: a guest that shows its frames with the context locked holds
   CGL's lock when it comes here for ours. */
static void metal_surface(struct cgl_ctx *ctx, int *sw, int *sh, int *dw, int *dh, id *layer)
{
    GLint enabled = 0, backing[2] = {0, 0};
    int on = CGLIsEnabled(ctx->host, kCGLCESurfaceBackingSize, &enabled) == kCGLNoError && enabled;
    if (CGLGetParameter(ctx->host, kCGLCPSurfaceBackingSize, backing) != kCGLNoError) backing[0] = backing[1] = 0;
    pthread_mutex_lock(&lock);
    const int *size = ctx->whole_on ? ctx->whole : ctx->surface_size;
    *sw = ctx->want_backing && ctx->want_size[0] > 0 ? ctx->want_size[0] : size[0];
    *sh = ctx->want_backing && ctx->want_size[1] > 0 ? ctx->want_size[1] : size[1];
    int own = ctx->want_backing && ctx->want_size[0] > 0 && ctx->want_size[1] > 0;
    if (!own && (ctx->want_backing || on) && backing[0] > 0 && backing[1] > 0) {
        *sw = backing[0];
        *sh = backing[1];
    }
    *dw = *sw;
    *dh = *sh;
    int in_pixels = (int64_t)*sw * *sh > (int64_t)ctx->pixel_size[0] * ctx->pixel_size[1];
    if (ctx->covers_screen && s32_display_whole()) in_pixels = 0;
    if (hud_on() && *sw > 0 && *sh > 0) in_pixels |= ctx->pixel_size[0] >= *sw && ctx->pixel_size[1] >= *sh;
    if (in_pixels && ctx->pixel_size[0] > 0) {
        *dw = ctx->pixel_size[0];
        *dh = ctx->pixel_size[1];
    }
    if (layer) *layer = ctx->metal_surface ? [((S32MetalSurface *)ctx->metal_surface)->layer retain] : nil;
    pthread_mutex_unlock(&lock);
}

static void metal_push_surface(struct cgl_ctx *ctx)
{
    int sw, sh, dw, dh;
    metal_surface(ctx, &sw, &sh, &dw, &dh, NULL);
    if (sw <= 0 || sh <= 0 || !ctx->mgl) return;
    s32_mgl_set_pixels(ctx->mgl, ctx->pixel_size[0], ctx->pixel_size[1]);
    s32_mgl_set_surface(ctx->mgl, sw, sh, ctx->depth_bits, ctx->stencil_bits, ctx->samples);
}

/* A full screen window ends below the camera of a MacBook. Should it end lower than the program's display does, a program
   that draws for the whole display gets a surface of that size, fitted into its view. */
static void measure_whole(struct cgl_ctx *ctx, NSWindow *window, NSSize points, int width, int height)
{
    uint32_t w = 0, h = 0;
    s32_display_native(&w, &h);
    int cut = ([window styleMask] & NSWindowStyleMaskFullScreen) && lround(points.width) == w && points.height < h && points.height > h * 0.9;
    pthread_mutex_lock(&lock);
    ctx->whole[0] = cut ? width : 0;
    ctx->whole[1] = cut ? (int)lround(h * (width / points.width)) : 0;
    if (!cut) ctx->whole_on = 0;
    pthread_mutex_unlock(&lock);
    s32_mgl_set_whole(ctx->mgl, ctx->whole[0], ctx->whole[1], height);
}

void s32_cgl_headless_whole(CGLContextObj host, NSView *view)
{
    struct cgl_ctx *ctx = s32_cgl_from_host(host);
    if (!ctx || !ctx->mgl || ctx->kind != DRAWABLE_VDF) return;
    ctx->whole_on = 0;
    ctx->surface_size[0] = ctx->vdf.width;
    ctx->surface_size[1] = ctx->vdf.height;
    measure_whole(ctx, [view window], [view bounds].size, ctx->vdf.width, ctx->vdf.height);
}

/* A program's view may leave its subviews as they are when it gets another size, which this returns. */
static NSSize metal_fill(NSView *view)
{
    NSView *parent = [view superview];
    if (!parent) return [view bounds].size;
    const NSRect part = s32_shown_part(parent);
    if (NSEqualRects([view frame], part)) return part.size;
    if ([NSThread isMainThread]) {
        [view setAutoresizingMask:filling(parent)];
        [view setFrame:part];
    } else {
        s32_main_turn(^{ metal_fill(view); });
    }
    return part.size;
}

static void metal_measure(struct cgl_ctx *ctx)
{
    S32MetalSurface *surface = ctx->metal_surface;
    if (!surface) return;
    pthread_mutex_lock(&lock);
    NSView *view = [(surface->placed ? surface->view : surface->parent) retain];
    NSSize points = surface->frame.size;
    int placed = surface->placed, fill = surface->fill;
    pthread_mutex_unlock(&lock);
    if (placed && fill) points = metal_fill(view);
    else if (fill) points = s32_shown_part(view).size;
    else if (placed) points = [view bounds].size;
    /* asked of the window: an OpenGL view drawn at one pixel a point answers with its points, and until the surface's
       own view is placed the view here is the program's */
    NSWindow *window = [view window];
    NSSize pixels = window ? [window convertRectToBacking:[view convertRect:(NSRect){NSZeroPoint, points} toView:nil]].size
                           : [view convertSizeToBacking:points];
    points = s32_view_points(view, points);
    NSScreen *screen = [window screen];
    int covers = screen && ([window styleMask] & NSWindowStyleMaskFullScreen || NSContainsRect([window frame], s32_screen_area(screen)));
    int refresh = 0;
    if (@available(macOS 12.0, *)) refresh = (int)[screen maximumFramesPerSecond];
    [window retain];
    [view release];
    pthread_mutex_lock(&lock);
    ctx->covers_screen = covers;
    ctx->refresh = refresh;
    ctx->pixel_size[0] = (int)lround(pixels.width);
    ctx->pixel_size[1] = (int)lround(pixels.height);
    int best = ctx->metal_best && !s32_display_mode_switched();
    ctx->surface_size[0] = best ? ctx->pixel_size[0] : (int)lround(points.width);
    ctx->surface_size[1] = best ? ctx->pixel_size[1] : (int)lround(points.height);
    CAMetalLayer *layer = [surface->layer retain];
    pthread_mutex_unlock(&lock);
    NSString *filter = s32_display_sharp() ? kCAFilterNearest : kCAFilterLinear;
    if (![layer.magnificationFilter isEqualToString:filter]) {
        layer.magnificationFilter = filter;
        if (![NSThread isMainThread]) [CATransaction flush];
    }
    [layer release];
    measure_whole(ctx, window, points, ctx->surface_size[0], ctx->surface_size[1]);
    [window release];
    metal_push_surface(ctx);
}

static void metal_attach(struct cgl_ctx *ctx, NSView *parent, NSRect frame, int fill, int best)
{
    S32MetalSurface *surface = ctx->metal_surface;
    if (!surface) {
        surface = [[S32MetalSurface alloc] init];
        CAMetalLayer *layer = take_layer();
        layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
        layer.framebufferOnly = YES;
        layer.opaque = YES;
        layer.maximumDrawableCount = 3;
        layer.contentsGravity = kCAGravityResize;
        layer.magnificationFilter = kCAFilterLinear;
        layer.device = s32_mgl_device(ctx->mgl);
        surface->layer = layer;
    }
    NSScreen *screen = [[parent window] screen] ? [[parent window] screen] : [NSScreen mainScreen];
    CGColorSpaceRef space = [[screen colorSpace] CGColorSpace];
    if (space) surface->layer.colorspace = space;
    if (![NSThread isMainThread]) [CATransaction flush];
    metal_want(surface, parent, frame, fill);
    pthread_mutex_lock(&lock);
    ctx->metal_surface = surface;
    pthread_mutex_unlock(&lock);
    ctx->metal_best = best;
    ctx->kind = DRAWABLE_VIEW;
    metal_measure(ctx);
    s32_debug("gl: context %08x presents through Metal at %dx%d (%dx%d pixels, %d samples)", ctx->guest, ctx->surface_size[0],
              ctx->surface_size[1], ctx->pixel_size[0], ctx->pixel_size[1], ctx->samples);
}

static void leave_offscreen(struct cgl_ctx *ctx);

void s32_cgl_metal_view(CGLContextObj host, NSView *view, int best, int another)
{
    struct cgl_ctx *ctx = s32_cgl_from_host(host);
    if (!ctx || !ctx->mgl) return;
    leave_offscreen(ctx);
    if (!view) {
        metal_release(ctx);
        return;
    }
    metal_attach(ctx, view, [view bounds], 1, best);
    objc_storeWeak(&ctx->shown_in, view);
    if (another) s32_mgl_fill_view(ctx->mgl);
}

/* view: the one an NSOpenGLContext still has. Its update brings the drawing back there after CGLClearDrawable. */
void s32_cgl_metal_update(CGLContextObj host, NSView *view)
{
    struct cgl_ctx *ctx = s32_cgl_from_host(host);
    if (!ctx) return;
    NSView *shown = view && ctx->kind == DRAWABLE_NONE ? objc_loadWeakRetained(&ctx->shown_in) : nil;
    if (shown && shown == view) s32_cgl_metal_view(host, view, ctx->metal_best, 1);
    else metal_measure(ctx);
    [shown release];
}

void s32_cgl_set_backing_size(CGLContextObj host, int width, int height)
{
    struct cgl_ctx *ctx = s32_cgl_from_host(host);
    if (!ctx || !ctx->mgl || ctx->kind == DRAWABLE_VDF || width <= 0 || height <= 0) return;
    pthread_mutex_lock(&lock);
    ctx->want_size[0] = width;
    ctx->want_size[1] = height;
    pthread_mutex_unlock(&lock);
    if (ctx->metal_surface) metal_push_surface(ctx);
}

void s32_cgl_set_swap_interval(CGLContextObj host, int interval)
{
    struct cgl_ctx *ctx = s32_cgl_from_host(host);
    if (ctx) ctx->swap_interval = interval;
}

int s32_cgl_is_metal(CGLContextObj host)
{
    struct cgl_ctx *ctx = s32_cgl_from_host(host);
    return ctx && ctx->mgl;
}
#endif

static void forget_gone(struct cgl_ctx *ctx)
{
    if (!ctx->borrowed) return;
    id there = objc_loadWeakRetained(&ctx->program);
    if (!there) {
        ctx->ns = nil;
        ctx->borrowed = 0;
    }
    [there release];
}

static void copy_out(struct cgl_ctx *ctx, int changed);

/* The context gets another drawable. Drawing on the program's memory writes to it at once, so nothing waits for a flush. */
static void leave_offscreen(struct cgl_ctx *ctx)
{
    if (ctx->vdf.offscreen_base && !ctx->vdf.offscreen_left) copy_out(ctx, 1);
    s32_pbuffer_leave(ctx);
    ctx->in_pbuffer = 0;
    if (!ctx->vdf.offscreen_base) return;
    gmem_unwatch(&ctx->memory);
    ctx->vdf.offscreen_base = 0;
    __atomic_sub_fetch(&memory_live, 1, __ATOMIC_RELAXED);
}

static void view_release(struct cgl_ctx *ctx)
{
#ifdef S32_MGL
    metal_release(ctx);
#endif
    forget_gone(ctx);
    if (!ctx->ns && !ctx->view && !ctx->window) return;
    NSOpenGLContext *ns = ctx->ns;
    S32GLView *view = ctx->view;
    NSWindow *window = ctx->window;
    int borrowed = ctx->borrowed;
    ctx->ns = nil;
    ctx->borrowed = 0;
    objc_storeWeak(&ctx->program, nil);
    ctx->view = nil;
    ctx->view_live = 0;
    ctx->window = nil;
    run_on_main(^{
        clearing_own_view = 1;
        [ns clearDrawable];
        clearing_own_view = 0;
        if (!borrowed) [ns release];
        NSWindow *shown = [view window];
        [view removeFromSuperview];
        [view release];
        s32_window_surface_opengl_changed(shown);
        [window orderOut:nil];
        [window release];
    });
    if (ctx->kind == DRAWABLE_VIEW) ctx->kind = DRAWABLE_NONE;
}

static void attach_vdf(struct cgl_ctx *ctx, int width, int height)
{
    GLint enabled = 0, backing[2] = {0, 0};
    if (!ctx->in_pbuffer && !ctx->vdf.offscreen_base && CGLIsEnabled(ctx->host, kCGLCESurfaceBackingSize, &enabled) == kCGLNoError && enabled &&
        CGLGetParameter(ctx->host, kCGLCPSurfaceBackingSize, backing) == kCGLNoError && backing[0] > 0 && backing[1] > 0) {
        width = backing[0];
        height = backing[1];
    }
    if (width <= 0 || height <= 0) {
        width = 640;
        height = 480;
    }
    view_release(ctx);
#ifdef S32_MGL
    if (ctx->mgl) {
        ctx->kind = DRAWABLE_VDF;
        ctx->vdf.width = width;
        ctx->vdf.height = height;
        ctx->vdf_pending = 0;
        s32_mgl_attach_offscreen(ctx->mgl, width, height, ctx->depth_bits, ctx->stencil_bits, ctx->samples);
        return;
    }
#endif
    if (ctx->kind != DRAWABLE_VDF) {
        count_vdf(ctx);
        ctx->kind = DRAWABLE_VDF;
        ctx->vdf_pending = 1;
    }
    if (ctx->vdf.width != width || ctx->vdf.height != height) {
        ctx->vdf.width = width;
        ctx->vdf.height = height;
        ctx->vdf_pending = 1;
    }
    if (ctx->vdf_pending && CGLGetCurrentContext() == ctx->host) vdf_build(ctx);
}

static void place_view(struct cgl_ctx *ctx, NSView *parent, NSRect frame, int fill)
{
#ifdef S32_MGL
    if (ctx->mgl) {
        ctx->kind = DRAWABLE_VIEW;
        metal_attach(ctx, parent, frame, fill, 0);
        return;
    }
#endif
    vdf_release(ctx);
    ctx->backing_off = 0;
    ctx->mode_size[0] = ctx->mode_size[1] = 0;
    ctx->kind = DRAWABLE_VIEW;
    forget_gone(ctx);
    if (!ctx->ns) ctx->ns = [[NSOpenGLContext alloc] initWithCGLContextObj:ctx->host];
    if (!ctx->view) {
        ctx->view = [[S32GLView alloc] initWithFrame:frame];
        [ctx->view setWantsBestResolutionOpenGLSurface:NO];
    }
    [ctx->view setAutoresizingMask:fill ? NSViewWidthSizable | NSViewHeightSizable : NSViewNotSizable];
    if ([ctx->view superview] != parent) {
        [ctx->view removeFromSuperview];
        add_surface_view(parent, ctx->view);
    }
    [ctx->view setFrame:frame];
    int visible = [[ctx->view window] isVisible];
    if ([ctx->ns view] != ctx->view || (visible && !ctx->view_live)) {
        [ctx->ns setView:ctx->view];
        ctx->view_live = visible;
    }
    [ctx->ns update];
    s32_window_surface_opengl_changed([parent window]);
}

static int fullscreen_contexts;
static _Atomic int windows_gone; /* with the picture, while another program is in front */

static void leave_fullscreen(struct cgl_ctx *ctx)
{
    if (ctx->fullscreen && ctx->picture_aspect > 0) s32_display_set_picture_aspect(0);
    if (ctx->fullscreen) __atomic_sub_fetch(&fullscreen_contexts, 1, __ATOMIC_RELAXED);
    if (ctx->fullscreen && windows_gone) s32_main_turn(^{ s32_cgl_show_uncovered_windows(); });
    int left = ctx->fullscreen;
    ctx->fullscreen = 0;
    ctx->picture_decided = 0;
    ctx->picture_aspect = 0;
    if (left) s32_display_review();
}

void s32_cgl_attach_view(struct cgl_ctx *ctx, NSView *parent, const int *rect)
{
    leave_offscreen(ctx);
    leave_fullscreen(ctx);
    void (^attach)(void) = ^{
        NSRect bounds = [parent bounds];
        NSRect frame = rect ? NSMakeRect(rect[0], rect[1], rect[2], rect[3]) : bounds;
        place_view(ctx, parent, frame, rect == NULL);
        GLint size[2] = {(GLint)lround(frame.size.width), (GLint)lround(frame.size.height)};
        if (ctx->want_backing && ctx->want_size[0] > 0 && ctx->want_size[1] > 0) memcpy(size, ctx->want_size, sizeof(size));
        if (size[0] > 0 && size[1] > 0) {
            CGLSetParameter(ctx->host, kCGLCPSurfaceBackingSize, size);
            CGLEnable(ctx->host, kCGLCESurfaceBackingSize);
            [ctx->ns update];
#ifdef S32_MGL
            if (ctx->mgl) metal_push_surface(ctx);
#endif
        }
    };
#ifdef S32_MGL
    if (ctx->mgl) {
        attach();
        return;
    }
#endif
    run_on_main(attach);
}

int s32_cgl_is_fullscreen_window(NSWindow *window)
{
    return [window isKindOfClass:[S32FullScreenWindow class]];
}

int s32_cgl_fullscreen_contexts(void) { return __atomic_load_n(&fullscreen_contexts, __ATOMIC_RELAXED); }

/* A view this file put in a window to show a context's drawing */
int s32_cgl_is_surface_view(NSView *view)
{
#ifdef S32_MGL
    if ([view isKindOfClass:[S32MetalView class]]) return 1;
#endif
    return [view isKindOfClass:[S32GLView class]];
}

void s32_cgl_attach_offscreen(struct cgl_ctx *ctx, int width, int height)
{
    leave_offscreen(ctx);
    leave_fullscreen(ctx);
    attach_vdf(ctx, width, height);
}

void s32_cgl_attach_pbuffer(struct cgl_ctx *ctx, int width, int height)
{
    leave_offscreen(ctx);
    leave_fullscreen(ctx);
    ctx->in_pbuffer = 1;
    attach_vdf(ctx, width, height);
}

static void take_in(struct cgl_ctx *ctx);

static NSRect letterbox_in(NSRect bounds)
{
    double f[4];
    s32_display_picture_in(bounds.size.width, bounds.size.height - s32_display_strip(), f);
    return NSMakeRect(floor(f[0]), floor(f[1]), floor(f[2]), floor(f[3]));
}

/* The full screen picture is hidden while another program is in front. A window of the program's own that it covered may be
   empty and as large as the display, and would hide the desktop, so it goes with the picture. */
static char gone_with_picture;

static void hide_covered_windows(void)
{
    if (!s32_cgl_fullscreen_contexts()) return;
    for (NSWindow *w in [NSApp windows]) {
        if (s32_cgl_is_fullscreen_window(w) || !s32_display_covered_by(w) || [w hidesOnDeactivate] || objc_getAssociatedObject(w, &gone_with_picture)) continue;
        objc_setAssociatedObject(w, &gone_with_picture, @[@([w alphaValue]), @([w ignoresMouseEvents])], OBJC_ASSOCIATION_RETAIN);
        [w setAlphaValue:0];
        [w setIgnoresMouseEvents:YES];
        windows_gone = 1;
    }
}

int s32_cgl_gone_with_picture(NSWindow *window) { return objc_getAssociatedObject(window, &gone_with_picture) != nil; }

/* The transparency a program sets while another one is in front stays. */
static void show_again(NSWindow *w)
{
    NSArray *was = objc_getAssociatedObject(w, &gone_with_picture);
    if (!was) return;
    if ([w alphaValue] == 0) [w setAlphaValue:[was[0] doubleValue]];
    [w setIgnoresMouseEvents:[was[1] boolValue]];
    objc_setAssociatedObject(w, &gone_with_picture, nil, OBJC_ASSOCIATION_RETAIN);
}

static void show_covered_windows(void)
{
    for (NSWindow *w in [NSApp windows]) show_again(w);
    windows_gone = 0;
}

/* A game may go back to a window while another program is in front. */
void s32_cgl_show_uncovered_windows(void)
{
    if (!windows_gone || s32_cgl_fullscreen_contexts()) return;
    for (NSWindow *w in [NSApp windows])
        if ([w isVisible] && !s32_display_covered_by(w)) show_again(w);
}

static void follow_leaving(void)
{
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        NSNotificationCenter *center = [NSNotificationCenter defaultCenter];
        [center addObserverForName:NSApplicationDidResignActiveNotification object:nil queue:nil usingBlock:^(NSNotification *n) { (void)n; hide_covered_windows(); }];
        [center addObserverForName:NSApplicationDidBecomeActiveNotification object:nil queue:nil usingBlock:^(NSNotification *n) { (void)n; show_covered_windows(); }];
    });
}

NSWindow *s32_cgl_new_fullscreen_window(void)
{
    follow_leaving();
    NSScreen *screen = [[NSScreen screens] firstObject]; /* the main display, where the pointer is mapped */
    S32FullScreenWindow *window = [[S32FullScreenWindow alloc] initWithContentRect:[screen frame]
                                                                         styleMask:NSWindowStyleMaskBorderless
                                                                           backing:NSBackingStoreBuffered
                                                                             defer:NO];
    [window setBackgroundColor:[NSColor blackColor]];
    [window setOpaque:YES];
    [window setLevel:NSMainMenuWindowLevel + 1];
    [window setHidesOnDeactivate:YES];
    [window setReleasedWhenClosed:NO];
    [window setAcceptsMouseMovedEvents:YES];
    return window;
}

void s32_cgl_show_fullscreen_window(NSWindow *window)
{
    NSWindow *key = [NSApp keyWindow];
    if (key && key != window)
        ((S32FullScreenWindow *)window)->behind = s32_cgl_is_fullscreen_window(key) ? ((S32FullScreenWindow *)key)->behind : [key windowNumber];
    [window makeKeyAndOrderFront:nil];
}

static void layout_fullscreen(struct cgl_ctx *ctx)
{
    uint32_t w, h;
    s32_display_mode(&w, &h, NULL);
    double f[4];
    s32_display_host_frame(f);
    s32_debug("gl: context %08x full screen at %ux%u, shown at %.0fx%.0f from %.0f,%.0f", ctx->guest, w, h, f[2], f[3],
              f[0], f[1]);
    if (s32_headless()) {
        attach_vdf(ctx, (int)w, (int)h);
        return;
    }
    run_on_main(^{
        if (!ctx->window) ctx->window = s32_cgl_new_fullscreen_window();
        NSRect all = [[[NSScreen screens] firstObject] frame];
        if (!NSEqualRects([ctx->window frame], all)) [ctx->window setFrame:all display:NO];
        s32_cgl_show_fullscreen_window(ctx->window);
        NSView *content = [ctx->window contentView];
        GLint size[2] = {(GLint)w, (GLint)h};
        CGLSetParameter(ctx->host, kCGLCPSurfaceBackingSize, size);
        CGLEnable(ctx->host, kCGLCESurfaceBackingSize);
        place_view(ctx, content, letterbox_in([content bounds]), 0);
        [ctx->ns update];
#ifdef S32_MGL
        if (ctx->mgl) metal_push_surface(ctx);
#endif
    });
}

static void display_changed(void *unused)
{
    (void)unused;
    pthread_mutex_lock(&lock);
    for (struct cgl_ctx *ctx = contexts; ctx; ctx = ctx->next) {
        if (!ctx->fullscreen) continue;
        ctx->picture_decided = 0;
        ctx->picture_aspect = 0;
        layout_fullscreen(ctx);
    }
    pthread_mutex_unlock(&lock);
}

void s32_cgl_attach_fullscreen(struct cgl_ctx *ctx, void *program)
{
    static int observing;
    if (!observing) {
        observing = 1;
        s32_display_add_observer(display_changed, NULL);
    }
    leave_offscreen(ctx);
    leave_fullscreen(ctx);
    ctx->fullscreen = 1;
    __atomic_add_fetch(&fullscreen_contexts, 1, __ATOMIC_RELAXED);
    forget_gone(ctx);
    if (program && !ctx->ns && !ctx->mgl && !s32_headless()) {
        ctx->ns = program;
        ctx->borrowed = 1;
        objc_storeWeak(&ctx->program, program);
    }
    s32_display_review();
    layout_fullscreen(ctx);
}

void s32_cgl_attach_buffer(struct cgl_ctx *ctx, int width, int height, int rowbytes, uint32_t base)
{
    leave_offscreen(ctx);
    leave_fullscreen(ctx);
    ctx->vdf.offscreen_base = base;
    if (base) __atomic_add_fetch(&memory_live, 1, __ATOMIC_RELAXED);
    attach_vdf(ctx, width, height);
    ctx->vdf.offscreen_rowbytes = rowbytes;
    ctx->vdf.offscreen_left = 0;
    gmem_watch(&ctx->memory, base);
    GLint color = 32;
    CGLPixelFormatObj format = CGLGetPixelFormat(ctx->host);
    if (format) CGLDescribePixelFormat(format, 0, kCGLPFAColorSize, &color);
    ctx->vdf.offscreen_color_size = color <= 16 || rowbytes < width * 4 ? 16 : 32;
    take_in(ctx);
}

/* The program takes the drawable away from a context that draws into its memory. What it draws until the next flush still
   gets there. */
int s32_cgl_let_go_of_buffer(struct cgl_ctx *ctx)
{
    if (ctx->kind != DRAWABLE_VDF || !ctx->vdf.offscreen_base) return 0;
    if (!ctx->vdf.offscreen_left) copy_out(ctx, 1);
    ctx->vdf.offscreen_left = 1;
    return 1;
}

void s32_cgl_detach(struct cgl_ctx *ctx)
{
    if (ctx->fullscreen) s32_debug("gl: context %08x leaves full screen", ctx->guest);
    leave_offscreen(ctx);
    leave_fullscreen(ctx);
    vdf_release(ctx);
    view_release(ctx);
    ctx->kind = DRAWABLE_NONE;
}

int s32_cgl_is_fullscreen(CGLContextObj host)
{
    struct cgl_ctx *ctx = s32_cgl_from_host(host);
    return ctx && ctx->fullscreen;
}

/* Or leaves the program's memory or the pixel buffer that it drew into. */
void s32_cgl_leave_fullscreen(CGLContextObj host, NSView *view)
{
    struct cgl_ctx *ctx = clearing_own_view || s32_cgl_is_surface_view(view) ? NULL : s32_cgl_from_host(host);
    if (ctx && (ctx->fullscreen || ctx->window || (ctx->kind == DRAWABLE_VDF && (ctx->vdf.offscreen_base || s32_pbuffer_bound(ctx))))) s32_cgl_detach(ctx);
}

void s32_gl_drawable_cleared(CGLContextObj host)
{
    if (clearing_own_view) return;
    struct cgl_ctx *ctx = s32_cgl_from_host(host);
    if (ctx) s32_cgl_detach(ctx);
}

void s32_gl_note_perspective(void)
{
    struct cgl_ctx *ctx = current_record();
    if (ctx) ctx->perspective = 1;
}

void s32_cgl_update(struct cgl_ctx *ctx)
{
    forget_gone(ctx);
    if (ctx->kind == DRAWABLE_VIEW && ctx->ns) {
        NSOpenGLContext *ns = ctx->ns;
        run_on_main(^{ [ns update]; });
    }
}

int s32_gl_attach_offscreen(CGLContextObj host, int width, int height)
{
    s32_cgl_guest_context(host);
    struct cgl_ctx *ctx = s32_cgl_from_host(host);
    if (!ctx) return -1;
    s32_cgl_attach_offscreen(ctx, width, height);
    return 0;
}

void s32_gl_detach_offscreen(CGLContextObj host)
{
    struct cgl_ctx *ctx = s32_cgl_from_host(host);
    if (ctx) s32_cgl_detach(ctx);
}

static uint64_t hash_row(uint64_t hash, const uint8_t *row, size_t size)
{
    for (size_t k = 0; k + 2 <= size; k += 8) {
        uint64_t word = 0;
        memcpy(&word, row + k, size - k < 8 ? size - k : 8);
        hash = (hash ^ word) * 0x9e3779b97f4a7c15u;
        hash ^= hash >> 29;
    }
    return hash;
}

/* What the program's memory holds is the picture to draw on. It starts with the top row, as a pixel map does. */
static void take_in(struct cgl_ctx *ctx)
{
    struct s32_vdf *v = &ctx->vdf;
    int bpp = v->offscreen_color_size / 8;
    size_t row = (size_t)v->width * 4;
    uint8_t *rgba = malloc(row * (size_t)v->height);
    v->offscreen_hash = 0;
    for (GLsizei y = 0; y < v->height; ++y) {
        const uint8_t *s = g2h(v->offscreen_base + (uint32_t)(y * v->offscreen_rowbytes));
        uint8_t *o = rgba + (size_t)(v->height - 1 - y) * row;
        v->offscreen_hash = hash_row(v->offscreen_hash, s, (size_t)v->width * (size_t)bpp);
        for (GLsizei x = 0; x < v->width; ++x, o += 4) {
            if (bpp == 2) {
                uint16_t p;
                memcpy(&p, s + 2 * x, 2);
                for (int k = 0; k < 3; ++k) {
                    uint8_t five = (p >> (10 - 5 * k)) & 31;
                    o[k] = (uint8_t)(five << 3 | five >> 2);
                }
                o[3] = p & 0x8000 ? 255 : 0;
            } else {
                o[0] = s[4 * x + 2];
                o[1] = s[4 * x + 1];
                o[2] = s[4 * x];
                o[3] = s[4 * x + 3];
            }
        }
    }
    s32_cgl_fill_offscreen(ctx, v->width, v->height, rgba);
    free(rgba);
}

static uint8_t *read_offscreen(struct cgl_ctx *ctx, int bpp)
{
    struct s32_vdf *v = &ctx->vdf;
    size_t row = (size_t)v->width * (size_t)bpp;
#ifdef S32_MGL
    if (ctx->mgl) {
        uint8_t *rgba = malloc((size_t)v->width * 4 * (size_t)v->height), *o = rgba;
        if (!s32_mgl_read_frame(ctx->mgl, v->width, v->height, rgba)) {
            free(rgba);
            return NULL;
        }
        const uint8_t *s = rgba, *end = rgba + (size_t)v->width * 4 * (size_t)v->height;
        for (; s < end; s += 4, o += bpp) {
            if (bpp == 2) {
                uint16_t p = (uint16_t)((s[3] >= 128 ? 0x8000 : 0) | ((s[0] >> 3) << 10) | ((s[1] >> 3) << 5) | (s[2] >> 3));
                memcpy(o, &p, 2);
            } else {
                uint8_t red = s[0];
                o[0] = s[2];
                o[2] = red;
            }
        }
        return rgba;
    }
#endif
    GLint read = 0, pack = 0, alignment = 4, row_length = 0, skip_rows = 0, skip_pixels = 0, swap = 0, lsb = 0;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING_EXT, &read);
    glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING_ARB, &pack);
    glGetIntegerv(GL_PACK_ALIGNMENT, &alignment);
    glGetIntegerv(GL_PACK_ROW_LENGTH, &row_length);
    glGetIntegerv(GL_PACK_SKIP_ROWS, &skip_rows);
    glGetIntegerv(GL_PACK_SKIP_PIXELS, &skip_pixels);
    glGetIntegerv(GL_PACK_SWAP_BYTES, &swap);
    glGetIntegerv(GL_PACK_LSB_FIRST, &lsb);
    glBindFramebufferEXT(GL_READ_FRAMEBUFFER_EXT, v->fbo);
    glBindBuffer(GL_PIXEL_PACK_BUFFER_ARB, 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glPixelStorei(GL_PACK_ROW_LENGTH, 0);
    glPixelStorei(GL_PACK_SKIP_ROWS, 0);
    glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
    glPixelStorei(GL_PACK_SWAP_BYTES, 0);
    glPixelStorei(GL_PACK_LSB_FIRST, 0);
    uint8_t *pixels = malloc(row * (size_t)v->height);
    glReadPixels(0, 0, v->width, v->height, GL_BGRA, bpp == 2 ? GL_UNSIGNED_SHORT_1_5_5_5_REV : GL_UNSIGNED_INT_8_8_8_8_REV, pixels);
    glPixelStorei(GL_PACK_ALIGNMENT, alignment);
    glPixelStorei(GL_PACK_ROW_LENGTH, row_length);
    glPixelStorei(GL_PACK_SKIP_ROWS, skip_rows);
    glPixelStorei(GL_PACK_SKIP_PIXELS, skip_pixels);
    glPixelStorei(GL_PACK_SWAP_BYTES, swap);
    glPixelStorei(GL_PACK_LSB_FIRST, lsb);
    glBindBuffer(GL_PIXEL_PACK_BUFFER_ARB, (GLuint)pack);
    glBindFramebufferEXT(GL_READ_FRAMEBUFFER_EXT, (GLuint)read);
    return pixels;
}

static void copy_out(struct cgl_ctx *ctx, int changed)
{
    struct s32_vdf *v = &ctx->vdf;
    if (ctx->kind != DRAWABLE_VDF || !v->offscreen_base || ctx->vdf_pending) return;
    if (__atomic_load_n(&ctx->memory.gone, __ATOMIC_RELAXED)) return;
    int bpp = v->offscreen_color_size / 8;
    size_t row = (size_t)v->width * (size_t)bpp;
    __block uint8_t *pixels = NULL;
    if (ctx->mgl) pixels = read_offscreen(ctx, bpp);
    else with_current(ctx, ^{ pixels = read_offscreen(ctx, bpp); });
    if (!pixels) return;
    uint64_t hash = 0;
    for (GLsizei y = v->height; y-- > 0;) hash = hash_row(hash, pixels + row * (size_t)y, row);
    if (!changed || hash != v->offscreen_hash)
        for (GLsizei y = 0; y < v->height; ++y)
            memcpy(g2h(v->offscreen_base + (uint32_t)(y * v->offscreen_rowbytes)), pixels + row * (size_t)(v->height - 1 - y), row);
    v->offscreen_hash = hash;
    free(pixels);
}

static void present(struct cgl_ctx *ctx);

/* textures that show another context's surface */

struct s32_surface_source s32_cgl_surface_source(struct cgl_ctx *ctx, int here)
{
    if (here && ctx->vdf_pending) with_current(ctx, ^{ vdf_build(ctx); });
    if (ctx->kind == DRAWABLE_VDF || ctx->scaled)
        return (struct s32_surface_source){ctx->vdf.fbo, GL_COLOR_ATTACHMENT0_EXT, ctx->vdf.width, ctx->vdf.height};
    GLint doubled = 1, enabled = 0, backing[2] = {0, 0};
    CGLDescribePixelFormat(CGLGetPixelFormat(ctx->host), 0, kCGLPFADoubleBuffer, &doubled);
    if (CGLIsEnabled(ctx->host, kCGLCESurfaceBackingSize, &enabled) || !enabled ||
        CGLGetParameter(ctx->host, kCGLCPSurfaceBackingSize, backing) || backing[0] <= 0 || backing[1] <= 0) {
        backing[0] = ctx->view_size[0];
        backing[1] = ctx->view_size[1];
    }
    if (ctx->kind == DRAWABLE_NONE && !ctx->external) backing[0] = backing[1] = 0;
    return (struct s32_surface_source){0, doubled ? GL_BACK : GL_FRONT, backing[0], backing[1]};
}

static int single_buffered(struct cgl_ctx *ctx)
{
    GLint doubled = 1;
    CGLDescribePixelFormat(CGLGetPixelFormat(ctx->host), 0, kCGLPFADoubleBuffer, &doubled);
    return !doubled;
}

static void show_surface(struct cgl_ctx *ctx)
{
    struct s32_surface_source source = s32_cgl_surface_source(ctx, 1);
    s32_surface_texture_show(ctx->host, &source);
}

/* what the program asked for: macOS gives alpha to all formats, and has none for the full screen */
static struct asked_pf {
    CGLPixelFormatObj host;
    int opaque, fullscreen, n;
    CGLPixelFormatAttribute list[130];
    struct asked_pf *next;
} *asked_pfs;

static void note_asked(CGLPixelFormatObj host, const CGLPixelFormatAttribute *list, int n, int opaque, int fullscreen)
{
    struct asked_pf *made = calloc(1, sizeof(*made));
    made->host = CGLRetainPixelFormat(host);
    made->opaque = opaque;
    made->fullscreen = fullscreen;
    made->n = n;
    memcpy(made->list, list, sizeof(list[0]) * (size_t)n);
    pthread_mutex_lock(&lock);
    for (struct asked_pf **link = &asked_pfs; *link;) {
        struct asked_pf *o = *link;
        if (CGLGetPixelFormatRetainCount(o->host) > 1) {
            link = &o->next;
            continue;
        }
        *link = o->next;
        CGLReleasePixelFormat(o->host);
        free(o);
    }
    made->next = asked_pfs;
    asked_pfs = made;
    pthread_mutex_unlock(&lock);
}

static struct asked_pf asked_for(CGLPixelFormatObj host)
{
    struct asked_pf found = {0};
    pthread_mutex_lock(&lock);
    struct asked_pf *o = asked_pfs;
    while (o && o->host != host) o = o->next;
    if (o) found = *o;
    pthread_mutex_unlock(&lock);
    return found;
}

static GLenum without_alpha(GLenum internal)
{
    switch (internal) {
    case GL_RGBA: case GL_RGBA8: case GL_RGB10_A2: case GL_RGBA12: case GL_RGBA16: case GL_BGRA: case 4: return GL_RGB8;
    case GL_RGBA2: case GL_RGBA4: case GL_RGB5_A1: return GL_RGB5;
    case GL_LUMINANCE_ALPHA: case GL_LUMINANCE8_ALPHA8: case 2: return GL_LUMINANCE8;
    default: return internal;
    }
}

CGLError s32_cgl_surface_texture(struct cgl_ctx *reader, GLenum target, GLenum internal, struct cgl_ctx *surface)
{
    if (!reader || !surface) return kCGLBadContext;
    int none = surface->kind == DRAWABLE_NONE && (surface->mgl || !surface->external);
    s32_debug("gl: a texture of context %08x shows the surface of context %08x%s", reader->guest, surface->guest, none ? ", which has none" : "");
    if (none) return (CGLError)kCGErrorInvalidConnection;
    if (target != GL_TEXTURE_2D && target != GL_TEXTURE_RECTANGLE_ARB) return kCGLBadEnumeration;
    if (asked_for(CGLGetPixelFormat(surface->host)).opaque) internal = without_alpha(internal);
#ifdef S32_MGL
    if (reader->mgl && surface->mgl) return s32_mgl_surface_texture(reader->mgl, target, internal, surface->mgl) ? kCGLNoError : kCGLBadValue;
    if (reader->mgl || surface->mgl) return kCGLBadMatch;
#endif
    return s32_surface_texture_tie(reader->host, target, internal, surface);
}

uint32_t s32_cgl_surface_id(struct cgl_ctx *ctx)
{
    static uint32_t given;
    if (!ctx || (ctx->kind == DRAWABLE_NONE && !ctx->external)) return 0;
    if (!ctx->surface_id) ctx->surface_id = __atomic_add_fetch(&given, 1, __ATOMIC_RELAXED);
    return ctx->surface_id;
}

struct cgl_ctx *s32_cgl_from_surface_id(uint32_t id)
{
    pthread_mutex_lock(&lock);
    struct cgl_ctx *ctx = contexts;
    while (ctx && (!id || ctx->surface_id != id)) ctx = ctx->next;
    pthread_mutex_unlock(&lock);
    return ctx;
}

void s32_gl_flushed(void)
{
    struct cgl_ctx *ctx = current_record();
    if (!ctx) return;
#ifdef S32_MGL
    if (ctx->mgl && ctx->mgl_single) {
        if (ctx->kind == DRAWABLE_VIEW) {
            present(ctx);
            return;
        }
        s32_mgl_show(ctx->mgl);
    }
    if (ctx->mgl && ctx->kind == DRAWABLE_VIEW && s32_mgl_front_drawn(ctx->mgl)) {
        int sw, sh, dw, dh;
        id layer = nil;
        metal_surface(ctx, &sw, &sh, &dw, &dh, &layer);
        if (layer) s32_mgl_present_front(ctx->mgl, layer, dw, dh);
        [layer release];
        return;
    }
#endif
    if (!ctx->mgl && s32_surface_textures && single_buffered(ctx)) show_surface(ctx);
    copy_out(ctx, ctx->vdf.offscreen_left);
}

/* QuickDraw is about to read the memory at base. Apple's software renderer drew straight into a program's memory, so a program
   may copy its picture from there without glFlush or glFinish (Director's Shockwave 3D does). */
void s32_gl_memory_read(uint32_t base)
{
    if (!base || !__atomic_load_n(&memory_live, __ATOMIC_RELAXED)) return;
    struct cgl_ctx *ctx = current_record();
    if (ctx && ctx->kind == DRAWABLE_VDF && ctx->vdf.offscreen_base == base) copy_out(ctx, 1);
}

int s32_mgl_dump_texture(void *opaque, unsigned name, const char *path);

static void dump_textures(struct cgl_ctx *ctx, int metal)
{
    const char *list = getenv("S32_DUMP_TEX"), *dir = getenv("S32_DUMP_TEX_DIR");
    if (!list || !dir) return;
    char *copy = strdup(list);
    for (char *save = NULL, *item = strtok_r(copy, ",", &save); item; item = strtok_r(NULL, ",", &save)) {
        unsigned name = (unsigned)strtoul(item, NULL, 0);
        char *path = NULL;
        asprintf(&path, "%s/tex-%u-%s.raw", dir, name, metal ? "metal" : "apple");
#ifdef S32_MGL
        if (metal) {
            s32_mgl_dump_texture(ctx->mgl, name, path);
            free(path);
            continue;
        }
#endif
        with_current(ctx, ^{
            GLint old = 0, old_cube = 0, pack = 0, align = 4;
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &old);
            glGetIntegerv(GL_TEXTURE_BINDING_CUBE_MAP, &old_cube);
            glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pack);
            glGetIntegerv(GL_PACK_ALIGNMENT, &align);
            glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
            glPixelStorei(GL_PACK_ALIGNMENT, 4);
            while (glGetError()) {}
            glBindTexture(GL_TEXTURE_CUBE_MAP, name);
            int cube = glGetError() == GL_NO_ERROR;
            if (!cube) glBindTexture(GL_TEXTURE_2D, name);
            FILE *f = fopen(path, "wb");
            for (int level = 0; f && level < 16; ++level) {
                for (int face = 0; face < (cube ? 6 : 1); ++face) {
                    GLenum target = cube ? (GLenum)(GL_TEXTURE_CUBE_MAP_POSITIVE_X + face) : GL_TEXTURE_2D;
                    GLint w = 0, h = 0;
                    glGetTexLevelParameteriv(target, level, GL_TEXTURE_WIDTH, &w);
                    glGetTexLevelParameteriv(target, level, GL_TEXTURE_HEIGHT, &h);
                    if (w <= 0 || h <= 0) break;
                    float *buffer = calloc((size_t)w * (size_t)h, 16);
                    GLint depth = 0;
                    glGetTexLevelParameteriv(target, level, GL_TEXTURE_DEPTH_SIZE, &depth);
                    glGetTexImage(target, level, depth ? GL_DEPTH_COMPONENT : GL_RGBA, GL_FLOAT, buffer);
                    for (size_t k = depth ? (size_t)w * (size_t)h : 0; k-- > 0;) {
                        float value = buffer[k];
                        for (int c = 0; c < 4; ++c) buffer[k * 4 + (size_t)c] = c < 3 ? value : 1;
                    }
                    fwrite(buffer, 16, (size_t)w * (size_t)h, f);
                    free(buffer);
                }
            }
            if (f) fclose(f);
            fprintf(stderr, "32silicon: dumped texture %u to %s\n", name, path);
            glBindTexture(GL_TEXTURE_CUBE_MAP, (GLuint)old_cube);
            glBindTexture(GL_TEXTURE_2D, (GLuint)old);
            glBindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)pack);
            glPixelStorei(GL_PACK_ALIGNMENT, align);
        });
        free(path);
    }
    free(copy);
}

static const char *dump_prefix(void)
{
    static const char *prefix;
    static int checked;
    if (!checked) {
        checked = 1;
        prefix = getenv("S32_GL_DUMP");
        if (prefix && !*prefix) prefix = NULL;
    }
    return prefix;
}

static void write_png(CGImageRef image, const char *path)
{
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), false);
    CGImageDestinationRef destination = url ? CGImageDestinationCreateWithURL(url, CFSTR("public.png"), 1, NULL) : NULL;
    if (destination && image) {
        CGImageDestinationAddImage(destination, image, NULL);
        CGImageDestinationFinalize(destination);
    }
    if (destination) CFRelease(destination);
    if (url) CFRelease(url);
}

void s32_gl_write_png(const char *path, int w, int h, const uint8_t *rgba_bottom_up)
{
    size_t row = (size_t)w * 4;
    uint8_t *flipped = malloc(row * (size_t)h);
    for (int y = 0; y < h; ++y) memcpy(flipped + row * (size_t)y, rgba_bottom_up + row * (size_t)(h - 1 - y), row);
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGContextRef bitmap = CGBitmapContextCreate(flipped, (size_t)w, (size_t)h, 8, row, space,
                                                kCGImageAlphaNoneSkipLast | kCGBitmapByteOrder32Big);
    CGImageRef image = bitmap ? CGBitmapContextCreateImage(bitmap) : NULL;
    write_png(image, path);
    if (image) CGImageRelease(image);
    if (bitmap) CGContextRelease(bitmap);
    CGColorSpaceRelease(space);
    free(flipped);
}

static char *_Atomic shot_path;

void s32_gl_shot(const char *path)
{
    free(atomic_exchange(&shot_path, *path ? strdup(path) : NULL));
}

static uint8_t *read_frame(struct cgl_ctx *ctx, GLsizei *width, GLsizei *height)
{
    GLsizei w, h;
    if (ctx->kind == DRAWABLE_VDF) {
        w = ctx->vdf.width;
        h = ctx->vdf.height;
    } else if (ctx->scaled) {
        w = ctx->shown_size[0];
        h = ctx->shown_size[1];
    } else {
        GLint size[2] = {0, 0}, backing = 0;
        if (CGLIsEnabled(ctx->host, kCGLCESurfaceBackingSize, &backing) == kCGLNoError && backing)
            CGLGetParameter(ctx->host, kCGLCPSurfaceBackingSize, size);
        if (!size[0] && ctx->view) {
            NSSize s = [ctx->view bounds].size;
            size[0] = (GLint)s.width;
            size[1] = (GLint)s.height;
        }
        if (!size[0]) memcpy(size, ctx->view_size, sizeof(size));
        w = size[0];
        h = size[1];
    }
    if (w <= 0 || h <= 0) return NULL;
    GLint read = 0, buffer = 0, pack = 0, alignment = 4, row_length = 0;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING_EXT, &read);
    glGetIntegerv(GL_READ_BUFFER, &buffer);
    glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING_ARB, &pack);
    glGetIntegerv(GL_PACK_ALIGNMENT, &alignment);
    glGetIntegerv(GL_PACK_ROW_LENGTH, &row_length);
    glBindFramebufferEXT(GL_READ_FRAMEBUFFER_EXT, ctx->kind == DRAWABLE_VDF ? ctx->vdf.fbo : 0);
    if (ctx->kind != DRAWABLE_VDF) glReadBuffer(GL_BACK);
    glBindBuffer(GL_PIXEL_PACK_BUFFER_ARB, 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glPixelStorei(GL_PACK_ROW_LENGTH, 0);
    uint8_t *pixels = malloc((size_t)w * 4 * (size_t)h);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    glPixelStorei(GL_PACK_ALIGNMENT, alignment);
    glPixelStorei(GL_PACK_ROW_LENGTH, row_length);
    glBindBuffer(GL_PIXEL_PACK_BUFFER_ARB, (GLuint)pack);
    if (ctx->kind != DRAWABLE_VDF) glReadBuffer((GLenum)buffer);
    glBindFramebufferEXT(GL_READ_FRAMEBUFFER_EXT, (GLuint)read);
    *width = w;
    *height = h;
    return pixels;
}

static void dump_frame(struct cgl_ctx *ctx, const char *path)
{
    GLsizei w, h;
    uint8_t *pixels = read_frame(ctx, &w, &h);
    if (!pixels) return;
    s32_gl_write_png(path, w, h, pixels);
    s32_debug("gl: wrote a frame to %s", path);
    free(pixels);
}

typedef CGImageRef (*window_image_fn)(CGRect, CGWindowListOption, CGWindowID, CGWindowImageOption);

static void shoot_windows(const char *prefix, unsigned shot)
{
    static window_image_fn create;
    if (!create) create = (window_image_fn)dlsym(RTLD_DEFAULT, "CGWindowListCreateImage");
    if (!create) {
        s32_warn("window shots: CGWindowListCreateImage is missing");
        return;
    }
    CFArrayRef list = CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID);
    if (!list) return;
    int me = getpid();
    for (CFIndex i = 0; i < CFArrayGetCount(list); ++i) {
        CFDictionaryRef info = CFArrayGetValueAtIndex(list, i);
        int owner = 0;
        CGWindowID wid = 0;
        CGRect bounds = CGRectZero;
        CFNumberRef number = CFDictionaryGetValue(info, kCGWindowOwnerPID);
        if (number) CFNumberGetValue(number, kCFNumberIntType, &owner);
        number = CFDictionaryGetValue(info, kCGWindowNumber);
        if (number) CFNumberGetValue(number, kCFNumberIntType, &wid);
        CFDictionaryRef rect = CFDictionaryGetValue(info, kCGWindowBounds);
        if (rect) CGRectMakeWithDictionaryRepresentation(rect, &bounds);
        if (owner != me || bounds.size.width < 64 || bounds.size.height < 64) continue;
        CGImageRef image = create(CGRectNull, kCGWindowListOptionIncludingWindow, wid,
                                  kCGWindowImageBoundsIgnoreFraming | kCGWindowImageNominalResolution);
        if (!image) {
            s32_warn("window shots: no image of window %u", wid);
            continue;
        }
        char path[1024];
        snprintf(path, sizeof(path), "%s-%03u-%u.png", prefix, shot, wid);
        write_png(image, path);
        s32_debug("window shots: wrote window %u (%.0fx%.0f) to %s", wid, bounds.size.width, bounds.size.height, path);
        CGImageRelease(image);
    }
    CFRelease(list);
}

static void note_window_shot(void)
{
    static const char *prefix;
    static double every = -1, next;
    static unsigned shots;
    if (every < 0) {
        prefix = getenv("S32_WINDOW_SHOT");
        const char *text = getenv("S32_WINDOW_SHOT_EVERY");
        every = text && atof(text) > 0 ? atof(text) : 15;
        next = CFAbsoluteTimeGetCurrent() + every;
    }
    if (!prefix || !*prefix) return;
    double now = CFAbsoluteTimeGetCurrent();
    if (now < next) return;
    next = now + every;
    unsigned shot = ++shots;
    s32_main_turn(^{ shoot_windows(prefix, shot); });
}

static void log_frame(void)
{
    static FILE *log;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        const char *path = getenv("S32_FRAME_LOG");
        log = path && *path ? fopen(path, "w") : NULL;
    });
    if (log) fprintf(log, "%llu\n", clock_gettime_nsec_np(CLOCK_UPTIME_RAW));
}

static void note_presented(void)
{
    log_frame();
    static double interval = -1, window_start;
    static unsigned long frames;
    if (interval < 0) {
        const char *text = getenv("S32_PRESENT_STATS");
        interval = text ? atof(text) : 0;
        if (text && interval <= 0) interval = 5;
    }
    if (interval == 0) return;
    double now = CFAbsoluteTimeGetCurrent();
    ++frames;
    if (!window_start) {
        window_start = now;
        return;
    }
    if (now - window_start < interval) return;
    fprintf(stderr, "32silicon: present fps=%.1f frames=%lu over %.1fs\n", (double)frames / (now - window_start), frames,
            now - window_start);
    s32_gl_twin_stats();
    window_start = now;
    frames = 0;
}

static int legacy_profile(struct cgl_ctx *ctx)
{
    GLint profile = kCGLOGLPVersion_Legacy;
    CGLPixelFormatObj format = CGLGetPixelFormat(ctx->host);
    if (format) CGLDescribePixelFormat(format, 0, kCGLPFAOpenGLProfile, &profile);
    return profile == kCGLOGLPVersion_Legacy;
}

static double canvas_aspect(struct cgl_ctx *ctx)
{
    if (ctx->perspective || !s32_display_mode_switched() || s32_display_whole()) return 0;
    if (!ctx->picture_decided && !legacy_profile(ctx)) {
        ctx->perspective = 1;
        return 0;
    }
    uint32_t w, h;
    s32_display_mode(&w, &h, NULL);
    GLint viewport[4] = {0, 0, 0, 0};
    GLdouble m[16] = {0};
    glGetIntegerv(GL_VIEWPORT, viewport);
    glGetDoublev(GL_PROJECTION_MATRIX, m);
    if (m[3] || m[7] || m[11] || m[15] != 1) {
        ctx->perspective = 1;
        return 0;
    }
    if (viewport[0] || viewport[1] || viewport[2] != (GLint)w || viewport[3] != (GLint)h) return -1;
    if (m[1] || m[2] || m[4] || m[6] || m[8] || m[9] || !m[0] || !m[5]) return -1;
    double cw = 2 / fabs(m[0]), ch = 2 / fabs(m[5]);
    if (cw < 160 || ch < 120) return -1;
    double aspect = cw / ch;
    return fabs(aspect * h / w - 1) > 0.01 ? aspect : 0;
}

static void follow_canvas(struct cgl_ctx *ctx)
{
    if (ctx->picture_decided && ctx->picture_aspect <= 0) return;
    double aspect = canvas_aspect(ctx);
    if (ctx->picture_decided) {
        if (!ctx->perspective) return;
        aspect = 0;
    } else if (aspect < 0) {
        return;
    }
    ctx->picture_decided = 1;
    if (aspect == ctx->picture_aspect) return;
    ctx->picture_aspect = aspect;
    s32_display_set_picture_aspect(aspect);
    layout_fullscreen(ctx);
}

/* A black screen may be a black picture or one that nobody sees: three times in a run the log says which. */
unsigned s32_cgl_look(void)
{
    static _Atomic unsigned pictures;
    unsigned number = atomic_fetch_add(&pictures, 1) + 1;
    return (number == 300 || number == 900 || number == 3000) && s32_log_in_file() ? number : 0;
}

static const char *one_colour(const uint8_t *pixels, size_t count, int bgra, char *out, size_t size)
{
    uint8_t low[3] = {255, 255, 255}, high[3] = {0, 0, 0};
    for (size_t k = 0; k < count; ++k) {
        for (int n = 0; n < 3; ++n) {
            low[n] = MIN(low[n], pixels[4 * k + (size_t)n]);
            high[n] = MAX(high[n], pixels[4 * k + (size_t)n]);
        }
    }
    for (int n = 0; n < 3; ++n)
        if (high[n] - low[n] > 2) return "has more than one colour";
    snprintf(out, size, "is all of one colour, %02x%02x%02x", high[bgra ? 2 : 0], high[1], high[bgra ? 0 : 2]);
    return out;
}

/* place: the view or the layer that shows the picture */
void s32_cgl_looked(id place, unsigned number, const uint8_t *pixels, size_t count, int bgra)
{
    char room[64], *what = strdup(one_colour(pixels, count, bgra, room, sizeof(room)));
    [place retain];
    s32_main_turn(^{
        static char last[200];
        char text[200], before[80] = "";
        id view = place;
        while ([view isKindOfClass:[CALayer class]]) view = [[view delegate] isKindOfClass:[NSView class]] ? [view delegate] : (id)[view superlayer];
        NSWindow *window = [(NSView *)view window];
        for (NSNumber *n in window && [window isVisible] ? [NSWindow windowNumbersWithOptions:0] : @[]) {
            NSWindow *w = [NSApp windowWithWindowNumber:[n integerValue]];
            if (w == window) break;
            NSRect both = NSIntersectionRect([w frame], [window frame]);
            if (both.size.width * both.size.height * 2 < [window frame].size.width * [window frame].size.height) continue;
            snprintf(before, sizeof(before), ", behind %s of %.0fx%.0f", s32_display_is_shield(w) ? "the black cover" : "another of its windows",
                     [w frame].size.width, [w frame].size.height);
            break;
        }
        snprintf(text, sizeof(text), "%s, %s%s", what, !window ? "it is in no window" : ![window isVisible] ? "its window is hidden" :
                 [window occlusionState] & NSWindowOcclusionStateVisible ? "its window can be seen" : "its window can't be seen", before);
        if (strcmp(text, last)) s32_note("picture %u %s", number, text);
        snprintf(last, sizeof(last), "%s", text);
        free(what);
        [place release];
    });
}

static int waits_for_display(const struct cgl_ctx *ctx) { return forced_sync() >= 0 ? forced_sync() : ctx->swap_interval != 0; }

#ifdef S32_MGL
static void follow_whole(struct cgl_ctx *ctx)
{
    int on = ctx->whole[1] && s32_mgl_draws_whole(ctx->mgl);
    if (on == ctx->whole_on) return;
    ctx->whole_on = on;
    const int *size = on ? ctx->whole : ctx->surface_size;
    s32_debug("gl: context %08x draws for a display of %dx%d in a view of %dx%d", ctx->guest, size[0], size[1], ctx->surface_size[0],
              ctx->surface_size[1]);
    if (ctx->kind == DRAWABLE_VDF) attach_vdf(ctx, size[0], size[1]);
}

static void present_mgl(struct cgl_ctx *ctx)
{
    s32_record_frame();
    note_window_shot();
    static unsigned frames;
    ++frames;
    note_presented();
    static int trace_from = -2, trace_count;
    static double trace_at, trace_started;
    if (trace_from == -2) {
        const char *text = getenv("S32_TRACE_FRAME");
        trace_from = text ? atoi(text) : -1;
        text = getenv("S32_TRACE_FRAME_COUNT");
        trace_count = text && atoi(text) > 0 ? atoi(text) : 1;
        text = getenv("S32_TRACE_AT");
        trace_at = text ? atof(text) : 0;
        trace_started = CFAbsoluteTimeGetCurrent();
        if (trace_at > 0) trace_from = INT_MAX;
    }
    if (trace_from == INT_MAX && CFAbsoluteTimeGetCurrent() - trace_started >= trace_at) trace_from = (int)frames;
    if (trace_from >= 0 && trace_from != INT_MAX) {
        s32_trace_gate = frames >= (unsigned)trace_from && frames < (unsigned)(trace_from + trace_count);
        if (s32_trace_gate) fprintf(stderr, "32silicon: frame %u begins\n", frames + 1);
        if (frames == (unsigned)(trace_from + trace_count)) dump_textures(ctx, 1);
    }
    if ((dump_prefix() || shot_path) && (ctx->kind == DRAWABLE_VDF || (ctx->kind == DRAWABLE_VIEW && ctx->metal_surface))) {
        static unsigned every, from, until;
        if (!every) {
            const char *text = getenv("S32_GL_DUMP_EVERY");
            every = text && atoi(text) > 0 ? (unsigned)atoi(text) : 60;
            text = getenv("S32_GL_DUMP_FROM");
            from = text ? (unsigned)atoi(text) : 0;
            text = getenv("S32_GL_DUMP_UNTIL");
            until = text && atoi(text) > 0 ? (unsigned)atoi(text) : UINT_MAX;
        }
        int w = ctx->vdf.width, h = ctx->vdf.height;
        if (ctx->kind == DRAWABLE_VIEW) {
            int dw, dh;
            metal_surface(ctx, &w, &h, &dw, &dh, NULL);
        }
        int dump = dump_prefix() && frames >= from && frames <= until && frames % every == 0;
        if ((dump || shot_path) && w > 0 && h > 0) {
            uint8_t *pixels = malloc((size_t)w * 4 * (size_t)h);
            if (s32_mgl_read_frame(ctx->mgl, w, h, pixels)) {
                char path[1024], *shot = atomic_exchange(&shot_path, NULL);
                snprintf(path, sizeof(path), "%s-%06u.png", dump_prefix(), frames);
                if (dump) s32_gl_write_png(path, w, h, pixels);
                if (shot) s32_gl_write_png(shot, w, h, pixels);
                free(shot);
            }
            free(pixels);
        }
    }
    if (ctx->kind == DRAWABLE_VIEW && ctx->metal_surface) {
        int sw, sh, dw, dh, sync = waits_for_display(ctx);
        id layer = nil;
        follow_whole(ctx);
        metal_surface(ctx, &sw, &sh, &dw, &dh, &layer);
        if (!layer) return;
        int stays = sync && frame_rate() ? refreshes(ctx, frame_rate()) : 1;
        if (sync) sync = stays > 1 ? (int)(stays * 980000.0 / ctx->refresh) : 1;
        else sync = ctx->covers_screen ? -1 : 0;
        s32_mgl_present_layer(ctx->mgl, layer, dw, dh, sync);
        [layer release];
        if (sw > 0 && sh > 0) s32_mgl_set_surface(ctx->mgl, sw, sh, ctx->depth_bits, ctx->stencil_bits, ctx->samples);
        return;
    }
    s32_mgl_present(ctx->mgl);
    if (ctx->kind == DRAWABLE_VDF && ctx->vdf.offscreen_base) copy_out(ctx, ctx->vdf.offscreen_left);
    follow_whole(ctx);
}
#endif

static void show(struct cgl_ctx *ctx)
{
#ifdef S32_MGL
    if (ctx->mgl) {
        present_mgl(ctx);
        return;
    }
#endif
    s32_gl_changed();
    s32_gl_gpu_frame();
    if (ctx->fullscreen) with_current(ctx, ^{ follow_canvas(ctx); });
    settle_size(ctx);
    if (s32_surface_textures) show_surface(ctx);
    int scaled = ctx->scaled && ctx->kind != DRAWABLE_VDF;
    GLint guest_fb[2] = {0, 0}, *guest = guest_fb;
    if (scaled) {
        with_current(ctx, ^{
            if (ctx->vdf_pending) vdf_build(ctx);
            s32_gl_present_scaled(ctx->vdf.fbo, ctx->vdf.width, ctx->vdf.height, ctx->shown_size[0], ctx->shown_size[1],
                                  guest);
        });
    }
    s32_record_frame();
    note_window_shot();
    static unsigned frames;
    static unsigned every, from, until;
    ++frames;
    note_presented();
    static int trace_from = -2, trace_count;
    static double trace_at, trace_started;
    if (trace_from == -2) {
        const char *text = getenv("S32_TRACE_FRAME");
        trace_from = text ? atoi(text) : -1;
        text = getenv("S32_TRACE_FRAME_COUNT");
        trace_count = text && atoi(text) > 0 ? atoi(text) : 1;
        text = getenv("S32_TRACE_AT");
        trace_at = text ? atof(text) : 0;
        trace_started = CFAbsoluteTimeGetCurrent();
        if (trace_at > 0) trace_from = INT_MAX;
    }
    if (trace_from == INT_MAX && CFAbsoluteTimeGetCurrent() - trace_started >= trace_at) trace_from = (int)frames;
    if (trace_from >= 0 && trace_from != INT_MAX) {
        s32_trace_gate = frames >= (unsigned)trace_from && frames < (unsigned)(trace_from + trace_count);
        if (s32_trace_gate) {
            glFinish();
            s32_gl_pass_mark("present");
            fprintf(stderr, "32silicon: frame %u begins\n", frames + 1);
        }
        if (frames == (unsigned)(trace_from + trace_count)) dump_textures(ctx, 0);
    }
    if (dump_prefix()) {
        if (!every) {
            const char *text = getenv("S32_GL_DUMP_EVERY");
            every = text && atoi(text) > 0 ? (unsigned)atoi(text) : 60;
            text = getenv("S32_GL_DUMP_FROM");
            from = text ? (unsigned)atoi(text) : 0;
            text = getenv("S32_GL_DUMP_UNTIL");
            until = text && atoi(text) > 0 ? (unsigned)atoi(text) : UINT_MAX;
        }
        static double at = -1, started;
        static unsigned count;
        if (at < 0) {
            const char *text = getenv("S32_GL_DUMP_AT");
            at = text ? atof(text) : 0;
            text = getenv("S32_GL_DUMP_COUNT");
            count = text && atoi(text) > 0 ? (unsigned)atoi(text) : 120;
            started = CFAbsoluteTimeGetCurrent();
            if (at > 0) from = UINT_MAX;
        }
        if (from == UINT_MAX && CFAbsoluteTimeGetCurrent() - started >= at) {
            from = frames;
            until = frames + count;
        }
        if (frames >= from && frames <= until && frames % every == 0) {
            with_current(ctx, ^{
                char path[1024];
                snprintf(path, sizeof(path), "%s-%06u.png", dump_prefix(), frames);
                dump_frame(ctx, path);
            });
        }
    }
    if (shot_path) {
        char *shot = atomic_exchange(&shot_path, NULL);
        if (shot) with_current(ctx, ^{ dump_frame(ctx, shot); });
        free(shot);
    }
    if (ctx->kind == DRAWABLE_VDF) {
        with_current(ctx, ^{
            if (ctx->vdf_pending) vdf_build(ctx);
            glFlush();
            copy_out(ctx, ctx->vdf.offscreen_left);
        });
    } else {
        GLint waits, sync = forced_sync();
        if (sync >= 0 && !CGLGetParameter(ctx->host, kCGLCPSwapInterval, &waits) && waits != sync)
            CGLSetParameter(ctx->host, kCGLCPSwapInterval, &sync);
        unsigned number = s32_cgl_look();
        if (number) with_current(ctx, ^{
            GLsizei w, h;
            uint8_t *pixels = read_frame(ctx, &w, &h);
            id view = ctx->view ? [ctx->view retain] : objc_loadWeakRetained(&ctx->shown_in);
            if (pixels) s32_cgl_looked(view, number, pixels, (size_t)w * (size_t)h, 0);
            [view release];
            free(pixels);
        });
        CGLFlushDrawable(ctx->host);
        if (scaled) with_current(ctx, ^{ s32_gl_present_scaled_done(guest); });
    }
}

static void present(struct cgl_ctx *ctx)
{
    uint64_t period = frame_period(ctx, waits_for_display(ctx));
    if (period) s32_pace_turn(&ctx->pace, period);
    show(ctx);
    if (period) s32_pace_rest(&ctx->pace, period);
}

void s32_cgl_flush(struct cgl_ctx *ctx)
{
    present(ctx);
}

void s32_gl_present(CGLContextObj host)
{
    s32_cgl_guest_context(host);
    struct cgl_ctx *ctx = s32_cgl_from_host(host);
    if (ctx) present(ctx);
}

CGLError s32_cgl_make_current(struct cgl_ctx *ctx)
{
    s32_gl_forget_thread_bindings();
    s32_cgl_entering(ctx ? ctx->host : NULL);
    CGLError error = CGLSetCurrentContext(ctx ? ctx->host : NULL);
    s32_cgl_entered();
    if (!error && ctx && ctx->vdf_pending) vdf_build(ctx);
    return error;
}

static void destroy_record(struct cgl_ctx *ctx)
{
    leave_offscreen(ctx);
    pthread_mutex_lock(&lock);
    for (struct cgl_ctx **link = &contexts; *link; link = &(*link)->next) {
        if (*link == ctx) {
            *link = ctx->next;
            break;
        }
    }
    ++generation;
    pthread_mutex_unlock(&lock);
    s32_gl_context_dying(ctx->host, 1);
    s32_surface_texture_gone(ctx->host);
#ifdef S32_MGL
    if (ctx->mgl) {
        s32_mgl_destroy(ctx->mgl);
        ctx->mgl = NULL;
    }
#endif
    leave_fullscreen(ctx);
    vdf_release(ctx);
    view_release(ctx);
    objc_storeWeak(&ctx->shown_in, nil);
    s32_gl_forget_bindings();
    s32_gl_forget_context(ctx->host);
    gw32(ctx->guest + magic_offset(), 0);
    gfree(ctx->guest);
    if (ctx->macros) gfree(ctx->macros);
    CGLReleaseContext(ctx->host);
    if (ctx->pf) s32_cgl_pf_release(ctx->pf);
    pthread_mutex_destroy(&ctx->lock.mutex);
    pthread_cond_destroy(&ctx->lock.opened);
    s32_pace_end(&ctx->pace);
    free(ctx);
}

/* by more references of the program than these, or by an NSOpenGLContext made of it */
static int kept(const struct cgl_ctx *ctx, int refs)
{
    return __atomic_load_n(&ctx->refs, __ATOMIC_SEQ_CST) > refs || CGLGetContextRetainCount(ctx->host) > 1u + (ctx->ns && !ctx->borrowed);
}

static int in_use(const struct cgl_ctx *ctx)
{
    for (struct user *u = users; u; u = u->after)
        if (u->now == ctx->host || u->next == ctx->host) return 1;
    return kept(ctx, 0);
}

static void bury(void)
{
    while (gone_contexts) {
        pthread_mutex_lock(&lock);
        struct cgl_ctx *ctx = contexts;
        while (ctx && (!ctx->gone || ctx->leaving || in_use(ctx))) ctx = ctx->next;
        if (ctx) {
            ctx->leaving = 1;
            --gone_contexts;
        }
        pthread_mutex_unlock(&lock);
        if (!ctx) return;
        destroy_record(ctx);
    }
}

void s32_cgl_release(struct cgl_ctx *ctx)
{
    if (!ctx || __atomic_sub_fetch(&ctx->refs, 1, __ATOMIC_SEQ_CST)) return;
    pthread_mutex_lock(&lock);
    int first = !ctx->gone;
    if (first) {
        ctx->gone = ctx->leaving = 1;
        ++gone_contexts;
    }
    pthread_mutex_unlock(&lock);
    if (first) {
        if (!kept(ctx, 0)) {
            if (CGLGetCurrentContext() == ctx->host) s32_cgl_make_current(NULL);
            if (in_use(ctx)) {
                s32_debug("gl: context %08x is destroyed while it is in use", ctx->guest);
                leave_fullscreen(ctx);
                if (ctx->kind != DRAWABLE_VDF) view_release(ctx);
            }
        }
        pthread_mutex_lock(&lock);
        ctx->leaving = 0;
        pthread_mutex_unlock(&lock);
    }
    bury();
}

static void clear_drawable(struct cgl_ctx *ctx)
{
    s32_cgl_detach(ctx);
    if (!ctx->mgl) CGLClearDrawable(ctx->host);
}

/* CGLDestroyContext and aglDestroyContext clear the drawable and let go of one reference. CGLReleaseContext leaves the drawable
   to whoever has another one. */
void s32_cgl_destroy(struct cgl_ctx *ctx)
{
    if (kept(ctx, 1)) clear_drawable(ctx);
    s32_cgl_release(ctx);
}

struct cgl_pf *s32_cgl_pf_from_handle(uint32_t handle)
{
    struct cgl_pf *pf = handle_host(handle);
    return pf && pf->magic == PF_MAGIC ? pf : NULL;
}

uint32_t s32_cgl_pf_handle(struct cgl_pf *pf) { return pf ? pf->handle : 0; }

struct wrapped_pf {
    struct cgl_pf *pf;
    struct wrapped_pf *next;
};

static struct wrapped_pf *wrapped_pfs;

uint32_t s32_cgl_pf_guest(CGLPixelFormatObj host)
{
    if (!host) return 0;
    pthread_mutex_lock(&lock);
    for (struct wrapped_pf *w = wrapped_pfs; w; w = w->next) {
        if (w->pf->host == host) {
            pthread_mutex_unlock(&lock);
            return w->pf->handle;
        }
    }
    struct cgl_pf *pf = calloc(1, sizeof(*pf));
    pf->magic = PF_MAGIC;
    pf->host = CGLRetainPixelFormat(host);
    GLint screens = 1;
    CGLDescribePixelFormat(host, 0, kCGLPFAVirtualScreenCount, &screens);
    pf->screens = screens;
    pf->refs = 1;
    pf->handle = handle_for_opaque(pf);
    struct wrapped_pf *w = calloc(1, sizeof(*w));
    w->pf = pf;
    w->next = wrapped_pfs;
    wrapped_pfs = w;
    pthread_mutex_unlock(&lock);
    return pf->handle;
}
CGLPixelFormatObj s32_cgl_pf_host(struct cgl_pf *pf) { return pf ? pf->host : NULL; }
int s32_cgl_pf_fullscreen(struct cgl_pf *pf) { return pf && pf->fullscreen; }

void s32_cgl_pf_retain(struct cgl_pf *pf)
{
    if (pf) ++pf->refs;
}

void s32_cgl_pf_release(struct cgl_pf *pf)
{
    if (!pf || --pf->refs > 0) return;
    handle_drop(pf->handle);
    CGLReleasePixelFormat(pf->host);
    pf->magic = 0;
    free(pf);
}

static int takes_value(int32_t attribute)
{
    switch (attribute) {
    case kCGLPFAAuxBuffers: case kCGLPFAColorSize: case kCGLPFAAlphaSize: case kCGLPFADepthSize:
    case kCGLPFAStencilSize: case kCGLPFAAccumSize: case kCGLPFASampleBuffers: case kCGLPFASamples:
    case kCGLPFARendererID: case kCGLPFADisplayMask: case kCGLPFAOpenGLProfile: case kCGLPFAVirtualScreenCount:
        return 1;
    default:
        return 0;
    }
}

static int known_flag(int32_t attribute)
{
    switch (attribute) {
    case kCGLPFAAllRenderers: case kCGLPFATripleBuffer: case kCGLPFADoubleBuffer: case kCGLPFAStereo:
    case kCGLPFAMinimumPolicy: case kCGLPFAMaximumPolicy: case kCGLPFAOffScreen: case kCGLPFAFullScreen:
    case kCGLPFAAuxDepthStencil: case kCGLPFAColorFloat: case kCGLPFAMultisample: case kCGLPFASupersample:
    case kCGLPFASampleAlpha: case kCGLPFASingleRenderer: case kCGLPFANoRecovery: case kCGLPFAAccelerated:
    case kCGLPFAClosestPolicy: case kCGLPFARobust: case kCGLPFABackingStore: case kCGLPFABackingVolatile:
    case kCGLPFAMPSafe: case kCGLPFAWindow: case kCGLPFAMultiScreen: case kCGLPFACompliant: case kCGLPFAPBuffer:
    case kCGLPFARemotePBuffer: case kCGLPFAAllowOfflineRenderers: case kCGLPFAAcceleratedCompute:
    case kCGLPFASupportsAutomaticGraphicsSwitching:
        return 1;
    default:
        return 0;
    }
}

/* What a pixel format can do without, the least important first. */
static const int32_t relaxable[] = {
    kCGLPFAPBuffer, kCGLPFABackingStore, kCGLPFARendererID, kCGLPFAAuxDepthStencil, kCGLPFASampleAlpha, kCGLPFASupersample, kCGLPFAMultisample,
    kCGLPFAColorFloat, kCGLPFAAuxBuffers, kCGLPFAAccumSize, kCGLPFASampleBuffers, kCGLPFASamples,
};

static int without(CGLPixelFormatAttribute *list, int n, int32_t attribute)
{
    int m = 0;
    for (int k = 0; k < n; ++k) {
        int valued = takes_value((int32_t)list[k]) && k + 1 < n;
        if ((int32_t)list[k] != attribute) {
            list[m++] = list[k];
            if (valued) list[m++] = list[k + 1];
        }
        k += valued;
    }
    list[m] = 0;
    return m;
}

struct cgl_pf *s32_cgl_choose(const int32_t *attributes, int count, int fullscreen, int offscreen, CGLError *error)
{
    CGLPixelFormatAttribute list[130];
    int n = 0, alpha = 0;
    for (int k = 0; k < count && n < 126; ++k) {
        int32_t a = attributes[k];
        int32_t value = takes_value(a) && k + 1 < count ? attributes[k + 1] : 0;
        if (takes_value(a)) ++k;
        switch (a) {
        case kCGLPFAFullScreen: fullscreen = 1; continue;
        case kCGLPFAOffScreen: offscreen = 1; continue;
        case kCGLPFAStereo: case kCGLPFARemotePBuffer: case kCGLPFARobust: case kCGLPFADisplayMask:
            continue;
        case kCGLPFAAlphaSize:
            alpha = value > 0;
            break;
        case kCGLPFAOpenGLProfile:
            if (value != kCGLOGLPVersion_Legacy && value != kCGLOGLPVersion_3_2_Core && value != kCGLOGLPVersion_GL4_Core)
                continue;
            break;
        default:
            break;
        }
        list[n++] = (CGLPixelFormatAttribute)a;
        if (takes_value(a)) list[n++] = (CGLPixelFormatAttribute)value;
    }
    list[n] = 0;
    CGLPixelFormatObj host = NULL;
    GLint screens = 0;
    CGLError result = CGLChoosePixelFormat(list, &host, &screens);
    enum { KINDS = sizeof(relaxable) / sizeof(relaxable[0]) };
    for (int k = 0; k < 2 * KINDS && (result || !host); ++k) {
        CGLPixelFormatAttribute fewer[130];
        memcpy(fewer, list, sizeof(list[0]) * (size_t)(n + 1));
        int m = without(fewer, n, relaxable[k % KINDS]);
        if (m == n) continue;
        result = CGLChoosePixelFormat(fewer, &host, &screens);
        if (k >= KINDS || (!result && host)) memcpy(list, fewer, sizeof(list[0]) * (size_t)((n = m) + 1));
    }
    *error = result;
    if (result || !host) return NULL;
    struct cgl_pf *pf = calloc(1, sizeof(*pf));
    pf->magic = PF_MAGIC;
    pf->host = host;
    pf->screens = screens;
    pf->fullscreen = fullscreen;
    pf->offscreen = offscreen;
    note_asked(host, list, n, !alpha, fullscreen);
    pf->refs = 1;
    pf->handle = handle_for_opaque(pf);
    return pf;
}

struct cgl_pf *s32_cgl_choose_list(const int32_t *list, CGLError *error)
{
    int32_t attributes[128];
    int count = 0;
    *error = kCGLNoError;
    while (list && count < 127) {
        int32_t a = list[count];
        if (!a) break;
        if (!takes_value(a) && !known_flag(a)) {
            *error = kCGLBadAttribute;
            return NULL;
        }
        attributes[count] = a;
        ++count;
        if (takes_value(a)) {
            attributes[count] = list[count];
            ++count;
        }
    }
    return s32_cgl_choose(attributes, count, 0, 0, error);
}

BRIDGE(b_CGLChoosePixelFormat)
{
    CGLError error = kCGLNoError;
    struct cgl_pf *pf = s32_cgl_choose_list(A(c, 0) ? (const int32_t *)g2h(A(c, 0)) : NULL, &error);
    if (A(c, 1)) gw32(A(c, 1), pf ? pf->handle : 0);
    if (A(c, 2)) gw32(A(c, 2), pf ? (uint32_t)pf->screens : 0);
    R32(c, (uint32_t)error);
}

BRIDGE(b_CGLDestroyPixelFormat)
{
    struct cgl_pf *pf = s32_cgl_pf_from_handle(A(c, 0));
    if (pf) s32_cgl_pf_release(pf);
    R32(c, pf ? kCGLNoError : kCGLBadPixelFormat);
}

BRIDGE(b_CGLRetainPixelFormat)
{
    struct cgl_pf *pf = s32_cgl_pf_from_handle(A(c, 0));
    s32_cgl_pf_retain(pf);
    R32(c, A(c, 0));
}

BRIDGE(b_CGLGetPixelFormatRetainCount)
{
    struct cgl_pf *pf = s32_cgl_pf_from_handle(A(c, 0));
    R32(c, pf ? (uint32_t)pf->refs : 0);
}

GLint s32_cgl_describe(struct cgl_pf *pf, GLint screen, int32_t attribute, CGLError *error)
{
    GLint value = 0;
    *error = kCGLNoError;
    switch (attribute) {
    case kCGLPFAFullScreen: return pf->fullscreen;
    case kCGLPFAOffScreen: return pf->offscreen;
    case kCGLPFAStereo: case kCGLPFARemotePBuffer: return 0;
    case kCGLPFAWindow: return 1;
    default:
        *error = CGLDescribePixelFormat(pf->host, screen, (CGLPixelFormatAttribute)attribute, &value);
        return value;
    }
}

BRIDGE(b_CGLDescribePixelFormat)
{
    struct cgl_pf *pf = s32_cgl_pf_from_handle(A(c, 0));
    if (!pf) {
        R32(c, kCGLBadPixelFormat);
        return;
    }
    CGLError error;
    GLint value = s32_cgl_describe(pf, (GLint)A(c, 1), (int32_t)A(c, 2), &error);
    if (A(c, 3)) gw32(A(c, 3), (uint32_t)value);
    R32(c, (uint32_t)error);
}

static void adopt_mgl(struct cgl_ctx *ctx, CGLPixelFormatObj format, struct cgl_ctx *share)
{
#ifdef S32_MGL
    GLint profile = kCGLOGLPVersion_Legacy;
    if (!format) format = CGLGetPixelFormat(ctx->host);
    if (format) CGLDescribePixelFormat(format, 0, kCGLPFAOpenGLProfile, &profile);
    int core = profile != kCGLOGLPVersion_Legacy;
    s32_debug("gl: context %08x profile %x share %08x%s", ctx->guest, profile, share ? share->guest : 0,
              share && !share->mgl ? " (not on Metal)" : "");
    if (!s32_mgl_enabled || (!core && s32_mgl_enabled < 2) || (share && !share->mgl)) return;
    with_current(ctx, ^{ s32_mgl_capture(core); });
    ctx->mgl = s32_mgl_create(share ? share->mgl : NULL, core);
    GLint doubled = 1, depth = 24, stencil = 8, accum = 0, auxiliary = 0, samples = 0;
    if (format) {
        CGLDescribePixelFormat(format, 0, kCGLPFADoubleBuffer, &doubled);
        CGLDescribePixelFormat(format, 0, kCGLPFADepthSize, &depth);
        CGLDescribePixelFormat(format, 0, kCGLPFAStencilSize, &stencil);
        CGLDescribePixelFormat(format, 0, kCGLPFAAccumSize, &accum);
        CGLDescribePixelFormat(format, 0, kCGLPFAAuxBuffers, &auxiliary);
        CGLDescribePixelFormat(format, 0, kCGLPFASamples, &samples);
    }
    ctx->depth_bits = depth;
    ctx->stencil_bits = stencil;
    ctx->samples = samples;
    s32_mgl_format(ctx->mgl, depth, stencil, accum, auxiliary);
    static const GLint unsynced = 0;
    CGLSetParameter(ctx->host, kCGLCPSwapInterval, &unsynced);
    if (!doubled) {
        s32_mgl_single_buffered(ctx->mgl);
        ctx->mgl_single = 1;
    }
    pthread_mutex_lock(&lock);
    ++generation;
    pthread_mutex_unlock(&lock);
    s32_debug("gl: context %08x renders through Metal", ctx->guest);
#else
    (void)ctx;
    (void)format;
    (void)share;
#endif
}

/* "Full screen implies no recovery" (Apple's QA1248): a format for the full screen never had the software renderer, and its
   contexts share with those of a format that goes without it. As an ordinary format it has it, and they do not. Returns such a
   format with the renderers of the other context, which the caller releases, or NULL. */
CGLPixelFormatObj s32_cgl_format_to_share(CGLPixelFormatObj format, CGLContextObj share)
{
    CGLPixelFormatObj other = share ? CGLGetPixelFormat(share) : NULL, result = NULL;
    GLint alone = 0, theirs_alone = 0, screens = 0;
    if (!format || !other || CGLDescribePixelFormat(format, 0, kCGLPFANoRecovery, &alone) ||
        CGLDescribePixelFormat(other, 0, kCGLPFANoRecovery, &theirs_alone) || !alone == !theirs_alone) return NULL;
    struct asked_pf asked = asked_for(format);
    if (!asked.host || !(alone ? asked_for(other).fullscreen : asked.fullscreen) || asked.n > 126) return NULL;
    CGLContextObj there = NULL;
    if (!CGLCreateContext(format, share, &there)) {
        CGLReleaseContext(there);
        return NULL;
    }
    if (alone) asked.n = without(asked.list, asked.n, kCGLPFANoRecovery);
    else asked.list[asked.n++] = kCGLPFANoRecovery;
    asked.list[asked.n] = 0;
    if (CGLChoosePixelFormat(asked.list, &result, &screens) || !result) return NULL;
    note_asked(result, asked.list, asked.n, asked.opaque, asked.fullscreen);
    s32_debug("gl: a format for the full screen %s the software renderer, to share", alone ? "gets" : "goes without");
    return result;
}

struct cgl_ctx *s32_cgl_create(struct cgl_pf *pf, struct cgl_ctx *share, CGLError *error)
{
    CGLContextObj host = NULL;
    CGLPixelFormatObj fitting = share ? s32_cgl_format_to_share(pf->host, share->host) : NULL;
    *error = CGLCreateContext(fitting ? fitting : pf->host, share ? share->host : NULL, &host);
    if (fitting) CGLReleasePixelFormat(fitting);
    if (host) {
        s32_gl_forget_context(host);
        s32_gl_context_dying(host, 0);
    }
    if (*error || !host) return NULL;
    struct cgl_ctx *ctx = new_record(host, pf, 0);
    adopt_mgl(ctx, pf->host, share);
    return ctx;
}

void s32_cgl_adopt_mgl(CGLContextObj host, CGLPixelFormatObj format, CGLContextObj share)
{
    if (!host) return;
    s32_cgl_guest_context(host);
    struct cgl_ctx *ctx = s32_cgl_from_host(host);
    if (ctx && !ctx->mgl) adopt_mgl(ctx, format, share ? s32_cgl_from_host(share) : NULL);
}

BRIDGE(b_CGLCreateContext)
{
    struct cgl_pf *pf = s32_cgl_pf_from_handle(A(c, 0));
    struct cgl_ctx *share = A(c, 1) ? s32_cgl_from_guest(A(c, 1)) : NULL;
    CGLError error = kCGLBadPixelFormat;
    struct cgl_ctx *ctx = NULL;
    if (pf && (!A(c, 1) || share)) ctx = s32_cgl_create(pf, share, &error);
    else if (pf) error = kCGLBadContext;
    if (A(c, 2)) gw32(A(c, 2), ctx ? ctx->guest : 0);
    R32(c, (uint32_t)error);
}

static struct cgl_ctx *context_arg(struct gcall *c, unsigned index)
{
    return s32_cgl_from_guest(A(c, index));
}

#define WITH_CONTEXT(name)                    \
    struct cgl_ctx *name = context_arg(c, 0); \
    if (!name) {                              \
        R32(c, kCGLBadContext);               \
        return;                               \
    }

BRIDGE(b_CGLDestroyContext)
{
    WITH_CONTEXT(ctx);
    s32_cgl_destroy(ctx);
    R32(c, kCGLNoError);
}

BRIDGE(b_CGLRetainContext)
{
    struct cgl_ctx *ctx = context_arg(c, 0);
    if (ctx) __atomic_add_fetch(&ctx->refs, 1, __ATOMIC_SEQ_CST);
    R32(c, A(c, 0));
}

BRIDGE(b_CGLReleaseContext)
{
    s32_cgl_release(context_arg(c, 0));
}

BRIDGE(b_CGLGetContextRetainCount)
{
    struct cgl_ctx *ctx = context_arg(c, 0);
    R32(c, ctx ? (uint32_t)ctx->refs : 0);
}

BRIDGE(b_CGLSetCurrentContext)
{
    if (!A(c, 0)) {
        R32(c, (uint32_t)s32_cgl_make_current(NULL));
        return;
    }
    WITH_CONTEXT(ctx);
    R32(c, (uint32_t)s32_cgl_make_current(ctx));
}

#ifdef S32_MGL
int s32_mgl_surface_image(void *ctx, GLenum target, GLenum internal, int width, int height, IOSurfaceRef surface, GLuint plane);
#endif

BRIDGE(b_CGLTexImageIOSurface2D)
{
    s32_gl_iosurface_textures = 1;
    CGLContextObj host = s32_cgl_host_context(A(c, 0));
    IOSurfaceRef surface = (IOSurfaceRef)s32_cf_from_guest(A(c, 7));
    if (!host) {
        R32(c, (uint32_t)kCGLBadContext);
        return;
    }
    if (!surface) {
        R32(c, (uint32_t)kCGLBadValue);
        return;
    }
#ifdef S32_MGL
    void *metal = s32_cgl_mgl_for_host(host);
    if (metal) {
        int made = s32_mgl_surface_image(metal, (GLenum)A(c, 1), (GLenum)A(c, 2), (int)A(c, 3), (int)A(c, 4), surface, A(c, 8));
        R32(c, made ? kCGLNoError : kCGLBadValue);
        return;
    }
#endif
    R32(c, (uint32_t)CGLTexImageIOSurface2D(host, (GLenum)A(c, 1), (GLenum)A(c, 2), (GLsizei)A(c, 3), (GLsizei)A(c, 4),
                                            (GLenum)A(c, 5), (GLenum)A(c, 6), surface, (GLuint)A(c, 8)));
}

BRIDGE(b_CGLGetCurrentContext)
{
    R32(c, s32_cgl_guest_context(CGLGetCurrentContext()));
}

BRIDGE(b_CGLGetPixelFormat)
{
    struct cgl_ctx *ctx = context_arg(c, 0);
    R32(c, !ctx ? 0 : ctx->pf ? ctx->pf->handle : s32_cgl_pf_guest(CGLGetPixelFormat(ctx->host)));
}

BRIDGE(b_CGLGetShareGroup)
{
    struct cgl_ctx *ctx = context_arg(c, 0);
    R32(c, ctx ? handle_for_opaque(CGLGetShareGroup(ctx->host)) : 0);
}

BRIDGE(b_CGLFlushDrawable)
{
    WITH_CONTEXT(ctx);
    present(ctx);
    R32(c, kCGLNoError);
}

BRIDGE(b_CGLClearDrawable)
{
    WITH_CONTEXT(ctx);
    clear_drawable(ctx);
    R32(c, kCGLNoError);
}

BRIDGE(b_CGLUpdateContext)
{
    WITH_CONTEXT(ctx);
    s32_cgl_update(ctx);
    R32(c, kCGLNoError);
}

BRIDGE(b_CGLSetFullScreen)
{
    WITH_CONTEXT(ctx);
    s32_cgl_attach_fullscreen(ctx, NULL);
    R32(c, kCGLNoError);
}

BRIDGE(b_CGLSetOffScreen)
{
    WITH_CONTEXT(ctx);
    int32_t width = (int32_t)A(c, 1), height = (int32_t)A(c, 2), rowbytes = (int32_t)A(c, 3);
    if (width <= 0 || height <= 0 || !A(c, 4) || rowbytes < width * 2) {
        R32(c, kCGLBadOffScreen);
        return;
    }
    s32_cgl_attach_buffer(ctx, width, height, rowbytes, A(c, 4));
    R32(c, kCGLNoError);
}

BRIDGE(b_CGLGetOffScreen)
{
    WITH_CONTEXT(ctx);
    int on = ctx->kind == DRAWABLE_VDF && ctx->vdf.offscreen_base && !ctx->vdf.offscreen_left;
    if (A(c, 1)) gw32(A(c, 1), on ? (uint32_t)ctx->vdf.width : 0);
    if (A(c, 2)) gw32(A(c, 2), on ? (uint32_t)ctx->vdf.height : 0);
    if (A(c, 3)) gw32(A(c, 3), on ? (uint32_t)ctx->vdf.offscreen_rowbytes : 0);
    if (A(c, 4)) gw32(A(c, 4), on ? ctx->vdf.offscreen_base : 0);
    R32(c, kCGLNoError);
}

CGLError s32_cgl_set_parameter(struct cgl_ctx *ctx, CGLContextParameter pname, const GLint *v)
{
    if (pname == kCGLCPSurfaceBackingSize && v && ctx->kind != DRAWABLE_VDF) {
        pthread_mutex_lock(&lock);
        ctx->want_size[0] = v[0];
        ctx->want_size[1] = v[1];
        update_scaled(ctx);
        int kept = ctx->scaled || sized_for_mode(ctx);
        pthread_mutex_unlock(&lock);
        if (kept) return kCGLNoError;
    }
    if (pname == kCGLCPSwapInterval && v) ctx->swap_interval = v[0];
#ifdef S32_MGL
    if (pname == kCGLCPSurfaceBackingSize && v && ctx->mgl && ctx->metal_surface) metal_push_surface(ctx);
#endif
    CGLError error = CGLSetParameter(ctx->host, pname, v);
    if (!error && pname == kCGLCPSurfaceBackingSize && ctx->kind == DRAWABLE_VDF) attach_vdf(ctx, ctx->vdf.width, ctx->vdf.height);
    return error;
}

CGLError s32_cgl_get_parameter(struct cgl_ctx *ctx, CGLContextParameter pname, GLint *v)
{
    if (v && pname == kCGLCPSurfaceBackingSize && (ctx->kind == DRAWABLE_VDF || ctx->scaled)) {
        v[0] = ctx->vdf.width;
        v[1] = ctx->vdf.height;
        return kCGLNoError;
    }
    if (v && pname == kCGLCPSurfaceBackingSize && sized_for_mode(ctx)) {
        memcpy(v, ctx->want_size, sizeof(ctx->want_size));
        return kCGLNoError;
    }
    if (v && pname == kCGLCPHasDrawable && (ctx->kind == DRAWABLE_VDF || (ctx->mgl && ctx->kind == DRAWABLE_VIEW))) {
        *v = 1;
        return kCGLNoError;
    }
    return CGLGetParameter(ctx->host, pname, v);
}

CGLError s32_cgl_enable(struct cgl_ctx *ctx, CGLContextEnable which, int on)
{
    GLint value;
    if (CGLIsEnabled(ctx->host, which, &value) == kCGLBadEnumeration) return kCGLBadEnumeration;
    if (which == kCGLCESurfaceBackingSize) {
        pthread_mutex_lock(&lock);
        ctx->want_backing = on;
        update_scaled(ctx);
        int kept = on ? ctx->scaled : sized_for_mode(ctx);
        pthread_mutex_unlock(&lock);
        if (kept) return kCGLNoError;
    }
#ifdef S32_MGL
    if (on && which == kCGLCEMPEngine && ctx->mgl) s32_mgl_threads(ctx->mgl);
#endif
    CGLError error = on ? CGLEnable(ctx->host, which) : CGLDisable(ctx->host, which);
    if (error || which != kCGLCESurfaceBackingSize) return error;
    if (on && ctx->kind == DRAWABLE_VDF) attach_vdf(ctx, ctx->vdf.width, ctx->vdf.height);
#ifdef S32_MGL
    if (ctx->mgl && ctx->metal_surface) metal_push_surface(ctx);
#endif
    return kCGLNoError;
}

CGLError s32_cgl_is_enabled(struct cgl_ctx *ctx, CGLContextEnable which, GLint *v)
{
    if (which == kCGLCESurfaceBackingSize && v && (ctx->scaled || sized_for_mode(ctx))) {
        *v = ctx->scaled;
        return kCGLNoError;
    }
    return CGLIsEnabled(ctx->host, which, v);
}

enum { SURFACE_TEXTURE = 228 }; /* kCGLCPSurfaceTexture, which newer headers leave out */

BRIDGE(b_CGLSetParameter)
{
    WITH_CONTEXT(ctx);
    uint32_t v = A(c, 2);
    s32_debug("gl: guest sets context %08x parameter %u to %d %d", A(c, 0), A(c, 1), v ? (int32_t)gr32(v) : 0,
              v ? (int32_t)gr32(v + 4) : 0);
    if (A(c, 1) == SURFACE_TEXTURE && v) {
        R32(c, (uint32_t)s32_cgl_surface_texture(ctx, (GLenum)gr32(v + 4), (GLenum)gr32(v + 8), s32_cgl_from_surface_id(gr32(v))));
        return;
    }
    R32(c, (uint32_t)s32_cgl_set_parameter(ctx, (CGLContextParameter)A(c, 1), AP(c, 2)));
}

BRIDGE(b_CGLGetParameter)
{
    WITH_CONTEXT(ctx);
    R32(c, (uint32_t)s32_cgl_get_parameter(ctx, (CGLContextParameter)A(c, 1), AP(c, 2)));
}

BRIDGE(b_CGLEnable)
{
    WITH_CONTEXT(ctx);
    R32(c, (uint32_t)s32_cgl_enable(ctx, (CGLContextEnable)A(c, 1), 1));
}

BRIDGE(b_CGLDisable)
{
    WITH_CONTEXT(ctx);
    R32(c, (uint32_t)s32_cgl_enable(ctx, (CGLContextEnable)A(c, 1), 0));
}

BRIDGE(b_CGLIsEnabled)
{
    WITH_CONTEXT(ctx);
    R32(c, (uint32_t)s32_cgl_is_enabled(ctx, (CGLContextEnable)A(c, 1), AP(c, 2)));
}

BRIDGE(b_CGLSetVirtualScreen)
{
    WITH_CONTEXT(ctx);
    R32(c, (uint32_t)CGLSetVirtualScreen(ctx->host, (GLint)A(c, 1)));
}

BRIDGE(b_CGLGetVirtualScreen)
{
    WITH_CONTEXT(ctx);
    R32(c, (uint32_t)CGLGetVirtualScreen(ctx->host, AP(c, 1)));
}

static uint32_t l_CGLLockContext(const uint32_t *a)
{
    struct cgl_ctx *ctx = s32_cgl_from_guest(a[0]);
    if (!ctx) return kCGLBadContext;
    if (!ctx->mgl) return (uint32_t)CGLLockContext(ctx->host);
    struct guest_lock *l = &ctx->lock;
    uintptr_t self = (uintptr_t)pthread_self(), none = 0;
    if (atomic_load_explicit(&l->owner, memory_order_relaxed) == self) {
        ++l->depth;
        return kCGLNoError;
    }
    if (atomic_compare_exchange_strong(&l->owner, &none, self)) return kCGLNoError;
    pthread_mutex_lock(&l->mutex);
    atomic_fetch_add(&l->waiting, 1);
    while (none = 0, !atomic_compare_exchange_strong(&l->owner, &none, self)) pthread_cond_wait(&l->opened, &l->mutex);
    atomic_fetch_sub(&l->waiting, 1);
    pthread_mutex_unlock(&l->mutex);
    return kCGLNoError;
}

static uint32_t l_CGLUnlockContext(const uint32_t *a)
{
    struct cgl_ctx *ctx = s32_cgl_from_guest(a[0]);
    if (!ctx) return kCGLBadContext;
    if (!ctx->mgl) return (uint32_t)CGLUnlockContext(ctx->host);
    struct guest_lock *l = &ctx->lock;
    if (atomic_load_explicit(&l->owner, memory_order_relaxed) != (uintptr_t)pthread_self()) return kCGLNoError;
    if (l->depth) {
        --l->depth;
        return kCGLNoError;
    }
    atomic_store(&l->owner, 0);
    if (atomic_load(&l->waiting)) {
        pthread_mutex_lock(&l->mutex);
        pthread_cond_signal(&l->opened);
        pthread_mutex_unlock(&l->mutex);
    }
    return kCGLNoError;
}

BRIDGE(b_CGLLockContext) { R32(c, l_CGLLockContext(c->args)); }
BRIDGE(b_CGLUnlockContext) { R32(c, l_CGLUnlockContext(c->args)); }

static uint32_t l_CGLSetCurrentContext(const uint32_t *a)
{
    CGLContextObj now = CGLGetCurrentContext();
    int idle = !now || (last.ctx && last.generation == __atomic_load_n(&generation, __ATOMIC_RELAXED) && last.ctx->host == now && last.ctx->mgl);
#ifdef S32_MGL
    if (__atomic_load_n(&mgl_ties, __ATOMIC_RELAXED)) idle = 0; /* the long way may have to draw first */
#endif
    struct cgl_ctx *ctx = a[0] ? s32_cgl_from_guest(a[0]) : NULL;
    if (a[0] ? ctx && ctx->mgl && !ctx->vdf_pending : idle) {
        CGLContextObj host = ctx ? ctx->host : NULL;
        if (now == host) return kCGLNoError;
        if (idle) {
            struct user *u = this_user();
            s32_gl_forget_thread_bindings();
            u->next = host;
            CGLError error = CGLSetCurrentContext(host);
            u->now = CGLGetCurrentContext();
            u->next = NULL;
            bury();
            return (uint32_t)error;
        }
    }
    static uint32_t id;
    return bridge_leaf_general("_CGLSetCurrentContext", &id, a);
}

const struct bridge_leaf bridge_cgl_leaves[] = {
    {b_CGLLockContext, l_CGLLockContext}, {b_CGLUnlockContext, l_CGLUnlockContext}, {b_CGLSetCurrentContext, l_CGLSetCurrentContext},
};
const unsigned bridge_cgl_leaf_count = sizeof(bridge_cgl_leaves) / sizeof(bridge_cgl_leaves[0]);

CGLError s32_cgl_copy(struct cgl_ctx *src, struct cgl_ctx *dst, GLbitfield mask)
{
#ifdef S32_MGL
    if (src->mgl && dst->mgl) {
        s32_mgl_copy_state(src->mgl, dst->mgl, mask);
        return kCGLNoError;
    }
#endif
    return CGLCopyContext(src->host, dst->host, mask);
}

BRIDGE(b_CGLCopyContext)
{
    struct cgl_ctx *src = context_arg(c, 0), *dst = context_arg(c, 1);
    R32(c, src && dst ? (uint32_t)s32_cgl_copy(src, dst, (GLbitfield)A(c, 2)) : kCGLBadContext);
}

BRIDGE(b_CGLGetVersion)
{
    GLint major = 0, minor = 0;
    CGLGetVersion(&major, &minor);
    if (A(c, 0)) gw32(A(c, 0), (uint32_t)major);
    if (A(c, 1)) gw32(A(c, 1), (uint32_t)minor);
}

BRIDGE(b_CGLErrorString) { R32(c, s32_gl_guest_string(CGLErrorString((CGLError)A(c, 0)))); }

/* Apple's CGL waits for itself when this cache is made larger. */
static GLint format_cache = 5;

int s32_cgl_set_option(int option, const GLint *value)
{
    if (!value) return kCGLBadAddress;
    if (option != kCGLGOFormatCacheSize) return CGLSetGlobalOption((CGLGlobalOption)option, value);
    if (*value <= 0) return kCGLBadValue;
    format_cache = *value;
    return kCGLNoError;
}

int s32_cgl_get_option(int option, GLint *value)
{
    if (!value) return kCGLBadAddress;
    if (option != kCGLGOFormatCacheSize) return CGLGetGlobalOption((CGLGlobalOption)option, value);
    *value = format_cache;
    return kCGLNoError;
}

BRIDGE(b_CGLSetOption)
{
    GLint value = (GLint)A(c, 1);
    R32(c, (uint32_t)s32_cgl_set_option((int)A(c, 0), &value));
}

BRIDGE(b_CGLSetGlobalOption) { R32(c, (uint32_t)s32_cgl_set_option((int)A(c, 0), AP(c, 1))); }
BRIDGE(b_CGLGetGlobalOption) { R32(c, (uint32_t)s32_cgl_get_option((int)A(c, 0), AP(c, 1))); }

enum { RI_MAGIC = 0x53334c52, RI_SORTED = 16 };

struct renderer_info {
    uint32_t magic;
    CGLRendererInfoObj host;
    GLint count, order[RI_SORTED];
};

/* The accelerated ones first: Civilization IV counts them all, but uses only those at the even places. */
static void sort_renderers(struct renderer_info *r, GLint count)
{
    const char *imitate = getenv("S32_TEST_RENDERERS");
    int reversed = imitate && !strcmp(imitate, "reversed");
    r->count = count < RI_SORTED ? count : RI_SORTED;
    GLint n = 0;
    for (int accelerated = 1; accelerated >= 0; --accelerated) {
        for (GLint k = 0; k < r->count; ++k) {
            GLint index = reversed ? r->count - 1 - k : k, value = 0;
            CGLDescribeRenderer(r->host, index, kCGLRPAccelerated, &value);
            if (!value == !accelerated) r->order[n++] = index;
        }
    }
}

uint32_t s32_cgl_query_renderers(uint32_t display_mask, GLint *count)
{
    CGLRendererInfoObj info = NULL;
    *count = 0;
    if (CGLQueryRendererInfo(display_mask, &info, count) || !info) {
        if (CGLQueryRendererInfo(0xffffffffu, &info, count) || !info) return 0;
    }
    struct renderer_info *r = calloc(1, sizeof(*r));
    r->magic = RI_MAGIC;
    r->host = info;
    sort_renderers(r, *count);
    return handle_for_opaque(r);
}

static struct renderer_info *renderer_arg(uint32_t handle)
{
    struct renderer_info *r = handle_host(handle);
    return r && r->magic == RI_MAGIC ? r : NULL;
}

CGLError s32_cgl_describe_renderer(uint32_t handle, GLint index, int32_t property, GLint *value)
{
    struct renderer_info *r = renderer_arg(handle);
    if (!r) return kCGLBadRendererInfo;
    if (index >= 0 && index < r->count) index = r->order[index];
    *value = 0;
    switch (property) {
    case kCGLRPVideoMemory: case kCGLRPTextureMemory:
        *value = 1 << 30;
        return kCGLNoError;
    case kCGLRPOffScreen:
        *value = 1;
        return kCGLNoError;
    default:
        break;
    }
    CGLError error = CGLDescribeRenderer(r->host, index, (CGLRendererProperty)property, value);
    /* Metal has only 32-bit depth, and games look for the 16 and 24 bits that every Intel Mac listed */
    if (!error && property == kCGLRPDepthModes && *value & kCGL32Bit) *value |= kCGL16Bit | kCGL24Bit;
    if (!error && (property == kCGLRPVideoMemoryMegabytes || property == kCGLRPTextureMemoryMegabytes) &&
        *value > 1024)
        *value = 1024;
    return error;
}

void s32_cgl_destroy_renderers(uint32_t handle)
{
    struct renderer_info *r = renderer_arg(handle);
    if (!r) return;
    CGLDestroyRendererInfo(r->host);
    r->magic = 0;
    handle_drop(handle);
    free(r);
}

BRIDGE(b_CGLQueryRendererInfo)
{
    GLint count = 0;
    uint32_t handle = s32_cgl_query_renderers(A(c, 0), &count);
    if (A(c, 1)) gw32(A(c, 1), handle);
    if (A(c, 2)) gw32(A(c, 2), (uint32_t)count);
    R32(c, handle ? kCGLNoError : kCGLBadDisplay);
}

BRIDGE(b_CGLDescribeRenderer)
{
    GLint value = 0;
    CGLError error = s32_cgl_describe_renderer(A(c, 0), (GLint)A(c, 1), (int32_t)A(c, 2), &value);
    if (A(c, 3)) gw32(A(c, 3), (uint32_t)value);
    R32(c, (uint32_t)error);
}

BRIDGE(b_CGLDestroyRendererInfo)
{
    int valid = renderer_arg(A(c, 0)) != NULL;
    s32_cgl_destroy_renderers(A(c, 0));
    R32(c, valid ? kCGLNoError : kCGLBadRendererInfo);
}

static const struct bridge_def cgl_defs[] = {
    BFN("_CGLChoosePixelFormat", b_CGLChoosePixelFormat),
    BFN("_CGLDestroyPixelFormat", b_CGLDestroyPixelFormat),
    BFN("_CGLReleasePixelFormat", b_CGLDestroyPixelFormat),
    BFN("_CGLRetainPixelFormat", b_CGLRetainPixelFormat),
    BFN("_CGLGetPixelFormatRetainCount", b_CGLGetPixelFormatRetainCount),
    BFN("_CGLDescribePixelFormat", b_CGLDescribePixelFormat),
    BFN("_CGLCreateContext", b_CGLCreateContext),
    BFN("_CGLDestroyContext", b_CGLDestroyContext),
    BFN("_CGLRetainContext", b_CGLRetainContext),
    BFN("_CGLReleaseContext", b_CGLReleaseContext),
    BFN("_CGLGetContextRetainCount", b_CGLGetContextRetainCount),
    BFN("_CGLSetCurrentContext", b_CGLSetCurrentContext),
    BFN("_CGLGetCurrentContext", b_CGLGetCurrentContext),
    BFN("_CGLTexImageIOSurface2D", b_CGLTexImageIOSurface2D),
    BFN("_CGLGetPixelFormat", b_CGLGetPixelFormat),
    BFN("_CGLGetShareGroup", b_CGLGetShareGroup),
    BFN("_CGLFlushDrawable", b_CGLFlushDrawable),
    BFN("_CGLClearDrawable", b_CGLClearDrawable),
    BFN("_CGLUpdateContext", b_CGLUpdateContext),
    BFN("_CGLSetFullScreen", b_CGLSetFullScreen),
    BFN("_CGLSetFullScreenOnDisplay", b_CGLSetFullScreen),
    BFN("_CGLSetOffScreen", b_CGLSetOffScreen),
    BFN("_CGLGetOffScreen", b_CGLGetOffScreen),
    BFN("_CGLSetParameter", b_CGLSetParameter),
    BFN("_CGLGetParameter", b_CGLGetParameter),
    BFN("_CGLEnable", b_CGLEnable),
    BFN("_CGLDisable", b_CGLDisable),
    BFN("_CGLIsEnabled", b_CGLIsEnabled),
    BFN("_CGLSetVirtualScreen", b_CGLSetVirtualScreen),
    BFN("_CGLGetVirtualScreen", b_CGLGetVirtualScreen),
    BFN("_CGLLockContext", b_CGLLockContext),
    BFN("_CGLUnlockContext", b_CGLUnlockContext),
    BFN("_CGLCopyContext", b_CGLCopyContext),
    BFN("_CGLGetVersion", b_CGLGetVersion),
    BFN("_CGLErrorString", b_CGLErrorString),
    BFN("_CGLSetGlobalOption", b_CGLSetGlobalOption),
    BFN("_CGLGetGlobalOption", b_CGLGetGlobalOption),
    BFN("_CGLSetOption", b_CGLSetOption),
    BFN("_CGLGetOption", b_CGLGetGlobalOption),
    BFN("_CGLQueryRendererInfo", b_CGLQueryRendererInfo),
    BFN("_CGLDescribeRenderer", b_CGLDescribeRenderer),
    BFN("_CGLDestroyRendererInfo", b_CGLDestroyRendererInfo),
};

void bridge_cgl_register(void)
{
    bridge_register(cgl_defs, sizeof(cgl_defs) / sizeof(cgl_defs[0]));
}
