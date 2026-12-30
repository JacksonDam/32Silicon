#include "gl_offscreen.h"

/* glTexSubImage2D from the program's memory, which is filled with something else as soon as the call returns. The pixels lie
   there in every way that glPixelStore can tell. */

enum { SIDE = 512, SPACE = 4 << 20 };

static unsigned char *memory;

static unsigned char value(int x, int y, int k, int seed) { return (unsigned char)(x * 7 + y * 13 + k * 31 + seed * 17 + 1); }

struct store {
    int alignment, row, rows, pixels, images, swap;
};

static void store(struct store s)
{
    glPixelStorei(GL_UNPACK_ALIGNMENT, s.alignment);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, s.row);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, s.rows);
    glPixelStoref(GL_UNPACK_SKIP_PIXELS, s.pixels);
    glPixelStorei(GL_UNPACK_SKIP_IMAGES, s.images);
    glPixelStorei(GL_UNPACK_SWAP_BYTES, s.swap);
}

static void fill(struct store s, int w, int h, int texel, int seed)
{
    int row = ((s.row ? s.row : w) * texel + s.alignment - 1) / s.alignment * s.alignment;
    memset(memory, 0xee, SPACE);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            for (int k = 0; k < texel; ++k) memory[(y + s.rows + s.images * h) * row + (x + s.pixels) * texel + (s.swap ? 3 - k : k)] = value(x, y, k, seed);
}

/* how many of the texels at x, y are not as they were filled */
static int wrong(int x0, int y0, int w, int h, int texel, int seed)
{
    static unsigned char out[SIDE * SIDE * 4];
    int n = 0;
    glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, out);
    glPopClientAttrib();
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            for (int k = 0; k < texel; ++k) n += out[((y + y0) * SIDE + x + x0) * 4 + k] != value(x, y, k, seed);
    return n;
}

static void update(const char *what, struct store s, int w, int h, int texel)
{
    static int seed;
    int bad = 0;
    store(s);
    for (int k = 0; k < 20; ++k) {
        int x = k % 3 * 5, y = k % 4 * 3;
        fill(s, w, h, texel, ++seed);
        glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, w, h, texel == 4 ? GL_RGBA : texel == 3 ? GL_RGB : GL_RED,
                        s.swap ? GL_UNSIGNED_INT_8_8_8_8_REV : GL_UNSIGNED_BYTE, memory);
        memset(memory, 0x55, SPACE);
        bad += wrong(x, y, w, h, texel, seed);
    }
    printf("%s: %d wrong\n", what, bad);
}

int main(void)
{
    if (!offscreen_open(64, 64, 0, 0)) return 1;
    memory = malloc(SPACE);
    GLuint texture, buffer;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, SIDE, SIDE, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);

    update("small", (struct store){4, 0, 0, 0, 0, 0}, 16, 16, 4);
    update("a row", (struct store){1, 0, 0, 0, 0, 0}, 200, 1, 4);
    update("one texel", (struct store){8, 0, 0, 0, 0, 0}, 1, 1, 4);
    update("rows of 3 bytes a texel, 4 aligned", (struct store){4, 0, 0, 0, 0, 0}, 13, 9, 3);
    update("rows of 1 byte a texel, 8 aligned", (struct store){8, 0, 0, 0, 0, 0}, 13, 9, 1);
    update("long rows", (struct store){4, 100, 0, 0, 0, 0}, 20, 30, 4);
    update("skipped rows and texels", (struct store){2, 77, 5, 9, 0, 0}, 21, 11, 3);
    update("swapped bytes", (struct store){4, 0, 2, 0, 0, 1}, 16, 16, 4);
    update("256 KB", (struct store){4, 0, 0, 0, 0, 0}, 256, 256, 4);
    update("a little more", (struct store){4, 0, 0, 1, 0, 0}, 256, 257, 4);
    update("large", (struct store){4, 0, 0, 0, 0, 0}, 480, 480, 4);

    struct store plain = {4, 0, 0, 0, 0, 0}, other = {1, 64, 3, 2, 0, 0};
    store(plain);
    glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);
    store(other);
    glPopClientAttrib();
    fill(plain, 15, 15, 3, 200);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 15, 15, GL_RGB, GL_UNSIGNED_BYTE, memory);
    memset(memory, 0x55, SPACE);
    printf("after glPopClientAttrib: %d wrong\n", wrong(0, 0, 15, 15, 3, 200));

    fill(plain, 32, 32, 4, 201);
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, buffer);
    glBufferData(GL_PIXEL_UNPACK_BUFFER, 32 * 32 * 4 + 64, NULL, GL_STREAM_DRAW);
    glBufferSubData(GL_PIXEL_UNPACK_BUFFER, 64, 32 * 32 * 4, memory);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 32, 32, GL_RGBA, GL_UNSIGNED_BYTE, (void *)64);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    int bad = wrong(0, 0, 32, 32, 4, 201);
    fill(plain, 32, 32, 4, 202);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 32, 32, GL_RGBA, GL_UNSIGNED_BYTE, memory);
    memset(memory, 0x55, SPACE);
    printf("from a buffer, then from memory: %d, %d wrong\n", bad, wrong(0, 0, 32, 32, 4, 202));

    fill(plain, 32, 32, 4, 203);
    glNewList(1, GL_COMPILE);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 32, 32, GL_RGBA, GL_UNSIGNED_BYTE, memory);
    glEndList();
    memset(memory, 0x55, SPACE);
    glCallList(1);
    printf("in a display list: %d wrong\n", wrong(0, 0, 32, 32, 4, 203));

    printf("error %x", glGetError());
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, GL_RGBA, GL_UNSIGNED_BYTE, memory);
    printf(", nothing to update %x", glGetError());
    glTexSubImage2D(GL_TEXTURE_2D, 99, 0, 0, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, memory);
    printf(", no such level %s\n", glGetError() ? "refused" : "taken");
    offscreen_close();
    return 0;
}
