#include "fixes.h"

#include "../gmem.h"
#include "../host.h"
#include "../loader/loader.h"
#include "../log.h"

#include <mach-o/loader.h>
#include <string.h>

/* Doom 3 and Prey, the game executables; only if the 32Silicon app's settings or S32_STEADY_FRAMES ask for it.

   The engine counts time in steps of 16 ms, 62.5 a second, and each frame shows the last one. A display shows 60 frames a
   second, or a multiple, so every now and then a frame moves on by two steps, which is seen when the view turns. The
   engine's com_fixedTic makes it take one step per frame, however fast the frames come. The fix sets that and holds the
   game at 60 frames a second. */

static int holds_text(const struct gimage *image, const char *text)
{
    size_t length = strlen(text) + 1;
    for (unsigned k = 0; k < image->nsections; ++k) {
        const struct gsection *s = &image->sections[k];
        if ((s->flags & SECTION_TYPE) == S_CSTRING_LITERALS && gmem_is_mapped(s->addr, s->size) &&
            memmem(g2h(s->addr), s->size, text, length))
            return 1;
    }
    return 0;
}

static void apply(struct gimage *image)
{
    if (image->filetype != MH_EXECUTE || !holds_text(image, "com_fixedTic")) return;
    if (!holds_text(image, "DoomConfig.cfg") && !holds_text(image, "preyconfig.cfg")) return;
    if (!s32_host_open()->steady_frames()) return;
    loader_add_argument("+set");
    loader_add_argument("com_fixedTic");
    loader_add_argument("1");
    s32_debug("game fix: one step of the game per frame, 60 frames a second");
}

const struct game_fix fix_steady_frames = {"Doom 3 and Prey", NULL, apply};
