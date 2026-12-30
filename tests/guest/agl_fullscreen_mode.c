// sdk: 10.6
// framework: AGL
// framework: Carbon
// framework: OpenGL
// The display mode that aglSetFullScreen chooses lasts until the last context leaves the full screen.
#include <AGL/agl.h>
#include <Carbon/Carbon.h>
#include <OpenGL/gl.h>
#include <stdio.h>

static size_t before[2];

static void show(const char *what)
{
    size_t w = CGDisplayPixelsWide(CGMainDisplayID()), h = CGDisplayPixelsHigh(CGMainDisplayID());
    if (w == before[0] && h == before[1]) printf("%s: as before\n", what);
    else printf("%s: %dx%d\n", what, (int)w, (int)h);
}

static void two_contexts(AGLPixelFormat format, GLsizei width, GLsizei height)
{
    AGLContext old = aglCreateContext(format, NULL), new = aglCreateContext(format, old);
    aglSetFullScreen(old, 640, 480, 0, 0);
    aglSetFullScreen(new, width, height, 0, 0);
    show("a second context");
    aglDestroyContext(old);
    show("the first is gone");
    aglSetCurrentContext(new);
    GLint viewport[4];
    glGetIntegerv(GL_VIEWPORT, viewport);
    printf("viewport %dx%d\n", (int)viewport[2], (int)viewport[3]);
    aglDestroyContext(new);
    show("both are gone");
}

static void refused(AGLContext context)
{
    HIRect r = {{0, 0}, {50, 50}};
    HIViewRef view = NULL;
    HIImageViewCreate(NULL, &view);
    HIViewSetFrame(view, &r);
    aglSetFullScreen(context, 640, 480, 0, 0);
    printf("a drawable that is none %d\n", aglSetDrawable(context, (AGLDrawable)&r));
    show("still");
    printf("a view without a window %d\n", aglSetHIViewRef(context, view));
    show("still");
    AGLPbuffer buffer = NULL;
    aglCreatePBuffer(64, 64, GL_TEXTURE_2D, GL_RGBA, 0, &buffer);
    printf("a level that the buffer lacks %d\n", aglSetPBuffer(context, buffer, 0, 3, 0));
    show("still");
    printf("a buffer %d\n", aglSetPBuffer(context, buffer, 0, 0, 0));
    show("in a buffer");
    aglSetDrawable(context, NULL);
    aglDestroyPBuffer(buffer);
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
    context = aglCreateContext(format, NULL);
    refused(context);
    aglDestroyContext(context);
    two_contexts(format, 640, 480);
    two_contexts(format, 800, 600);
    aglDestroyPixelFormat(format);
    return 0;
}
