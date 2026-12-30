// framework: OpenGL
// A context draws into textures that another context, on another thread, deletes or gives another size.
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

enum { DELETED, GROWN, SHRUNK };
static CGLContextObj contexts[2];
static GLuint texture;
static int way;

static void *other(void *unused)
{
    static unsigned char blue[128 * 128 * 4];
    int size = way == GROWN ? 128 : 16;
    for (int k = 0; k < 128 * 128; ++k) blue[4 * k + 2] = blue[4 * k + 3] = 255;
    CGLSetCurrentContext(contexts[1]);
    if (way == DELETED) glDeleteTextures(1, &texture);
    else {
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, size, size, 0, GL_RGBA, GL_UNSIGNED_BYTE, blue);
    }
    glFlush();
    CGLSetCurrentContext(NULL);
    return unused;
}

static int looks(int at, int r, int g, int b)
{
    unsigned char p[4] = {0};
    glReadPixels(at, at, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
    return p[0] == r && p[1] == g && p[2] == b;
}

static GLuint image(void)
{
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glBindTexture(GL_TEXTURE_2D, 0);
    return t;
}

int main(void)
{
    static const CGLPixelFormatAttribute list[] = {kCGLPFAAccelerated, kCGLPFAColorSize, (CGLPixelFormatAttribute)24, (CGLPixelFormatAttribute)0};
    static const char *const names[] = {"deleted", "grown", "shrunk"};
    CGLPixelFormatObj format;
    GLint n;
    GLuint frame, last;
    int good[3] = {0};
    CGLChoosePixelFormat(list, &format, &n);
    CGLCreateContext(format, NULL, &contexts[0]);
    CGLCreateContext(format, contexts[0], &contexts[1]);
    CGLSetCurrentContext(contexts[0]);
    last = image();
    glGenFramebuffersEXT(1, &frame);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, frame);
    glClearColor(1, 0, 0, 1);
    for (int k = 0; k < 30; ++k) {
        pthread_t thread;
        way = k % 3;
        texture = image();
        glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, texture, 0);
        glViewport(0, 0, 64, 64);
        if (k & 1) glRectf(-1, -1, 1, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        if (way == DELETED) glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, 0, 0);
        else glFlush();
        pthread_create(&thread, NULL, other, NULL);
        pthread_join(thread, NULL);
        int end = way == DELETED ? 60 : way == GROWN ? 125 : 13, ok = 1;
        glBindTexture(GL_TEXTURE_2D, way == DELETED ? last : texture);
        glBindTexture(GL_TEXTURE_2D, 0);
        glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, way == DELETED ? last : texture, 0);
        glViewport(0, 0, end + 3, end + 3);
        if (way != DELETED) ok = looks(end, 0, 0, 255);
        glColor3f(0, 1, 0);
        glRectf(-1, -1, 1, 1);
        good[way] += ok && looks(end, 0, 255, 0) && !glGetError();
        glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, last, 0);
        if (way != DELETED) glDeleteTextures(1, &texture);
    }
    for (int k = 0; k < 3; ++k) printf("%s by another context: %d of 10 good\n", names[k], good[k]);
    return 0;
}
