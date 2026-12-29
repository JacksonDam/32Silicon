// More textures loaded in one go, and in the middle of a picture, than may wait for the GPU at a time.
#include "gl_offscreen.h"
#include <stdint.h>

enum { COUNT = 48, SIDE = 1024, SMALL = 600, SHOWN = 256 };

static uint32_t texel(int texture, int x, int y) { return 0xff000000u | (uint32_t)(texture * 5) << 16 | (uint32_t)(y / 4) << 8 | (uint32_t)(x / 4); }

static void fill(uint32_t *to, int texture, int w, int h)
{
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) to[y * w + x] = texel(texture, x, y);
}

static void quad(float x0, float y0, float x1, float y1)
{
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0), glVertex2f(x0, y0);
    glTexCoord2f(1, 0), glVertex2f(x1, y0);
    glTexCoord2f(1, 1), glVertex2f(x1, y1);
    glTexCoord2f(0, 1), glVertex2f(x0, y1);
    glEnd();
}

static void loaded_at_once(uint32_t *pixels, uint32_t *back)
{
    GLuint names[COUNT];
    int wrong = 0;
    glGenTextures(COUNT, names);
    for (int k = 0; k < COUNT; ++k) {
        fill(pixels, k, SIDE, SIDE);
        glBindTexture(GL_TEXTURE_2D, names[k]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, SIDE, SIDE, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, pixels);
    }
    memset(pixels, 0, SIDE * SIDE * 4);
    for (int k = 0; k < COUNT; ++k) {
        glBindTexture(GL_TEXTURE_2D, names[k]);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, back);
        fill(pixels, k, SIDE, SIDE);
        wrong += memcmp(back, pixels, SIDE * SIDE * 4) != 0;
    }
    printf("at once: %d wrong, error %x\n", wrong, glGetError());
    glDeleteTextures(COUNT, names);
}

static void loaded_while_drawing(uint32_t *pixels)
{
    GLuint name;
    int wrong = 0;
    glGenTextures(1, &name);
    glBindTexture(GL_TEXTURE_2D, name);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, SMALL, SMALL, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, NULL);
    glClearColor(1, 1, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_TEXTURE_2D);
    glColor3f(1, 1, 1);
    for (int k = 0; k < 40; ++k) {
        for (int n = 0; n < SMALL * SMALL; ++n) pixels[n] = 0xff000000u | (uint32_t)(k * 6 + 1) * 0x10101u;
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, SMALL, SMALL, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, pixels);
        float x = -1 + 2 * (k % 8) / 8.f, y = -1 + 2 * (k / 8) / 8.f;
        quad(x, y, x + .25f, y + .25f);
    }
    glDisable(GL_TEXTURE_2D);
    for (int k = 0; k < 64; ++k) {
        GLubyte p[4];
        glReadPixels(k % 8 * SHOWN / 8 + 2, k / 8 * SHOWN / 8 + 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
        wrong += p[0] != (k < 40 ? k * 6 + 1 : 255);
    }
    printf("while drawing: %d wrong, error %x\n", wrong, glGetError());
    glDeleteTextures(1, &name);
}

int main(void)
{
    uint32_t *pixels = malloc(SIDE * SIDE * 4), *back = malloc(SIDE * SIDE * 4);
    if (!offscreen_open(SHOWN, SHOWN, 0, 0)) return 1;
    loaded_at_once(pixels, back);
    loaded_while_drawing(pixels);
    loaded_at_once(pixels, back);
    offscreen_close();
    return 0;
}
