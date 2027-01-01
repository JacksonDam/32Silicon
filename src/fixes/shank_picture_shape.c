#include "fixes.h"

#include "../loader/loader.h"
#include "../log.h"

#include <stdlib.h>
#include <string.h>

/* Shank, the game executable; only with S32_ENLARGE=stretch.

   The game draws a 16:9 picture over the whole display while its aspect ratio is set to 16:9, as it is at first. Its settings
   page starts with the display's aspect ratio instead of the one in use, so that applying any change puts black bars above and
   below the picture on a display that is less wide. The fix lets the page start with the aspect ratio in use. */

enum { CALL = 0x6e83f, CALL_BEFORE = 0x9, CALL_LENGTH = 0x1a, CALL_HASH = 0x574f3d90u,
       IN_USE = 0x9940, IN_USE_LENGTH = 0x17, IN_USE_HASH = 0xcd5b3591u };

static void apply(struct gimage *image)
{
    const char *setting = getenv("S32_ENLARGE");
    uint32_t call = CALL + image->slide, in_use = IN_USE + image->slide;
    if (!setting || strcmp(setting, "stretch")) return;
    if (fixes_code_hash(call - CALL_BEFORE, CALL_LENGTH) != CALL_HASH || fixes_code_hash(in_use, IN_USE_LENGTH) != IN_USE_HASH) return;
    if (fixes_call(call, in_use) == 0) s32_debug("game fix: Shank's settings keep the aspect ratio in use");
}

const struct game_fix fix_shank_picture_shape = {"Shank", "Shank", apply};
