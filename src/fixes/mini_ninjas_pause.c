#include "fixes.h"

#include <stdlib.h>
#include <string.h>

#include "../bridge/bridge.h"
#include "../cpu/cpu.h"
#include "../gmem.h"
#include "../loader/loader.h"
#include "../log.h"

/* Mini Ninjas, the game executable, only with S32_CLEAR_PAUSE=1.

   The pause menu and its questions lay a brown picture over the whole game, at 87%. That is how the game was made and no fault
   of it, so this is an option for who wants to see the game behind the menu. The colour is in the game's pausemenu.xml, as
   0xdfffffff. The game reads it like every other colour set, and this makes that one transparent. */

enum { READ_COLOUR = 0x26c700, ATTRIBUTE = 0x26c350, CALL = 0x22fcee };

static uint32_t slide;

BRIDGE(b_colour)
{
    uint32_t read[3] = {A(c, 0), A(c, 1), A(c, 2)}, name[3] = {A(c, 1), s32_static_string("Name"), 0};
    uint32_t result = cpu_call(READ_COLOUR + slide, read, 3);
    const char *set = gp(cpu_call(ATTRIBUTE + slide, name, 3));
    if (set && !strcmp(set, "PauseMenuBackground")) {
        gw32(read[0], 0x00ffffff);
        s32_debug("game fix: Mini Ninjas pauses without the brown picture");
    }
    R32(c, result);
}

static void apply(struct gimage *image)
{
    static const uint8_t call[] = {0xe8, 0x0d, 0xca, 0x03, 0x00};
    const char *wanted = getenv("S32_CLEAR_PAUSE");
    if (!wanted || !atoi(wanted)) return;
    slide = image->slide;
    if (!gmem_is_mapped(CALL + slide, sizeof(call)) || memcmp(g2h(CALL + slide), call, sizeof(call))) return;
    fixes_call(CALL + slide, bridge_callback(b_colour, "Mini Ninjas: the pause menu's colour"));
}

const struct game_fix fix_mini_ninjas_pause = {"Mini Ninjas", "Mini Ninjas", apply};
