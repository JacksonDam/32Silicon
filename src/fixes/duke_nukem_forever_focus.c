#include "fixes.h"

#include "../loader/loader.h"
#include "../log.h"

/* Duke Nukem Forever, the game executable.

   When the game loses the keyboard focus, UWindowsViewport::ViewportWndProc ends full screen and remembers to go back to
   it. It goes back once Windows restores a minimised window, which has no counterpart in the Mac version: the game stays
   in a window, saves that, and starts in it from then on. It leaves all this out while Steam's overlay is on, and the fix
   leaves it out always. */

enum { LENGTH = 0x1c26, HASH = 0xfea689cbu, WINDOW_LOST_FOCUS = 0xb81, PROGRAM_LOST_FOCUS = 0xcfd };

static void apply(struct gimage *image)
{
    static const uint8_t always = 0xeb;
    uint32_t function = loader_local_symbol(image, "__ZN16UWindowsViewport15ViewportWndProcEjjl");
    if (!function || fixes_code_hash(function, LENGTH) != HASH) return;
    if (!fixes_patch(function + WINDOW_LOST_FOCUS, &always, 1) && !fixes_patch(function + PROGRAM_LOST_FOCUS, &always, 1))
        s32_debug("game fix: Duke Nukem Forever keeps full screen without the keyboard focus");
}

const struct game_fix fix_duke_nukem_forever_focus = {"Duke Nukem Forever", "Duke Nukem Forever", apply};
