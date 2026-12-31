#include "fixes.h"

#include "../loader/loader.h"
#include "../log.h"

#include <stdlib.h>
#include <string.h>

/* Where's Waldo? The Fantastic Journey, the game executable; only with S32_ENLARGE=stretch.

   The game doesn't switch the display's mode: it covers the display with a window and works out the largest 4:3 rectangle in
   it, for its viewport and for the mouse. The fix makes that rectangle the whole window. */

enum { PICTURE = 0x27328d, LENGTH = 0xa8, HASH = 0x183df4e0u, CHOICE = 0x3e };

static void apply(struct gimage *image)
{
    /* The width is in edx, and the code at +0x53 stores a rectangle of the full height that starts at edi and is esi wide. */
    static const uint8_t whole[] = {0x89, 0xd6, /* mov esi, edx */
                                    0x31, 0xff, /* xor edi, edi */
                                    0xeb, 0x0f, /* jmp to +0x53 */};
    const char *setting = getenv("S32_ENLARGE");
    uint32_t code = PICTURE + image->slide;
    if (!setting || strcmp(setting, "stretch") || fixes_code_hash(code, LENGTH) != HASH) return;
    if (!fixes_patch(code + CHOICE, whole, sizeof(whole))) s32_debug("game fix: Where's Waldo's picture fills the display");
}

const struct game_fix fix_wheres_waldo_wide_picture = {"Where's Waldo? The Fantastic Journey",
                                                       "Where's Waldo?\xe2\x84\xa2 The Fantastic Journey", apply};
