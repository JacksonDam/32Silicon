#include "fixes.h"

#include <string.h>

#include "../gmem.h"
#include "../loader/loader.h"
#include "../log.h"

/* Garry's Mod (Steam app 4000), the 32-bit Mac build of 2026, bin/libtogl.dylib.

   The library tells the engine that it has textures with one 32-bit float, but its list of formats has none. The engine
   makes _rt_ResolvedFullFrameDepth with that format at every start, and the library reads the sizes of an entry that isn't
   there. Counter-Strike: Source has the same library with the entry, which the fix adds to a copy of the list.

   Formats with more than 8 bits have 0 for the sRGB kind of the format, and OpenGL makes no texture from that when the
   game asks for one. Direct3D doesn't convert them, so the plain format takes that place. */

enum {
    COUNT = 21,
    RGBA16F = 18,
    R32F = 20,
    RGBA32F = 21,
    HERE = 0x11, /* what the function's addresses count from */
    LIST = 0x32, /* leal list(%ebx), %edi */
};

struct format {
    uint32_t name, d3d, internal, srgb, format, type, block, bytes;
};

static void apply(struct gimage *image)
{
    static const char name[] = "_R32F";
    uint32_t user = loader_local_symbol(image, "__ZN18CGLMTexLayoutTable12NewLayoutRefEP15GLMTexLayoutKey");
    uint32_t list = loader_local_symbol(image, "__ZL17g_formatDescTable");
    uint32_t count = loader_local_symbol(image, "_g_formatDescTableCount");
    if (!user || !list || !count || gr32(count) != COUNT || gr16(user + LIST) != 0xbb8d) return;
    if (user + HERE + gr32(user + LIST + 2) != list) return;
    const struct format *old = g2h(list);
    for (int k = 0; k < COUNT; ++k)
        if (old[k].d3d == R32F) return;
    uint32_t page = gmem_map(0, GMEM_PAGE, GPROT_R | GPROT_W, 0);
    if (!page) return;
    struct format *formats = g2h(page);
    uint32_t text = page + (COUNT + 1) * (uint32_t)sizeof(*formats);
    memcpy(formats, old, COUNT * sizeof(*formats));
    formats[COUNT] = (struct format){text, R32F, 0x822e /* GL_R32F */, 0x822e, 0x1903 /* GL_RED */, 0x1406 /* GL_FLOAT */, 1, 4};
    memcpy(g2h(text), name, sizeof(name));
    for (int k = 0; k < COUNT; ++k)
        if (!formats[k].srgb && formats[k].d3d >= RGBA16F && formats[k].d3d <= RGBA32F) formats[k].srgb = formats[k].internal;
    const uint32_t now = COUNT + 1, to = page - (user + HERE);
    if (fixes_patch(user + LIST + 2, &to, sizeof(to)) || fixes_patch(count, &now, sizeof(now))) return;
    s32_debug("game fix: Garry's Mod can make its picture of the depth");
}

const struct game_fix fix_garrys_mod_formats = {"Garry's Mod (formats)", "libtogl.dylib", apply};
