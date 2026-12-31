#include "fixes.h"

#include "../bridge/bridge.h"
#include "../cpu/cpu.h"
#include "../gmem.h"
#include "../loader/loader.h"
#include "../log.h"

#include <string.h>

/* Equilibrio, the game executable.

   In full screen the game draws in a loop that never waits, and measures each frame in whole milliseconds. It asks its
   window's context to wait for the display, but not the one it makes for full screen. At thousands of frames per second
   every frame takes 0 ms, so the game stands still. The fix asks the second context as well.

   For full screen the launcher writes "screenx 800" and "screenx 600" to the settings, never a screeny, and the game falls
   back to 800 x 600 when one of the two is missing. The fix gives it a wide size then. Window sizes have both and stay.

   The frame around the picture is drawn as wide as the screen, seen from 1.2083 times its height, where 1.2071 would fit.
   So it ends before the screen's edge, and its texture fades there: a line of the level shows around it. The fix looks from
   a little nearer.

   Every picture repeats. The dark one over the top of a level ends clear at the bottom, but there it takes in some of its
   dark other end: a thin line across the level. The buttons and message boxes are put together from pictures with the same
   trouble: lines where these meet, and marks beside the corners. The fix lets all of them end at their edges.

   The mouse tilts the level, and also counts while a menu or message is open. Closing it sets the tilt to 0, but the input
   manager has already copied the old one for this frame, so the level flashes up slanted. The fix clears the copy too.

   The words at the end of a level, "Great !!!" and "Shame !!!", and the edges of the level itself are plain polygons, and the
   game asks for no smoothing: their steps show when the picture is enlarged. The fix asks for 4 samples. */

enum { SET_FULL_SCREEN = 0x2f882, LENGTH = 0x29, HASH = 0xa702e605u, CALL = 0xf, SET_VALUES = 0x2ca024, SWAP_INTERVAL = 222 };

enum { READ_SIZE = 0x2f2d5, SIZE_LENGTH = 0x38, SIZE_HASH = 0xa7af8757u, CALL_WIDTH = 0x2f2e5, CALL_HEIGHT = 0x2f2fc, NAME_HEIGHT = 0x337e5,
       RESET_VIEW = 0x31e4, VIEW_LENGTH = 0xc1, VIEW_HASH = 0x8601256eu, VIEW_FACTOR = 0x33c14, WIDTH = 1280, HEIGHT = 800 };

enum { LOAD_PICTURE = 0x1bfee, LOAD_LENGTH = 0x20b, LOAD_HASH = 0x6ea1141cu, CALL_ACROSS = 0x1c1d8, CALL_DOWN = 0x1c1f4, NAME = 0x4c / 4, CLAMP_TO_EDGE = 0x812f };

enum { LEAVE_MENU = 0xfdfa, LEAVE_LENGTH = 0x1f, LEAVE_HASH = 0xdaf05c0u, CALL_RESET = 0xfe08, INPUTS = 4, INPUT_SIZE = 0x1c };

enum { MAKE_FORMAT = 0x2f6a2, FORMAT_LENGTH = 0xa5, FORMAT_HASH = 0xd6ef7d50u, CALL_FORMAT = 0x2f742,
       MAKE_VIEW = 0x2e8ee, VIEW_FORMAT_LENGTH = 0x9b, VIEW_FORMAT_HASH = 0x9cc017b2u, CALL_VIEW_FORMAT = 0x2e984, MOST_ATTRIBUTES = 9, SAMPLE_BUFFERS = 55, SAMPLES = 56 };

static uint32_t parameter, reset, format_message, smooth;

static uint32_t message, set_values, one, get_int, name_height;

BRIDGE(b_set_full_screen)
{
    const uint32_t full_screen[] = {A(c, 0), A(c, 1)}, wait[] = {A(c, 0), gr32(set_values), one, SWAP_INTERVAL};
    cpu_call(message, wait, 4);
    R32(c, (uint32_t)cpu_call(message, full_screen, 2));
}

static int32_t height_of(uint32_t settings)
{
    const uint32_t arguments[] = {settings, name_height};
    return (int32_t)cpu_call(get_int, arguments, 2);
}

BRIDGE(b_width)
{
    const uint32_t arguments[] = {A(c, 0), A(c, 1)};
    uint32_t width = (uint32_t)cpu_call(get_int, arguments, 2);
    R32(c, height_of(A(c, 0)) <= 50 ? WIDTH : width);
}

BRIDGE(b_height)
{
    int32_t height = height_of(A(c, 0));
    R32(c, height <= 50 ? HEIGHT : height);
}

/* The loader keeps the picture's name on its stack, above the call's arguments. */
BRIDGE(b_repeat)
{
    const char *name = (const char *)(c->args + NAME);
    int ends = !strcmp(name, "hudtop") || !strncmp(name, "Frame", 5);
    const uint32_t arguments[] = {A(c, 0), A(c, 1), ends ? CLAMP_TO_EDGE : A(c, 2)};
    cpu_call(parameter, arguments, 3);
}

