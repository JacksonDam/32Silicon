#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "bridge.h"
#include "cgdisplay.h"
#include "frame_pace.h"
#include "qt_internal.h"
#include "../cpu/cpu.h"
#include "../gmem.h"
#include "window.h"

enum {
    NOT_RESERVED = -30445,
    INVALID_CONTEXT = -30442,
    INVALID_ATTRIBUTES = -30443,
    ALREADY_RESERVED = -30444,
    NOT_FOUND = -30446,
    ACTIVE = 0,
    PAUSED = 1,
    INACTIVE = 2,
    DONT_SYNC = 1 << 2,
    ALL_OPTIONS = 0xe,
    DEPTHS = 8 | 16 | 32,
    PLAIN_WINDOW = 13,
    OS_EVENT = 15,
    SUSPEND_RESUME = 1,
    RESUMED = 1,
};

enum {
    AT_FREQUENCY = 0,
    AT_WIDTH = 4,
    AT_HEIGHT = 8,
    AT_COLOR_NEEDS = 20,
    AT_COLOR_TABLE = 24,
    AT_OPTIONS = 28,
    AT_BACK_MASK = 32,
    AT_DISPLAY_MASK = 36,
    AT_BACK_DEPTH = 40,
    AT_DISPLAY_DEPTH = 44,
    AT_PAGES = 48,
    ATTRIBUTES_SIZE = 72,
};

/* what a program holds is the address of a block that only names the context */
struct context {
    uint32_t guest, width, height, depth;
    uint32_t reserved, state, options, pages;
    uint32_t used_width, used_height, back_depth, table;
    uint32_t window, back, shown;
    double swapped;
    struct s32_pace pace;
    struct context *parent;
    int waiting;
};

static struct context *contexts;
static int context_count;
static struct context *showing;
static uint8_t blanking[6];

static void make_contexts(void)
{
    static const uint32_t depths[3] = {32, 16, 8};
    if (contexts) return;
    uint32_t sizes[128][2];
    int n = s32_display_sizes(sizes, 128);
    if (n > 128) n = 128;
    contexts = calloc((size_t)n * 3 + 1, sizeof(*contexts));
    for (int k = 0; k < n; ++k)
        for (int d = 0; d < 3; ++d) {
            struct context *x = &contexts[context_count++];
            *x = (struct context){.guest = gcalloc(1, 16), .width = sizes[k][0], .height = sizes[k][1], .depth = depths[d],
                                  .state = INACTIVE};
        }
}

static struct context *context_of(uint32_t guest)
{
    for (int k = 0; guest && k < context_count; ++k)
        if (contexts[k].guest == guest) return &contexts[k];
    return NULL;
}

#define CONTEXT(c, k)                             \
    struct context *x = context_of(A(c, k));      \
    if (!x) {                                     \
        R32(c, (uint32_t)INVALID_CONTEXT);        \
        return;                                   \
    }

#define RESERVED(c, k)                            \
    CONTEXT(c, k)                                 \
    if (!x->reserved) {                           \
        R32(c, (uint32_t)NOT_RESERVED);           \
        return;                                   \
    }

static void found(struct gcall *c, uint32_t out, struct context *x)
{
    if (!out) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (x) gw32(out, x->guest);
    R32(c, x ? noErr : (uint32_t)NOT_FOUND);
}

static uint32_t new_world(uint32_t width, uint32_t height, uint32_t depth, uint32_t table)
{
    uint32_t cell = gcalloc(1, 12), args[] = {cell, depth, cell + 4, table, 0, 0};
    gw16(cell + 8, (uint16_t)height);
    gw16(cell + 10, (uint16_t)width);
    uint32_t world = qt_toolbox("_NewGWorld", args, 6) & 0xffff ? 0 : gr32(cell);
    gfree(cell);
    if (world) {
        uint32_t map = qt_toolbox("_GetGWorldPixMap", &world, 1);
        qt_toolbox("_LockPixels", &map, 1);
    }
    return world;
}

