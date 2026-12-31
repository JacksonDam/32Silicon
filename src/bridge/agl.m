#define GL_SILENCE_DEPRECATION
#import <AppKit/AppKit.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>

#include "bridge.h"
#include "cfm.h"
#include "cgdisplay.h"
#include "fonts.h"
#include "glcontext.h"
#include "handles.h"
#include "surface_texture.h"
#include "window.h"
#include "../log.h"

#include <pthread.h>
#include <stdlib.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

enum {
    AGL_NONE = 0,
    AGL_ALL_RENDERERS = 1,
    AGL_BUFFER_SIZE = 2,
    AGL_LEVEL = 3,
    AGL_RGBA = 4,
    AGL_DOUBLEBUFFER = 5,
    AGL_STEREO = 6,
    AGL_AUX_BUFFERS = 7,
    AGL_RED_SIZE = 8,
    AGL_GREEN_SIZE = 9,
    AGL_BLUE_SIZE = 10,
    AGL_ALPHA_SIZE = 11,
    AGL_DEPTH_SIZE = 12,
    AGL_STENCIL_SIZE = 13,
    AGL_ACCUM_RED_SIZE = 14,
    AGL_ACCUM_GREEN_SIZE = 15,
    AGL_ACCUM_BLUE_SIZE = 16,
    AGL_ACCUM_ALPHA_SIZE = 17,
    AGL_PIXEL_SIZE = 50,
    AGL_MINIMUM_POLICY = 51,
    AGL_MAXIMUM_POLICY = 52,
    AGL_OFFSCREEN = 53,
    AGL_FULLSCREEN = 54,
    AGL_SAMPLE_BUFFERS_ARB = 55,
    AGL_SAMPLES_ARB = 56,
    AGL_AUX_DEPTH_STENCIL = 57,
    AGL_COLOR_FLOAT = 58,
    AGL_MULTISAMPLE = 59,
    AGL_SUPERSAMPLE = 60,
    AGL_SAMPLE_ALPHA = 61,
    AGL_RENDERER_ID = 70,
    AGL_SINGLE_RENDERER = 71,
    AGL_NO_RECOVERY = 72,
    AGL_ACCELERATED = 73,
    AGL_CLOSEST_POLICY = 74,
    AGL_ROBUST = 75,
    AGL_BACKING_STORE = 76,
    AGL_MP_SAFE = 78,
    AGL_WINDOW = 80,
    AGL_MULTISCREEN = 81,
    AGL_VIRTUAL_SCREEN = 82,
    AGL_COMPLIANT = 83,
    AGL_DISPLAY_MASK = 84,
    AGL_PBUFFER = 90,
    AGL_REMOTE_PBUFFER = 91,
    AGL_ALLOW_OFFLINE_RENDERERS = 96,
    AGL_BUFFER_MODES = 100,
    AGL_MIN_LEVEL = 101,
    AGL_MAX_LEVEL = 102,
    AGL_SWAP_RECT = 200,
    AGL_BUFFER_RECT = 202,
    AGL_SWAP_LIMIT = 203,
    AGL_COLORMAP_TRACKING = 210,
    AGL_COLORMAP_ENTRY = 212,
    AGL_RASTERIZATION = 220,
    AGL_SWAP_INTERVAL = 222,
    AGL_STATE_VALIDATION = 230,
    AGL_BUFFER_NAME = 231,
    AGL_ORDER_CONTEXT_TO_FRONT = 232,
    AGL_CONTEXT_SURFACE_ID = 233,
    AGL_CONTEXT_DISPLAY_ID = 234,
    AGL_SURFACE_ORDER = 235,
    AGL_SURFACE_OPACITY = 236,
    AGL_CLIP_REGION = 254,
    AGL_FS_CAPTURE_SINGLE = 255,
    AGL_SURFACE_BACKING_SIZE = 304,
    AGL_ENABLE_SURFACE_BACKING_SIZE = 305,
    AGL_SURFACE_VOLATILE = 306,
    AGL_NO_ERROR = 0,
    AGL_BAD_ATTRIBUTE = 10000,
    AGL_BAD_PROPERTY = 10001,
    AGL_BAD_PIXELFMT = 10002,
    AGL_BAD_RENDINFO = 10003,
    AGL_BAD_CONTEXT = 10004,
    AGL_BAD_DRAWABLE = 10005,
    AGL_BAD_GDEV = 10006,
    AGL_BAD_STATE = 10007,
    AGL_BAD_VALUE = 10008,
    AGL_BAD_MATCH = 10009,
    AGL_BAD_ENUM = 10010,
    AGL_BAD_OFFSCREEN = 10011,
    AGL_BAD_FULLSCREEN = 10012,
    AGL_BAD_WINDOW = 10013,
    AGL_BAD_POINTER = 10014,
    AGL_BAD_MODULE = 10015,
    AGL_BAD_ALLOC = 10016,
    AGL_BAD_CONNECTION = 10017,
};

enum {
    AGL_RI_MAGIC = 0x53334152,
};

struct agl_ctx {
    uint32_t handle;
    struct cgl_ctx *cgl;
    uint32_t port;
    uint32_t window;
    uint32_t observed_window;
    int buffer_rect_enabled, swap_unlimited;
    int buffer_rect[4];
    int fullscreen;
    int fills_screen;
    uint32_t hiview;
    struct agl_ctx *next;
};

struct agl_renderer {
    uint32_t magic;
    uint32_t cgl_info;
    GLint index;
    GLint count;
    uint32_t next;
    uint32_t handle;
};

static __thread GLenum agl_error;

static void fail(GLenum error)
{
    agl_error = error;
}

static pthread_mutex_t contexts_lock = PTHREAD_MUTEX_INITIALIZER;
static struct agl_ctx *contexts;
static uint32_t mode_before[3], mode_set[3];

static struct agl_ctx *agl_arg(uint32_t handle)
{
    pthread_mutex_lock(&contexts_lock);
    struct agl_ctx *ctx = contexts;
    while (ctx && ctx->handle != handle) ctx = ctx->next;
    pthread_mutex_unlock(&contexts_lock);
    if (!ctx) fail(AGL_BAD_CONTEXT);
    return ctx;
}

