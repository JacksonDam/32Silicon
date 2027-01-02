#include "gl_offscreen.h"
#include <pthread.h>

/* A thread that only loads: it makes textures in a context of its group, never draws and never calls glFlush, and waits for more work.
   The other context draws with them at once, as in Call of Duty 4. */

enum { SIDE = 8 };

static CGLContextObj loader;
static GLuint names[8];
static unsigned made;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static int turn;

static const unsigned char *plain(int r, int g, int b)
{
    static unsigned char pixels[SIDE * SIDE * SIDE * 4];
    for (int k = 0; k < SIDE * SIDE * SIDE; ++k) {
        pixels[4 * k] = (unsigned char)r;
        pixels[4 * k + 1] = (unsigned char)g;
        pixels[4 * k + 2] = (unsigned char)b;
        pixels[4 * k + 3] = 255;
    }
    return pixels;
}

static void next(GLenum target, GLenum filter)
{
    glGenTextures(1, &names[made]);
    glBindTexture(target, names[made++]);
    glTexParameteri(target, GL_TEXTURE_MIN_FILTER, (GLint)filter);
    glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
}

static void image(GLenum target, int level, int side, const void *pixels)
{
    glTexImage2D(target, level, GL_RGBA8, side, side, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
}

static void load(int round)
{
    int c = 100 + 50 * round;
    made = 0;
    next(GL_TEXTURE_2D, GL_NEAREST);
    image(GL_TEXTURE_2D, 0, 1, NULL);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, plain(c, 1, 2));
    next(GL_TEXTURE_2D, GL_NEAREST);
    image(GL_TEXTURE_2D, 0, SIDE, plain(c, 3, 4));
    next(GL_TEXTURE_2D, GL_NEAREST_MIPMAP_NEAREST);
    for (int l = 0; l < 4; ++l) image(GL_TEXTURE_2D, l, SIDE >> l, plain(c, 5, 10 * l));
    next(GL_TEXTURE_2D, GL_NEAREST_MIPMAP_NEAREST);
    image(GL_TEXTURE_2D, 0, SIDE, plain(c, 7, 8));
    glGenerateMipmapEXT(GL_TEXTURE_2D);
    next(GL_TEXTURE_2D, GL_NEAREST);
    static const unsigned char blocks[] = {0x00, 0xf8, 0x00, 0xf8, 0, 0, 0, 0, 0xe0, 0x07, 0xe0, 0x07, 0, 0, 0, 0};
    glCompressedTexImage2DARB(GL_TEXTURE_2D, 0, GL_COMPRESSED_RGBA_S3TC_DXT1_EXT, 4, 4, 0, 8, blocks + 8 * round);
    next(GL_TEXTURE_CUBE_MAP, GL_NEAREST);
    for (GLenum f = 0; f < 6; ++f) image(GL_TEXTURE_CUBE_MAP_POSITIVE_X + f, 0, SIDE, plain(c, 9, 10));
    next(GL_TEXTURE_3D, GL_NEAREST);
    glTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA8, SIDE, SIDE, SIDE, 0, GL_RGBA, GL_UNSIGNED_BYTE, plain(c, 11, 12));
}

static void pass_to(int whose)
{
    pthread_mutex_lock(&lock);
    turn = whose;
    pthread_cond_broadcast(&changed);
    while (turn == whose) pthread_cond_wait(&changed, &lock);
    pthread_mutex_unlock(&lock);
}

static void *loads(void *unused)
{
    CGLSetCurrentContext(loader);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    pthread_mutex_lock(&lock);
    for (int round = 0; round < 2; ++round) {
        while (turn != 1) pthread_cond_wait(&changed, &lock);
        load(round);
        turn = 0;
        pthread_cond_broadcast(&changed);
    }
    while (turn != 1) pthread_cond_wait(&changed, &lock);
    printf("error %x\n", glGetError());
    CGLSetCurrentContext(NULL);
    turn = 0;
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&lock);
    return unused;
}

static void show(const char *what)
{
    unsigned char p[4];
    glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
    printf("  %s %d %d %d %d\n", what, p[0], p[1], p[2], p[3]);
}

static void draw(const char *what, GLenum target, unsigned k, int side)
{
    glViewport(0, 0, side, side);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(target);
    glBindTexture(target, names[k]);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glBegin(GL_QUADS);
    for (int c = 0; c < 4; ++c) {
        GLfloat x = c == 1 || c == 2, y = c > 1;
        if (target == GL_TEXTURE_CUBE_MAP) glTexCoord3f(1, x - 0.5f, y - 0.5f);
        else glTexCoord3f(x, y, 0.5f);
        glVertex2f(2 * x - 1, 2 * y - 1);
    }
    glEnd();
    glDisable(target);
    show(what);
}

int main(void)
{
    pthread_t thread;
    if (!offscreen_open(SIDE, SIDE, 0, 0) || CGLCreateContext(offscreen_format, offscreen_context, &loader)) return 1;
    pthread_create(&thread, NULL, loads, NULL);
    for (int round = 0; round < 2; ++round) {
        pass_to(1);
        printf("round %d\n", round);
        draw("one pixel", GL_TEXTURE_2D, 0, SIDE);
        draw("one level", GL_TEXTURE_2D, 1, SIDE);
        draw("level 0", GL_TEXTURE_2D, 2, SIDE);
        draw("level 1", GL_TEXTURE_2D, 2, SIDE / 2);
        draw("level 2", GL_TEXTURE_2D, 2, SIDE / 4);
        draw("level 3", GL_TEXTURE_2D, 2, SIDE / 8);
        draw("generated level 0", GL_TEXTURE_2D, 3, SIDE);
        draw("generated level 2", GL_TEXTURE_2D, 3, SIDE / 4);
        draw("compressed", GL_TEXTURE_2D, 4, SIDE);
        draw("cube", GL_TEXTURE_CUBE_MAP, 5, SIDE);
        draw("3d", GL_TEXTURE_3D, 6, SIDE);
        glFlush();
        CGLFlushDrawable(offscreen_context);
    }
    printf("error %x\n", glGetError());
    pass_to(1);
    pthread_join(thread, NULL);
    CGLDestroyContext(loader);
    offscreen_close();
    return 0;
}
