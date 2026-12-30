// sdk: 10.6
// A context whose pixel format asks for antialiasing draws with that many samples, as a framebuffer object with them does.
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <stdio.h>
#include <string.h>

enum { SIZE = 32 };

static void scene(void)
{
    glViewport(0, 0, SIZE, SIZE);
    glClearColor(0, 0, 0.5f, 1);
    glClearDepth(1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glColor3f(1, 1, 1);
    glBegin(GL_TRIANGLES);
    glVertex3f(-0.9f, -0.8f, 0), glVertex3f(0.95f, -0.1f, 0), glVertex3f(-0.2f, 0.85f, 0);
    glEnd();
}

static int between(const GLubyte *p)
{
    int n = 0;
    for (int k = 0; k < SIZE * SIZE; ++k) n += p[4 * k] != 0 && p[4 * k] != 255;
    return n;
}

int main(void)
{
    CGLPixelFormatAttribute wanted[] = {kCGLPFAColorSize, 24, kCGLPFAAlphaSize, 8, kCGLPFADepthSize, 24, kCGLPFAStencilSize, 8, kCGLPFASampleBuffers, 1,
                                        kCGLPFASamples, 4, 0};
    CGLPixelFormatObj format = NULL;
    CGLContextObj context = NULL;
    CGLPBufferObj buffer = NULL;
    GLint n = 0, buffers = 0, samples = 0;
    static GLubyte window[SIZE * SIZE * 4], object[SIZE * SIZE * 4];
    CGLChoosePixelFormat(wanted, &format, &n);
    if (!format || CGLCreateContext(format, NULL, &context)) return printf("no context\n"), 1;
    CGLCreatePBuffer(SIZE, SIZE, GL_TEXTURE_RECTANGLE_EXT, GL_RGBA, 0, &buffer);
    CGLSetPBuffer(context, buffer, 0, 0, 0);
    CGLSetCurrentContext(context);
    glGetIntegerv(GL_SAMPLE_BUFFERS, &buffers), glGetIntegerv(GL_SAMPLES, &samples);
    printf("sample buffers %d samples %d\n", buffers, samples);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);

    scene();
    glReadPixels(0, 0, SIZE, SIZE, GL_RGBA, GL_UNSIGNED_BYTE, window);

    GLuint fb[2], rb[3];
    glGenFramebuffersEXT(2, fb), glGenRenderbuffersEXT(3, rb);
    for (int k = 0; k < 3; ++k) {
        glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, rb[k]);
        glRenderbufferStorageMultisampleEXT(GL_RENDERBUFFER_EXT, k == 2 ? 0 : 4, k == 1 ? GL_DEPTH_COMPONENT24 : GL_RGBA8, SIZE, SIZE);
    }
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fb[0]);
    glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_RENDERBUFFER_EXT, rb[0]);
    glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_DEPTH_ATTACHMENT_EXT, GL_RENDERBUFFER_EXT, rb[1]);
    glGetIntegerv(GL_SAMPLES, &samples);
    printf("framebuffer object samples %d\n", samples);
    scene();
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fb[1]);
    glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_RENDERBUFFER_EXT, rb[2]);
    glGetIntegerv(GL_SAMPLES, &samples);
    printf("plain framebuffer object samples %d\n", samples);
    glBindFramebufferEXT(GL_READ_FRAMEBUFFER_EXT, fb[0]);
    glBlitFramebufferEXT(0, 0, SIZE, SIZE, 0, 0, SIZE, SIZE, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fb[1]);
    glReadPixels(0, 0, SIZE, SIZE, GL_RGBA, GL_UNSIGNED_BYTE, object);
    printf("smooth edge %d, same as the framebuffer object %d\n", between(window) > 20, !memcmp(window, object, sizeof(window)));

    glClearColor(0, 1, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glBindFramebufferEXT(GL_DRAW_FRAMEBUFFER_EXT, 0);
    glBlitFramebufferEXT(0, 0, SIZE, SIZE, 0, 0, SIZE, SIZE, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
    printf("blit into the window error %x\n", glGetError());
    glEnable(GL_SCISSOR_TEST), glScissor(0, 0, 8, 8);
    glClearColor(1, 0, 0, 1), glClear(GL_COLOR_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
    glReadPixels(0, 0, SIZE, SIZE, GL_RGBA, GL_UNSIGNED_BYTE, window);
    const GLubyte *a = window + 4 * (4 * SIZE + 4), *b = window + 4 * (20 * SIZE + 20);
    printf("after a clear in one corner %02x%02x%02x and elsewhere %02x%02x%02x\n", a[0], a[1], a[2], b[0], b[1], b[2]);

    scene();
    GLfloat depth[2] = {-1, -1};
    GLubyte stencil = 9;
    glReadPixels(14, 14, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &depth[0]);
    glReadPixels(31, 31, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &depth[1]);
    glClearStencil(5), glClear(GL_STENCIL_BUFFER_BIT);
    glReadPixels(3, 3, 1, 1, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, &stencil);
    printf("depth in the triangle %.2f beside it %.2f, stencil %d, error %x\n", depth[0], depth[1], stencil, glGetError());
    CGLSetCurrentContext(NULL);
    CGLDestroyContext(context), CGLDestroyPBuffer(buffer), CGLDestroyPixelFormat(format);
    return 0;
}
