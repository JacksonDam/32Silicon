// framework: AGL
// framework: Carbon
// framework: OpenGL
// framework: QuickTime
/* A program that draws into a GWorld's memory and copies the picture from there with CopyBits, without glFlush or glFinish. */
#define GL_SILENCE_DEPRECATION
#include <OpenGL/gl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef void *AGLPixelFormat;
typedef void *AGLContext;
typedef struct { int16_t top, left, bottom, right; } QDRect;

extern AGLPixelFormat aglChoosePixelFormat(const void *devices, GLint count, const GLint *attributes);
extern void aglDestroyPixelFormat(AGLPixelFormat format);
extern AGLContext aglCreateContext(AGLPixelFormat format, AGLContext share);
extern GLboolean aglDestroyContext(AGLContext context);
extern GLboolean aglSetCurrentContext(AGLContext context);
extern GLboolean aglSetOffScreen(AGLContext context, GLsizei w, GLsizei h, GLsizei rowbytes, GLvoid *base);
extern GLboolean aglSetDrawable(AGLContext context, void *port);

extern int QTNewGWorldFromPtr(void **world, uint32_t format, const QDRect *bounds, void *colors, void *device, uint32_t flags,
                              void *base, int32_t row_bytes);
extern void DisposeGWorld(void *world);
extern void **GetGWorldPixMap(void *world);
extern unsigned char LockPixels(void **map);
extern void SetGWorld(void *world, void *device);
extern void CopyBits(const void *from, const void *to, const QDRect *source, const QDRect *target, int16_t mode, void *mask);
extern void CopyMask(const void *from, const void *mask, const void *to, const QDRect *source, const QDRect *masked, const QDRect *target);
extern void CopyDeepMask(const void *from, const void *mask, const void *to, const QDRect *source, const QDRect *masked,
                         const QDRect *target, int16_t mode, void *region);

enum { AGL_RGBA = 4, AGL_PIXEL_SIZE = 50, AGL_OFFSCREEN = 53, W = 32, H = 16 };

static uint32_t drawn[W * H], copied[W * H], black[W * H];
static void *from, *into, *mask;

static void part(int y, int h, float r, float g, float b)
{
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, y, W, h);
    glClearColor(r, g, b, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
}

static void copy(const char *what)
{
    QDRect bounds = {0, 0, H, W};
    CopyBits(*GetGWorldPixMap(from), *GetGWorldPixMap(into), &bounds, &bounds, 0, NULL);
    printf("%s: top %06x, bottom %06x\n", what, copied[3] & 0xffffff, copied[(H - 1) * W + 3] & 0xffffff);
}

static void copy_masked(const char *what, int deep)
{
    QDRect bounds = {0, 0, H, W};
    const void *source = *GetGWorldPixMap(from), *masked = *GetGWorldPixMap(mask), *target = *GetGWorldPixMap(into);
    if (deep) CopyDeepMask(source, masked, target, &bounds, &bounds, &bounds, 0, NULL);
    else CopyMask(source, masked, target, &bounds, &bounds, &bounds);
    printf("%s: top %06x, bottom %06x\n", what, copied[3] & 0xffffff, copied[(H - 1) * W + 3] & 0xffffff);
}

int main(void)
{
    QDRect bounds = {0, 0, H, W};
    int a = QTNewGWorldFromPtr(&from, 'BGRA', &bounds, NULL, NULL, 0, drawn, W * 4);
    int b = QTNewGWorldFromPtr(&into, 'BGRA', &bounds, NULL, NULL, 0, copied, W * 4);
    int m = QTNewGWorldFromPtr(&mask, 'BGRA', &bounds, NULL, NULL, 0, black, W * 4);
    printf("worlds %d %d %d\n", a, b, m);
    LockPixels(GetGWorldPixMap(mask));
    LockPixels(GetGWorldPixMap(from));
    LockPixels(GetGWorldPixMap(into));
    SetGWorld(into, NULL);

    GLint attributes[] = {AGL_RGBA, AGL_OFFSCREEN, AGL_PIXEL_SIZE, 32, 0};
    AGLPixelFormat format = aglChoosePixelFormat(NULL, 0, attributes);
    AGLContext context = aglCreateContext(format, NULL);
    aglDestroyPixelFormat(format);
    printf("off screen %d", aglSetOffScreen(context, W, H, W * 4, drawn));
    printf(" current %d\n", aglSetCurrentContext(context));

    part(0, H, 1, 0, 0);
    glFinish();
    copy("red, glFinish");
    part(H / 2, H / 2, 0, 0, 1);
    copy("blue above, no glFinish");
    aglSetDrawable(context, NULL);
    part(0, H / 2, 0, 1, 0);
    copy("no drawable, green below");
    part(0, H / 2, 1, 1, 0);
    copy_masked("CopyMask, yellow below", 0);
    part(0, H / 2, 0, 1, 1);
    copy_masked("CopyDeepMask, cyan below", 1);
    memset(drawn, 0x66, sizeof(drawn));
    copy("nothing new drawn, the memory as it is");

    aglSetCurrentContext(NULL);
    aglDestroyContext(context);
    DisposeGWorld(from);
    DisposeGWorld(into);
    DisposeGWorld(mask);
    return 0;
}