static void drop_world(uint32_t *world)
{
    if (*world) qt_toolbox("_DisposeGWorld", world, 1);
    *world = 0;
}

static uint32_t window_port(struct context *x) { return x->window ? qt_toolbox("_GetWindowPort", &x->window, 1) : 0; }

static uint32_t world_table(uint32_t world)
{
    uint32_t map = world ? qt_toolbox("_GetGWorldPixMap", &world, 1) : 0;
    return map && gr32(map) ? gr32(gr32(map) + 42) : 0;
}

static void copy(struct context *x, uint32_t from, uint32_t to)
{
    if (!from || !to) return;
    uint32_t cell = gcalloc(1, 32), rect = cell + 8, fore = cell + 16, back = cell + 24;
    uint32_t save[] = {cell, cell + 4}, use[] = {to, 0}, black = 33, white = 30;
    gw16(rect + 4, (uint16_t)x->used_height);
    gw16(rect + 6, (uint16_t)x->used_width);
    qt_toolbox("_GetGWorld", save, 2);
    qt_toolbox("_SetGWorld", use, 2);
    qt_toolbox("_GetForeColor", &fore, 1);
    qt_toolbox("_GetBackColor", &back, 1);
    qt_toolbox("_ForeColor", &black, 1);
    qt_toolbox("_BackColor", &white, 1);
    uint32_t args[] = {qt_toolbox("_GetPortBitMapForCopyBits", &from, 1), qt_toolbox("_GetPortBitMapForCopyBits", &to, 1), rect, rect, 0, 0};
    qt_toolbox("_CopyBits", args, 6);
    qt_toolbox("_RGBForeColor", &fore, 1);
    qt_toolbox("_RGBBackColor", &back, 1);
    uint32_t before[] = {gr32(cell), gr32(cell + 4)};
    qt_toolbox("_SetGWorld", before, 2);
    gfree(cell);
}

static void present(struct context *x, uint32_t from)
{
    uint32_t port = window_port(x), args[] = {port, 0};
    if (!port) return;
    copy(x, from, port);
    qt_toolbox("_QDFlushPortBuffer", args, 2);
}

static void open_window(struct context *x)
{
    uint32_t block = gcalloc(1, 24), args[] = {PLAIN_WINDOW, 0, block, block + 8};
    gw16(block + 4, (uint16_t)x->used_height);
    gw16(block + 6, (uint16_t)x->used_width);
    if (qt_toolbox("_CreateNewWindow", args, 4) == noErr) x->window = gr32(block + 8);
    memcpy(g2h(block + 16), blanking, 6);
    uint32_t color[] = {x->window, block + 16};
    if (x->window) qt_toolbox("_SetWindowContentColor", color, 2);
    gfree(block);
}

static void show(struct context *x, int visible)
{
    if (!x->window) return;
    qt_toolbox(visible ? "_HideMenuBar" : "_ShowMenuBar", NULL, 0);
    qt_toolbox(visible ? "_ShowWindow" : "_HideWindow", &x->window, 1);
    if (visible) qt_toolbox("_SelectWindow", &x->window, 1);
}

static void deactivate(struct context *x)
{
    if (x->window) {
        if (x->state == ACTIVE) show(x, 0);
        qt_toolbox("_DisposeWindow", &x->window, 1);
        x->window = 0;
    }
    x->state = INACTIVE;
    if (showing != x) return;
    showing = NULL;
    uint32_t display = s32_shown_main_display();
    qt_toolbox("_CGDisplayRelease", &display, 1);
}

static int32_t set_state(struct context *x, uint32_t state)
{
    if (state == x->state) return noErr;
    if (state == INACTIVE) {
        deactivate(x);
        return noErr;
    }
    if (showing != x) {
        if (showing) deactivate(showing);
        uint32_t display = s32_shown_main_display();
        qt_toolbox("_CGDisplayCapture", &display, 1);
        s32_display_switch(x->used_width, x->used_height, x->depth == 16 ? 16 : 32);
        showing = x;
        open_window(x);
        if (!x->window) {
            deactivate(x);
            return -30449;
        }
    }
    show(x, state == ACTIVE);
    x->state = state;
    return noErr;
}

