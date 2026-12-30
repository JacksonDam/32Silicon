// sdk: 10.6
// framework: AGL
// framework: OpenGL
// Contexts for a window and for the full screen that share their objects. Apple's QA1248: "full screen implies no recovery", so
// a format for the full screen goes with one for a window that asks for no recovery, as in Apple's sample NSOpenGL Fullscreen.
#include <AGL/agl.h>
#include <OpenGL/CGLDevice.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <stdio.h>

static CGLContextObj make(const char *what, const CGLPixelFormatAttribute *attributes, CGLContextObj share)
{
    CGLPixelFormatObj format = NULL;
    CGLContextObj context = NULL;
    GLint count = 0, full = 0, alone = 0;
    CGLError chosen = CGLChoosePixelFormat(attributes, &format, &count);
    CGLError made = CGLCreateContext(format, share, &context);
    CGLDescribePixelFormat(format, 0, kCGLPFAFullScreen, &full);
    CGLDescribePixelFormat(format, 0, kCGLPFANoRecovery, &alone);
    printf("%s: format %d, full screen %d, no recovery %d, context %d %s, its format %s\n", what, (int)chosen, (int)full, (int)alone,
           (int)made, context ? "made" : "none", !context ? "none" : CGLGetPixelFormat(context) == format ? "the same" : "another");
    CGLDestroyPixelFormat(format);
    return context;
}

static void shares(CGLContextObj a, CGLContextObj b)
{
    static const unsigned char pixels[4] = {10, 20, 30, 255};
    unsigned char back[4] = {0};
    GLuint texture = 0, list;
    CGLSetCurrentContext(a);
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    list = glGenLists(1);
    glNewList(list, GL_COMPILE), glColor3f(1, 0, 0), glEndList();
    glFlush();
    CGLSetCurrentContext(b);
    glBindTexture(GL_TEXTURE_2D, texture);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, back);
    printf("  texture %d %d %d, list %d, group %s, error %d\n", back[0], back[1], back[2], glIsList(list),
           CGLGetShareGroup(a) == CGLGetShareGroup(b) ? "the same" : "another", (int)glGetError());
    CGLSetCurrentContext(NULL);
}

int main(void)
{
    static const CGLPixelFormatAttribute alone[] = {kCGLPFANoRecovery, kCGLPFADoubleBuffer, kCGLPFAAccelerated, kCGLPFAColorSize, 24, kCGLPFADepthSize, 16, 0};
    static const CGLPixelFormatAttribute plain[] = {kCGLPFADoubleBuffer, kCGLPFAColorSize, 24, kCGLPFADepthSize, 16, 0};
    static const CGLPixelFormatAttribute full[] = {kCGLPFAFullScreen, kCGLPFADisplayMask, 1, kCGLPFADoubleBuffer, kCGLPFAAccelerated, kCGLPFAColorSize, 24, kCGLPFADepthSize, 16, 0};
    static const CGLPixelFormatAttribute full_alone[] = {kCGLPFAFullScreen, kCGLPFADisplayMask, 1, kCGLPFANoRecovery, kCGLPFADoubleBuffer, kCGLPFAColorSize, 24, 0};
    CGLContextObj window = make("window without recovery", alone, NULL), screen = make("full screen beside it", full, window);
    if (screen) shares(window, screen);
    CGLContextObj third = make("window beside the full screen", alone, screen);
    if (third) shares(screen, third);
    CGLContextObj fourth = make("full screen without recovery beside it", full_alone, screen);
    if (fourth) shares(fourth, window);
    CGLContextObj first = make("full screen first", full, NULL), after = make("window without recovery beside it", alone, first);
    if (after) shares(first, after);
    CGLContextObj other = make("window", plain, NULL), other_screen = make("full screen beside it", full, other);
    if (other_screen) shares(other, other_screen);
    make("window without recovery beside a window", alone, other);
    make("window beside one without recovery", plain, window);

    GLint agl_window[] = {AGL_RGBA, AGL_DOUBLEBUFFER, AGL_NO_RECOVERY, AGL_ACCELERATED, AGL_DEPTH_SIZE, 16, AGL_NONE};
    GLint agl_full[] = {AGL_RGBA, AGL_FULLSCREEN, AGL_DOUBLEBUFFER, AGL_ACCELERATED, AGL_DEPTH_SIZE, 16, AGL_NONE};
    AGLContext a = aglCreateContext(aglChoosePixelFormat(NULL, 0, agl_window), NULL);
    AGLContext b = aglCreateContext(aglChoosePixelFormat(NULL, 0, agl_full), a);
    printf("agl: window %s, full screen %s, error %d\n", a ? "made" : "none", b ? "made" : "none", (int)aglGetError());
    if (a && b) {
        CGLContextObj ca = NULL, cb = NULL;
        aglGetCGLContext(a, (void **)&ca), aglGetCGLContext(b, (void **)&cb);
        shares(ca, cb);
    }
    return 0;
}
