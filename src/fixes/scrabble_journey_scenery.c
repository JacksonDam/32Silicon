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

   The third tile, at the bottom left, has 88 rows, which the plug-in scales to a texture of 64. That mixes the black of the
   transparent gaps between two mountains into the pixels beside them, which shows as dotted dark lines. The fix takes the
   black out again.

   The mountains are painted on black. In eleven levels the edge of a mountain is at the edge of its texture or a little
   outside of it, and the texture repeats, so the black from its other side is drawn there: a line in "Hawaii to Lima" and
   short dashes or dots in the others. The fix doesn't let those textures repeat. */

enum {
    TEXTURE_2D = 0x0de1, TEXTURE_BINDING_2D = 0x8069, WRAP_S = 0x2802, WRAP_T = 0x2803, REPEAT = 0x2901, CLAMP_TO_EDGE = 0x812f,
    RGB = 0x1907, RGBA = 0x1908, UNSIGNED_BYTE = 0x1401
};

/* fixes_code_hash of the textures' pixels, by the place of the level in Quick Play. */
static const struct { uint32_t side, hash; } mountains[] = {
    {256, 0x3334c176u},                     /* 25 */
    {256, 0xa4cd395fu}, {256, 0x4d597faau}, /* 28 */
    {256, 0x278c3bd9u},                     /* 30 */
    {256, 0x74c4482au}, {256, 0x8385e67eu}, /* 34 */
    {256, 0xf87fb5dcu}, {256, 0x6c1778f3u}, /* 37 */
    {256, 0xd70d65d4u},                     /* 39 */
    {512, 0x2e2c8759u}, {512, 0xf4979917u}, /* 41 */
    {512, 0x87b5491au}, {256, 0x606c0da1u}, /* 45 */
    {512, 0x8250f221u}, {512, 0xb670812eu}, /* 58, "Hawaii to Lima" */
    {256, 0x8efbcee9u},                     /* 59 */
    {256, 0xb8522b86u},                     /* 60 */
};
enum { MOUNTAINS = sizeof mountains / sizeof *mountains };

static uint32_t names[MOUNTAINS]; /* the textures' names, 0 for those that aren't loaded */
static unsigned loaded;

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

enum { TILE_WIDTH = 512, TILE_HEIGHT = 64 };

/* The third tile is uploaded right after the first two, which are 512 x 512. */
static int third_tile(const uint32_t *args)
{
    static unsigned large;
    if (args[0] != TEXTURE_2D || args[1]) return 0;
    int rgba = args[3] == TILE_WIDTH && args[6] == RGBA && args[7] == UNSIGNED_BYTE && args[8];
    int third = rgba && args[4] == TILE_HEIGHT && large >= 2;
    large = rgba && args[4] == TILE_WIDTH ? large + 1 : 0;
    return third;
}

/* A pixel beside a gap has lost as much of its colour as of its alpha. It gets it back, up to the colour of the most opaque
   pixel around it. */
static uint32_t without_black(uint32_t pixels)
{
    static uint32_t copy;
    if (!copy) copy = gcalloc(1, TILE_WIDTH * TILE_HEIGHT * 4);
    const uint8_t *from = g2h(pixels);
    uint8_t *to = g2h(copy);
    memcpy(to, from, TILE_WIDTH * TILE_HEIGHT * 4);
    for (int y = 0; y < TILE_HEIGHT; ++y)
        for (int x = 0; x < TILE_WIDTH; ++x) {
            const uint8_t *pixel = from + 4 * (y * TILE_WIDTH + x), *opaque = pixel;
            int gap = 0;
            for (int v = y - 1; v <= y + 1; ++v)
                for (int u = x - 1; u <= x + 1; ++u) {
                    if (u < 0 || v < 0 || u == TILE_WIDTH || v == TILE_HEIGHT) continue;
                    const uint8_t *near = from + 4 * (v * TILE_WIDTH + u);
                    if (near[3] > opaque[3]) opaque = near;
                    if (!near[3]) gap = 1;
                }
            if (!gap || !pixel[3] || opaque == pixel) continue;
            for (int k = 0; k < 3; ++k) {
                int whole = pixel[k] * opaque[3] / pixel[3];
                if (whole > opaque[k]) whole = opaque[k];
                if (whole > pixel[k]) to[4 * (y * TILE_WIDTH + x) + k] = (uint8_t)whole;
            }
        }
    return copy;
}

BRIDGE(b_tex_image)
{
    uint32_t args[9];
    for (int k = 0; k < 9; ++k) args[k] = A(c, k);
    if (third_tile(args)) args[8] = without_black(args[8]);
    cpu_call(bridge_lookup("_glTexImage2D"), args, 9);
    if (args[0] != TEXTURE_2D || args[1]) return;
    int found = -1;
    uint32_t side = args[3];
    if ((side == 256 || side == 512) && args[4] == side && args[6] == RGB && args[7] == UNSIGNED_BYTE && args[8]) {
        uint32_t hash = fixes_code_hash(args[8], side * side * 3);
        for (int k = 0; k < MOUNTAINS; ++k)
            if (mountains[k].side == side && mountains[k].hash == hash) found = k;
    }
    if (found < 0 && !loaded) return;
    uint32_t name = bound_texture();
    for (int k = 0; k < MOUNTAINS; ++k) /* the name may have been another mountain's */
        if (names[k] && (names[k] == name || k == found)) names[k] = 0, --loaded;
    if (found >= 0 && name) names[found] = name, ++loaded;
}

static int is_mountain(uint32_t name)
{
    for (int k = 0; k < MOUNTAINS; ++k)
        if (name && names[k] == name) return 1;
    return 0;
}

BRIDGE(b_tex_parameter)
{
    uint32_t args[3] = {A(c, 0), A(c, 1), A(c, 2)};
    if (loaded && args[0] == TEXTURE_2D && (args[1] == WRAP_S || args[1] == WRAP_T) && args[2] == REPEAT &&
        is_mountain(bound_texture()))
        args[2] = CLAMP_TO_EDGE;
    cpu_call(bridge_lookup("_glTexParameteri"), args, 3);
}

static uint32_t replacement(const char *name)
{
    if (!strcmp(name, "_glLoadMatrixf")) return bridge_callback(b_load_matrix, "Scrabble Journey fix: the fourth tile's place");
    if (!strcmp(name, "_glTexImage2D")) return bridge_callback(b_tex_image, "Scrabble Journey fix: the third tile, and find the mountains' textures");
    if (!strcmp(name, "_glTexParameteri")) return bridge_callback(b_tex_parameter, "Scrabble Journey fix: don't repeat the mountains");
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
