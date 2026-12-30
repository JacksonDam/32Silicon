#include "fixes.h"

#include "../bridge/bridge.h"
#include "../cpu/cpu.h"
#include "../loader/loader.h"
#include "../log.h"

/* Sid Meier's Civilization IV, the game executable.

   The game leaves out every display mode below 1024x720 and, in a window, every one larger than the desktop. A MacBook set
   to larger text has a desktop below that, and nothing is left. GetAdapterModeCount then returns an error code, which the
   engine takes for a count of 2.3 billion modes: the game stays at "Init Engine". The fix lets the desktop's size pass. */

enum { FITS = 0x23ee, FITS_LENGTH = 0x2f, FITS_HASH = 0x0c7be94au };

static int at_least(const char *side, uint32_t display, int32_t size, int32_t wanted)
{
    int32_t desktop = (int32_t)cpu_call(bridge_lookup(side), &display, 1);
    return size >= (desktop < wanted ? desktop : wanted);
}

BRIDGE(b_fits)
{
    uint32_t display = A(c, 0);
    R32(c, A(c, 3) == 32 && !(A(c, 5) & 1) && at_least("_CGDisplayPixelsWide", display, (int32_t)A(c, 1), 1024) &&
               at_least("_CGDisplayPixelsHigh", display, (int32_t)A(c, 2), 720));
}

static void apply(struct gimage *image)
{
    uint32_t fits = FITS + image->slide;
    if (fixes_code_hash(fits, FITS_LENGTH) != FITS_HASH) return;
    if (fixes_jump(fits, bridge_callback(b_fits, "Civilization IV fix: sizes the game can use")) == 0)
        s32_debug("game fix: Civilization IV can use a desktop below 1024x720");
}

const struct game_fix fix_civilization_iv_sizes = {"Sid Meier's Civilization IV", "Civilization IV", apply};