static int agl_takes_value(int32_t attribute)
{
    switch (attribute) {
    case AGL_BUFFER_SIZE: case AGL_LEVEL: case AGL_AUX_BUFFERS: case AGL_RED_SIZE: case AGL_GREEN_SIZE:
    case AGL_BLUE_SIZE: case AGL_ALPHA_SIZE: case AGL_DEPTH_SIZE: case AGL_STENCIL_SIZE: case AGL_ACCUM_RED_SIZE:
    case AGL_ACCUM_GREEN_SIZE: case AGL_ACCUM_BLUE_SIZE: case AGL_ACCUM_ALPHA_SIZE: case AGL_PIXEL_SIZE:
    case AGL_SAMPLE_BUFFERS_ARB: case AGL_SAMPLES_ARB: case AGL_RENDERER_ID: case AGL_VIRTUAL_SCREEN:
    case AGL_DISPLAY_MASK:
        return 1;
    default:
        return 0;
    }
}

static int agl_same_as_cgl(int32_t attribute)
{
    switch (attribute) {
    case AGL_ALL_RENDERERS: case AGL_DOUBLEBUFFER: case AGL_MINIMUM_POLICY: case AGL_MAXIMUM_POLICY:
    case AGL_AUX_DEPTH_STENCIL: case AGL_COLOR_FLOAT: case AGL_MULTISAMPLE: case AGL_SUPERSAMPLE:
    case AGL_SAMPLE_ALPHA: case AGL_SINGLE_RENDERER: case AGL_NO_RECOVERY: case AGL_ACCELERATED:
    case AGL_CLOSEST_POLICY: case AGL_BACKING_STORE: case AGL_MP_SAFE: case AGL_WINDOW: case AGL_MULTISCREEN:
    case AGL_COMPLIANT: case AGL_PBUFFER: case AGL_ALLOW_OFFLINE_RENDERERS:
        return 1;
    default:
        return 0;
    }
}

static void choose_pixel_format(struct gcall *c, uint32_t list)
{
    int32_t out[128];
    int n = 0, fullscreen = 0, offscreen = 0;
    int32_t rgb = 0, alpha = -1, pixel = 0, accum = 0;
    for (uint32_t k = 0; list && n < 110; ++k) {
        int32_t a = (int32_t)gr32(list + 4 * k);
        if (a == AGL_NONE) break;
        int32_t value = agl_takes_value(a) ? (int32_t)gr32(list + 4 * ++k) : 0;
        switch (a) {
        case AGL_RGBA: case AGL_STEREO: case AGL_ROBUST: case AGL_REMOTE_PBUFFER: case AGL_BUFFER_SIZE: case AGL_LEVEL:
        case AGL_VIRTUAL_SCREEN: case AGL_DISPLAY_MASK:
            break;
        case AGL_FULLSCREEN: fullscreen = 1; break;
        case AGL_OFFSCREEN: offscreen = 1; break;
        case AGL_RED_SIZE: case AGL_GREEN_SIZE: case AGL_BLUE_SIZE: rgb += value; break;
        case AGL_ALPHA_SIZE: alpha = value; break;
        case AGL_PIXEL_SIZE: pixel = value; break;
        case AGL_ACCUM_RED_SIZE: case AGL_ACCUM_GREEN_SIZE: case AGL_ACCUM_BLUE_SIZE: case AGL_ACCUM_ALPHA_SIZE:
            accum += value;
            break;
        case AGL_AUX_BUFFERS: out[n++] = kCGLPFAAuxBuffers; out[n++] = value; break;
        case AGL_DEPTH_SIZE: out[n++] = kCGLPFADepthSize; out[n++] = value; break;
        case AGL_STENCIL_SIZE: out[n++] = kCGLPFAStencilSize; out[n++] = value; break;
        case AGL_SAMPLE_BUFFERS_ARB: out[n++] = kCGLPFASampleBuffers; out[n++] = value; break;
        case AGL_SAMPLES_ARB: out[n++] = kCGLPFASamples; out[n++] = value; break;
        case AGL_RENDERER_ID: out[n++] = kCGLPFARendererID; out[n++] = value; break;
        default:
            if (!agl_same_as_cgl(a)) {
                fail(AGL_BAD_ATTRIBUTE);
                R32(c, 0);
                return;
            }
            out[n++] = a;
            break;
        }
    }
    int32_t color = pixel > rgb ? pixel : rgb;
    if (color > 0) {
        out[n++] = kCGLPFAColorSize;
        out[n++] = color;
    }
    if (alpha >= 0) {
        out[n++] = kCGLPFAAlphaSize;
        out[n++] = alpha;
    }
    if (accum > 0) {
        out[n++] = kCGLPFAAccumSize;
        out[n++] = accum;
    }
    CGLError error;
    struct cgl_pf *pf = s32_cgl_choose(out, n, fullscreen, offscreen, &error);
    if (!pf) fail(AGL_BAD_PIXELFMT);
    R32(c, s32_cgl_pf_handle(pf));
}

BRIDGE(b_aglChoosePixelFormat) { choose_pixel_format(c, A(c, 2)); }
BRIDGE(b_aglCreatePixelFormat) { choose_pixel_format(c, A(c, 0)); }

BRIDGE(b_aglDestroyPixelFormat)
{
    struct cgl_pf *pf = s32_cgl_pf_from_handle(A(c, 0));
    if (pf) s32_cgl_pf_release(pf);
    else fail(AGL_BAD_PIXELFMT);
}

BRIDGE(b_aglNextPixelFormat) { R32(c, 0); }

