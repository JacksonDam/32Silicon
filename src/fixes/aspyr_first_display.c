#include "fixes.h"
#include "../gmem.h"
#include "../loader/loader.h"
#include "../log.h"

#include <mach-o/loader.h>
#include <string.h>

/* Sid Meier's Civilization IV, Duke Nukem Forever and any other Aspyr game compiled the same way.

   Their Direct3D has the mistake described in bioshock_infinite_displays.c: the "display before the first one" is display 1.
   That is the display built into a MacBook or iMac with Apple silicon, and the game copies its number of modes from the
   memory before the table and finds 0. Civilization IV turns that into an error code, which the engine takes for 2.3 billion
   modes: the game stays at "Init Engine". Duke Nukem Forever stays in a window of 1024x640. */

static const char setting[] = "ASLFixedWindowedResolutions";
static const int16_t first_display[] = {0xb9, 1, 0, 0, 0, /* mov $1, %ecx */
                                        /* movl $0, -x(%ebp), three times */
                                        0xc7, 0x85, FIXES_ANY, FIXES_ANY, 0xff, 0xff, 0, 0, 0, 0,
                                        0xc7, 0x85, FIXES_ANY, FIXES_ANY, 0xff, 0xff, 0, 0, 0, 0,
                                        0xc7, 0x85, FIXES_ANY, FIXES_ANY, 0xff, 0xff, 0, 0, 0, 0};

static void apply(struct gimage *image)
{
    if (image->filetype != MH_EXECUTE) return;
    const struct gsection *text = loader_section(image, "__TEXT", "__text"), *names = loader_section(image, "__TEXT", "__cstring");
    if (!text || !names || !gmem_is_mapped(text->addr, text->size) || !gmem_is_mapped(names->addr, names->size)) return;
    if (!memmem(g2h(names->addr), names->size, setting, sizeof(setting))) return;
    unsigned count = 0;
    uint32_t site = fixes_find(g2h(text->addr), text->size, first_display, sizeof(first_display) / sizeof(first_display[0]), &count);
    static const uint8_t none = 0;
    if (count == 1 && fixes_patch(text->addr + site + 1, &none, 1) == 0)
        s32_debug("game fix: the game's display table starts from no display instead of display 1");
}

const struct game_fix fix_aspyr_first_display = {"Civilization IV, Duke Nukem Forever", NULL, apply};
