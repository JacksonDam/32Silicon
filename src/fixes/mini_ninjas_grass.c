#include "fixes.h"

#include <math.h>
#include <string.h>

#include "../bridge/bridge.h"
#include "../cpu/cpu.h"
#include "../gmem.h"
#include "../loader/loader.h"
#include "../log.h"

#pragma STDC FP_CONTRACT OFF

/* Mini Ninjas, the game executable.

   The game turns every leaf and blade of grass to the camera itself, on its main thread, with two to five sines for each, and
   sorts them by depth: a fifth of a frame in a full level. This does the same sums as native code, in place of the loop
   that writes the corners. The names are those of the game's stack frame and of its description of a kind of plant. */

enum { LOOP = 0x118fc0, AFTER = 0x11930a, LOOP_LENGTH = AFTER - LOOP,  CORNERS = 0x8ee3a0, EDGES = 0x8ee400, EDGES_TURNED = 0x8ee420 };
static const uint32_t LOOP_HASH = 0xeaaf7132;
enum { DEPTHS = 256, IN_CHUNK = 7, CHUNK = 16, PLANT = 28, CORNER = 28 };

static uint32_t slide;

struct pusher { /* something that bends the plants near it */
    float at[4], across, radius, strength, rest;
};

static inline float f32(const uint8_t *at) { float v; memcpy(&v, at, 4); return v; }
static inline uint32_t u32(const uint8_t *at) { uint32_t v; memcpy(&v, at, 4); return v; }
static inline uint16_t u16(const uint8_t *at) { uint16_t v; memcpy(&v, at, 2); return v; }

