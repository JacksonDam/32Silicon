// sdk: 10.6
// framework: AGL
// framework: Carbon
// framework: OpenGL
// framework: QuickTime
#include <AGL/agl.h>
#include <Carbon/Carbon.h>
#include <OpenGL/gl.h>
#include <QuickTime/QuickTime.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { W = 32, H = 16, ROW = W * 4 + 32 };

static uint32_t memory[ROW / 4 * H];

static uint32_t at(int x, int row) { return memory[row * (ROW / 4) + x]; }

static int beside(uint32_t value)
{
    for (int y = 0; y < H; ++y)
        for (int x = W; x < ROW / 4; ++x)
            if (at(x, y) != value) return 0;
    return 1;
}

static void part(int x, int y, int w, int h, float r, float g, float b)
{
    glEnable(GL_SCISSOR_TEST);
    glScissor(x, y, w, h);
    glClearColor(r, g, b, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
}

/* red below, blue above, as OpenGL counts */
static void halves(void)
{
    part(0, 0, W, H / 2, 1, 0, 0);
    part(0, H / 2, W, H / 2, 0, 0, 1);
}

static AGLContext context_of(int pixel_size, int doubled)
{
    GLint attributes[] = {AGL_RGBA, AGL_OFFSCREEN, AGL_PIXEL_SIZE, pixel_size, AGL_NONE, AGL_NONE};
    if (doubled) attributes[4] = AGL_DOUBLEBUFFER;
    AGLPixelFormat format = aglChoosePixelFormat(NULL, 0, attributes);
    AGLContext context = format ? aglCreateContext(format, NULL) : NULL;
    if (format) aglDestroyPixelFormat(format);
    return context;
}

int main(void)
{
    AGLContext context = context_of(32, 0);
    memset(memory, 0x55, sizeof(memory));
    printf("context %d, off screen %d", context != NULL, aglSetOffScreen(context, W, H, ROW, memory));
    printf(" current %d\n", aglSetCurrentContext(context));
    printf("before drawing: %08x\n", at(3, 0));

    halves();
    glFinish();
    printf("first row %08x, last row %08x, beside them as before %d\n", at(3, 0), at(3, H - 1), beside(0x55555555));
    unsigned char read[4] = {0};
    glReadPixels(3, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, read);
    printf("read from the lowest line %02x%02x%02x%02x\n", read[0], read[1], read[2], read[3]);

    memset(memory, 0x55, sizeof(memory));
    printf("the same memory again %d", aglSetOffScreen(context, W, H, ROW, memory));
    glReadPixels(3, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, read);
    printf(", its picture %02x%02x%02x%02x\n", read[0], read[1], read[2], read[3]);
    part(0, 0, 4, 4, 0, 1, 0);
    glFinish();
    printf("a corner drawn %08x, the rest %08x %08x\n", at(1, H - 2), at(1, 1), at(W - 1, H - 1));

    halves();
    printf("drawn, then no drawable %d: %08x %08x\n", aglSetDrawable(context, NULL), at(3, 0), at(3, H - 1));
    memset(memory, 0x66, sizeof(memory));
    glFinish();
    printf("nothing new drawn: %08x %08x\n", at(3, 0), at(3, H - 1));

    memset(memory, 0x55, sizeof(memory));
    aglSetOffScreen(context, W, H, ROW, memory);
    printf("no drawable %d, then drawn:", aglSetDrawable(context, NULL));
    printf(" %08x", at(3, 0));
    halves();
    glFinish();
    printf(" %08x %08x\n", at(3, 0), at(3, H - 1));

    uint32_t *block = malloc(ROW * H);
    memset(block, 0x55, ROW * H);
    aglSetOffScreen(context, W, H, ROW, block);
    halves();
    aglSetDrawable(context, NULL);
    printf("a block of the heap %08x %08x", block[3], block[(H - 1) * (ROW / 4) + 3]);
    free(block);
    part(0, 0, W, H, 1, 1, 0);
    glFinish();
    block = malloc(64);
    memset(block, 0x77, 64);
    aglSetCurrentContext(NULL);
    printf(", after it is gone %08x\n", block[3]);
    free(block);
    printf("destroy %d\n", aglDestroyContext(context));

    static uint16_t small[H][W + 8];
    memset(small, 0x55, sizeof(small));
    context = context_of(16, 0);
    printf("16 bit %d", aglSetOffScreen(context, W, H, sizeof(small[0]), small));
    aglSetCurrentContext(context);
    halves();
    glFinish();
    printf(": %04x %04x beside %04x\n", small[0][3] & 0x7fff, small[H - 1][3] & 0x7fff, small[0][W]);
    aglSetCurrentContext(NULL);
    aglDestroyContext(context);

    Rect bounds = {0, 0, H, W};
    GWorldPtr world = NULL, target = NULL;
    printf("worlds %d", (int)QTNewGWorld(&world, k32BGRAPixelFormat, &bounds, NULL, NULL, 0));
    printf(" %d\n", (int)QTNewGWorld(&target, k32BGRAPixelFormat, &bounds, NULL, NULL, 0));
    PixMapHandle from = GetGWorldPixMap(world), into = GetGWorldPixMap(target);
    LockPixels(from);
    LockPixels(into);
    context = context_of(32, 0);
    printf("off screen %d\n", aglSetOffScreen(context, W, H, GetPixRowBytes(from), GetPixBaseAddr(from)));
    aglSetCurrentContext(context);
    halves();
    aglSetDrawable(context, NULL);
    glFinish();
    SetGWorld(target, NULL);
    CopyBits((BitMap *)*from, (BitMap *)*into, &bounds, &bounds, srcCopy, NULL);
    RGBColor top, bottom;
    GetCPixel(3, 0, &top);
    GetCPixel(3, H - 1, &bottom);
    printf("copied: top %04x %04x %04x, bottom %04x %04x %04x\n", top.red, top.green, top.blue, bottom.red, bottom.green, bottom.blue);
    aglSetCurrentContext(NULL);
    aglDestroyContext(context);
    DisposeGWorld(world);
    DisposeGWorld(target);
    printf("error %d\n", aglGetError());
    return 0;
}
