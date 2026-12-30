#include "fixes.h"

#include "../log.h"

/* Max Payne 3, MaxPayne3.exe.

   While a film covers the loading of a level, the drawing thread calls a function through a pointer for every frame. It
   reads the pointer once to see that there is one and again for the call. The main thread clears the pointer when the
   film ends, and if it does that between the two, the call goes to address 0 and the game ends. The fix calls the
   address that was looked at. */

enum { DRAW_FILM = 0xdc2e50, LENGTH = 0x42, HASH = 0x7cf73647, READ_AGAIN = 0xdc2e6a };

static void apply(void)
{
    static const uint8_t same[] = {0x89, 0xca, 0x90, 0x90, 0x90, 0x90}; /* mov edx, ecx */
    if (fixes_code_hash(DRAW_FILM, LENGTH) == HASH && fixes_patch(READ_AGAIN, same, sizeof(same)) == 0)
        s32_debug("game fix: Max Payne 3 draws the last frame of a film");
}

const struct windows_fix fix_max_payne_3_film = {"Max Payne 3", DRAW_FILM, apply};