static size_t draw_plants(uint32_t ebp, uint8_t *out)
{
    static const float turn = 6.2831854820251465f;
    const uint8_t *frame = g2h(ebp), *kind = g2h(u32(frame - 0x4778)), *depths = frame - 0x880, *chunks = frame - 0x4700;
    const uint8_t *plants = g2h(u32(frame - 0x476c)), *looks = g2h(u32(frame - 0x4770)), *colours = g2h(u32(frame - 0x4774));
    const uint8_t *places = g2h(u32(frame - 0x47c0)), *near = frame - 0x80;
    const struct pusher *pushers = (const struct pusher *)g2h(u32(frame - 0x4758));
    int npushers = (int)u32(frame - 0x20);
    float time = f32(frame - 0x474c), pushed_time = f32(frame - 0x4748), roll_time = f32(frame - 0x4750);
    float speed_x = f32(frame - 0x47a8), speed_y = f32(frame - 0x479c), across = f32(frame - 0x4764), mirrored = f32(frame - 0x47bc);
    float sway_x = f32(kind + 0x7c), sway_y = f32(kind + 0x80), roll = f32(kind + 0x70), spin = f32(kind + 0x88), spread = f32(kind + 0x84);
    int moves = kind[0x6a], stands = kind[0x6c], rocks = kind[0x6d], bends = kind[0x6e];
    const uint8_t *corners = g2h(CORNERS + slide + 32u * (uint32_t)stands), *edges[] = {g2h(EDGES_TURNED + slide), g2h(EDGES + slide)};
    uint8_t *start = out;
    for (int depth = DEPTHS - 1; depth >= 0; --depth) {
        const uint8_t *d = depths + 8 * depth;
        unsigned count = u16(d), chunk = u16(d + 2), slot = 0;
        if (!count) continue;
        for (unsigned k = 0; k < count; ++k) {
            if (slot >= IN_CHUNK) slot = 0;
            const uint8_t *c = chunks + CHUNK * chunk;
            unsigned plant = u16(c + 2 * slot);
            if (slot >= IN_CHUNK - 1) chunk = u16(c + 2 * IN_CHUNK);
            ++slot;
            const uint8_t *p = plants + PLANT * plant, *at = places + 12 * plant;
            float x = f32(at), y = f32(at + 4), z = f32(at + 8), dx = 0, dy = 0, angle = 0, size = f32(p + 16);
            if (moves) {
                float own = (float)(int8_t)p[0], part = (own + 128.0f) * 0.003921568859368563f, pace = 0.5f + part;
                float own_x = own * 0.03730641305446625f, own_y = own * 0.02258019894361496f, t = time * pace;
                dx = (float)((double)sway_x * sin((double)(speed_x * t * turn + own_x)));
                dy = (float)((double)sway_y * sin((double)(t * speed_y * turn + own_y)));
                if (bends) {
                    float push = 0;
                    for (int n = 0; n < npushers; ++n) {
                        float ax = x - f32(near + 12 * n), ay = (y - f32(near + 12 * n + 4)) * 0.5f, az = z - f32(near + 12 * n + 8);
                        float far = ((ax * ax + ay * ay) + az * az - pushers[n].radius) * pushers[n].across, here;
                        here = far > 0 ? far >= 1.0f ? 0 : 1.0f - far : 1.0f;
                        here *= pushers[n].strength;
                        if (!(push > here)) push = here;
                    }
                    if (npushers > 0 && push != 0) {
                        float pt = pace * pushed_time;
                        float bx = (float)((double)(8.0f * sway_x) * sin((double)(speed_x * pt * turn + own_x)));
                        float by = (float)((double)(8.0f * sway_y) * sin((double)(pt * speed_y * turn + own_y)));
                        float more_x = (bx - dx) * push, more_y = (by - dy) * push;
                        dx = more_x + dx;
                        dy = more_y + dy;
                    }
                }
                if (rocks)
                    angle = (float)((double)roll * sin((double)(turn * (roll_time * ((own + 128.0f) * 0.0009803922148421407f - 0.5f + 1.0f)))));
                else
                    angle = (plant & 1 ? turn : -turn) * (((spin + spin) * (part - 0.5f) + 1.0f) * roll_time);
            }
            if (!stands) dy -= size;
            else if (stands == 1) dy += size;
            unsigned look = looks[plant], picture = look & 3;
            float vary = (float)((int)(look >> 3) - 16) * 0.0625f, s, co;
            size *= vary * f32(kind + 0x8c + 4 * picture) + 1.0f;
            angle = vary * spread + f32(p + 24) + angle;
            __sincosf(angle, &s, &co);
            float ys = s, yc = co, left = (float)(int)picture * across;
            if (!(mirrored >= 0)) ys = -s, yc = -co;
            const uint8_t *e = edges[look >> 2 & 1], *colour = colours + 16 * plant;
            for (int n = 0; n < 4; ++n, out += CORNER) {
                float cx = size * f32(corners + 8 * n), cy = size * f32(corners + 8 * n + 4);
                float v[7] = {co * cx + -s * cy + x + dx, cx * ys + cy * yc + y + dy, z, 0, 0, across * f32(e + 8 * n) + left, f32(e + 8 * n + 4)};
                memcpy(&v[3], colour + 4 * n, 4);
                memcpy(&v[4], &depth, 4);
                memcpy(out, v, CORNER);
            }
        }
    }
    return (size_t)(out - start);
}

BRIDGE(b_plants)
{
    draw_plants(A(c, 0), g2h(gr32(A(c, 0) - 0x4754)));
}

static void apply(struct gimage *image)
{
    static const uint8_t pass[] = {0x89, 0x2c, 0x24}; /* movl %ebp, (%esp) */
    slide = image->slide;
    uint32_t loop = LOOP + slide;
    if (!gmem_is_mapped(loop, LOOP_LENGTH) || fixes_code_hash(loop, LOOP_LENGTH) != LOOP_HASH) return;
    fixes_patch(loop, pass, sizeof(pass));
    fixes_call(loop + 3, bridge_callback(b_plants, "Mini Ninjas: the plants"));
    fixes_jump(loop + 8, AFTER + slide);
    s32_debug("game fix: Mini Ninjas draws its plants with native code");
}

const struct game_fix fix_mini_ninjas_grass = {"Mini Ninjas", "Mini Ninjas", apply};
