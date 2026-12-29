// sdk: 10.6
// framework: AGL
// framework: Carbon
// framework: OpenGL
// Drawing on the whole display through its QuickDraw port.
#include <AGL/agl.h>
#include <ApplicationServices/ApplicationServices.h>
#include <Carbon/Carbon.h>
#include <OpenGL/gl.h>
#include <stdio.h>

int main(void)
{
    static const GLint wanted[] = {AGL_RGBA, AGL_DOUBLEBUFFER, AGL_DEPTH_SIZE, 24, AGL_NONE};
    CGDirectDisplayID display = CGMainDisplayID();
    CGDisplayCapture(display);
    CGrafPtr port = CreateNewPortForCGDisplayID((UInt32)display);
    AGLPixelFormat format = aglChoosePixelFormat(NULL, 0, wanted);
    AGLContext context = aglCreateContext(format, NULL);
    printf("port %d context %d\n", port != NULL, context != NULL);
    printf("set %d error %d\n", aglSetDrawable(context, port), aglGetError());
    printf("drawable is the port %d\n", aglGetDrawable(context) == port);
    aglSetCurrentContext(context);

    GLint view[4];
    CGRect bounds = CGDisplayBounds(display);
    glGetIntegerv(GL_VIEWPORT, view);
    printf("viewport covers the display %d\n", view[2] == (GLint)bounds.size.width && view[3] == (GLint)bounds.size.height);
    unsigned char pixel[4] = {0};
    glClearColor(1, 0.5f, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glReadPixels(view[2] - 1, view[3] - 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    printf("far corner %d %d %d\n", pixel[0], pixel[1] / 8, pixel[2]);
    aglSwapBuffers(context);
    printf("swap error %d gl %x\n", aglGetError(), glGetError());

    printf("none %d, then %d\n", aglSetDrawable(context, NULL), aglGetDrawable(context) == NULL);
    aglSetCurrentContext(NULL);
    aglDestroyContext(context);
    aglDestroyPixelFormat(format);
    DisposePort(port);
    CGDisplayRelease(display);
    return 0;
}