BRIDGE(b_aglDescribePixelFormat)
{
    struct cgl_pf *pf = s32_cgl_pf_from_handle(A(c, 0));
    int32_t attribute = (int32_t)A(c, 1);
    if (!pf) {
        fail(AGL_BAD_PIXELFMT);
        R32(c, GL_FALSE);
        return;
    }
    CGLError error = kCGLNoError;
    GLint value = 0;
    switch (attribute) {
    case AGL_RGBA: value = 1; break;
    case AGL_LEVEL: case AGL_STEREO: case AGL_ROBUST: case AGL_REMOTE_PBUFFER: value = 0; break;
    case AGL_BUFFER_SIZE: case AGL_PIXEL_SIZE:
        value = s32_cgl_describe(pf, 0, kCGLPFAColorSize, &error);
        break;
    case AGL_RED_SIZE: case AGL_GREEN_SIZE: case AGL_BLUE_SIZE: {
        GLint color = s32_cgl_describe(pf, 0, kCGLPFAColorSize, &error);
        GLint alpha = s32_cgl_describe(pf, 0, kCGLPFAAlphaSize, &error);
        value = (color - alpha) / 3;
        break;
    }
    case AGL_ACCUM_RED_SIZE: case AGL_ACCUM_GREEN_SIZE: case AGL_ACCUM_BLUE_SIZE: case AGL_ACCUM_ALPHA_SIZE:
        value = s32_cgl_describe(pf, 0, kCGLPFAAccumSize, &error) / 4;
        break;
    case AGL_AUX_BUFFERS: value = s32_cgl_describe(pf, 0, kCGLPFAAuxBuffers, &error); break;
    case AGL_ALPHA_SIZE: value = s32_cgl_describe(pf, 0, kCGLPFAAlphaSize, &error); break;
    case AGL_DEPTH_SIZE: value = s32_cgl_describe(pf, 0, kCGLPFADepthSize, &error); break;
    case AGL_STENCIL_SIZE: value = s32_cgl_describe(pf, 0, kCGLPFAStencilSize, &error); break;
    case AGL_SAMPLE_BUFFERS_ARB: value = s32_cgl_describe(pf, 0, kCGLPFASampleBuffers, &error); break;
    case AGL_SAMPLES_ARB: value = s32_cgl_describe(pf, 0, kCGLPFASamples, &error); break;
    case AGL_RENDERER_ID: value = s32_cgl_describe(pf, 0, kCGLPFARendererID, &error); break;
    case AGL_FULLSCREEN: value = s32_cgl_describe(pf, 0, kCGLPFAFullScreen, &error); break;
    case AGL_OFFSCREEN: value = s32_cgl_describe(pf, 0, kCGLPFAOffScreen, &error); break;
    case AGL_VIRTUAL_SCREEN: value = 0; break;
    default:
        if (agl_same_as_cgl(attribute)) value = s32_cgl_describe(pf, 0, attribute, &error);
        else error = kCGLBadAttribute;
        break;
    }
    if (error) {
        fail(AGL_BAD_ATTRIBUTE);
        R32(c, GL_FALSE);
        return;
    }
    if (A(c, 2)) gw32(A(c, 2), (uint32_t)value);
    R32(c, GL_TRUE);
}

BRIDGE(b_aglGetCGLPixelFormat)
{
    struct cgl_pf *pf = s32_cgl_pf_from_handle(A(c, 0));
    if (A(c, 1)) gw32(A(c, 1), s32_cgl_pf_handle(pf));
    R32(c, pf ? GL_TRUE : GL_FALSE);
}

BRIDGE(b_aglCreateContext)
{
    struct cgl_pf *pf = s32_cgl_pf_from_handle(A(c, 0));
    struct agl_ctx *share = A(c, 1) ? agl_arg(A(c, 1)) : NULL;
    if (!pf) {
        fail(AGL_BAD_PIXELFMT);
        R32(c, 0);
        return;
    }
    CGLError error;
    struct cgl_ctx *cgl = s32_cgl_create(pf, share ? share->cgl : NULL, &error);
    if (!cgl) {
        fail(error == kCGLBadMatch ? AGL_BAD_MATCH : AGL_BAD_ALLOC);
        R32(c, 0);
        return;
    }
    struct agl_ctx *ctx = calloc(1, sizeof(*ctx));
    ctx->cgl = cgl;
    ctx->fullscreen = s32_cgl_pf_fullscreen(pf);
    ctx->handle = s32_cgl_new_macro_record(cgl);
    s32_cgl_set_user(cgl, ctx);
    pthread_mutex_lock(&contexts_lock);
    ctx->next = contexts;
    contexts = ctx;
    pthread_mutex_unlock(&contexts_lock);
    R32(c, ctx->handle);
}

static void drawable_changed(uint32_t window_ref, void *context);

/* The mode that aglSetFullScreen changed the display to lasts until the last context leaves the full screen */
static void end_fullscreen(struct agl_ctx *ctx)
{
    if (!ctx->fills_screen) return;
    pthread_mutex_lock(&contexts_lock);
    ctx->fills_screen = 0;
    struct agl_ctx *other = contexts;
    while (other && !other->fills_screen) other = other->next;
    pthread_mutex_unlock(&contexts_lock);
    if (other || !mode_set[0]) return;
    uint32_t now[3];
    s32_display_mode(&now[0], &now[1], &now[2]);
    int still = !memcmp(now, mode_set, sizeof(now));
    mode_set[0] = 0;
    if (s32_cgl_is_fullscreen(s32_cgl_host(ctx->cgl))) s32_cgl_detach(ctx->cgl);
    if (still) s32_display_switch(mode_before[0], mode_before[1], mode_before[2]);
}

BRIDGE(b_aglDestroyContext)
{
    struct agl_ctx *ctx = agl_arg(A(c, 0));
    if (!ctx) {
        R32(c, GL_FALSE);
        return;
    }
    if (ctx->observed_window) {
        s32_window_unregister_drawable_observer(ctx->observed_window, drawable_changed, (void *)(uintptr_t)ctx->handle);
    }
    end_fullscreen(ctx);
    s32_cgl_set_user(ctx->cgl, NULL);
    s32_cgl_release(ctx->cgl);
    pthread_mutex_lock(&contexts_lock);
    struct agl_ctx **at = &contexts;
    while (*at != ctx) at = &(*at)->next;
    *at = ctx->next;
    pthread_mutex_unlock(&contexts_lock);
    gfree(ctx->handle);
    free(ctx);
    R32(c, GL_TRUE);
}

BRIDGE(b_aglCopyContext)
{
    struct agl_ctx *src = agl_arg(A(c, 0)), *dst = agl_arg(A(c, 1));
    if (!src || !dst) {
        R32(c, GL_FALSE);
        return;
    }
    R32(c, s32_cgl_copy(src->cgl, dst->cgl, (GLbitfield)A(c, 2)) ? GL_FALSE : GL_TRUE);
}

static void attach_window(struct agl_ctx *ctx);

static void drawable_changed(uint32_t window_ref, void *context)
{
    (void)window_ref;
    struct agl_ctx *ctx = agl_arg((uint32_t)(uintptr_t)context);
    if (ctx && ctx->window) attach_window(ctx);
}

