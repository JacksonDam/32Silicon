#include "fixes.h"

#include "../gmem.h"
#include "../loader/loader.h"
#include "../log.h"

#include <string.h>

/* Age of Empires III, the game executable.

   The game knows the graphics cards of its time and which kinds of shaders each of them runs. For any other card it asks
   the driver. The function for pixel shaders writes "ps_2_0" into one buffer and returns the other, with "vs_2_0": every
   pixel shader is compiled as a vertex shader, fails, and is tried again for each object in each frame. The city and
   the units have no picture. The fix returns the buffer that was written.

   The code is searched for, because its place differs between the trial and the versions of the game. */

enum { FORMAT = 21, WRITTEN = 28, RETURNED = 38 };

static const char code[] = "\x8b\x45\x94\x0f\xb6\xd0\x89\x54\x24\x0c\x0f\xb6\xc4\x89\x44\x24\x08" /* the two numbers */
                           "\xc7\x44\x24\x04????"                                                 /* the format */
                           "\xc7\x04\x24????"                                                     /* where to write it */
                           "\xe8????"                                                             /* call sprintf */
                           "\xb8????";                                                            /* what to return */

static int matches(const uint8_t *at)
{
    for (unsigned k = 0; k < sizeof(code) - 1; ++k)
        if (code[k] != '?' && at[k] != (uint8_t)code[k]) return 0;
    return 1;
}

static uint32_t word(uint32_t address)
{
    uint32_t value;
    memcpy(&value, g2h(address), 4);
    return value;
}

static void apply(struct gimage *image)
{
    static const char format[] = "ps_%d_%d", name[] = "Age of Empires III";
    const char *base = strrchr(image->path, '/');
    if (strncmp(base ? base + 1 : image->path, name, sizeof(name) - 1)) return;
    const struct gsection *text = loader_section(image, "__TEXT", "__text");
    if (!text || text->size < sizeof(code) || !gmem_is_mapped(text->addr, text->size)) return;
    for (uint32_t at = text->addr, end = at + text->size - sizeof(code); at < end; ++at) {
        if (!matches(g2h(at))) continue;
        uint32_t kind = word(at + FORMAT), written = word(at + WRITTEN);
        if (!gmem_is_mapped(kind, sizeof(format)) || strcmp(g2h(kind), format) || word(at + RETURNED) == written) continue;
        if (!fixes_patch(at + RETURNED, &written, 4)) s32_debug("game fix: Age of Empires III compiles pixel shaders as such");
    }
}

const struct game_fix fix_age_of_empires_3_shaders = {"Age of Empires III", NULL, apply};
