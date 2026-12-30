#include "gl_offscreen.h"
#include <pthread.h>

/* Textures that one context of a group changes from the program's memory, and that another context then reads, draws with or deletes, in
   the same thread and in a second one, with OpenGL's multithreaded engine in one or both. The program's memory changes right after each
   call. Without glFlush the other context may see some of it late, but nothing may break. The other context binds the texture again
   before it uses it, or has it bound all the time. */

enum { SIDE = 64, ROUNDS = 24, MOST = 256 };

static CGLContextObj one, two;
static GLuint texture;
static unsigned char memory[MOST * MOST * 4], out[MOST * MOST * 4];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static int turn, flushing, threads, side = SIDE;
static void (*work)(int round);

static void fill_rows(int round, int y, int rows)
{
    for (int k = y * side * 4; k < (y + rows) * side * 4; ++k) memory[k] = (unsigned char)(k * 7 + round * 13);
}

static void fill(int round) { fill_rows(round, 0, side); }

static void update(int round)
{
    glBindTexture(GL_TEXTURE_2D, texture);
    for (int y = 0; y < side; y += side / 4) {
        fill_rows(round, y, side / 4);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, y, side, side / 4, GL_RGBA, GL_UNSIGNED_BYTE, memory + y * side * 4);
        memset(memory + y * side * 4, 0x55, (size_t)(side * side));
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

static int draw(int round)
{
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

static int drawn(int round)
{
    glBindTexture(GL_TEXTURE_2D, 0);
    glBindTexture(GL_TEXTURE_2D, texture);
    return draw(round);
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

enum { MINE, WORK, FINISH, DONE };

static void wait_for_mine(void)
{
    pthread_mutex_lock(&lock);
    while (turn != MINE) pthread_cond_wait(&changed, &lock);
    pthread_mutex_unlock(&lock);
}

static int next_turn(void)
{
    pthread_mutex_lock(&lock);
    while (turn == MINE) pthread_cond_wait(&changed, &lock);
    int whose = turn;
    pthread_mutex_unlock(&lock);
    return whose;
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
    for (int round = 0, what; (what = next_turn()) != DONE;) {
        if (what == WORK) work(round++);
        else glFinish();
        pass_to(MINE);
    }
    CGLSetCurrentContext(NULL);
    return unused;
}

/* the first context finishes all it was told to do */
static void settle(void)
{
    if (threads == 2) {
        pass_to(FINISH);
        wait_for_mine();
        return;
    }
    CGLSetCurrentContext(one);
    glFinish();
    CGLSetCurrentContext(two);
}

static int still_bound_read(int round)
{
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, out);
    return compare(round);
}

/* The other context's change comes last, so it is what stays. */
static int still_bound_updated(int round)
{
    fill(round + 1);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, side, side, GL_RGBA, GL_UNSIGNED_BYTE, memory);
    settle();
    return still_bound_read(round + 1);
}

static int still_bound_defined(int round)
{
    fill(round + 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, side / 2, side / 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, memory);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, side, side, 0, GL_RGBA, GL_UNSIGNED_BYTE, memory);
    settle();
    return still_bound_read(round + 1);
}

static int still_bound_copied(int round)
{
    int right = round >= 0;
    glCopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 0, 0, SIDE / 2, SIDE / 2, 0);
    glCopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 0, 0, SIDE, SIDE, 0);
    settle();
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, out);
    for (int k = 0; k < SIDE * SIDE * 4; ++k) right &= out[k] == (k % 4 == 0 || k % 4 == 2 ? 255 : 0);
    return right;
}

/* the picture gets another size each time, and many updates */
static void resize(int round)
{
    side = round % 2 ? MOST : MOST / 2;
    image(texture, NULL);
    for (int k = 0; k < 8; ++k) {
        memset(memory, round + k, (size_t)(side * side * 4));
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, side, side, GL_BGRA, GL_UNSIGNED_BYTE, memory);
    }
}

static void both_ways(const char *what, void (*first)(int), int (*then)(int), int least)
{
    int n = 0;
    threads = 1;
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
    threads = 2;
    pthread_create(&other, NULL, worker, NULL);
    for (int round = 0; round < ROUNDS; ++round) {
        pass_to(WORK);
        wait_for_mine();
        n += then(round);
    }
    pass_to(DONE);
    pthread_join(other, NULL);
    turn = MINE;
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
        CGLSetCurrentContext(two);
        glBindTexture(GL_TEXTURE_2D, texture);
        both_ways("still bound and read, most of the time", update, still_bound_read, ROUNDS * 9 / 10);
        both_ways("still bound and updated", update, still_bound_updated, ROUNDS);
        both_ways("still bound and defined again", update, still_bound_defined, ROUNDS);
        both_ways("still bound and drawn", update, draw, 0);
        both_ways("another size, still bound and drawn", resize, draw, 0);
        both_ways("another size, still bound and defined again", resize, still_bound_defined, ROUNDS);
        glClearColor(1, 0, 1, 0);
        glClear(GL_COLOR_BUFFER_BIT);
        both_ways("another size, still bound and copied", resize, still_bound_copied, ROUNDS);
        side = SIDE;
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