static void attach_window(struct agl_ctx *ctx)
{
    uint32_t window = ctx->window;
    if (ctx->observed_window != window) {
        if (ctx->observed_window) {
            s32_window_unregister_drawable_observer(ctx->observed_window, drawable_changed,
                                                    (void *)(uintptr_t)ctx->handle);
        }
        ctx->observed_window = window;
        s32_window_register_drawable_observer(window, drawable_changed, (void *)(uintptr_t)ctx->handle);
    }
    const int *rect = ctx->buffer_rect_enabled ? ctx->buffer_rect : NULL;
    NSView *view = s32_headless() ? NULL : s32_window_content_view(window);
    if (view) {
        s32_cgl_attach_view(ctx->cgl, view, rect);
        return;
    }
    int width = 0, height = 0;
    if (rect) {
        width = rect[2];
        height = rect[3];
    } else if (s32_window_content_size(window, &width, &height) < 0) {
        width = height = 0;
    }
    if (!s32_headless()) {
        static int warned;
        if (!warned++) s32_warn("agl: window %08x has no host view; rendering offscreen", window);
    }
    s32_cgl_attach_offscreen(ctx->cgl, width, height);
}

static uint32_t call_guest(const char *name, const uint32_t *args, unsigned n)
{
    uint32_t fn = bridge_lookup(name);
    return fn ? (uint32_t)cpu_call(fn, args, n) : 0;
}

static float guest_float(uint32_t a)
{
    float f;
    memcpy(&f, g2h(a), 4);
    return f;
}

static int attach_view(struct agl_ctx *ctx)
{
    const uint32_t view_args[] = {ctx->hiview};
    uint32_t window = call_guest("_HIViewGetWindow", view_args, 1);
    if (!window) return 0;
    const uint32_t root_args[] = {window};
    uint32_t root = call_guest("_HIViewGetRoot", root_args, 1);
    uint32_t scratch = gcalloc(1, 32);
    const uint32_t find_args[] = {root, 0x77696e64u, 1, scratch + 16};
    call_guest("_HIViewFindByID", find_args, 4);
    uint32_t content = gr32(scratch + 16);
    const uint32_t bounds_args[] = {ctx->hiview, scratch};
    call_guest("_HIViewGetBounds", bounds_args, 2);
    const uint32_t convert_args[] = {scratch, ctx->hiview, content};
    if (content) call_guest("_HIViewConvertRect", convert_args, 3);
    float x = guest_float(scratch), y = guest_float(scratch + 4), w = guest_float(scratch + 8), h = guest_float(scratch + 12);
    gfree(scratch);
    int cw = 0, ch = 0;
    if (s32_window_content_size(window, &cw, &ch) < 0) ch = (int)(y + h);
    ctx->window = window;
    ctx->port = s32_window_port(window);
    ctx->buffer_rect_enabled = 1;
    ctx->buffer_rect[0] = (int)x;
    ctx->buffer_rect[1] = ch - (int)(y + h);
    ctx->buffer_rect[2] = (int)w;
    ctx->buffer_rect[3] = (int)h;
    attach_window(ctx);
    return 1;
}

BRIDGE(b_aglSetHIViewRef)
{
    struct agl_ctx *ctx = agl_arg(A(c, 0));
    if (!ctx) {
        R32(c, GL_FALSE);
        return;
    }
    uint32_t view = A(c, 1);
    if (view && !call_guest("_HIViewGetWindow", &view, 1)) {
        fail(AGL_BAD_DRAWABLE);
        R32(c, GL_FALSE);
        return;
    }
    end_fullscreen(ctx);
    ctx->hiview = view;
    if (!view) {
        ctx->window = 0;
        ctx->port = 0;
        ctx->buffer_rect_enabled = 0;
        s32_cgl_detach(ctx->cgl);
        R32(c, GL_TRUE);
        return;
    }
    attach_view(ctx);
    R32(c, GL_TRUE);
}

BRIDGE(b_aglGetHIViewRef)
{
    struct agl_ctx *ctx = agl_arg(A(c, 0));
    R32(c, ctx ? ctx->hiview : 0);
}

static uint32_t one_display(void)
{
    static uint32_t cell;
    if (!cell) {
        cell = bridge_data_alloc(4);
        gw32(cell, CGMainDisplayID());
    }
    return cell;
}

BRIDGE(b_aglDisplaysOfPixelFormat)
{
    if (!s32_cgl_pf_from_handle(A(c, 0))) {
        fail(AGL_BAD_PIXELFMT);
        if (A(c, 1)) gw32(A(c, 1), 0);
        R32(c, 0);
        return;
    }
    if (A(c, 1)) gw32(A(c, 1), 1);
    R32(c, one_display());
}

BRIDGE(b_aglDevicesOfPixelFormat)
{
    static uint32_t cell;
    if (!s32_cgl_pf_from_handle(A(c, 0))) {
        fail(AGL_BAD_PIXELFMT);
        if (A(c, 1)) gw32(A(c, 1), 0);
        R32(c, 0);
        return;
    }
    if (!cell) {
        cell = bridge_data_alloc(4);
        gw32(cell, call_guest("_GetMainDevice", NULL, 0));
    }
    if (A(c, 1)) gw32(A(c, 1), 1);
    R32(c, cell);
}

static struct s32_pbuffer *pbuffer_arg(uint32_t handle)
{
    struct s32_pbuffer *pb = s32_pbuffer_from_handle(handle);
    if (!pb) fail(AGL_BAD_VALUE);
    return pb;
}

static GLenum agl_code(int error)
{
    return error == kCGLBadValue ? AGL_BAD_VALUE : error == kCGLBadContext ? AGL_BAD_CONTEXT : AGL_BAD_VALUE;
}

BRIDGE(b_aglCreatePBuffer)
{
    uint32_t handle = 0;
    int error = s32_pbuffer_create((int)A(c, 0), (int)A(c, 1), A(c, 2), A(c, 3), (int)A(c, 4), &handle);
    if (A(c, 5)) gw32(A(c, 5), handle);
    if (error) fail(agl_code(error));
    R32(c, error ? GL_FALSE : GL_TRUE);
}

BRIDGE(b_aglDestroyPBuffer)
{
    struct s32_pbuffer *pb = pbuffer_arg(A(c, 0));
    if (pb) s32_pbuffer_release(pb);
    R32(c, pb ? GL_TRUE : GL_FALSE);
}

