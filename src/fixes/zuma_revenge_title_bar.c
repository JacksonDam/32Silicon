#include "fixes.h"

#include "../host.h"
#include "../loader/loader.h"
#include "../log.h"

/* Zuma's Revenge! (2010), the game executable.

   When the game sizes its window, it adds 22 points to the height of the picture for the title bar. Since macOS 11 the bar is
   higher. The content ends up too low for the picture, which is squeezed, and a strip of it at the bottom is left out when the
   game blurs the rest behind a box. The fix adds the height that the bar has. */

enum { MOVE_WINDOW = 0x4587a0, LENGTH = 0x168, HASH = 0xdc44a2b8u, HEIGHT = 0xa9 };

static void apply(struct gimage *image)
{
    uint32_t code = MOVE_WINDOW + image->slide;
    if (fixes_code_hash(code, LENGTH) != HASH) return;
    int height = s32_host_open()->title_bar_height();
    if (height <= 22 || height > 100) return;
    const uint8_t byte = (uint8_t)height; /* of add eax, 22 */
    if (!fixes_patch(code + HEIGHT, &byte, 1)) s32_debug("game fix: Zuma's Revenge's window has a title bar of %d", height);
}

const struct game_fix fix_zuma_revenge_title_bar = {"Zuma's Revenge!", "Zuma's Revenge!", apply};
