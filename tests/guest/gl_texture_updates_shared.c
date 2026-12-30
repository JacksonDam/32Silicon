#include "gl_offscreen.h"
#include <pthread.h>

/* Textures that one context of a group changes from the program's memory, and that another context then reads, draws with or deletes, in
   the same thread and in a second one, with OpenGL's multithreaded engine in one or both. The program's memory changes right after each
   call. Without glFlush the other context may see some of it late, but nothing may break. */

enum { SIDE = 64, ROUNDS = 40, MOST = 256 };

static CGLContextObj one, two;
static GLuint texture;
static unsigned char memory[MOST * MOST * 4], out[MOST * MOST * 4];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static int turn, flushing, side = SIDE;
static void (*work)(int round);

static void fill(int round)
{
    for (int k = 0; k < side * side * 4; ++k) memory[k] = (unsigned char)(k * 7 + round * 13);
}

static void update(int round)
{
    glBindTexture(GL_TEXTURE_2D, texture);
    for (int y = 0; y < side; y += side / 4) {
        fill(round);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, y, side, side / 4, GL_RGBA, GL_UNSIGNED_BYTE, memory + y * side * 4);
        memset(memory, 0x55, (size_t)(side * side * 4));
    }
    if (flushing) glFlush();
}

static int compare(int round)
{
    fill(round);
    return !memcmp(memory, out, (size_t)(side * side * 4));
}

static int read_back(int round)
{
    glBindTexture(GL_TEXTURE_2D, texture);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, out);
    return compare(round);
}

static int drawn(int round)
{
    glBindTexture(GL_TEXTURE_2D, 0);
    glBindTexture(GL_TEXTURE_2D, texture);
    glEnable(GL_TEXTURE_2D);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glViewport(0, 0, SIDE, SIDE);
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0), glVertex2f(-1, -1);
    glTexCoord2f(1, 0), glVertex2f(1, -1);
    glTexCoord2f(1, 1), glVertex2f(1, 1);
    glTexCoord2f(0, 1), glVertex2f(-1, 1);
    glEnd();
    glReadPixels(0, 0, SIDE, SIDE, GL_RGBA, GL_UNSIGNED_BYTE, out);
    return compare(round);
}

static void image(GLuint name, const void *pixels)
{
    glBindTexture(GL_TEXTURE_2D, name);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, side, side, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
}

/* a texture that the other context deletes after the last update, and whose name it uses again */
static void make(int round)
{
    glGenTextures(1, &texture);
    image(texture, NULL);
    update(round);
    glBindTexture(GL_TEXTURE_2D, 0);
}

static int again(int round)
{
    int right = read_back(round);
    glDeleteTextures(1, &texture);
    fill(round + 1);
    image(texture, memory);
    right &= read_back(round + 1);
    glDeleteTextures(1, &texture);
    return right;
}

static void wait_for(int whose)
{
    pthread_mutex_lock(&lock);
    while (turn != whose) pthread_cond_wait(&changed, &lock);
    pthread_mutex_unlock(&lock);
}

static void pass_to(int whose)
{
    pthread_mutex_lock(&lock);
    turn = whose;
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&lock);
}

static void *worker(void *unused)
{
    CGLSetCurrentContext(one);
    for (int round = 0; round < ROUNDS; ++round) {
        wait_for(1);
        work(round);
        pass_to(0);
    }
    CGLSetCurrentContext(NULL);
    return unused;
}

static void both_ways(const char *what, void (*first)(int), int (*then)(int), int least)
{
    int n = 0;
    work = first;
    for (int round = 0; round < ROUNDS; ++round) {
        CGLSetCurrentContext(one);
        first(round);
        CGLSetCurrentContext(two);
        n += then(round);
    }
    int one_thread = n;
    pthread_t other;
    n = 0;
    pthread_create(&other, NULL, worker, NULL);
    for (int round = 0; round < ROUNDS; ++round) {
        pass_to(1);
        wait_for(0);
        n += then(round);
    }
    pthread_join(other, NULL);
    if (least) printf("  %s: %s in one thread, %s in two\n", what, one_thread >= least ? "right" : "wrong", n >= least ? "right" : "wrong");
    else printf("  %s: done\n", what);
}

int main(void)
{
    if (!offscreen_open(SIDE, SIDE, 0, 0)) return 1;
    one = offscreen_context;
    if (CGLCreateContext(offscreen_format, one, &two)) return 1;
    CGLSetPBuffer(two, offscreen_buffer, 0, 0, 0);
    for (int engines = 1; engines < 3; ++engines) {
        CGLEnable(engines == 1 ? one : two, kCGLCEMPEngine);
        printf("the engine in %s\n", engines == 1 ? "the first context" : "both");
        CGLSetCurrentContext(one);
        glGenTextures(1, &texture);
        image(texture, NULL);
        glFlush();
        flushing = 1;
        both_ways("read after glFlush", update, read_back, ROUNDS);
        both_ways("drawn after glFlush", update, drawn, ROUNDS);
        flushing = 0;
        both_ways("read without it, most of the time", update, read_back, ROUNDS * 9 / 10);
        both_ways("drawn without it", update, drawn, 0);
        CGLSetCurrentContext(one);
        glDeleteTextures(1, &texture);
        both_ways("deleted without it", make, again, 0);
        side = MOST;
        both_ways("larger ones deleted without it", make, again, 0);
        flushing = 1;
        both_ways("larger ones deleted after glFlush", make, again, ROUNDS);
        side = SIDE;
    }
    CGLSetCurrentContext(one);
    printf("error %x", glGetError());
    CGLSetCurrentContext(two);
    printf(", %x\n", glGetError());
    CGLSetCurrentContext(NULL);
    CGLDestroyContext(two);
    offscreen_close();
    return 0;
}