BRIDGE(b_aglDescribePBuffer)
{
    struct s32_pbuffer *pb = pbuffer_arg(A(c, 0));
    if (!pb) {
        R32(c, GL_FALSE);
        return;
    }
    int w, h, level;
    unsigned target, internal;
    s32_pbuffer_describe(pb, &w, &h, &target, &internal, &level);
    if (A(c, 1)) gw32(A(c, 1), (uint32_t)w);
    if (A(c, 2)) gw32(A(c, 2), (uint32_t)h);
    if (A(c, 3)) gw32(A(c, 3), target);
    if (A(c, 4)) gw32(A(c, 4), internal);
    if (A(c, 5)) gw32(A(c, 5), (uint32_t)level);
    R32(c, GL_TRUE);
}

BRIDGE(b_aglSetPBuffer)
{
    struct agl_ctx *ctx = agl_arg(A(c, 0));
    struct s32_pbuffer *pb = ctx ? pbuffer_arg(A(c, 1)) : NULL;
    if (!pb) {
        R32(c, GL_FALSE);
        return;
    }
    int error = s32_pbuffer_attach(ctx->cgl, pb, A(c, 2), (int)A(c, 3), (int)A(c, 4));
    if (error) {
        fail(agl_code(error));
        R32(c, GL_FALSE);
        return;
    }
    end_fullscreen(ctx);
    ctx->window = 0;
    ctx->port = 0;
    ctx->hiview = 0;
    R32(c, GL_TRUE);
}

BRIDGE(b_aglGetPBuffer)
{
    struct agl_ctx *ctx = agl_arg(A(c, 0));
    if (!ctx) {
        R32(c, GL_FALSE);
        return;
    }
    uint32_t pb;
    unsigned face;
    int level, screen;
    s32_pbuffer_get(ctx->cgl, &pb, &face, &level, &screen);
    if (A(c, 1)) gw32(A(c, 1), pb);
    if (A(c, 2)) gw32(A(c, 2), face);
    if (A(c, 3)) gw32(A(c, 3), (uint32_t)level);
    if (A(c, 4)) gw32(A(c, 4), (uint32_t)screen);
    R32(c, GL_TRUE);
}

BRIDGE(b_aglTexImagePBuffer)
{
    struct agl_ctx *ctx = agl_arg(A(c, 0));
    struct s32_pbuffer *pb = ctx ? pbuffer_arg(A(c, 1)) : NULL;
    if (!pb) {
        R32(c, GL_FALSE);
        return;
    }
    int error = s32_pbuffer_tex_image(ctx->cgl, pb, A(c, 2));
    if (error) fail(agl_code(error));
    R32(c, error ? GL_FALSE : GL_TRUE);
}

BRIDGE(b_aglSetDrawable)
{
    struct agl_ctx *ctx = agl_arg(A(c, 0));
    if (!ctx) {
        R32(c, GL_FALSE);
        return;
    }
    uint32_t port = A(c, 1), window = port ? s32_window_for_port(port) : 0;
    int display = port && !window && s32_port_is_display(port);
    if (port && !window && !display) {
        fail(AGL_BAD_DRAWABLE);
        R32(c, GL_FALSE);
        return;
    }
    if (!display) end_fullscreen(ctx);
    ctx->port = port;
    ctx->window = window;
    if (display) {
        ctx->fills_screen = 1;
        s32_cgl_attach_fullscreen(ctx->cgl, NULL);
    } else if (window) {
        attach_window(ctx);
    } else if (!s32_cgl_has_buffer(ctx->cgl)) { /* no window leaves a context that draws into memory as it is */
        s32_cgl_detach(ctx->cgl);
    }
    R32(c, GL_TRUE);
}

BRIDGE(b_aglGetDrawable)
{
    struct agl_ctx *ctx = agl_arg(A(c, 0));
    R32(c, ctx ? ctx->port : 0);
}

BRIDGE(b_aglSetWindowRef)
{
    struct agl_ctx *ctx = agl_arg(A(c, 0));
    if (!ctx) {
        R32(c, GL_FALSE);
        return;
    }
    end_fullscreen(ctx);
    ctx->window = A(c, 1);
    ctx->port = ctx->window ? s32_window_port(ctx->window) : 0;
    if (ctx->window) attach_window(ctx);
    else s32_cgl_detach(ctx->cgl);
    R32(c, GL_TRUE);
}

BRIDGE(b_aglGetWindowRef)
{
    struct agl_ctx *ctx = agl_arg(A(c, 0));
    R32(c, ctx ? ctx->window : 0);
}

BRIDGE(b_aglSetFullScreen)
{
    struct agl_ctx *ctx = agl_arg(A(c, 0));
    if (!ctx) {
        R32(c, GL_FALSE);
        return;
    }
    int32_t width = (int32_t)A(c, 1), height = (int32_t)A(c, 2);
    if (width > 0 && height > 0) {
        uint32_t before[3], after[3];
        s32_display_mode(&before[0], &before[1], &before[2]);
        s32_display_switch((uint32_t)width, (uint32_t)height, 32);
        s32_display_mode(&after[0], &after[1], &after[2]);
        if (memcmp(before, after, sizeof(after))) {
            if (memcmp(before, mode_set, sizeof(before))) memcpy(mode_before, before, sizeof(before));
            memcpy(mode_set, after, sizeof(after));
        }
    }
    ctx->fills_screen = 1;
    ctx->window = 0;
    ctx->port = 0;
    s32_cgl_attach_fullscreen(ctx->cgl, NULL);
    R32(c, GL_TRUE);
}

BRIDGE(b_aglSetOffScreen)
{
    struct agl_ctx *ctx = agl_arg(A(c, 0));
    int32_t width = (int32_t)A(c, 1), height = (int32_t)A(c, 2), rowbytes = (int32_t)A(c, 3);
    if (!ctx || width <= 0 || height <= 0 || !A(c, 4) || rowbytes < width * 2) {
        if (ctx) fail(AGL_BAD_OFFSCREEN);
        R32(c, GL_FALSE);
        return;
    }
    end_fullscreen(ctx);
    s32_cgl_attach_buffer(ctx->cgl, width, height, rowbytes, A(c, 4));
    R32(c, GL_TRUE);
}

BRIDGE(b_aglUpdateContext)
{
    struct agl_ctx *ctx = agl_arg(A(c, 0));
    if (!ctx) {
        R32(c, GL_FALSE);
        return;
    }
    if (ctx->hiview) attach_view(ctx);
    else if (ctx->window) attach_window(ctx);
    else s32_cgl_update(ctx->cgl);
    R32(c, GL_TRUE);
}

