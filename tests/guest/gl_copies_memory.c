#include "gl_offscreen.h"
#include <mach/mach.h>
#include <pthread.h>

/* A thread that never makes an autorelease pool changes textures, reads them back and copies between buffers for a while, without and
   with OpenGL's multithreaded engine. What that needs on the way is given back: the process doesn't grow by what went through. */

enum { SIDE = 1024, ROUNDS = 400, MOST = 400 };

static unsigned char memory[SIDE * SIDE * 4], out[SIDE * SIDE * 4];

/* what the process takes in all, with what the graphics driver keeps for it; newer than the SDK */
static int megabytes(void)
{
    enum { VM_INFO = 22, FOOTPRINT = 36 };
    natural_t info[256];
    mach_msg_type_number_t count = 256;
    return task_info(mach_task_self(), VM_INFO, (task_info_t)info, &count) ? -1 : (int)(info[FOOTPRINT + 1] << 12 | info[FOOTPRINT] >> 20);
}

static void update(int round)
{
    memset(memory, round, sizeof(memory));
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, SIDE, SIDE, GL_RGBA, GL_UNSIGNED_BYTE, memory);
}

static void read_back(int round)
{
    (void)round;
    glReadPixels(0, 0, SIDE, SIDE, GL_RGBA, GL_UNSIGNED_BYTE, out);
}

static void into_buffer(int round)
{
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 1);
    glReadPixels(0, 0, SIDE, SIDE, GL_RGBA, GL_UNSIGNED_BYTE, (void *)0);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
}

/* the last of several pictures that were read into the same place */
static void last_one(void)
{
    for (int k = 1; k <= 3; ++k) {
        glClearColor(k / 4.0f, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        into_buffer(k);
    }
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 1);
    const unsigned char *seen = glMapBuffer(GL_PIXEL_PACK_BUFFER, GL_READ_ONLY);
    printf("  the last picture: %d\n", seen ? seen[0] : -1);
    glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
}

static void grows(const char *name, void (*work)(int))
{
    for (int k = 0; k < 20; ++k) work(k);
    glFinish();
    int before = megabytes();
    for (int k = 0; k < ROUNDS; ++k) {
        work(k);
        if (k % 10 == 0) glFinish();
    }
    glFinish();
    int more = megabytes() - before;
    printf("  %s: %s, error %x\n", name, more < MOST ? "no growth" : "grows", glGetError());
    fprintf(stderr, "%s: %d MB more\n", name, more);
}

static void *draw(void *engine)
{
    if (!offscreen_open(SIDE, SIDE, 0, 0)) return NULL;
    if (engine) CGLEnable(offscreen_context, kCGLCEMPEngine);
    printf("%s the engine\n", engine ? "with" : "without");
    GLuint texture, buffer, frame;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, SIDE, SIDE, 0, GL_RGBA, GL_UNSIGNED_BYTE, memory);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glGenFramebuffers(1, &frame);
    glBindFramebuffer(GL_FRAMEBUFFER, frame);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    while (glGetError()) {}
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, buffer);
    glBufferData(GL_PIXEL_PACK_BUFFER, sizeof(memory), NULL, GL_STREAM_READ);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    grows("updates", update);
    grows("pictures", read_back);
    grows("pictures into a buffer", into_buffer);
    last_one();
    offscreen_close();
    return NULL;
}

int main(void)
{
    for (int k = 0; k < 2; ++k) {
        pthread_t thread;
        pthread_create(&thread, NULL, draw, k ? &thread : NULL);
        pthread_join(thread, NULL);
    }
    return 0;
}
