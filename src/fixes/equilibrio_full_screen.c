#include "fixes.h"

#include "../bridge/bridge.h"
#include "../cpu/cpu.h"
#include "../gmem.h"
#include "../loader/loader.h"
#include "../log.h"

/* Equilibrio, the game executable.

   In full screen the game draws in a loop that never waits, and measures each frame in whole milliseconds. It asks its
   window's context to wait for the display, but not the one it makes for full screen. At thousands of frames per second
   every frame takes 0 ms, so the game stands still. The fix asks the second context as well. */

enum { SET_FULL_SCREEN = 0x2f882, LENGTH = 0x29, HASH = 0xa702e605u, CALL = 0xf, SET_VALUES = 0x2ca024, SWAP_INTERVAL = 222 };

static uint32_t message, set_values, one;

BRIDGE(b_set_full_screen)
{
    const uint32_t full_screen[] = {A(c, 0), A(c, 1)}, wait[] = {A(c, 0), gr32(set_values), one, SWAP_INTERVAL};
    cpu_call(message, wait, 4);
    R32(c, (uint32_t)cpu_call(message, full_screen, 2));
}

static void apply(struct gimage *image)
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

const struct game_fix fix_equilibrio_full_screen = {"Equilibrio", "Equilibrio", apply};