/* Each input starts with its buttons, then come the two tilts. The buttons stay, so that a held one is not a new press. */
BRIDGE(b_reset)
{
    const uint32_t manager = A(c, 0);
    cpu_call(reset, &manager, 1);
    for (uint32_t i = 0; i < INPUTS; i++) {
        gw32(manager + i * INPUT_SIZE + 4, 0);
        gw32(manager + i * INPUT_SIZE + 8, 0);
    }
}

/* The game's lists, 9 values for full screen and 7 for a window, end with a 0. No value in them is 0. */
BRIDGE(b_format)
{
    const uint32_t more[] = {SAMPLE_BUFFERS, 1, SAMPLES, 4, 0}, smoothed[] = {A(c, 0), A(c, 1), smooth};
    uint32_t count = 0, value;
    while (count < MOST_ATTRIBUTES && (value = gr32(A(c, 2) + 4 * count))) gw32(smooth + 4 * count++, value);
    for (uint32_t i = 0; i < 5; i++) gw32(smooth + 4 * (count + i), more[i]);
    R32(c, (uint32_t)cpu_call(format_message, smoothed, 3));
}

static void apply_wait(struct gimage *image)
{
    uint32_t code = SET_FULL_SCREEN + image->slide, call = code + CALL;
    if (fixes_code_hash(code, LENGTH) != HASH || gr8(call) != 0xe8) return;
    set_values = SET_VALUES + image->slide;
    if (!gmem_is_mapped(set_values, 4)) return;
    message = call + 5 + gr32(call + 1);
    one = bridge_data_alloc(4);
    gw32(one, 1);
    if (!fixes_call(call, bridge_callback(b_set_full_screen, "Equilibrio fix: full screen waits for the display")))
        s32_debug("game fix: Equilibrio waits for the display in full screen");
}

static void apply_picture(struct gimage *image)
{
    uint32_t slide = image->slide, width = CALL_WIDTH + slide, height = CALL_HEIGHT + slide;
    if (fixes_code_hash(READ_SIZE + slide, SIZE_LENGTH) == SIZE_HASH && gr8(width) == 0xe8 && gr8(height) == 0xe8) {
        get_int = width + 5 + gr32(width + 1);
        name_height = NAME_HEIGHT + slide;
        if (!fixes_call(width, bridge_callback(b_width, "Equilibrio fix: width")) &&
            !fixes_call(height, bridge_callback(b_height, "Equilibrio fix: height")))
            s32_debug("game fix: Equilibrio is wide in full screen");
    }
    if (fixes_code_hash(RESET_VIEW + slide, VIEW_LENGTH) == VIEW_HASH) {
        const float nearer = -1.3253f; /* was -4/3; times 0.90625 */
        if (!fixes_patch(VIEW_FACTOR + slide, &nearer, sizeof(nearer))) s32_debug("game fix: Equilibrio's frame reaches the edges");
    }
}

static void apply_edges(struct gimage *image)
{
    uint32_t code = LOAD_PICTURE + image->slide, across = CALL_ACROSS + image->slide, down = CALL_DOWN + image->slide;
    if (fixes_code_hash(code, LOAD_LENGTH) != LOAD_HASH || gr8(across) != 0xe8 || gr8(down) != 0xe8) return;
    parameter = down + 5 + gr32(down + 1);
    uint32_t to = bridge_callback(b_repeat, "Equilibrio fix: edges of pictures");
    if (!fixes_call(across, to) && !fixes_call(down, to)) s32_debug("game fix: Equilibrio's boxes and frame end at their edges");
}

static void apply_tilt(struct gimage *image)
{
    uint32_t call = CALL_RESET + image->slide;
    if (fixes_code_hash(LEAVE_MENU + image->slide, LEAVE_LENGTH) != LEAVE_HASH || gr8(call) != 0xe8) return;
    reset = call + 5 + gr32(call + 1);
    if (!fixes_call(call, bridge_callback(b_reset, "Equilibrio fix: tilt after a menu")))
        s32_debug("game fix: Equilibrio's level is not slanted when a menu closes");
}

static int smooth_call(uint32_t code, uint32_t length, uint32_t hash, uint32_t call)
{
    if (fixes_code_hash(code, length) != hash || gr8(call) != 0xe8) return 0;
    format_message = call + 5 + gr32(call + 1);
    return !fixes_call(call, bridge_callback(b_format, "Equilibrio fix: smooth edges"));
}

static void apply_smooth(struct gimage *image)
{
    uint32_t slide = image->slide;
    smooth = bridge_data_alloc(4 * (MOST_ATTRIBUTES + 5));
    if (smooth_call(MAKE_FORMAT + slide, FORMAT_LENGTH, FORMAT_HASH, CALL_FORMAT + slide)) s32_debug("game fix: Equilibrio has smooth edges in full screen");
    if (smooth_call(MAKE_VIEW + slide, VIEW_FORMAT_LENGTH, VIEW_FORMAT_HASH, CALL_VIEW_FORMAT + slide)) s32_debug("game fix: Equilibrio has smooth edges in a window");
}

static void apply(struct gimage *image)
{
    apply_wait(image);
    apply_picture(image);
    apply_edges(image);
    apply_tilt(image);
    apply_smooth(image);
}

const struct game_fix fix_equilibrio_full_screen = {"Equilibrio", "Equilibrio", apply};