static void release(struct context *x)
{
    deactivate(x);
    drop_world(&x->back);
    drop_world(&x->shown);
    x->reserved = 0;
    x->waiting = 0;
    x->parent = NULL;
    for (int k = 0; k < context_count; ++k)
        if (contexts[k].parent == x) release(&contexts[k]);
}

static int32_t reserve(struct context *x, uint32_t wanted)
{
    if (!wanted) return paramErr;
    if (x->reserved) return ALREADY_RESERVED;
    uint32_t width = gr32(wanted + AT_WIDTH), height = gr32(wanted + AT_HEIGHT), depth = gr32(wanted + AT_BACK_DEPTH);
    if (width > x->width || height > x->height || gr32(wanted + AT_DISPLAY_DEPTH) != x->depth) return INVALID_ATTRIBUTES;
    x->used_width = width ? width : x->width;
    x->used_height = height ? height : x->height;
    x->back_depth = depth == 8 || depth == 16 || depth == 32 ? depth : x->depth;
    x->options = gr32(wanted + AT_OPTIONS);
    x->pages = gr32(wanted + AT_PAGES);
    x->table = gr32(wanted + AT_COLOR_TABLE);
    x->back = new_world(x->used_width, x->used_height, x->back_depth, x->back_depth == 8 ? x->table : 0);
    if (x->back && x->back_depth == 8) x->shown = new_world(x->used_width, x->used_height, 8, x->table);
    if (!x->back) return memFullErr;
    x->reserved = 1;
    return noErr;
}

static void find_best(struct gcall *c, int display_matches)
{
    uint32_t wanted = A(c, 0), out = A(c, 1);
    make_contexts();
    if (!wanted || !out) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint32_t width = gr32(wanted + AT_WIDTH), height = gr32(wanted + AT_HEIGHT), depth = gr32(wanted + AT_DISPLAY_DEPTH);
    struct context *best = NULL;
    for (int k = 0; display_matches && !(gr32(wanted + AT_OPTIONS) & ~(uint32_t)ALL_OPTIONS) && k < context_count; ++k) {
        struct context *x = &contexts[k];
        if (x->depth != depth || x->width < width || x->height < height) continue;
        if (!best || x->width * x->height < best->width * best->height) best = x;
    }
    if (best && !best->reserved) {
        best->options = gr32(wanted + AT_OPTIONS) | DONT_SYNC;
        best->pages = gr32(wanted + AT_PAGES);
    }
    found(c, out, best);
}

BRIDGE(b_DSpStartup)
{
    make_contexts();
    R32(c, noErr);
}

BRIDGE(b_DSpShutdown)
{
    for (int k = 0; k < context_count; ++k)
        if (contexts[k].reserved) release(&contexts[k]);
    R32(c, noErr);
}

BRIDGE(b_DSpGetVersion) { R32(c, 0x02038000); }

BRIDGE(b_DSpGetFirstContext)
{
    make_contexts();
    found(c, A(c, 1), A(c, 0) && context_count ? &contexts[0] : NULL);
}

BRIDGE(b_DSpGetNextContext)
{
    CONTEXT(c, 0)
    found(c, A(c, 1), x + 1 < contexts + context_count ? x + 1 : NULL);
}

BRIDGE(b_DSpGetCurrentContext)
{
    if (A(c, 1)) gw32(A(c, 1), showing ? showing->guest : 0);
    R32(c, A(c, 1) ? noErr : (uint32_t)paramErr);
}

BRIDGE(b_DSpFindBestContext) { find_best(c, 1); }
BRIDGE(b_DSpFindBestContextOnDisplayID) { find_best(c, A(c, 2) != 0); }

/* the program becoming inactive hides the picture, and coming back shows it */
BRIDGE(b_DSpProcessEvent)
{
    uint32_t event = A(c, 0);
    int handled = 0;
    if (event && gr16(event) == OS_EVENT && gr32(event + 2) >> 24 == SUSPEND_RESUME && showing) {
        uint32_t state = gr32(event + 2) & RESUMED ? ACTIVE : PAUSED;
        handled = showing->state != state;
        set_state(showing, state);
    }
    if (A(c, 1)) gw8(A(c, 1), (uint8_t)handled);
    R32(c, noErr);
}

