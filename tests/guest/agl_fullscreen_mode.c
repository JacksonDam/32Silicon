// sdk: 10.6
// framework: AGL
// framework: Carbon
// framework: OpenGL
// The display mode that aglSetFullScreen chooses lasts as long as the context's full screen.
#include <AGL/agl.h>
#include <Carbon/Carbon.h>
#include <stdio.h>

static size_t before[2];

static void show(const char *what)
{
    size_t w = CGDisplayPixelsWide(CGMainDisplayID()), h = CGDisplayPixelsHigh(CGMainDisplayID());
    if (w == before[0] && h == before[1]) printf("%s: as before\n", what);
    else printf("%s: %dx%d\n", what, (int)w, (int)h);
}

int main(void)
{
    const GLint full[] = {AGL_RGBA, AGL_DOUBLEBUFFER, AGL_FULLSCREEN, AGL_NONE};
    GDHandle device = GetMainDevice();
    AGLPixelFormat format = aglChoosePixelFormat(&device, 1, full);
    AGLContext context = aglCreateContext(format, NULL);
    before[0] = CGDisplayPixelsWide(CGMainDisplayID());
    before[1] = CGDisplayPixelsHigh(CGMainDisplayID());
    printf("context %d\n", context != NULL);
    printf("set %d\n", aglSetFullScreen(context, 640, 480, 0, 0));
    show("full screen");
    printf("set %d\n", aglSetFullScreen(context, 800, 600, 0, 0));
    show("another size");
    aglSetDrawable(context, NULL);
    show("no drawable");
    aglSetFullScreen(context, 640, 480, 0, 0);
    show("again");
    Rect r = {100, 100, 300, 400};
    WindowRef window = NULL;
    CreateNewWindow(kDocumentWindowClass, kWindowStandardDocumentAttributes, &r, &window);
    aglSetDrawable(context, GetWindowPort(window));
    show("in a window");
    aglSetFullScreen(context, 640, 480, 0, 0);
    aglDestroyContext(context);
    show("no context");
    aglDestroyPixelFormat(format);
    return 0;
}
