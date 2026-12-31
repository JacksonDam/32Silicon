#include "fixes.h"

#include "../bridge/bridge.h"
#include "../gmem.h"
#include "../loader/loader.h"
#include "../log.h"

/* Mini Ninjas, the game executable.

   The game draws its own pointer and moves it by what the mouse has moved. Every scene starts it at 0, 0, where only the tip
   of its picture is on the screen, and it looks like a fault in the corner of the menus until the mouse moves. The fix
   starts it in the middle of the picture. */

enum { SETUP = 0x211840, LENGTH = 0x129, HASH = 0xd8d719f8u, CLEARS = 0x29, /* the instructions that clear X and Y */
       ENGINE = 0xa92084, WIDTH = 0x78, HEIGHT = 0x7c, X = 0x64, Y = 0x68, MOVED = 0x1e5 };

static uint32_t engine;

static void put_half(uint32_t to, uint32_t size)
{
    int32_t pixels = (int32_t)gr32(size);
    float half = pixels > 0 ? (float)(pixels / 2) : 0;
    memcpy(g2h(to), &half, sizeof(half));
}

/* It takes the place of code that leaves 0 in eax for the instructions after it. */
BRIDGE(b_start)
{
    uint32_t windows = A(c, 0), at = gr32(gr32(engine));
    put_half(windows + X, at + WIDTH);
    put_half(windows + Y, at + HEIGHT);
    gw8(windows + MOVED, 1); /* its picture follows only when this is set or the mouse moves */
    R32(c, 0);
}

static void apply(struct gimage *image)
{
    static const uint8_t pass_windows[] = {0x89, 0x34, 0x24}; /* mov %esi, (%esp) */
    uint32_t setup = SETUP + image->slide;
    if (fixes_code_hash(setup, LENGTH) != HASH) return;
    engine = ENGINE + image->slide;
    if (!fixes_patch(setup + CLEARS, pass_windows, sizeof(pass_windows)) &&
        !fixes_call(setup + CLEARS + sizeof(pass_windows), bridge_callback(b_start, "Mini Ninjas fix: the pointer's first place")))
        s32_debug("game fix: Mini Ninjas starts its pointer in the middle");
}

const struct game_fix fix_mini_ninjas_pointer = {"Mini Ninjas", "Mini Ninjas", apply};
