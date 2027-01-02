#include "fixes.h"

#include "../loader/loader.h"
#include "../log.h"

/* Zuma's Revenge! (2010), the game executable.

   A click on the loading screen lets it fade out, and with no player yet the box that asks for a name opens. The loading
   screen stays until there is a name, invisible and above the box, and takes every click and movement of the mouse: only
   Return works, not OK. Sexy::LoadingScreen::MouseDown notes the click, so that it counts only once. The fix makes it give
   up the mouse there too: it clears the widget's mMouseVisible. */

enum { MOUSE_DOWN = 0x175e70, LENGTH = 0x60, HASH = 0xd5d24d4du, NOTED = 0x47 };

static void apply(struct gimage *image)
{
    /* The old end of the function and the padding after it make the room. */
    static const uint8_t end[] = {0xc6, 0x83, 0x87, 0x02, 0x00, 0x00, 0x01, /* mov byte [ebx+0x287], 1 */
                                  0xc6, 0x43, 0x4d, 0x00,                   /* mov byte [ebx+0x4d], 0 */
                                  0x83, 0xc4, 0x14, 0x5b, 0xc9, 0xc3,       /* add esp, 0x14; pop ebx; leave; ret */};
    uint32_t code = MOUSE_DOWN + image->slide;
    if (fixes_code_hash(code, LENGTH) != HASH) return;
    if (!fixes_patch(code + NOTED, end, sizeof(end))) s32_debug("game fix: Zuma's Revenge's loading screen gives up the mouse");
}

const struct game_fix fix_zuma_revenge_name_box = {"Zuma's Revenge!", "Zuma's Revenge!", apply};
