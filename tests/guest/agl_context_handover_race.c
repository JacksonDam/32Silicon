// sdk: 10.6
// framework: AGL
// framework: Carbon
// framework: OpenGL
// Contexts drawn with by the first thread, then used up by a second one while the first goes on with others.
#include <AGL/agl.h>
#include <Carbon/Carbon.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <pthread.h>
#include <stdio.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

enum { ROUNDS = 60, WINDOWS = 4 };

static AGLPixelFormat format;
static AGLContext given;
static int done, used, wrong;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;

static AGLContext context(WindowRef *window, AGLContext share)
{
    Rect r = {60, 40, 124, 104};
    AGLContext c = aglCreateContext(format, share);
    if (!*window) CreateNewWindow(kSimpleWindowClass, 0, &r, window);
    aglSetDrawable(c, GetWindowPort(*window));
    return c;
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
}

static void give(AGLContext c)
{
    pthread_mutex_lock(&lock);
    while (given) pthread_cond_wait(&changed, &lock);
    given = c;
    done = !c;
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&lock);
}

static AGLContext take(void)
{
    pthread_mutex_lock(&lock);
    while (!given && !done) pthread_cond_wait(&changed, &lock);
    AGLContext c = given;
    given = NULL;
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&lock);
    return c;
}

static void *use_up(void *unused)
{
    for (AGLContext c; (c = take()); ++used) {
        GLubyte p[4] = {0};
        aglSetCurrentContext(c);
        glReadPixels(9, 9, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
        if (p[0] + p[1] + p[2] != 255) ++wrong;
        aglSetCurrentContext(NULL);
        aglDestroyContext(c);
    }
    return unused;
}

int main(void)
{
    GLint wanted[] = {AGL_RGBA, AGL_DOUBLEBUFFER, AGL_NONE};
    format = aglChoosePixelFormat(NULL, 0, wanted);
    WindowRef first = NULL, others[WINDOWS] = {NULL};
    AGLContext shown = context(&first, NULL);
    pthread_t thread;
    pthread_create(&thread, NULL, use_up, NULL);
    for (int k = 0; k < ROUNDS; ++k) {
        aglSetCurrentContext(shown);
        glColor3f(k % 3 == 0, k % 3 == 1, k % 3 == 2);
        glRectf(-1, -1, 1, 1);
        aglSwapBuffers(shown);
        AGLContext reader = context(&others[k % WINDOWS], k & 1 ? shown : NULL);
        GLuint name;
        aglSetCurrentContext(reader);
        glGenTextures(1, &name);
        glBindTexture(GL_TEXTURE_RECTANGLE_ARB, name);
        glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        aglSurfaceTexture(reader, GL_TEXTURE_RECTANGLE_ARB, GL_RGBA8, shown);
        quad();
        aglSetCurrentContext(NULL);
        give(reader);
    }
    give(NULL);
    pthread_join(thread, NULL);
    printf("used %d, wrong %d, error %d\n", used, wrong, (int)aglGetError());
    return 0;
}