BRIDGE(b_DSpSetBlankingColor)
{
    if (A(c, 0)) memcpy(blanking, g2h(A(c, 0)), 6);
    R32(c, A(c, 0) ? noErr : (uint32_t)paramErr);
}

BRIDGE(b_nothing) { R32(c, noErr); }

BRIDGE(b_DSpFindContextFromPoint)
{
    int16_t v = (int16_t)A(c, 0), h = (int16_t)(A(c, 0) >> 16);
    struct context *hit = NULL;
    for (int k = 0; k < context_count && !hit; ++k) {
        struct context *x = &contexts[k];
        if (x->reserved && h >= 0 && v >= 0 && (uint32_t)h < x->used_width && (uint32_t)v < x->used_height && (!showing || showing == x)) hit = x;
    }
    if (A(c, 1)) gw32(A(c, 1), hit ? hit->guest : 0);
    R32(c, A(c, 1) ? noErr : (uint32_t)paramErr);
}

BRIDGE(b_DSpGetMouse)
{
    uint32_t point = A(c, 0);
    if (point) qt_toolbox("_GetGlobalMouse", &point, 1);
    R32(c, point ? noErr : (uint32_t)paramErr);
}

BRIDGE(b_DSpContext_GetAttributes)
{
    CONTEXT(c, 0)
    uint32_t out = A(c, 1);
    if (!out) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    memset(g2h(out), 0, ATTRIBUTES_SIZE);
    gw32(out + AT_FREQUENCY, 60 << 16);
    gw32(out + AT_WIDTH, x->reserved ? x->used_width : x->width);
    gw32(out + AT_HEIGHT, x->reserved ? x->used_height : x->height);
    gw32(out + AT_COLOR_NEEDS, 2);
    if (x->reserved) gw32(out + AT_COLOR_TABLE, x->table);
    gw32(out + AT_OPTIONS, x->options);
    gw32(out + AT_BACK_MASK, DEPTHS);
    gw32(out + AT_DISPLAY_MASK, DEPTHS);
    gw32(out + AT_BACK_DEPTH, x->reserved ? x->back_depth : x->depth);
    gw32(out + AT_DISPLAY_DEPTH, x->depth);
    gw32(out + AT_PAGES, x->pages);
    R32(c, noErr);
}

BRIDGE(b_DSpContext_Reserve)
{
    CONTEXT(c, 0)
    R32(c, (uint32_t)reserve(x, A(c, 1)));
}

BRIDGE(b_DSpContext_Release)
{
    RESERVED(c, 0)
    release(x);
    R32(c, noErr);
}

BRIDGE(b_DSpContext_Dispose)
{
    CONTEXT(c, 0)
    if (x->reserved) release(x);
    R32(c, noErr);
}

/* the child is reserved and waits for DSpContext_Switch */
BRIDGE(b_DSpContext_Queue)
{
    CONTEXT(c, 0)
    struct context *child = context_of(A(c, 1));
    int32_t err = !child || child == x || !x->reserved ? INVALID_CONTEXT : child->reserved ? noErr : reserve(child, A(c, 2));
    if (!err) {
        if (x->parent != child) child->parent = x;
        child->waiting = child != showing;
    }
    R32(c, (uint32_t)err);
}

BRIDGE(b_DSpContext_Switch)
{
    CONTEXT(c, 0)
    struct context *next = context_of(A(c, 1));
    if (!next || !next->reserved || !x->reserved) {
        R32(c, (uint32_t)INVALID_CONTEXT);
        return;
    }
    uint32_t state = x->state;
    if (state == INACTIVE) state = ACTIVE;
    int32_t err = set_state(next, state);
    if (!err) {
        next->waiting = 0;
        x->waiting = x != next;
    }
    R32(c, (uint32_t)err);
}

