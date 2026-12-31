#include "fixes.h"

#include "../loader/loader.h"
#include "../log.h"

/* Where's Waldo? The Fantastic Journey, the game executable.

   The game's clock is the time since the Mac started, in nanoseconds, which it turns into milliseconds as a float. A float
   holds 24 bits, so the clock moves in steps that double with the time: 8 ms after a day and 34 ms after four. The game
   moves everything by that clock 50 times a second, and gets more uneven the longer the Mac is on.

   The fix divides the nanoseconds as integers in the four places that do this. The results are the same milliseconds,
   which wrap after 49 days as before. */

enum { CLOCK = 0x204d08, LENGTH = 0x2d9, HASH = 0x5b9aef92u, SAVED = 2, SAVED_AGAIN = 16, SKIP = 22 };

/* Where the time is in edx:eax, where the milliseconds are expected in ecx or eax, and an unused place in the frame. */
static const struct {
    uint16_t from, to;
    int8_t local;
} places[] = {{0x011, 0x05d, -0x18}, {0x125, 0x171, -0x18}, {0x1fc, 0x249, -0x10}, {0x286, 0x2d3, -0x10}};

static void apply(struct gimage *image)
{
    uint32_t code = CLOCK + image->slide;
    if (fixes_code_hash(code, LENGTH) != HASH) return;
    int failed = 0;
    for (unsigned k = 0; k < sizeof(places) / sizeof(places[0]); ++k) {
        uint8_t divide[] = {0x89, 0x45, 0,                /* mov local(ebp), eax */
                            0x89, 0xd0,                   /* mov eax, edx */
                            0x31, 0xd2,                   /* xor edx, edx */
                            0xb9, 0x40, 0x42, 0x0f, 0x00, /* mov ecx, 1000000 */
                            0xf7, 0xf1,                   /* div ecx */
                            0x8b, 0x45, 0,                /* mov eax, local(ebp) */
                            0xf7, 0xf1,                   /* div ecx */
                            0x89, 0xc1,                   /* mov ecx, eax */
                            0xeb, 0};                     /* jmp to the end */
        divide[SAVED] = divide[SAVED_AGAIN] = (uint8_t)places[k].local;
        divide[SKIP] = (uint8_t)(places[k].to - places[k].from - sizeof(divide));
        failed |= fixes_patch(code + places[k].from, divide, sizeof(divide));
    }
    if (!failed) s32_debug("game fix: Where's Waldo's clock counts single milliseconds");
}

const struct game_fix fix_wheres_waldo_clock = {"Where's Waldo? The Fantastic Journey",
                                                "Where's Waldo?\xe2\x84\xa2 The Fantastic Journey", apply};
