// sdk: 10.6
// framework: AGL
// framework: Carbon
// framework: OpenGL
// A program draws into hidden windows and shows them as textures in its visible one: tied once, then only swapped.
#include <AGL/agl.h>
#include <Carbon/Carbon.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/glext.h>
#include <stdio.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

enum { RED, GREEN, BLUE, WHITE, BLACK, YELLOW };
static const GLfloat colors[][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {1, 1, 1}, {0, 0, 0}, {1, 1, 0}};
static const char *const names[] = {"red", "green", "blue", "white", "black", "yellow"};

struct screen {
    WindowRef window;
    AGLContext context;
    int width, height;
};

static const char *at(int x, int y)
{
    static char other[4][24];
    static int next;
    GLubyte p[4];
    glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
    for (int k = 0; k < 6; ++k) {
        int same = 1;
        for (int c = 0; c < 3; ++c) same &= abs(p[c] - (int)(colors[k][c] * 255)) < 3;
        if (same) return names[k];
    }
    char *text = other[next++ & 3];
    snprintf(text, sizeof(other[0]), "%02x%02x%02x", p[0], p[1], p[2]);
    return text;
}

static struct screen new_screen(AGLPixelFormat format, AGLContext share, int hidden, int width, int height)
{
    struct screen s = {NULL, aglCreateContext(format, share), width, height};
    Rect r = {60, 40, 60 + height, 40 + width};
    CreateNewWindow(hidden ? kSimpleWindowClass : kDocumentWindowClass, hidden ? 0 : kWindowStandardHandlerAttribute, &r, &s.window);
    if (!hidden) ShowWindow(s.window);
    aglSetDrawable(s.context, GetWindowPort(s.window));
    return s;
}

/* four colors: lower left, lower right, upper left, upper right */
static void four(struct screen *s, int a, int b, int c, int d)
{
    int all[4] = {a, b, c, d};
    aglSetCurrentContext(s->context);
    glViewport(0, 0, s->width, s->height);
    glEnable(GL_SCISSOR_TEST);
    for (int k = 0; k < 4; ++k) {
        glScissor(k % 2 * s->width / 2, k / 2 * s->height / 2, s->width / 2, s->height / 2);
        glClearColor(colors[all[k]][0], colors[all[k]][1], colors[all[k]][2], 1);
        glClear(GL_COLOR_BUFFER_BIT);
    }
    glDisable(GL_SCISSOR_TEST);
}

