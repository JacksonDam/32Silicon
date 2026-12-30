// sdk: 10.6
// framework: AGL
// framework: Carbon
// framework: OpenGL
// One thread draws a surface all the time while another ties textures to it, ties them again and deletes them.
#include <AGL/agl.h>
#include <Carbon/Carbon.h>
#include <OpenGL/glext.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

enum { SIZE = 128, RECT = GL_TEXTURE_RECTANGLE_ARB };

static AGLContext reader, drawn;
static volatile int stop, frames;

static void one_color(int red, int green, int blue)
{
    glClearColor(red / 255.0f, green / 255.0f, blue / 255.0f, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glColor3ub((GLubyte)red, (GLubyte)green, (GLubyte)blue);
    glRectf(-1, -1, 1, 1);
}

static void *draws(void *unused)
{
    aglSetCurrentContext(drawn);
    while (!stop) {
        int gray = 1 + frames % 250;
        one_color(gray, gray, gray);
        aglSwapBuffers(drawn);
        ++frames;
    }
    one_color(255, 128, 0);
    aglSwapBuffers(drawn);
    /* and ends with the context still current */
    return unused;
}

static void tie(void) { aglSurfaceTexture(reader, RECT, GL_RGBA8, drawn); }

static GLuint tied_texture(void)
{
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(RECT, t);
    glTexParameteri(RECT, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(RECT, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    tie();
    return t;
}

/* draws the texture and counts the places that differ from the first */
static int show(GLubyte first[4])
{
    static GLubyte all[SIZE * SIZE][4];
    int differ = 0;
    glClearColor(1, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(RECT);
    glColor3f(1, 1, 1);
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0), glVertex2f(-1, -1);
    glTexCoord2f(SIZE, 0), glVertex2f(1, -1);
    glTexCoord2f(SIZE, SIZE), glVertex2f(1, 1);
    glTexCoord2f(0, SIZE), glVertex2f(-1, 1);
    glEnd();
    glDisable(RECT);
    glReadPixels(0, 0, SIZE, SIZE, GL_RGBA, GL_UNSIGNED_BYTE, all);
    memcpy(first, all[0], 4);
    for (int k = 0; k < SIZE * SIZE; k += 7) differ += memcmp(all[k], first, 4) != 0;
    aglSwapBuffers(reader);
    return differ;
}

static void round_of(int shared, int again)
{
    GLint attributes[] = {AGL_RGBA, AGL_DOUBLEBUFFER, AGL_NONE};
    AGLPixelFormat format = aglChoosePixelFormat(NULL, 0, attributes);
    WindowRef windows[2];
    Rect r = {0, 0, SIZE, SIZE};
    int torn = 0, not_gray = 0;
    GLubyte c[4];
    pthread_t thread;
    for (int k = 0; k < 2; ++k) CreateNewWindow(kPlainWindowClass, 0, &r, &windows[k]);
    reader = aglCreateContext(format, NULL);
    drawn = aglCreateContext(format, shared ? reader : NULL);
    aglSetDrawable(reader, GetWindowPort(windows[0]));
    aglSetDrawable(drawn, GetWindowPort(windows[1]));
    stop = frames = 0;
    pthread_create(&thread, NULL, draws, NULL);
    aglSetCurrentContext(reader);
    GLuint kept = again ? tied_texture() : 0;
    for (int k = 0; k < 250; ++k) {
        GLuint t = again ? 0 : tied_texture();
        if (again) tie();
        torn += show(c) != 0;
        not_gray += c[0] != c[1] || c[1] != c[2];
        if (t) glDeleteTextures(1, &t);
    }
    stop = 1;
    pthread_join(thread, NULL);
    if (!kept) kept = tied_texture();
    int differ = show(c);
    printf("%s contexts, %s: torn %d, not gray %d, at the end %02x%02x%02x %d, errors %d %d\n", shared ? "shared" : "separate",
           again ? "tied again" : "new textures", torn, not_gray, c[0], c[1], c[2], differ, (int)aglGetError(), (int)glGetError());
    aglSetCurrentContext(NULL);
    aglDestroyContext(drawn), aglDestroyContext(reader);
    for (int k = 0; k < 2; ++k) DisposeWindow(windows[k]);
}

int main(void)
{
    for (int k = 0; k < 4; ++k) round_of(k & 1, k >> 1);
    return 0;
}