BRIDGE(b_DSpContext_GetDisplayID)
{
    CONTEXT(c, 0)
    if (A(c, 1)) gw32(A(c, 1), s32_shown_main_display());
    R32(c, A(c, 1) ? noErr : (uint32_t)paramErr);
}

/* the picture always starts at the top left corner of the display */
BRIDGE(b_same_point)
{
    CONTEXT(c, 0)
    R32(c, A(c, 1) ? noErr : (uint32_t)paramErr);
}

BRIDGE(b_DSpContext_GetMonitorFrequency)
{
    CONTEXT(c, 0)
    if (A(c, 1)) gw32(A(c, 1), 60 << 16);
    R32(c, A(c, 1) ? noErr : (uint32_t)paramErr);
}

BRIDGE(b_DSpContext_SetState)
{
    CONTEXT(c, 0)
    uint32_t state = A(c, 1);
    R32(c, (uint32_t)(state > INACTIVE ? paramErr : !x->reserved ? NOT_RESERVED : set_state(x, state)));
    if (x->reserved && state <= INACTIVE) x->waiting = 0;
    for (int k = 0; state == INACTIVE && k < context_count; ++k)
        if (contexts[k].parent == x) contexts[k].waiting = 0;
}

BRIDGE(b_DSpContext_GetState)
{
    CONTEXT(c, 0)
    if (A(c, 1)) gw32(A(c, 1), x->waiting ? ACTIVE : x->state);
    R32(c, A(c, 1) ? noErr : (uint32_t)paramErr);
}

BRIDGE(b_DSpContext_IsBusy)
{
    CONTEXT(c, 0)
    if (A(c, 1)) gw8(A(c, 1), 0);
    R32(c, A(c, 1) ? noErr : (uint32_t)paramErr);
}

/* nothing darkens the real screen, so a fade is over at once */
BRIDGE(b_fade)
{
    if (A(c, 0) && !context_of(A(c, 0))) R32(c, (uint32_t)INVALID_CONTEXT);
    else R32(c, noErr);
}

