// sdk: 10.6
// framework: AGL
// framework: Carbon
// framework: OpenGL
/* A picture that was not flushed does not go into memory that the program has freed, nor into what has its place now. */
#include <AGL/agl.h>
#include <Carbon/Carbon.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <malloc/malloc.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

enum { W = 32, H = 16, ROW = W * 4, SIZE = ROW * H, PAGES = 8192, TRIES = 8 };

static AGLContext context;
static uint32_t elsewhere[W * H];

static void all(float r, float g, float b)
{
    glClearColor(r, g, b, 1);
    glClear(GL_COLOR_BUFFER_BIT);
}

static void begin(void *pixels, int w, int h)
{
    GLint attributes[] = {AGL_RGBA, AGL_OFFSCREEN, AGL_PIXEL_SIZE, 32, AGL_NONE};
    AGLPixelFormat format = aglChoosePixelFormat(NULL, 0, attributes);
    context = aglCreateContext(format, NULL);
    aglDestroyPixelFormat(format);
    aglSetOffScreen(context, w, h, w * 4, pixels);
    aglSetCurrentContext(context);
    all(1, 0, 0);
    glFinish();
    all(0, 1, 0);
}

static void end(void)
{
    aglSetCurrentContext(NULL);
    if (context) aglDestroyContext(context);
    context = NULL;
}

static char *tries[TRIES];

static void take(size_t size)
{
    for (int k = 0; k < TRIES; ++k) memset(tries[k] = malloc(size), 0x77, size);
}

static int touched(size_t size)
{
    int n = 0;
    for (int k = 0; k < TRIES; ++k) {
        for (size_t i = 0; i < size; ++i) n += tries[k][i] != 0x77;
        free(tries[k]);
    }
    return n;
}

static void leave(int how)
{
    CGLContextObj cgl = NULL;
    aglGetCGLContext(context, (void **)&cgl);
    switch (how) {
    case 0: aglSetDrawable(context, NULL); break;
    case 1: aglSetOffScreen(context, W, H, ROW, elsewhere); break;
    case 2: CGLClearDrawable(cgl); break;
    case 3: aglSetFullScreen(context, 0, 0, 0, 0); break;
    case 4: glFinish(); break;
    case 5: aglDestroyContext(context); context = NULL; break;
    }
}

int main(void)
{
    begin(elsewhere, W, H);
    printf("flushed %08x\n", elsewhere[0]);
    end();
    printf("destroyed %08x\n", elsewhere[0]);
    static const char *const ways[] = {"no drawable", "another memory", "CGLClearDrawable", "full screen", "a flush", "destroyed"};
    for (int how = 0; how < 6; ++how) {
        void *pixels = malloc(SIZE);
        begin(pixels, W, H);
        free(pixels);
        take(SIZE);
        leave(how);
        end();
        printf("freed, then %s: %d bytes touched\n", ways[how], touched(SIZE));
    }

    char *block = malloc(SIZE + 64);
    begin(block + 32, W, H);
    free(block);
    take(SIZE + 64);
    leave(0);
    end();
    printf("a part of a block: %d\n", touched(SIZE + 64));

    void *pixels = malloc(SIZE);
    begin(pixels, W, H);
    leave(0);
    printf("no drawable %08x", *(uint32_t *)pixels);
    free(pixels);
    take(SIZE);
    all(0, 0, 1);
    glFinish();
    end();
    printf(", freed and drawn on: %d\n", touched(SIZE));

    pixels = malloc(SIZE);
    begin(pixels, W, H);
    void *moved = realloc(pixels, SIZE * 40);
    take(SIZE);
    leave(0);
    end();
    printf("moved by realloc: %d\n", touched(SIZE));
    free(moved);

    malloc_zone_t *zone = malloc_create_zone(0, 0);
    begin(malloc_zone_malloc(zone, SIZE), W, H);
    malloc_destroy_zone(zone);
    take(SIZE);
    leave(0);
    end();
    printf("its zone destroyed: %d\n", touched(SIZE));

    pixels = NewPtr(SIZE);
    begin(pixels, W, H);
    DisposePtr(pixels);
    take(SIZE);
    leave(0);
    end();
    printf("DisposePtr: %d\n", touched(SIZE));

    Rect bounds = {0, 0, H, W};
    GWorldPtr world = NULL;
    NewGWorld(&world, 32, &bounds, NULL, NULL, 0);
    LockPixels(GetGWorldPixMap(world));
    begin(GetPixBaseAddr(GetGWorldPixMap(world)), W, H);
    DisposeGWorld(world);
    take(SIZE);
    leave(0);
    end();
    printf("DisposeGWorld: %d\n", touched(SIZE));

    pixels = mmap(NULL, PAGES, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    begin(pixels, W, H);
    mmap(pixels, PAGES, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE | MAP_FIXED, -1, 0);
    leave(0);
    end();
    printf("mapped again: %08x\n", *(uint32_t *)pixels);

    begin(pixels, W, H);
    printf("the same place: %08x", *(uint32_t *)pixels);
    leave(0);
    printf(", no drawable %08x", *(uint32_t *)pixels);
    leave(1);
    all(0, 0, 1);
    leave(5);
    printf(", elsewhere and destroyed %08x\n", elsewhere[0]);
    munmap(pixels, PAGES);

    pixels = malloc(1600 * 1200 * 4);
    begin(pixels, 1600, 1200);
    free(pixels);
    leave(0);
    end();
    printf("a large block freed\n");

    pixels = mmap(NULL, PAGES, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    begin(pixels, W, H);
    munmap(pixels, PAGES);
    leave(0);
    end();
    printf("munmap\n");
    return 0;
}