BRIDGE(b_aglSetCurrentContext)
{
    struct agl_ctx *ctx = A(c, 0) ? agl_arg(A(c, 0)) : NULL;
    if (A(c, 0) && !ctx) {
        R32(c, GL_FALSE);
        return;
    }
    R32(c, s32_cgl_make_current(ctx ? ctx->cgl : NULL) ? GL_FALSE : GL_TRUE);
}

BRIDGE(b_aglGetCurrentContext)
{
    struct cgl_ctx *cgl = s32_cgl_from_host(CGLGetCurrentContext());
    struct agl_ctx *ctx = s32_cgl_user(cgl);
    R32(c, ctx ? ctx->handle : 0);
}

BRIDGE(b_aglSwapBuffers)
{
    struct agl_ctx *ctx = agl_arg(A(c, 0));
    if (ctx) s32_cgl_flush(ctx->cgl);
}

BRIDGE(b_aglGetCGLContext)
{
    struct agl_ctx *ctx = agl_arg(A(c, 0));
    if (A(c, 1)) gw32(A(c, 1), ctx ? s32_cgl_guest(ctx->cgl) : 0);
    R32(c, ctx ? GL_TRUE : GL_FALSE);
}

static int cgl_parameter(int32_t pname)
{
    switch (pname) {
    case AGL_SWAP_RECT: return kCGLCPSwapRectangle;
    case AGL_SWAP_INTERVAL: return kCGLCPSwapInterval;
    case AGL_SURFACE_ORDER: return kCGLCPSurfaceOrder;
    case AGL_SURFACE_OPACITY: return kCGLCPSurfaceOpacity;
    case AGL_SURFACE_BACKING_SIZE: return kCGLCPSurfaceBackingSize;
    case AGL_SURFACE_VOLATILE: return kCGLCPSurfaceSurfaceVolatile;
    default: return 0;
    }
}

BRIDGE(b_aglSetInteger)
{
    struct agl_ctx *ctx = agl_arg(A(c, 0));
    int32_t pname = (int32_t)A(c, 1);
    uint32_t params = A(c, 2);
    if (!ctx) {
        R32(c, GL_FALSE);
        return;
    }
    if (pname == AGL_BUFFER_RECT) {
        if (params) {
            for (int k = 0; k < 4; ++k) ctx->buffer_rect[k] = (int32_t)gr32(params + 4 * (uint32_t)k);
        }
        if (ctx->buffer_rect_enabled && ctx->window) attach_window(ctx);
        R32(c, GL_TRUE);
        return;
    }
    int cgl = cgl_parameter(pname);
    if (cgl) {
        R32(c, s32_cgl_set_parameter(ctx->cgl, (CGLContextParameter)cgl, gp(params)) ? GL_FALSE : GL_TRUE);
        return;
    }
    switch (pname) {
    case AGL_SWAP_LIMIT: case AGL_COLORMAP_ENTRY: case AGL_STATE_VALIDATION: case AGL_BUFFER_NAME:
    case AGL_ORDER_CONTEXT_TO_FRONT: case AGL_CLIP_REGION:
        R32(c, GL_TRUE);
        return;
    default:
        fail(AGL_BAD_ENUM);
        R32(c, GL_FALSE);
    }
}

BRIDGE(b_aglGetInteger)
{
    struct agl_ctx *ctx = agl_arg(A(c, 0));
    int32_t pname = (int32_t)A(c, 1);
    uint32_t params = A(c, 2);
    if (!ctx || !params) {
        R32(c, GL_FALSE);
        return;
    }
    if (pname == AGL_BUFFER_RECT) {
        for (int k = 0; k < 4; ++k) gw32(params + 4 * (uint32_t)k, (uint32_t)ctx->buffer_rect[k]);
        R32(c, GL_TRUE);
        return;
    }
    if (pname == AGL_CONTEXT_DISPLAY_ID) {
        gw32(params, CGMainDisplayID());
        R32(c, GL_TRUE);
        return;
    }
    if (pname == AGL_CONTEXT_SURFACE_ID) {
        gw32(params, s32_cgl_surface_id(ctx->cgl));
        R32(c, GL_TRUE);
        return;
    }
    int cgl = cgl_parameter(pname);
    if (cgl) {
        R32(c, s32_cgl_get_parameter(ctx->cgl, (CGLContextParameter)cgl, gp(params)) ? GL_FALSE : GL_TRUE);
        return;
    }
    fail(AGL_BAD_ENUM);
    R32(c, GL_FALSE);
}

static int cgl_enable(int32_t pname)
{
    switch (pname) {
    case AGL_SWAP_RECT: return kCGLCESwapRectangle;
    case AGL_RASTERIZATION: return kCGLCERasterization;
    case AGL_STATE_VALIDATION: return kCGLCEStateValidation;
    case AGL_ENABLE_SURFACE_BACKING_SIZE: return kCGLCESurfaceBackingSize;
    default: return 0;
    }
}

static void enable(struct gcall *c, int on)
{
    struct agl_ctx *ctx = agl_arg(A(c, 0));
    int32_t pname = (int32_t)A(c, 1);
    if (!ctx) {
        R32(c, GL_FALSE);
        return;
    }
    if (pname == AGL_BUFFER_RECT) {
        ctx->buffer_rect_enabled = on;
        if (ctx->window) attach_window(ctx);
        R32(c, GL_TRUE);
        return;
    }
    int cgl = cgl_enable(pname);
    if (cgl) {
        R32(c, s32_cgl_enable(ctx->cgl, (CGLContextEnable)cgl, on) ? GL_FALSE : GL_TRUE);
        return;
    }
    if (pname == AGL_SWAP_LIMIT) {
        ctx->swap_unlimited = !on;
        R32(c, GL_TRUE);
        return;
    }
    if (pname == AGL_COLORMAP_TRACKING || pname == AGL_CLIP_REGION || pname == AGL_FS_CAPTURE_SINGLE) {
        R32(c, GL_TRUE);
        return;
    }
    fail(AGL_BAD_ENUM);
    R32(c, GL_FALSE);
}

BRIDGE(b_aglEnable) { enable(c, 1); }
BRIDGE(b_aglDisable) { enable(c, 0); }

