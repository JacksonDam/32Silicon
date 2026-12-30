// sdk: 10.6
// The buffers of a context with two of them and an auxiliary one: what is drawn into one is in no other.
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <stdio.h>

static CGLContextObj context;

static void fill(GLenum buffer, int corner, float r, float g, float b)
{
    glDrawBuffer(buffer);
    glClearColor(r, g, b, 1);
    if (corner) glEnable(GL_SCISSOR_TEST), glScissor(0, 0, 8, 8);
    glClear(GL_COLOR_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
}

static void show(const char *when)
{
    static const GLenum buffers[] = {GL_FRONT, GL_BACK, GL_AUX0};
    static const char *const names[] = {"front", "back", "aux"};
    printf("%s:", when);
    for (int k = 0; k < 3; ++k) {
        GLubyte p[2][4] = {{0}};
        glReadBuffer(buffers[k]);
        glReadPixels(2, 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p[0]);
        glReadPixels(12, 12, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p[1]);
        printf(" %s %02x%02x%02x %02x%02x%02x", names[k], p[0][0], p[0][1], p[0][2], p[1][0], p[1][1], p[1][2]);
    }
    printf(" error %x\n", glGetError());
}

static void run(int samples)
{
    CGLPixelFormatAttribute wanted[] = {kCGLPFADoubleBuffer, kCGLPFAColorSize, 24, kCGLPFAAlphaSize, 8, kCGLPFADepthSize, 24, kCGLPFAAuxBuffers, 1,
                                        samples ? kCGLPFASampleBuffers : 0, 1, kCGLPFASamples, samples, 0};
    CGLPixelFormatObj format = NULL;
    CGLPBufferObj buffer = NULL;
    GLint n = 0, aux = 0;
    CGLChoosePixelFormat(wanted, &format, &n);
    if (!format || CGLCreateContext(format, NULL, &context)) return;
    CGLCreatePBuffer(16, 16, GL_TEXTURE_RECTANGLE_EXT, GL_RGBA, 0, &buffer);
    CGLSetPBuffer(context, buffer, 0, 0, 0);
    CGLSetCurrentContext(context);
    glGetIntegerv(GL_AUX_BUFFERS, &aux);
    printf("%d samples, auxiliary buffers %d\n", samples, aux);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glViewport(0, 0, 16, 16);

    fill(GL_AUX0, 0, 0, 1, 1);
    fill(GL_BACK, 0, 1, 0, 0);
    CGLFlushDrawable(context);
    fill(GL_FRONT, 1, 0, 1, 0);
    glFlush();
    fill(GL_BACK, 0, 0, 0, 1);
    show("drawn into the front one");
    CGLFlushDrawable(context);
    fill(GL_BACK, 0, 1, 1, 0);
    show("after the next picture");
    fill(GL_FRONT_AND_BACK, 1, 1, 1, 1);
    fill(GL_AUX0, 1, 1, 0, 1);
    show("aux corner");

    glReadBuffer(GL_AUX0);
    glDrawBuffer(GL_BACK);
    glWindowPos2i(0, 0);
    glCopyPixels(0, 0, 16, 16, GL_COLOR);
    glColor3f(0, 0, 0);
    glRectf(0, 0, 0.99f, 0.99f);
    show("aux copied to the back");
    CGLFlushDrawable(context);
    show("and handed over");
    glDrawBuffer(GL_AUX1), printf("a buffer it does not have: error %x", glGetError());
    glDrawBuffer(GL_BACK_RIGHT), printf(" %x\n", glGetError());
    CGLSetCurrentContext(NULL);
    CGLDestroyContext(context), CGLDestroyPBuffer(buffer), CGLDestroyPixelFormat(format);
}

int main(void)
{
    run(0);
    run(4);
    return 0;
}
