#include "fixes.h"

#include "../bridge/bridge.h"
#include "../cpu/cpu.h"
#include "../gmem.h"
#include "../loader/loader.h"
#include "../log.h"

/* Garry's Mod (Steam app 4000), the 32-bit Mac build of 2026, bin/libtogl.dylib.

   IDirect3DDevice9::DrawPrimitive, which draws vertices without an index, was never written: it calls Debugger() and draws
   nothing. The game itself always has an index, but the quads that mods draw over the whole picture have none. The fix does
   what DrawIndexedPrimitive does and then has OpenGL draw the vertices in their order.

   Of Direct3D's ways to blend the library knows adding only and gives OpenGL an equation of -1 for the others, which
   subtract or take the smaller or the larger colour. */

enum {
    LENGTH = 0x22,
    CONTEXT = 0x424, /* in the device */
    PROGRAMS = 0x2bb8, /* in the context: the vertex and the pixel shader in use */
    DISABLE = 0xac, /* in the list of OpenGL's functions */
    DRAW_ARRAYS = 0xb4,
    ENABLE = 0xc0,
    POINTS = 1,
    SIZE_FROM_SHADER = 0x8642, /* GL_VERTEX_PROGRAM_POINT_SIZE */
    EVERYTHING = -1,
};

static const uint32_t HASH = 0xe1a30a54;

/* in SetRenderState, the choice of the equation */
enum { BLENDING = 0x188fa - 0x186e0 };
static const uint32_t BLENDING_HASH = 0x8c498e84;
/* takes the last digit of 0x8006, 0x800a, 0x800b, 0x8007 or 0x8008 by the number of the way, 1 to 5 */
static const uint8_t any_way[] = {0xc1, 0xe0, 0x02, 0x91, 0xb8, 0x60, 0xba, 0x87, 0, 0xd3, 0xe8, 0x24, 0x0f, 0x88, 0xc1, 0xb5, 0x80, 0x0f, 0x1f, 0};

static uint32_t flush_states, flush_samplers, flush_vertices, flush_drawing, functions;

static uint32_t vertices(uint32_t kind, uint32_t count)
{
    switch (kind) {
    case POINTS: return count;
    case 2: return 2 * count;
    case 3: return count + 1;
    case 4: return 3 * count;
    case 5:
    case 6: return count + 2;
    default: return 0;
    }
}

BRIDGE(b_draw)
{
    static const uint8_t modes[] = {0, 0 /* GL_POINTS */, 1, 3, 4, 5, 6 /* GL_TRIANGLE_FAN */};
    const uint32_t device = A(c, 0), kind = A(c, 1), first = A(c, 2), count = vertices(kind, A(c, 3)), context = gr32(device + CONTEXT);
    const uint32_t all[] = {device, (uint32_t)EVERYTHING}, from[] = {device, 0}, now[] = {context, 1};
    R32(c, 0);
    cpu_call(flush_states, all, 2);
    cpu_call(flush_samplers, all, 2);
    cpu_call(flush_vertices, from, 2);
    cpu_call(flush_drawing, now, 2);
    if (!count || !gr32(context + PROGRAMS) || !gr32(context + PROGRAMS + 4)) return;
    const uint32_t draw[] = {modes[kind], first, count}, size[] = {SIZE_FROM_SHADER}, list = gr32(functions);
    if (kind == POINTS) cpu_call(gr32(list + ENABLE), size, 1);
    cpu_call(gr32(list + DRAW_ARRAYS), draw, 3);
    if (kind == POINTS) cpu_call(gr32(list + DISABLE), size, 1);
}

static void apply(struct gimage *image)
{
    uint32_t function = loader_local_symbol(image, "__ZN16IDirect3DDevice913DrawPrimitiveE17_D3DPRIMITIVETYPEjj");
    if (!function || fixes_code_hash(function, LENGTH) != HASH) return;
    flush_states = loader_local_symbol(image, "__ZN16IDirect3DDevice911FlushStatesEj");
    flush_samplers = loader_local_symbol(image, "__ZN16IDirect3DDevice913FlushSamplersEj");
    flush_vertices = loader_local_symbol(image, "__ZN16IDirect3DDevice919FlushVertexBindingsEj");
    flush_drawing = loader_local_symbol(image, "__ZN10GLMContext15FlushDrawStatesEb");
    functions = loader_local_symbol(image, "_gGL");
    if (!flush_states || !flush_samplers || !flush_vertices || !flush_drawing || !functions) return;
    if (!fixes_jump(function, bridge_callback(b_draw, "Garry's Mod fix: vertices without an index")))
        s32_debug("game fix: Garry's Mod draws vertices without an index");
    uint32_t states = loader_local_symbol(image, "__ZN16IDirect3DDevice914SetRenderStateE19_D3DRENDERSTATETYPEj");
    if (!states || fixes_code_hash(states + BLENDING, sizeof(any_way)) != BLENDING_HASH) return;
    if (!fixes_patch(states + BLENDING, any_way, sizeof(any_way))) s32_debug("game fix: Garry's Mod blends in every way");
}

const struct game_fix fix_garrys_mod_drawing = {"Garry's Mod (drawing)", "libtogl.dylib", apply};
