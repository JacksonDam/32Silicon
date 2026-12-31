#include "fixes.h"
#include "../bridge/bridge.h"
#include "../cpu/cpu.h"
#include "../gmem.h"
#include "../loader/loader.h"
#include "../log.h"

#include <errno.h>
#include <mach-o/loader.h>

/* Peggle Deluxe, Peggle Nights, Plants vs. Zombies and any other PopCap game with the same sound code.

   Sexy::CoreAudioSoundInstance::Release waits until the audio thread has set the sound's state to 4. The audio thread
   signals the condition first and stores the state much later, outside the lock. If the waiter looks in between, it
   goes back to sleep and nothing ever wakes it again: the game freezes when it lets go of its sounds.

   The fix makes that one wait return every 25 ms, so its loop looks at the state again. */

enum { WAIT_NANOSECONDS = 25000000, ANY = FIXES_ANY };

static const int16_t plain[] = {0x83, 0xc0, 0x44,       /* add $0x44, %eax: the mutex */
                                0x8b, 0x55, 0x08,       /* mov 0x8(%ebp), %edx */
                                0x83, 0xc2, 0x70,       /* add $0x70, %edx: the condition */
                                0x89, 0x44, 0x24, 0x04, /* mov %eax, 0x4(%esp) */
                                0x89, 0x14, 0x24,       /* mov %edx, (%esp) */
                                0xe8, ANY,  ANY,  ANY,  ANY,
                                0x89, 0x45}; /* mov %eax, the result */
static const int16_t optimised[] = {0x89, 0x44, 0x24, 0x04, /* mov %eax, 0x4(%esp): the mutex */
                                    0x8d, 0x47, 0x70,       /* lea 0x70(%edi), %eax: the condition */
                                    0x89, 0x04, 0x24,       /* mov %eax, (%esp) */
                                    0xe8, ANY,  ANY,  ANY,  ANY,
                                    0x85, 0xc0, 0x74, ANY, /* test %eax, %eax; je */
                                    0x89, 0x44, 0x24, 0x08};

static uint32_t wait_for, timeout;

BRIDGE(b_wait_briefly)
{
    const uint32_t args[] = {A(c, 0), A(c, 1), timeout};
    uint32_t r = (uint32_t)cpu_call(wait_for, args, 3);
    R32(c, r == ETIMEDOUT ? 0 : r);
}

static void apply(struct gimage *image)
{
    const struct gsection *text = image->filetype == MH_EXECUTE ? loader_section(image, "__TEXT", "__text") : NULL;
    if (!text || !gmem_is_mapped(text->addr, text->size)) return;
    unsigned count = 0;
    uint32_t site = fixes_find(g2h(text->addr), text->size, plain, sizeof(plain) / sizeof(plain[0]), &count) + 16;
    if (!count) site = fixes_find(g2h(text->addr), text->size, optimised, sizeof(optimised) / sizeof(optimised[0]), &count) + 10;
    if (count != 1) return;
    site += text->addr;
    wait_for = bridge_lookup("_pthread_cond_timedwait_relative_np");
    timeout = bridge_data_alloc(8);
    if (!wait_for || !timeout) return;
    gw32(timeout, 0);
    gw32(timeout + 4, WAIT_NANOSECONDS);
    if (fixes_call(site, bridge_callback(b_wait_briefly, "PopCap sound release fix")) == 0)
        s32_debug("game fix: PopCap's sound release looks at the sound's state again every 25 ms");
}

const struct game_fix fix_popcap_sound_release = {"Peggle, Peggle Nights, Plants vs. Zombies", NULL, apply};
