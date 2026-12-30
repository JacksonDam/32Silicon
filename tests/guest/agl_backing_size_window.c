// sdk: 10.6
#include <AGL/agl.h>
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <string.h>

static unsigned pixel_at(int x, int y)
{
    unsigned char p[4] = {0, 0, 0, 0};
    glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
    return (unsigned)p[0] << 24 | (unsigned)p[1] << 16 | (unsigned)p[2] << 8 | p[3];
}

int main(void)
{
    GLint attributes[] = {AGL_RGBA, AGL_DOUBLEBUFFER, AGL_NONE};
    AGLPixelFormat format = aglChoosePixelFormat(NULL, 0, attributes);
    AGLContext context = aglCreateContext(format, NULL);
    WindowRef window;
    Rect bounds = {100, 100, 400, 500};
    CreateNewWindow(kPlainWindowClass, 0, &bounds, &window);
    aglSetCurrentContext(context);
    aglSetDrawable(context, GetWindowPort(window));

    GLint size[2] = {1000, 700}, got[2] = {0, 0}, interval = 1, now = 0;
    printf("enabled at first %d\n", aglIsEnabled(context, AGL_ENABLE_SURFACE_BACKING_SIZE));
    printf("set %d enable %d\n", aglSetInteger(context, AGL_SURFACE_BACKING_SIZE, size), aglEnable(context, AGL_ENABLE_SURFACE_BACKING_SIZE));
    aglUpdateContext(context);
    printf("enabled %d\n", aglIsEnabled(context, AGL_ENABLE_SURFACE_BACKING_SIZE));
    aglGetInteger(context, AGL_SURFACE_BACKING_SIZE, got);
    printf("size %d x %d\n", (int)got[0], (int)got[1]);
    glViewport(0, 0, size[0], size[1]);
    glClearColor(1, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    printf("inside the window %08x beyond it %08x\n", pixel_at(10, 10), pixel_at(900, 650));

    aglSetInteger(context, AGL_SWAP_INTERVAL, &interval);
    aglGetInteger(context, AGL_SWAP_INTERVAL, &now);
    printf("swap interval %d error %d %d\n", (int)now, (int)aglGetError(), (int)glGetError());
    aglDisable(context, AGL_ENABLE_SURFACE_BACKING_SIZE);
    printf("disabled %d\n", aglIsEnabled(context, AGL_ENABLE_SURFACE_BACKING_SIZE));
    aglDestroyContext(context);
    return 0;
}
