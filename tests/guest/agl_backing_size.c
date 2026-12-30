// sdk: 10.6
// framework: AGL
// framework: Carbon
// framework: OpenGL
// A picture smaller or larger than its window, asked for through AGL before and after the window is given. The window is never shown.
#include <AGL/agl.h>
#include <Carbon/Carbon.h>
#include <stdio.h>

static void look(const char *name, AGLContext a, int x, int y)
{
    GLint size[2] = {0, 0};
    GLubyte p[4] = {0};
    glDisable(GL_SCISSOR_TEST);
    glClearColor(1, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glScissor(x, y, 1, 1);
    glClearColor(0, 1, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
    aglGetInteger(a, AGL_SURFACE_BACKING_SIZE, size);
    printf("%s: on %d, size %d %d, pixel %d %d is %02x%02x%02x, error %d\n", name, aglIsEnabled(a, AGL_ENABLE_SURFACE_BACKING_SIZE) != 0, size[0], size[1],
           x, y, p[0], p[1], p[2], aglGetError());
}

int main(void)
{
    GLint attributes[] = {AGL_RGBA, AGL_DOUBLEBUFFER, AGL_DEPTH_SIZE, 16, AGL_NONE}, size[2] = {640, 480}, one = 1, got = -1;
    AGLPixelFormat format = aglChoosePixelFormat(NULL, 0, attributes);
    AGLContext before = aglCreateContext(format, NULL), after = aglCreateContext(format, NULL);
    WindowRef window[2] = {NULL, NULL};
    Rect bounds = {100, 100, 180, 220};
    for (int k = 0; k < 2; ++k) CreateNewWindow(kDocumentWindowClass, kWindowStandardDocumentAttributes, &bounds, &window[k]);

    printf("set %d", aglSetInteger(before, AGL_SURFACE_BACKING_SIZE, size) != 0);
    printf(" enabled %d\n", aglEnable(before, AGL_ENABLE_SURFACE_BACKING_SIZE) != 0);
    aglSetWindowRef(before, window[0]);
    aglSetCurrentContext(before);
    look("asked before the window", before, 600, 440);
    aglUpdateContext(before);
    look("after an update", before, 600, 440);

    aglSetWindowRef(after, window[1]);
    aglSetCurrentContext(after);
    size[0] = 320, size[1] = 240;
    aglSetInteger(after, AGL_SURFACE_BACKING_SIZE, size);
    aglEnable(after, AGL_ENABLE_SURFACE_BACKING_SIZE);
    aglUpdateContext(after);
    look("asked after the window", after, 300, 220);

    printf("swap interval set %d", aglSetInteger(after, AGL_SWAP_INTERVAL, &one) != 0);
    aglGetInteger(after, AGL_SWAP_INTERVAL, &got);
    printf(" %d error %d\n", got, aglGetError());
    aglSetCurrentContext(NULL);
    aglDestroyContext(before), aglDestroyContext(after), aglDestroyPixelFormat(format);
    DisposeWindow(window[0]), DisposeWindow(window[1]);
    return 0;
}
