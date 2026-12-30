// sdk: 10.6
// framework: AGL
// framework: Carbon
// framework: OpenGL
// One thread draws with a context and lets it go, another one uses and destroys it, and the first goes on with others.
#include <AGL/agl.h>
#include <Carbon/Carbon.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <pthread.h>
#include <stdio.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

static AGLPixelFormat format;

struct surface {
    WindowRef window;
    AGLContext context;
};

static struct surface surface(AGLContext share)
{
    Rect r = {60, 40, 124, 104};
    struct surface s = {NULL, aglCreateContext(format, share)};
    CreateNewWindow(kSimpleWindowClass, 0, &r, &s.window);
    aglSetDrawable(s.context, GetWindowPort(s.window));
    return s;
}

static void on_a_thread(void *(*work)(void *), void *argument)
{
    pthread_t thread;
    pthread_create(&thread, NULL, work, argument);
    pthread_join(thread, NULL);
}

static void quad(void)
{
    glEnable(GL_TEXTURE_RECTANGLE_ARB);
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0), glVertex2f(-1, -1);
    glTexCoord2f(64, 0), glVertex2f(1, -1);
    glTexCoord2f(64, 64), glVertex2f(1, 1);
    glTexCoord2f(0, 64), glVertex2f(-1, 1);
    glEnd();
    glDisable(GL_TEXTURE_RECTANGLE_ARB);
}

static void pixel(const char *what)
{
    GLubyte p[4] = {0};
    glReadPixels(30, 30, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
    printf("%s: %02x%02x%02x, error %x\n", what, p[0], p[1], p[2], glGetError());
}

static void show(struct surface s, float red, float green, float blue)
{
    aglSetCurrentContext(s.context);
    glColor3f(red, green, blue);
    glRectf(-1, -1, 1, 1);
    aglSwapBuffers(s.context);
}

static void tie(struct surface reader, struct surface shown)
{
    GLuint name;
    aglSetCurrentContext(reader.context);
    glGenTextures(1, &name);
    glBindTexture(GL_TEXTURE_RECTANGLE_ARB, name);
    glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    aglSurfaceTexture(reader.context, GL_TEXTURE_RECTANGLE_ARB, GL_RGBA8, shown.context);
    printf("tied, error %d\n", (int)aglGetError());
}

static void *finish_and_destroy(void *context)
{
    aglSetCurrentContext(context);
    pixel("what the first thread drew");
    aglSetCurrentContext(NULL);
    aglDestroyContext(context);
    return NULL;
}

static void *clear_only(void *context)
{
    CGLSetCurrentContext(context);
    glClear(GL_COLOR_BUFFER_BIT);
    CGLSetCurrentContext(NULL);
    CGLDestroyContext(context);
    return NULL;
}

static void *draw_and_leave(void *context)
{
    aglSetCurrentContext(context);
    quad();
    aglSetCurrentContext(NULL);
    return NULL;
}

static void *swap_blue(void *surface)
{
    show(*(struct surface *)surface, 0, 0, 1);
    aglSetCurrentContext(NULL);
    return NULL;
}

static void untied(int round)
{
    CGLPixelFormatAttribute wanted[] = {kCGLPFADoubleBuffer, kCGLPFAColorSize, 24, 0};
    CGLPixelFormatObj f;
    CGLContextObj first, second;
    GLint screens;
    CGLChoosePixelFormat(wanted, &f, &screens);
    CGLCreateContext(f, NULL, &first);
    CGLCreateContext(f, NULL, &second);
    CGLSetCurrentContext(first);
    glClearColor(1, 0, 0, 1);
    CGLSetCurrentContext(NULL);
    on_a_thread(clear_only, first);
    CGLSetCurrentContext(second);
    glClearColor(0, 0, 0, 1);
    printf("round %d, another context: error %x\n", round, glGetError());
    CGLSetCurrentContext(NULL);
    CGLDestroyContext(second);
    CGLDestroyPixelFormat(f);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    GLint wanted[] = {AGL_RGBA, AGL_DOUBLEBUFFER, AGL_NONE};
    format = aglChoosePixelFormat(NULL, 0, wanted);
    untied(1);

    struct surface shown = surface(NULL), kept = surface(shown.context), given = surface(shown.context);
    show(shown, 1, 0, 0);
    tie(kept, shown);
    tie(given, shown);

    quad();
    aglSetCurrentContext(NULL);
    on_a_thread(finish_and_destroy, given.context);
    aglSwapBuffers(shown.context);
    show(shown, 0, 1, 0);
    aglSetCurrentContext(kept.context);
    quad();
    pixel("after the other context is gone");

    quad();
    glFlush();
    aglSetCurrentContext(NULL);
    on_a_thread(swap_blue, &shown);
    aglSetCurrentContext(kept.context);
    pixel("drawn before the swap of a thread");
    quad();
    pixel("drawn after it");

    aglSetCurrentContext(NULL);
    on_a_thread(draw_and_leave, kept.context);
    aglDestroyContext(kept.context);
    show(shown, 1, 1, 0);
    printf("errors %x %d\n", glGetError(), (int)aglGetError());
    aglSetCurrentContext(NULL);
    untied(2);
    aglDestroyContext(shown.context);
    puts("done");
    return 0;
}
