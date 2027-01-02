#include "fixes.h"

#include "../bridge/bridge.h"
#include "../cpu/cpu.h"
#include "../gmem.h"
#include "../loader/loader.h"
#include "../log.h"

#include <string.h>

/* Shank, the game executable.

   In most of the game's films the last row and the last column of the picture are wrong: too bright, and with too little red
   and blue, in the luma and in both chroma planes. It is in the files, and shows as a thin green line at the bottom and on the
   right. In places the compression has spread the colour into the next two rows and columns of the chroma planes. The fix
   gives them all the samples beside them before the game puts a frame into its textures. */

enum { UPLOAD = 0x17610, LENGTH = 0x174, HASH = 0xe65523a3u, CALL = 0x1aa6f8, CALL_BEFORE = 0xf, CALL_LENGTH = 0x14, CALL_HASH = 0xcb8debeu,
       WIDTH = 0x20, HEIGHT = 0x24, LARGEST = 4096,
       LUMA_EDGE = 1, CHROMA_EDGE = 3 };

static uint32_t upload;

/* the textures of the three planes, which the object begins with; the planes, one after the other */
BRIDGE(b_upload)
{
    const uint32_t args[] = {A(c, 0), A(c, 1)};
    uint32_t plane = args[1];
    for (uint32_t k = 0; plane && k < 3; ++k) {
        uint32_t texture = gr32(args[0] + 4 * k), width = gr32(texture + WIDTH), height = gr32(texture + HEIGHT);
        uint32_t edge = k ? CHROMA_EDGE : LUMA_EDGE;
        if (width <= edge || height <= edge || width > LARGEST || height > LARGEST || !gmem_is_mapped(plane, width * height)) break;
        uint8_t *samples = g2h(plane), *row = samples + (height - edge) * width;
        for (uint32_t y = 0; y < edge; ++y) memcpy(row + y * width, row - width, width);
        for (uint32_t y = 0; y < height; ++y) {
            uint8_t *end = samples + (y + 1) * width - edge;
            memset(end, end[-1], edge);
        }
        plane += width * height;
    }
    cpu_call(upload, args, 2);
}

static void apply(struct gimage *image)
{
    uint32_t call = CALL + image->slide;
    upload = UPLOAD + image->slide;
    if (fixes_code_hash(upload, LENGTH) != HASH || fixes_code_hash(call - CALL_BEFORE, CALL_LENGTH) != CALL_HASH) return;
    if (fixes_call(call, bridge_callback(b_upload, "Shank fix: film edge")) == 0)
        s32_debug("game fix: Shank's films have no green line at the edge");
}

const struct game_fix fix_shank_film_edge = {"Shank", "Shank", apply};
