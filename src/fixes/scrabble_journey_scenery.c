#include "fixes.h"
#include "../bridge/bridge.h"
#include "../cpu/cpu.h"
#include "../gmem.h"
#include "../loader/loader.h"
#include "../log.h"

#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <string.h>

/* Scrabble Journey, the OpenGL part of Director's Shockwave 3D.

   The game draws a level's scenery once, cuts the picture into four tiles and lays them over the ground in every frame.
   It puts the fourth tile, at the bottom right, one pixel too far to the right: its left edge is at 513 and that of the
   tile above it at 512. Where a mountain or a building is there, the ground shows through as a thin line. The fix moves
   the tile back.

   In "Hawaii to Lima" the edge of one mountain is a little outside of its texture, which repeats, so a black line from the
   other side of the texture is drawn along it. The fix doesn't let that texture repeat. */

enum {
    TEXTURE_2D = 0x0de1, TEXTURE_BINDING_2D = 0x8069, WRAP_S = 0x2802, WRAP_T = 0x2803, REPEAT = 0x2901, CLAMP_TO_EDGE = 0x812f,
    RGB = 0x1907, UNSIGNED_BYTE = 0x1401, SIDE = 512
};
#define MOUNTAIN 0x8250f221u /* fixes_code_hash of the texture's pixels */

static uint32_t mountain; /* the texture's name, 0 without it */

static uint32_t bound_texture(void)
{
    static uint32_t cell;
    if (!cell) cell = gcalloc(1, 4);
    uint32_t args[2] = {TEXTURE_BINDING_2D, cell};
    cpu_call(bridge_lookup("_glGetIntegerv"), args, 2);
    return gr32(cell);
}

/* The middle of the fourth tile, which is 512 x 128: from the corner of the picture while the level loads, and from the
   picture's middle when it is played. */
static int fourth_tile(const float *m)
{
    return m[0] == -512 && m[5] == 128 && ((m[12] == 768 && m[13] == -575) || (m[12] == 369 && m[13] == -276));
}

BRIDGE(b_load_matrix)
{
    static uint32_t moved;
    uint32_t matrix = A(c, 0);
    if (matrix && fourth_tile(g2h(matrix))) {
        if (!moved) moved = gcalloc(1, 64);
        float *m = g2h(moved);
        memcpy(m, g2h(matrix), 64);
        m[12] -= 1;
        matrix = moved;
    }
    cpu_call(bridge_lookup("_glLoadMatrixf"), &matrix, 1);
}

BRIDGE(b_tex_image)
{
    uint32_t args[9];
    for (int k = 0; k < 9; ++k) args[k] = A(c, k);
    cpu_call(bridge_lookup("_glTexImage2D"), args, 9);
    if (args[0] != TEXTURE_2D || args[1]) return;
    int found = args[3] == SIDE && args[4] == SIDE && args[6] == RGB && args[7] == UNSIGNED_BYTE && args[8] &&
                fixes_code_hash(args[8], SIDE * SIDE * 3) == MOUNTAIN;
    if (!found && !mountain) return;
    uint32_t name = bound_texture();
    if (found) mountain = name;
    else if (name == mountain) mountain = 0;
}

BRIDGE(b_tex_parameter)
{
    uint32_t args[3] = {A(c, 0), A(c, 1), A(c, 2)};
    if (mountain && args[0] == TEXTURE_2D && (args[1] == WRAP_S || args[1] == WRAP_T) && args[2] == REPEAT &&
        bound_texture() == mountain)
        args[2] = CLAMP_TO_EDGE;
    cpu_call(bridge_lookup("_glTexParameteri"), args, 3);
}

static uint32_t replacement(const char *name)
{
    if (!strcmp(name, "_glLoadMatrixf")) return bridge_callback(b_load_matrix, "Scrabble Journey fix: the fourth tile's place");
    if (!strcmp(name, "_glTexImage2D")) return bridge_callback(b_tex_image, "Scrabble Journey fix: find the mountain's texture");
    if (!strcmp(name, "_glTexParameteri")) return bridge_callback(b_tex_parameter, "Scrabble Journey fix: don't repeat the mountain");
    return 0;
}

/* The plug-in calls the system through a table of jumps of 5 bytes each, which fixes_imports doesn't change. */
static unsigned change_jumps(struct gimage *image)
{
    const struct gsection *jumps = loader_section(image, "__IMPORT", "__jump_table");
    if (!jumps || jumps->reserved2 != 5 || !image->symtab || !image->dysymtab) return 0;
    const uint32_t *indirect = (const void *)(image->file + image->dysymtab->indirectsymoff);
    const struct nlist *symbols = (const void *)(image->file + image->symtab->symoff);
    const char *names = (const char *)image->file + image->symtab->stroff;
    unsigned changed = 0;
    for (uint32_t k = 0; k < jumps->size / 5 && jumps->reserved1 + k < image->dysymtab->nindirectsyms; ++k) {
        uint32_t index = indirect[jumps->reserved1 + k];
        if (index >= image->symtab->nsyms || symbols[index].n_un.n_strx >= image->symtab->strsize) continue;
        uint32_t function = replacement(names + symbols[index].n_un.n_strx);
        if (function && fixes_jump(jumps->addr + 5 * k, function) == 0) ++changed;
    }
    return changed;
}

static void apply(struct gimage *image)
{
    const char *program = loader_main ? strrchr(loader_main->path, '/') : NULL;
    if (!program || strcmp(program + 1, "SCRABBLE Journey")) return;
    if (change_jumps(image) == 3) s32_debug("game fix: no lines in Scrabble Journey's scenery");
}

const struct game_fix fix_scrabble_journey_scenery = {"Scrabble Journey", "Shockwave 3D Asset Xtra", apply};
