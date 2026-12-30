#import <Foundation/Foundation.h>
#if !__OBJC2__
@class NSExtensionContext;
@interface NSItemProvider : NSObject
@end
#endif
#import <AppKit/AppKit.h>
#include <OpenGL/gl.h>
#include <stdio.h>

/* The way Apple's sample NSOpenGL Fullscreen goes to full screen: a second context shares the textures and display lists of the
   window's, whose format asks for no recovery. The full screen format doesn't: it never has the software renderer. */
static void show_sizes(const char *what, NSOpenGLContext *context)
{
    GLint depth = 0, stencil = 0, accum = 0;
    [context setFullScreen];
    [context makeCurrentContext];
    glGetIntegerv(GL_DEPTH_BITS, &depth);
    glGetIntegerv(GL_STENCIL_BITS, &stencil);
    glGetIntegerv(GL_ACCUM_RED_BITS, &accum);
    static GLint first[3];
    if (!first[0]) first[0] = depth, first[1] = stencil, first[2] = accum;
    printf("%s: stencil %d, sizes %s\n", what, (int)stencil,
           depth == first[0] && stencil == first[1] && accum == first[2] ? "as without sharing" : "of another format");
    [NSOpenGLContext clearCurrentContext];
    [context clearDrawable];
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSOpenGLPixelFormatAttribute windowed[] = {NSOpenGLPFANoRecovery, NSOpenGLPFAColorSize, 24, NSOpenGLPFADepthSize, 16,
                                               NSOpenGLPFADoubleBuffer, NSOpenGLPFAAccelerated, 0};
    NSOpenGLPixelFormatAttribute full[] = {NSOpenGLPFAFullScreen, NSOpenGLPFAScreenMask, CGDisplayIDToOpenGLDisplayMask(kCGDirectMainDisplay),
                                           NSOpenGLPFAAccumSize, 64, NSOpenGLPFAStencilSize, 8, NSOpenGLPFAColorSize, 24, NSOpenGLPFADepthSize, 16,
                                           NSOpenGLPFADoubleBuffer, NSOpenGLPFAAccelerated, 0};
    [NSApplication sharedApplication];
    NSOpenGLPixelFormat *format = [[NSOpenGLPixelFormat alloc] initWithAttributes:windowed];
    NSOpenGLContext *window = [[NSOpenGLContext alloc] initWithFormat:format shareContext:nil];
    NSOpenGLPixelFormat *full_format = [[NSOpenGLPixelFormat alloc] initWithAttributes:full];
    NSOpenGLContext *screen = [[NSOpenGLContext alloc] initWithFormat:full_format shareContext:window];
    printf("window %s, full screen %s\n", window ? "made" : "none", screen ? "made" : "none");
    if (!screen) return 1;
    NSOpenGLContext *single = [[NSOpenGLContext alloc] initWithFormat:full_format shareContext:nil];
    show_sizes("without sharing", single);
    show_sizes("shared", screen);
    [single release];
    [window makeCurrentContext];
    GLuint list = glGenLists(1);
    glNewList(list, GL_COMPILE);
    glColor3f(0, 1, 0);
    glRectf(-1, -1, 1, 1);
    glEndList();
    [screen setFullScreen];
    [screen makeCurrentContext];
    glClearColor(1, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glCallList(list);
    unsigned char p[4] = {0};
    glReadPixels(10, 10, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
    printf("the window's list draws %d %d %d in full screen, error %d\n", p[0], p[1], p[2], (int)glGetError());
    [screen flushBuffer];
    [NSOpenGLContext clearCurrentContext];
    [screen clearDrawable];
    [screen release];
    [window release];
    [pool drain];
    return 0;
}
