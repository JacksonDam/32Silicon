#include "fixes.h"

#include <string.h>

#include "../gmem.h"
#include "../log.h"

/* Max Payne 3, MaxPayne3.exe.

   The game keeps the memory of freed buffers to use it again, but files it under a size that it never looks for. So the
   store only grows, until something loads and cuts it back to 128 MB, or no memory is left. During a film nothing loads,
   and at thousands of frames per second the film fills all 4 GB. The fix also cuts the store back before the game takes
   new memory. */

enum {
    ALLOCATE = 0xec85f0, ALLOCATE_LENGTH = 0x26b, ALLOCATE_HASH = 0x602dde92,
    CUT_BACK = 0xec8360, CUT_BACK_LENGTH = 0x1ea, CUT_BACK_HASH = 0x5fdd036a,
    TAKE_CALL = 0xec8697, TAKE = 0xdafd10
};

static void apply(void)
{
    uint8_t code[] = {0x6a, 0x00,             /* push 0 */
                      0x89, 0xf1,             /* mov ecx, esi */
                      0xe8, 0, 0, 0, 0,       /* call CUT_BACK */
                      0xe9, 0, 0, 0, 0};      /* jmp TAKE */
    if (fixes_code_hash(ALLOCATE, ALLOCATE_LENGTH) != ALLOCATE_HASH || fixes_code_hash(CUT_BACK, CUT_BACK_LENGTH) != CUT_BACK_HASH)
        return;
    uint32_t page = gmem_map(0, GMEM_PAGE, GPROT_RWX, 0);
    if (!page) return;
    uint32_t cut_back = CUT_BACK - (page + 9), take = TAKE - (page + 14);
    memcpy(code + 5, &cut_back, 4);
    memcpy(code + 10, &take, 4);
    if (fixes_patch(page, code, sizeof(code)) == 0 && fixes_call(TAKE_CALL, page) == 0)
        s32_debug("game fix: Max Payne 3 gives back the memory of freed buffers");
}

const struct windows_fix fix_max_payne_3_memory = {"Max Payne 3", ALLOCATE, apply};
