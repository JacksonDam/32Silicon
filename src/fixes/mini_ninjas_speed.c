#include "fixes.h"

#include <string.h>
#include <time.h>

#include "../bridge/bridge.h"
#include "../cpu/cpu.h"
#include "../gmem.h"
#include "../loader/loader.h"
#include "../log.h"

/* Mini Ninjas, the game executable.

   The main thread, which does nearly all of the work, sleeps 1.8 ms for each of two objects in every frame, however late the
   frame already is. In a full level that is a fifth of its time. The fix sleeps only as long as the frame is ahead of 120 a
   second, and never longer than the game asks: a menu does not run faster than it did, and a slow level gets the time back. */

enum { CALL_SLEEP = 0x8ab1e, FRAME = 1000000000 / 120, SAME_FRAME = 1000000 };

BRIDGE(b_sleep)
{
    static uint64_t left, due;
    uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW), asked = A(c, 0) * 1000ull;
    if (now - left > SAME_FRAME) due = left + FRAME;
    if (now < due) s32_sleep(due - now < asked ? due - now : asked, NULL);
    left = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    R32(c, 0);
}

static void apply(struct gimage *image)
{
    static const uint8_t code[] = {0xc7, 0x04, 0x24, 0x08, 0x07, 0x00, 0x00, 0xe8, 0x51, 0xc2, 0xa0, 0x00};
    uint32_t call = CALL_SLEEP + image->slide, start = call - 7;
    if (!gmem_is_mapped(start, sizeof(code)) || memcmp(g2h(start), code, sizeof(code))) return;
    if (!fixes_call(call, bridge_callback(b_sleep, "Mini Ninjas: the sleep in every frame")))
        s32_debug("game fix: Mini Ninjas sleeps only when a frame is early");
}

const struct game_fix fix_mini_ninjas_speed = {"Mini Ninjas", "Mini Ninjas", apply};
