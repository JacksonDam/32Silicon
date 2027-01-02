#include "fixes.h"

#include <string.h>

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
   subtract or take the smaller or the larger colour. It also drops the four states that blend alpha in another way than
   colour. They come to the fix, and while they are on, so do the library's two calls of OpenGL that set the blending. */

enum {
    LENGTH = 0x22,
    CONTEXT = 0x424, /* in the device */
    PROGRAMS = 0x2bb8, /* in the context: the vertex and the pixel shader in use */
    FACTORS_CHANGED = 0x3c0,
    EQUATION_CHANGED = 0x3c8,
    BLEND_EQUATION = 0x4c, /* in the list of OpenGL's functions */
    BLEND_FACTORS = 0x50,
    DISABLE = 0xac,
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

/* in SetRenderState, what happens with a state the library doesn't have: it leaves */
enum { UNKNOWN = 0x18718 - 0x186e0, LEAVES = 0x18725 - 0x186e0, END = 0x187eb - 0x186e0, UNKNOWN_LENGTH = 19 };
static const uint32_t UNKNOWN_HASH = 0xc340a6d9;
enum { ALPHA_APART = 206, ALPHA_SOURCE, ALPHA_TARGET, ALPHA_WAY };

static uint32_t apart, alpha[3] = {2, 1, 1}, plain_factors, plain_equation, apart_factors, apart_equation;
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

BRIDGE(b_factors)
{
    static const uint16_t factors[] = {0, 0, 1, 0x300, 0x301, 0x302, 0x303, 0x304, 0x305, 0x306, 0x307, 0x308};
    const uint32_t all[] = {A(c, 0), A(c, 1), factors[alpha[0] < 12 ? alpha[0] : 2], factors[alpha[1] < 12 ? alpha[1] : 1]};
    cpu_call(bridge_lookup("_glBlendFuncSeparate"), all, 4);
    R32(c, 0);
}

BRIDGE(b_equation)
{
    static const uint16_t ways[] = {0x8006, 0x8006, 0x800a, 0x800b, 0x8007, 0x8008};
    const uint32_t both[] = {A(c, 0), ways[alpha[2] < 6 ? alpha[2] : 1]};
    cpu_call(bridge_lookup("_glBlendEquationSeparate"), both, 2);
    R32(c, 0);
}

BRIDGE(b_alpha_state)
{
    const uint32_t context = gr32(A(c, 0) + CONTEXT), state = A(c, 1), value = state == ALPHA_APART ? A(c, 2) != 0 : A(c, 2), list = gr32(functions);
    uint32_t *held = state == ALPHA_APART ? &apart : &alpha[(state - ALPHA_SOURCE) % 3];
    R32(c, 0);
    if (*held == value || !context || !list) return;
    *held = value;
    if (!apart && state != ALPHA_APART) return;
    if (!plain_factors) {
        plain_factors = gr32(list + BLEND_FACTORS);
        plain_equation = gr32(list + BLEND_EQUATION);
        apart_factors = bridge_callback(b_factors, "Garry's Mod fix: factors for alpha");
        apart_equation = bridge_callback(b_equation, "Garry's Mod fix: a way for alpha");
    }
    gw32(list + BLEND_FACTORS, apart ? apart_factors : plain_factors);
    gw32(list + BLEND_EQUATION, apart ? apart_equation : plain_equation);
    gw8(context + FACTORS_CHANGED, 1);
    gw8(context + EQUATION_CHANGED, 1);
}

static void put_address(uint8_t *code, unsigned at, uint32_t page, uint32_t to)
{
    uint32_t relative = to - (page + at + 4);
    memcpy(code + at, &relative, 4);
}

static void alpha_states(uint32_t function)
{
    /* leal -206(%ebx), %ecx; cmpl $4, %ecx; jae end; pushl 16(%ebp); pushl %ebx; pushl 8(%ebp); calll fix; addl $12, %esp; jmp end */
    uint8_t code[] = {0x8d, 0x8b, 0x32, 0xff, 0xff, 0xff, 0x83, 0xf9, 4, 0x0f, 0x83, 0, 0, 0, 0, 0xff, 0x75, 16, 0x53, 0xff, 0x75, 8,
                      0xe8, 0, 0, 0, 0, 0x83, 0xc4, 12, 0xe9, 0, 0, 0, 0};
    uint8_t leave[] = {0x0f, 0x85, 0, 0, 0, 0};
    if (fixes_code_hash(function + UNKNOWN, UNKNOWN_LENGTH) != UNKNOWN_HASH) return;
    uint32_t page = gmem_map(0, GMEM_PAGE, GPROT_RWX, 0);
    if (!page) return;
    put_address(code, 11, page, function + END);
    put_address(code, 23, page, bridge_callback(b_alpha_state, "Garry's Mod fix: blending alpha apart"));
    put_address(code, 31, page, function + END);
    memcpy(g2h(page), code, sizeof(code));
    gmem_protect(page, GMEM_PAGE, GPROT_R | GPROT_X);
    put_address(leave, 2, function + LEAVES, page);
    if (!fixes_patch(function + LEAVES, leave, sizeof(leave))) s32_debug("game fix: Garry's Mod blends alpha apart");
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
    if (!states) return;
    alpha_states(states);
    if (fixes_code_hash(states + BLENDING, sizeof(any_way)) != BLENDING_HASH) return;
    if (!fixes_patch(states + BLENDING, any_way, sizeof(any_way))) s32_debug("game fix: Garry's Mod blends in every way");
}

const struct game_fix fix_garrys_mod_drawing = {"Garry's Mod (drawing)", "libtogl.dylib", apply};