BRIDGE(b_aglIsEnabled)
{
    struct agl_ctx *ctx = agl_arg(A(c, 0));
    int32_t pname = (int32_t)A(c, 1);
    if (!ctx) {
        R32(c, GL_FALSE);
        return;
    }
    if (pname == AGL_BUFFER_RECT) {
        R32(c, (uint32_t)ctx->buffer_rect_enabled);
        return;
    }
    if (pname == AGL_SWAP_LIMIT) {
        R32(c, !ctx->swap_unlimited);
        return;
    }
    int cgl = cgl_enable(pname);
    GLint on = 0;
    if (cgl) s32_cgl_is_enabled(ctx->cgl, (CGLContextEnable)cgl, &on);
    R32(c, on ? GL_TRUE : GL_FALSE);
}

BRIDGE(b_aglGetError)
{
    GLenum error = agl_error;
    agl_error = AGL_NO_ERROR;
    R32(c, error);
}

BRIDGE(b_aglErrorString)
{
    static const char *const names[] = {
        "invalid pixel format attribute", "invalid renderer property", "invalid pixel format",
        "invalid renderer info", "invalid context", "invalid drawable", "invalid graphics device",
        "invalid context state", "invalid numerical value", "invalid share context", "invalid enumerant",
        "invalid offscreen drawable", "invalid offscreen drawable", "invalid window", "invalid pointer",
        "invalid code module", "memory allocation failure", "invalid CoreGraphics connection",
    };
    uint32_t code = A(c, 0);
    const char *text = "unknown error";
    if (code == AGL_NO_ERROR) text = "no error";
    else if (code >= AGL_BAD_ATTRIBUTE && code <= AGL_BAD_CONNECTION) text = names[code - AGL_BAD_ATTRIBUTE];
    R32(c, s32_gl_guest_string(text));
}

BRIDGE(b_aglGetVersion)
{
    if (A(c, 0)) gw32(A(c, 0), 2);
    if (A(c, 1)) gw32(A(c, 1), 0);
}

BRIDGE(b_aglConfigure) { R32(c, GL_TRUE); }
BRIDGE(b_aglResetLibrary) { (void)c; }
BRIDGE(b_aglGetVirtualScreen) { R32(c, 0); }
BRIDGE(b_aglSetVirtualScreen) { R32(c, GL_TRUE); }
static void gl_call(const char *name, const uint32_t *args, int count) { cpu_call(bridge_lookup(name), args, count); }

static uint32_t float_word(float value)
{
    uint32_t word;
    memcpy(&word, &value, 4);
    return word;
}

/* Text drawn from these lists stands one pixel above the raster position, as with the real framework. */
static void character_list(uint32_t list, const struct s32_glyph *glyph)
{
    size_t size = (size_t)((glyph->width + 7) / 8 * glyph->height);
    uint32_t bits = size ? gcalloc(1, (uint32_t)size) : 0;
    if (size) memcpy(g2h(bits), glyph->bits, size);
    gl_call("_glNewList", (uint32_t[]){list, GL_COMPILE}, 2);
    gl_call("_glBitmap",
            (uint32_t[]){(uint32_t)glyph->width, (uint32_t)glyph->height, float_word((float)-glyph->x),
                         float_word((float)(-glyph->y - 1)), float_word((float)glyph->advance), 0, bits},
            7);
    gl_call("_glEndList", NULL, 0);
    if (bits) gfree(bits);
}

BRIDGE(b_aglUseFont)
{
    struct agl_ctx *ctx = agl_arg(A(c, 0));
    int16_t family = (int16_t)A(c, 1);
    CFStringRef name = s32_font_family_copy_name(family);
    if (name) CFRelease(name);
    if (!ctx || !name) {
        fail(AGL_BAD_VALUE);
        R32(c, GL_FALSE);
        return;
    }
    struct cgl_ctx *before = s32_cgl_from_host(CGLGetCurrentContext());
    if (before != ctx->cgl) s32_cgl_make_current(ctx->cgl);
    gl_call("_glPushClientAttrib", (uint32_t[]){GL_CLIENT_PIXEL_STORE_BIT}, 1);
    gl_call("_glPixelStorei", (uint32_t[]){GL_UNPACK_ALIGNMENT, 1}, 2);
    gl_call("_glPixelStorei", (uint32_t[]){GL_UNPACK_ROW_LENGTH, 0}, 2);
    gl_call("_glPixelStorei", (uint32_t[]){GL_UNPACK_SKIP_ROWS, 0}, 2);
    gl_call("_glPixelStorei", (uint32_t[]){GL_UNPACK_SKIP_PIXELS, 0}, 2);
    for (int32_t k = 0; k < (int32_t)A(c, 5); ++k) {
        struct s32_glyph glyph;
        s32_glyph_bitmap(family, (int)(A(c, 2) & 0xff), (int32_t)A(c, 3), (uint8_t)(A(c, 4) + (uint32_t)k), &glyph);
        character_list(A(c, 6) + (uint32_t)k, &glyph);
        free(glyph.bits);
    }
    gl_call("_glPopClientAttrib", NULL, 0);
    if (before != ctx->cgl) s32_cgl_make_current(before);
    R32(c, GL_TRUE);
}

BRIDGE(b_aglSurfaceTexture)
{
    struct agl_ctx *reader = agl_arg(A(c, 0));
    if (!reader) return;
    struct agl_ctx *surface = A(c, 3) ? agl_arg(A(c, 3)) : NULL;
    CGLError error = (CGLError)kCGErrorInvalidConnection;
    if (surface) error = s32_cgl_surface_texture(reader->cgl, (GLenum)A(c, 1), (GLenum)A(c, 2), surface->cgl);
    if (error) fail((GLenum)error);
}

static uint32_t renderer_chain(uint32_t info, GLint index, GLint count)
{
    if (index >= count) return 0;
    struct agl_renderer *r = calloc(1, sizeof(*r));
    r->magic = AGL_RI_MAGIC;
    r->cgl_info = info;
    r->index = index;
    r->count = count;
    r->handle = handle_for_opaque(r);
    r->next = renderer_chain(info, index + 1, count);
    return r->handle;
}

static struct agl_renderer *renderer_arg(uint32_t handle)
{
    struct agl_renderer *r = handle_host(handle);
    return r && r->magic == AGL_RI_MAGIC ? r : NULL;
}

