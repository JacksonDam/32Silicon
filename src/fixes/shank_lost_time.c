#include "fixes.h"

#include "../gmem.h"
#include "../loader/loader.h"
#include "../log.h"

#include <string.h>

/* Shank, the game executable.

   The main loop adds up the milliseconds that have passed and plays one step of the game for each 60th of a second. It loses
   some of them in two places, so that the game runs slower than it should and shows fewer than 60 pictures a second, however
   fast the Mac is:

   - At the top of the loop it asks for the time twice, for what has passed and for the new start. A millisecond that ends in
     between is lost, and while the game waits for the next step it goes round all the time. The fix moves the start on by
     what has passed.
   - After the steps and the picture it starts its clock again, which throws away the time they took. The fix leaves that out.

   The start that gives up when the game is more than ten steps late stays. */

static const struct {
    uint32_t at;
    uint8_t length, code[14], fixed[14];
} places[] = {
    {0x43df6, 14, {0x89, 0x3c, 0x24, 0xd9, 0x9d, 0x8c, 0xfe, 0xff, 0xff, 0xe8, 0x2c, 0xdc, 0x17, 0x00},
     {0x01, 0x47, 0x0c,                     /* add 0xc(edi), eax */
      0xd9, 0x9d, 0x8c, 0xfe, 0xff, 0xff,   /* as before */
      0x0f, 0x1f, 0x44, 0x00, 0x00}},       /* nop */
    {0x44147, 5, {0xe8, 0xe4, 0xd8, 0x17, 0x00}, {0x0f, 0x1f, 0x44, 0x00, 0x00}},
    {0x44187, 5, {0xe8, 0xa4, 0xd8, 0x17, 0x00}, {0x0f, 0x1f, 0x44, 0x00, 0x00}},
};

enum { PASSED = 0x1c18b0, PASSED_LENGTH = 0x42, PASSED_HASH = 0x6f45dd74u, COUNT = sizeof(places) / sizeof(places[0]) };

static void apply(struct gimage *image)
{
    if (fixes_code_hash(PASSED + image->slide, PASSED_LENGTH) != PASSED_HASH) return; /* leaves the milliseconds in eax */
    for (unsigned k = 0; k < COUNT; ++k) {
        uint32_t at = places[k].at + image->slide;
        if (!gmem_is_mapped(at, places[k].length) || memcmp(g2h(at), places[k].code, places[k].length)) return;
    }
    int failed = 0;
    for (unsigned k = 0; k < COUNT; ++k) failed |= fixes_patch(places[k].at + image->slide, places[k].fixed, places[k].length);
    if (!failed) s32_debug("game fix: Shank counts all of the time that passes");
}

const struct game_fix fix_shank_lost_time = {"Shank", "Shank", apply};
