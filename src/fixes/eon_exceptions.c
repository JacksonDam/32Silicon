#include "fixes.h"

#include <mach-o/loader.h>
#include <string.h>

#include "../bridge/bridge.h"
#include "../cpu/cpu.h"
#include "../ending.h"
#include "../gmem.h"
#include "../loader/loader.h"
#include "../log.h"

/* Windows programs that came to the Mac in eON.

   This mends nothing. A Windows program throws its C++ exceptions, and raises others, through one function of eON's, and one
   that nothing catches ends the program, often without a word. The log names the last ones then. */

enum { CODE_SIZE = 0x1000 };

/* an EXCEPTION_RECORD: code, flags, the next one, address, count, parameters */
BRIDGE(b_raised_record)
{
    uint32_t esp = A(c, 0), record = gr32(esp + 4);
    if (gmem_is_mapped(record, 20)) s32_end_raised(gr32(record), gr32(record + 4), gr32(record + 16), record + 20, esp);
}

BRIDGE(b_raised)
{
    uint32_t esp = A(c, 0);
    s32_end_raised(gr32(esp + 4), gr32(esp + 8), gr32(esp + 12), gr32(esp + 16), esp);
}

/* Calls seen with the stack pointer before the function does anything, and leaves all registers as they were. */
static int watch(uint32_t function, bridge_fn seen)
{
    uint32_t length = function ? fixes_prologue(function) : 0, code = length ? gmem_map(0, CODE_SIZE, GPROT_RWX, 0) : 0;
    if (!code) return 0;
    /* pushfl; pushal; leal 36(%esp), %eax; pushl %eax; call seen; popl %eax; popal; popfl; the start of the function; jmp after it */
    static const uint8_t before[] = {0x9c, 0x60, 0x8d, 0x44, 0x24, 0x24, 0x50}, after[] = {0x58, 0x61, 0x9d};
    uint32_t call = code + sizeof(before), copy = call + 5 + sizeof(after);
    memcpy(g2h(code), before, sizeof(before));
    memcpy(g2h(call + 5), after, sizeof(after));
    memcpy(g2h(copy), g2h(function), length);
    cpu_flush_code(code, CODE_SIZE);
    return fixes_call(call, bridge_callback(seen, "a Windows exception")) == 0 && fixes_jump(copy + length, function + length) == 0 &&
           fixes_jump(function, code) == 0;
}

static void apply(struct gimage *image)
{
    static int watched;
    if (watched || image->filetype != MH_EXECUTE) return;
    watched = watch(loader_local_symbol(image, "_RtlRaiseException"), b_raised_record) ||
              watch(loader_local_symbol(image, "_eON_RaiseException"), b_raised);
    if (watched) s32_debug("the log will name the last Windows exceptions");
}

const struct game_fix fix_eon_exceptions = {"programs made with eON (what the log says about their end)", NULL, apply};
