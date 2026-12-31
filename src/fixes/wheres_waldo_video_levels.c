#include "fixes.h"

#include "../bridge/bridge.h"
#include "../gmem.h"
#include "../loader/loader.h"
#include "../log.h"

#include <stdlib.h>

/* Where's Waldo? The Fantastic Journey, the game executable; only with S32_VIDEO_LEVELS=1.

   The game's videos are Theora, where black is 16 and white is 235. The game stretches that range by 255 / 219 but doesn't
   subtract the 16 first, so everything is 19 too bright: the black behind the Ludia logo is dark grey, and light colours
   are washed out.

   The fix replaces the call that converts a frame of a video with half as many chroma samples each way, which all of them
   are, with one that subtracts it. */

enum { CONVERT = 0x230ad2, LENGTH = 0x3e, HASH = 0xd29ce592u, CALL = 0x39 };

static uint8_t level(int32_t value)
{
    value = (value + 0x8000) >> 16;
    return value < 0 ? 0 : value > 255 ? 255 : (uint8_t)value;
}

/* this, width, height, luma row, chroma row, luma, blue chroma, red chroma, picture, picture row; the picture's first row
   is the video's last */
BRIDGE(b_convert)
{
    int32_t width = (int32_t)A(c, 1), height = (int32_t)A(c, 2);
    for (int32_t y = 0; y < height; ++y) {
        const uint8_t *luma = g2h(A(c, 5) + (uint32_t)y * A(c, 3));
        const uint8_t *blue = g2h(A(c, 6) + (uint32_t)(y / 2) * A(c, 4)), *red = g2h(A(c, 7) + (uint32_t)(y / 2) * A(c, 4));
        uint8_t *out = g2h(A(c, 8) + (uint32_t)(height - 1 - y) * A(c, 9));
        for (int32_t x = 0; x < width; ++x, out += 4) {
            int32_t light = (luma[x] - 16) * 76309, b = blue[x / 2] - 128, r = red[x / 2] - 128;
            out[0] = level(light + b * 132201);
            out[1] = level(light - b * 25675 - r * 53279);
            out[2] = level(light + r * 104597);
            out[3] = 255;
        }
    }
}

static void apply(struct gimage *image)
{
    const char *setting = getenv("S32_VIDEO_LEVELS");
    uint32_t code = CONVERT + image->slide;
    if (!setting || atoi(setting) != 1 || fixes_code_hash(code, LENGTH) != HASH) return;
    if (fixes_call(code + CALL, bridge_callback(b_convert, "Where's Waldo fix: video levels")) == 0)
        s32_debug("game fix: Where's Waldo's videos have their own black and white");
}

const struct game_fix fix_wheres_waldo_video_levels = {"Where's Waldo? The Fantastic Journey",
                                                       "Where's Waldo?\xe2\x84\xa2 The Fantastic Journey", apply};
