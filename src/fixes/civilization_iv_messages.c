#include "fixes.h"

#include "../bridge/bridge.h"
#include "../cpu/cpu.h"
#include "../loader/loader.h"
#include "../log.h"

/* Sid Meier's Civilization IV, the game executable.

   The game asks for messages about five times a frame with PeekMessage, which answers at once on Windows. The Mac version's
   PeekMessage waits up to a millisecond for an event, and each event makes the game ask again. That takes about a quarter of
   the frames away, and more than a third while the mouse moves. The fix leaves out the wait where the game only looks.
   GetMessage, which calls PeekMessage until something arrives while the game is in the background, keeps it. */

enum {
    PEEK = 0xd03a3,
    PEEK_LENGTH = 0x53,
    PEEK_HASH = 0x5e823374u,
    PUMP = 0xaf604,
    PUMP_LENGTH = 0x6c,
    PUMP_HASH = 0x742630d7u,
    WAIT = 0x1525ad0
};

static const uint32_t calls[] = {0x92117c, 0xb598a3, 0xb5b8e7, 0xb5b9a2};
static uint32_t slide;

BRIDGE(b_peek_message)
{
    uint32_t args[5];
    for (int k = 0; k < 5; ++k) args[k] = A(c, k);
    uint64_t wait = gr64(WAIT + slide);
    gw64(WAIT + slide, 0);
    uint32_t found = (uint32_t)cpu_call(PEEK + slide, args, 5);
    gw64(WAIT + slide, wait);
    R32(c, found);
}

static void apply(struct gimage *image)
{
    slide = image->slide;
    if (fixes_code_hash(PEEK + slide, PEEK_LENGTH) != PEEK_HASH || fixes_code_hash(PUMP + slide, PUMP_LENGTH) != PUMP_HASH) return;
    uint32_t look = bridge_callback(b_peek_message, "Civilization IV fix: look for messages without waiting");
    for (unsigned k = 0; k < sizeof(calls) / sizeof(calls[0]); ++k) {
        uint32_t call = calls[k] + slide;
        if (gmem_is_mapped(call, 5) && gr8(call) == 0xe8 && call + 5 + gr32(call + 1) == PEEK + slide) fixes_call(call, look);
    }
    s32_debug("game fix: Civilization IV looks for messages without waiting");
}

const struct game_fix fix_civilization_iv_messages = {"Sid Meier's Civilization IV", "Civilization IV", apply};