BRIDGE(b_DSpContext_SwapBuffers)
{
    RESERVED(c, 0)
    if (x->state != ACTIVE) {
        R32(c, noErr);
        return;
    }
    uint64_t period = s32_frame_limit() ? (uint64_t)(1e9 / s32_frame_limit()) : 0;
    if (period) s32_pace_turn(&x->pace, period);
    if (x->shown) copy(x, x->back, x->shown);
    present(x, x->shown ? x->shown : x->back);
    if ((s32_vsync() < 0 ? !(x->options & DONT_SYNC) : s32_vsync()) && !s32_headless()) {
        double now = (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9, next = x->swapped + 1 / 60.0;
        if (next > now && next - now < 1 / 30.0) {
            s32_sleep((uint64_t)((next - now) * 1e9), NULL);
            now = next;
        }
        x->swapped = now;
    }
    if (period) s32_pace_rest(&x->pace, period);
    R32(c, noErr);
}

BRIDGE(b_DSpContext_GetBackBuffer)
{
    RESERVED(c, 0)
    if (A(c, 2)) gw32(A(c, 2), x->back);
    R32(c, A(c, 2) ? noErr : (uint32_t)paramErr);
}

BRIDGE(b_DSpContext_GetFrontBuffer)
{
    RESERVED(c, 0)
    if (A(c, 1)) gw32(A(c, 1), window_port(x));
    R32(c, A(c, 1) ? noErr : (uint32_t)paramErr);
}

static uint32_t entries(struct gcall *c, uint32_t *first, uint32_t *last)
{
    struct context *x = context_of(A(c, 0));
    *first = A(c, 2) & 0xffff;
    *last = A(c, 3) & 0xffff;
    uint32_t table = x && x->reserved && x->shown ? world_table(x->back) : 0;
    if (!table) R32(c, (uint32_t)(x && !x->reserved ? NOT_RESERVED : INVALID_CONTEXT));
    else if (!A(c, 1) || *first > *last || *last > 255) R32(c, (uint32_t)paramErr);
    else return table;
    return 0;
}

BRIDGE(b_DSpContext_GetCLUTEntries)
{
    uint32_t first, last, table = entries(c, &first, &last);
    if (!table) return;
    for (uint32_t k = first; k <= last; ++k) {
        uint32_t to = A(c, 1) + 8 * (k - first);
        gw16(to, (uint16_t)k);
        memcpy(g2h(to + 2), g2h(gr32(table) + 8 + 8 * k + 2), 6);
    }
    R32(c, noErr);
}

BRIDGE(b_DSpContext_SetCLUTEntries)
{
    uint32_t first, last, table = entries(c, &first, &last);
    if (!table) return;
    struct context *x = context_of(A(c, 0));
    uint32_t tables[2] = {table, world_table(x->shown)};
    for (int t = 0; t < 2 && tables[t]; ++t) {
        for (uint32_t k = first; k <= last; ++k) memcpy(g2h(gr32(tables[t]) + 8 + 8 * k + 2), g2h(A(c, 1) + 8 * (k - first) + 2), 6);
        qt_toolbox("_CTabChanged", &tables[t], 1);
    }
    if (x->state == ACTIVE) present(x, x->shown);
    R32(c, noErr);
}

static const struct bridge_def defs[] = {
    BFN("_DSpStartup", b_DSpStartup),
    BFN("_DSpShutdown", b_DSpShutdown),
    BFN("_DSpGetVersion", b_DSpGetVersion),
    BFN("_DSpGetFirstContext", b_DSpGetFirstContext),
    BFN("_DSpGetNextContext", b_DSpGetNextContext),
    BFN("_DSpGetCurrentContext", b_DSpGetCurrentContext),
    BFN("_DSpFindBestContext", b_DSpFindBestContext),
    BFN("_DSpFindBestContextOnDisplayID", b_DSpFindBestContextOnDisplayID),
    BFN("_DSpProcessEvent", b_DSpProcessEvent),
    BFN("_DSpSetBlankingColor", b_DSpSetBlankingColor),
    BFN("_DSpSetDebugMode", b_nothing),
    BFN("_DSpFindContextFromPoint", b_DSpFindContextFromPoint),
    BFN("_DSpGetMouse", b_DSpGetMouse),
    BFN("_DSpContext_GetAttributes", b_DSpContext_GetAttributes),
    BFN("_DSpContext_Reserve", b_DSpContext_Reserve),
    BFN("_DSpContext_Release", b_DSpContext_Release),
    BFN("_DSpContext_Dispose", b_DSpContext_Dispose),
    BFN("_DSpContext_Queue", b_DSpContext_Queue),
    BFN("_DSpContext_Switch", b_DSpContext_Switch),
    BFN("_DSpContext_GetDisplayID", b_DSpContext_GetDisplayID),
    BFN("_DSpContext_GlobalToLocal", b_same_point),
    BFN("_DSpContext_LocalToGlobal", b_same_point),
    BFN("_DSpContext_GetMonitorFrequency", b_DSpContext_GetMonitorFrequency),
    BFN("_DSpContext_SetState", b_DSpContext_SetState),
    BFN("_DSpContext_GetState", b_DSpContext_GetState),
    BFN("_DSpContext_IsBusy", b_DSpContext_IsBusy),
    BFN("_DSpContext_FadeGamma", b_fade),
    BFN("_DSpContext_FadeGammaIn", b_fade),
    BFN("_DSpContext_FadeGammaOut", b_fade),
    BFN("_DSpContext_SwapBuffers", b_DSpContext_SwapBuffers),
    BFN("_DSpContext_GetBackBuffer", b_DSpContext_GetBackBuffer),
    BFN("_DSpContext_GetFrontBuffer", b_DSpContext_GetFrontBuffer),
    BFN("_DSpContext_GetCLUTEntries", b_DSpContext_GetCLUTEntries),
    BFN("_DSpContext_SetCLUTEntries", b_DSpContext_SetCLUTEntries),
};

void bridge_draw_sprocket_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