static void tie(struct screen *reader, GLuint texture, GLenum target, GLenum format, struct screen *surface)
{
    aglSetCurrentContext(reader->context);
    glBindTexture(target, texture);
    glTexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(target, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(target, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    aglSurfaceTexture(reader->context, target, format, surface->context);
}

static void quad(struct screen *s, int x, int width, GLenum target, float w, float h)
{
    glViewport(0, 0, s->width, s->height);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, s->width, 0, s->height, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glEnable(target);
    glColor4f(1, 1, 1, 1);
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0), glVertex2i(x, 0);
    glTexCoord2f(w, 0), glVertex2i(x + width, 0);
    glTexCoord2f(w, h), glVertex2i(x + width, s->height);
    glTexCoord2f(0, h), glVertex2i(x, s->height);
    glEnd();
    glDisable(target);
}

static void say(const char *what, struct screen *s, int x, int width)
{
    int l = x + width / 4, r = x + width * 3 / 4, b = s->height / 4, t = s->height * 3 / 4;
    const char *a = at(l, b), *c = at(r, b), *d = at(l, t), *e = at(r, t);
    printf("%s: %s %s, above %s %s\n", what, a, c, d, e);
}

static void ties_once(AGLPixelFormat format, int shared)
{
    struct screen main_screen = new_screen(format, NULL, 0, 200, 100);
    struct screen one = new_screen(format, shared ? main_screen.context : NULL, 1, 64, 48);
    struct screen two = new_screen(format, shared ? main_screen.context : NULL, 1, 100, 60);
    GLenum rect = GL_TEXTURE_RECTANGLE_ARB;
    GLuint t[2] = {0, 0};
    char line[64];
    printf("%s contexts\n", shared ? "shared" : "separate");
    aglSetCurrentContext(main_screen.context);
    glGenTextures(2, t);
    tie(&main_screen, t[0], rect, GL_RGBA8, &one);
    tie(&main_screen, t[1], rect, GL_RGBA8, &two);
    printf("errors %d %d\n", (int)aglGetError(), (int)glGetError());
    for (int frame = 0; frame < 6; ++frame) {
        four(&one, frame % 4, (frame + 1) % 4, (frame + 2) % 4, (frame + 3) % 4);
        aglSwapBuffers(one.context);
        four(&two, (frame + 3) % 4, (frame + 2) % 4, (frame + 1) % 4, frame % 4);
        aglSwapBuffers(two.context);
        aglSetCurrentContext(main_screen.context);
        glClearColor(1, 1, 1, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glBindTexture(rect, t[0]);
        quad(&main_screen, 0, 100, rect, 64, 48);
        glBindTexture(rect, t[1]);
        quad(&main_screen, 100, 100, rect, 100, 60);
        snprintf(line, sizeof(line), "frame %d left", frame);
        say(line, &main_screen, 0, 100);
        snprintf(line, sizeof(line), "frame %d right", frame);
        say(line, &main_screen, 100, 100);
        aglSwapBuffers(main_screen.context);
    }

    /* a surface without alpha covers what is behind it */
    aglSetCurrentContext(two.context);
    glClearColor(1, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    aglSwapBuffers(two.context);
    aglSetCurrentContext(main_screen.context);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    quad(&main_screen, 0, 200, rect, 100, 60);
    glDisable(GL_BLEND);
    say("no alpha", &main_screen, 0, 200);

    /* what isn't swapped yet doesn't show */
    four(&two, YELLOW, YELLOW, YELLOW, YELLOW);
    glFlush();
    aglSetCurrentContext(main_screen.context);
    quad(&main_screen, 0, 100, rect, 100, 60);
    say("before the swap", &main_screen, 0, 100);
    /* a swap needs neither the context to be current nor the texture to be bound again, and what is drawn stays */
    aglSwapBuffers(two.context);
    quad(&main_screen, 100, 100, rect, 100, 60);
    say("drawn before", &main_screen, 0, 100);
    say("drawn after", &main_screen, 100, 100);

    GLint w = 0, h = 0;
    GLubyte all[64 * 48 * 4] = {0};
    glBindTexture(rect, t[0]);
    glGetTexLevelParameteriv(rect, 0, GL_TEXTURE_WIDTH, &w);
    glGetTexLevelParameteriv(rect, 0, GL_TEXTURE_HEIGHT, &h);
    glGetTexImage(rect, 0, GL_RGBA, GL_UNSIGNED_BYTE, all);
    printf("texture %d x %d, first %02x%02x%02x, last %02x%02x%02x\n", w, h, all[0], all[1], all[2], all[sizeof(all) - 4],
           all[sizeof(all) - 3], all[sizeof(all) - 2]);

    /* the window grows */
    SizeWindow(one.window, 80, 40, false);
    one.width = 80, one.height = 40;
    aglSetCurrentContext(one.context);
    aglUpdateContext(one.context);
    for (int k = 0; k < 2; ++k) {
        four(&one, GREEN, WHITE, RED, BLUE);
        aglSwapBuffers(one.context);
    }
    aglSetCurrentContext(main_screen.context);
    glGetTexLevelParameteriv(rect, 0, GL_TEXTURE_WIDTH, &w);
    glGetTexLevelParameteriv(rect, 0, GL_TEXTURE_HEIGHT, &h);
    printf("after the window grew %d x %d\n", w, h);
    quad(&main_screen, 0, 200, rect, 80, 40);
    say("grown", &main_screen, 0, 200);

    /* the program gives the texture a picture of its choice: the surface has no more to do with it */
    GLubyte blue[2 * 2 * 4];
    for (int k = 0; k < 16; ++k) blue[k] = k % 4 == 2 || k % 4 == 3 ? 255 : 0;
    glTexImage2D(rect, 0, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, blue);
    four(&one, RED, RED, RED, RED);
    aglSwapBuffers(one.context);
    aglSetCurrentContext(main_screen.context);
    quad(&main_screen, 0, 200, rect, 2, 2);
    say("glTexImage2D", &main_screen, 0, 200);

    /* a deleted texture, and another one under its name */
    glDeleteTextures(1, &t[1]);
    four(&two, RED, RED, RED, RED);
    aglSwapBuffers(two.context);
    aglSetCurrentContext(main_screen.context);
    printf("deleted %d\n", !glIsTexture(t[1]));
    glBindTexture(rect, t[1]);
    glTexParameteri(rect, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexImage2D(rect, 0, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, blue);
    aglSwapBuffers(two.context);
    quad(&main_screen, 0, 200, rect, 2, 2);
    say("its name again", &main_screen, 0, 200);

    /* the surface goes away first */
    tie(&main_screen, t[0], rect, GL_RGBA8, &two);
    aglSetDrawable(two.context, NULL);
    aglDestroyContext(two.context);
    DisposeWindow(two.window);
    aglSetCurrentContext(main_screen.context);
    quad(&main_screen, 0, 200, rect, 1, 1);
    glFinish();
    /* and here the reader */
    tie(&main_screen, t[1], rect, GL_RGBA8, &one);
    aglSetCurrentContext(NULL);
    aglDestroyContext(main_screen.context);
    DisposeWindow(main_screen.window);
    four(&one, GREEN, WHITE, RED, BLUE);
    aglSwapBuffers(one.context);
    printf("errors %d %d\n", (int)aglGetError(), (int)glGetError());
    aglSetCurrentContext(NULL);
    aglDestroyContext(one.context);
    DisposeWindow(one.window);
}

static void others(void)
{
    GLint attributes[] = {AGL_RGBA, AGL_DOUBLEBUFFER, AGL_ALPHA_SIZE, 8, AGL_NONE}, single[] = {AGL_RGBA, AGL_NONE};
    AGLPixelFormat format = aglChoosePixelFormat(NULL, 0, attributes), plain = aglChoosePixelFormat(NULL, 0, single);
    struct screen main_screen = new_screen(format, NULL, 0, 200, 100), square = new_screen(format, NULL, 1, 64, 64);
    struct screen front = new_screen(plain, NULL, 1, 32, 32);
    GLuint t[2];

    /* the surface has its picture before it is tied, as in Apple's sample */
    four(&square, BLUE, RED, GREEN, WHITE);
    aglSwapBuffers(square.context);
    aglSetCurrentContext(main_screen.context);
    glGenTextures(2, t);
    tie(&main_screen, t[0], GL_TEXTURE_2D, GL_RGBA, &square);
    quad(&main_screen, 0, 200, GL_TEXTURE_2D, 1, 1);
    say("2D", &main_screen, 0, 200);
    four(&square, WHITE, GREEN, RED, BLUE);
    aglSwapBuffers(square.context);
    aglSetCurrentContext(main_screen.context);
    quad(&main_screen, 0, 200, GL_TEXTURE_2D, 1, 1);
    say("2D again", &main_screen, 0, 200);

    /* alpha of a surface that has it */
    aglSetCurrentContext(square.context);
    glClearColor(1, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    aglSwapBuffers(square.context);
    aglSetCurrentContext(main_screen.context);
    glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    quad(&main_screen, 0, 200, GL_TEXTURE_2D, 1, 1);
    say("transparent", &main_screen, 0, 200);
    glDisable(GL_BLEND);

    /* a single buffer shows what is flushed */
    tie(&main_screen, t[1], GL_TEXTURE_RECTANGLE_ARB, GL_RGB8, &front);
    for (int k = 0; k < 2; ++k) {
        four(&front, k ? RED : GREEN, BLUE, WHITE, YELLOW);
        glFlush();
        aglSetCurrentContext(main_screen.context);
        quad(&main_screen, 0, 200, GL_TEXTURE_RECTANGLE_ARB, 32, 32);
        say("flushed", &main_screen, 0, 200);
    }

    /* the same through CGL, by the surface's number */
    GLint id = 0, also = 0;
    printf("number %d", aglGetInteger(square.context, AGL_CONTEXT_SURFACE_ID, &id) && id);
    aglGetInteger(front.context, AGL_CONTEXT_SURFACE_ID, &also);
    printf(" another %d\n", also && also != id);
    CGLContextObj cgl = NULL;
    aglGetCGLContext(main_screen.context, (void **)&cgl);
    GLint parameters[3] = {id, GL_TEXTURE_2D, GL_RGBA};
    glBindTexture(GL_TEXTURE_2D, t[0]);
    printf("CGLSetParameter %d\n", CGLSetParameter(cgl, (CGLContextParameter)228 /* kCGLCPSurfaceTexture */, parameters));
    four(&square, GREEN, GREEN, BLUE, BLUE);
    aglSwapBuffers(square.context);
    aglSetCurrentContext(main_screen.context);
    quad(&main_screen, 0, 200, GL_TEXTURE_2D, 1, 1);
    say("by number", &main_screen, 0, 200);

    aglGetError();
    aglSurfaceTexture(main_screen.context, GL_TEXTURE_2D, GL_RGBA, NULL);
    printf("without a context %d\n", (int)aglGetError());
    aglSurfaceTexture(main_screen.context, GL_TEXTURE_2D, GL_RGBA, square.context);
    printf("with one %d\n", (int)aglGetError());
    aglSetCurrentContext(NULL);
    struct screen *all[3] = {&main_screen, &square, &front};
    for (int k = 0; k < 3; ++k) aglDestroyContext(all[k]->context), DisposeWindow(all[k]->window);
}

int main(void)
{
    GLint attributes[] = {AGL_RGBA, AGL_DOUBLEBUFFER, AGL_DEPTH_SIZE, 16, AGL_NONE};
    AGLPixelFormat format = aglChoosePixelFormat(NULL, 0, attributes);
    ties_once(format, 1);
    ties_once(format, 0);
    others();
    return 0;
}