BRIDGE(b_aglQueryRendererInfoForCGDirectDisplayIDs)
{
    GLint count = 0;
    uint32_t mask = 0;
    for (int32_t k = 0; k < (int32_t)A(c, 1) && A(c, 0); ++k)
        if (gr32(A(c, 0) + 4 * (uint32_t)k) == CGMainDisplayID()) mask = CGDisplayIDToOpenGLDisplayMask(CGMainDisplayID());
    uint32_t info = mask ? s32_cgl_query_renderers(mask, &count) : 0;
    uint32_t first = info ? renderer_chain(info, 0, count) : 0;
    if (!first) {
        if (info) s32_cgl_destroy_renderers(info);
        fail(AGL_BAD_RENDINFO);
    }
    R32(c, first);
}

BRIDGE(b_aglQueryRendererInfo)
{
    GLint count = 0;
    uint32_t info = s32_cgl_query_renderers(CGDisplayIDToOpenGLDisplayMask(CGMainDisplayID()), &count);
    uint32_t first = info ? renderer_chain(info, 0, count) : 0;
    if (!first) {
        if (info) s32_cgl_destroy_renderers(info);
        fail(AGL_BAD_RENDINFO);
    }
    R32(c, first);
}

BRIDGE(b_aglNextRendererInfo)
{
    struct agl_renderer *r = renderer_arg(A(c, 0));
    R32(c, r ? r->next : 0);
}

BRIDGE(b_aglDescribeRenderer)
{
    struct agl_renderer *r = renderer_arg(A(c, 0));
    int32_t property = (int32_t)A(c, 1);
    if (!r) {
        fail(AGL_BAD_RENDINFO);
        R32(c, GL_FALSE);
        return;
    }
    GLint value = 0;
    CGLError error = kCGLNoError;
    if (property == AGL_MIN_LEVEL || property == AGL_MAX_LEVEL) value = 0;
    else if (property == AGL_FULLSCREEN || property == AGL_WINDOW) value = 1;
    else error = s32_cgl_describe_renderer(r->cgl_info, r->index, property, &value);
    if (error) {
        fail(AGL_BAD_PROPERTY);
        R32(c, GL_FALSE);
        return;
    }
    if (A(c, 2)) gw32(A(c, 2), (uint32_t)value);
    R32(c, GL_TRUE);
}

BRIDGE(b_aglDestroyRendererInfo)
{
    struct agl_renderer *r = renderer_arg(A(c, 0));
    if (!r) {
        fail(AGL_BAD_RENDINFO);
        return;
    }
    uint32_t info = r->cgl_info;
    for (uint32_t h = A(c, 0); h;) {
        struct agl_renderer *each = renderer_arg(h);
        if (!each) break;
        uint32_t next = each->next;
        each->magic = 0;
        handle_drop(h);
        free(each);
        h = next;
    }
    s32_cgl_destroy_renderers(info);
}

static const struct bridge_def agl_defs[] = {
    BFN("_aglChoosePixelFormat", b_aglChoosePixelFormat),
    BFN("_aglCreatePixelFormat", b_aglCreatePixelFormat),
    BFN("_aglDisplaysOfPixelFormat", b_aglDisplaysOfPixelFormat),
    BFN("_aglDevicesOfPixelFormat", b_aglDevicesOfPixelFormat),
    BFN("_aglQueryRendererInfoForCGDirectDisplayIDs", b_aglQueryRendererInfoForCGDirectDisplayIDs),
    BFN("_aglSetHIViewRef", b_aglSetHIViewRef),
    BFN("_aglGetHIViewRef", b_aglGetHIViewRef),
    BFN("_aglCreatePBuffer", b_aglCreatePBuffer),
    BFN("_aglDestroyPBuffer", b_aglDestroyPBuffer),
    BFN("_aglDescribePBuffer", b_aglDescribePBuffer),
    BFN("_aglSetPBuffer", b_aglSetPBuffer),
    BFN("_aglGetPBuffer", b_aglGetPBuffer),
    BFN("_aglTexImagePBuffer", b_aglTexImagePBuffer),
    BFN("_aglDestroyPixelFormat", b_aglDestroyPixelFormat),
    BFN("_aglNextPixelFormat", b_aglNextPixelFormat),
    BFN("_aglDescribePixelFormat", b_aglDescribePixelFormat),
    BFN("_aglGetCGLPixelFormat", b_aglGetCGLPixelFormat),
    BFN("_aglCreateContext", b_aglCreateContext),
    BFN("_aglDestroyContext", b_aglDestroyContext),
    BFN("_aglCopyContext", b_aglCopyContext),
    BFN("_aglUpdateContext", b_aglUpdateContext),
    BFN("_aglSetCurrentContext", b_aglSetCurrentContext),
    BFN("_aglGetCurrentContext", b_aglGetCurrentContext),
    BFN("_aglSetDrawable", b_aglSetDrawable),
    BFN("_aglGetDrawable", b_aglGetDrawable),
    BFN("_aglSetWindowRef", b_aglSetWindowRef),
    BFN("_aglGetWindowRef", b_aglGetWindowRef),
    BFN("_aglSetFullScreen", b_aglSetFullScreen),
    BFN("_aglSetOffScreen", b_aglSetOffScreen),
    BFN("_aglSwapBuffers", b_aglSwapBuffers),
    BFN("_aglGetCGLContext", b_aglGetCGLContext),
    BFN("_aglSetInteger", b_aglSetInteger),
    BFN("_aglGetInteger", b_aglGetInteger),
    BFN("_aglEnable", b_aglEnable),
    BFN("_aglDisable", b_aglDisable),
    BFN("_aglIsEnabled", b_aglIsEnabled),
    BFN("_aglGetError", b_aglGetError),
    BFN("_aglErrorString", b_aglErrorString),
    BFN("_aglGetVersion", b_aglGetVersion),
    BFN("_aglConfigure", b_aglConfigure),
    BFN("_aglResetLibrary", b_aglResetLibrary),
    BFN("_aglGetVirtualScreen", b_aglGetVirtualScreen),
    BFN("_aglSetVirtualScreen", b_aglSetVirtualScreen),
    BFN("_aglUseFont", b_aglUseFont),
    BFN("_aglSurfaceTexture", b_aglSurfaceTexture),
    BFN("_aglQueryRendererInfo", b_aglQueryRendererInfo),
    BFN("_aglNextRendererInfo", b_aglNextRendererInfo),
    BFN("_aglDescribeRenderer", b_aglDescribeRenderer),
    BFN("_aglDestroyRendererInfo", b_aglDestroyRendererInfo),
};

void bridge_agl_register(void)
{
    bridge_register(agl_defs, sizeof(agl_defs) / sizeof(agl_defs[0]));
}
