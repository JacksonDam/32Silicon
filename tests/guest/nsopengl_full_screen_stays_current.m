// sdk: 10.6
// framework: AGL
// A full screen context that is made current once stays so, although the window behind it was shown a moment before.
#import <AppKit/AppKit.h>
#include <AGL/agl.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <stdio.h>

static NSOpenGLView *view;

static void spin(void) { [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.2]]; }

static NSWindow *window_with_view(NSOpenGLPixelFormat *format)
{
    NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 320, 200) styleMask:NSTitledWindowMask backing:NSBackingStoreBuffered defer:NO];
    [w setReleasedWhenClosed:NO];
    view = [[[NSOpenGLView alloc] initWithFrame:NSMakeRect(0, 0, 320, 200) pixelFormat:format] autorelease];
    [w setContentView:view];
    [w makeKeyAndOrderFront:nil];
    return w;
}

static void look(const char *what, CGLContextObj full)
{
    unsigned char p[4] = {0};
    spin();
    CGLContextObj now = CGLGetCurrentContext();
    glClearColor(0, 1, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glReadPixels(500, 300, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
    printf("%s: current %s, a pixel outside the window's size %d %d %d\n", what,
           now == full ? "the full screen context" : now == [[view openGLContext] CGLContextObj] ? "the view's" : now ? "another" : "none", p[0], p[1], p[2]);
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    CGDirectDisplayID display = CGMainDisplayID();
    NSOpenGLPixelFormatAttribute windowed[] = {NSOpenGLPFADoubleBuffer, NSOpenGLPFAColorSize, 24, 0};
    NSOpenGLPixelFormatAttribute whole[] = {NSOpenGLPFAFullScreen, NSOpenGLPFAScreenMask, CGDisplayIDToOpenGLDisplayMask(display), NSOpenGLPFAColorSize, 24,
                                            NSOpenGLPFADoubleBuffer, NSOpenGLPFAAccelerated, 0};
    NSOpenGLPixelFormat *format = [[NSOpenGLPixelFormat alloc] initWithAttributes:windowed], *full_format = [[NSOpenGLPixelFormat alloc] initWithAttributes:whole];
    CGDisplayCapture(display);
    CGDisplaySwitchToMode(display, CGDisplayBestModeForParameters(display, 32, 800, 600, NULL));

    NSWindow *w = window_with_view(format);
    NSOpenGLContext *full = [[NSOpenGLContext alloc] initWithFormat:full_format shareContext:nil];
    [full setFullScreen];
    [full makeCurrentContext];
    look("NSOpenGL", [full CGLContextObj]);
    [NSOpenGLContext clearCurrentContext];
    [full clearDrawable];
    [full release];
    [w close];
    [w release];

    w = window_with_view(format);
    CGLContextObj raw = NULL;
    CGLCreateContext([full_format CGLPixelFormatObj], NULL, &raw);
    CGLSetFullScreen(raw);
    CGLSetCurrentContext(raw);
    look("CGL", raw);
    CGLSetCurrentContext(NULL);
    CGLClearDrawable(raw);
    CGLDestroyContext(raw);
    [w close];
    [w release];

    w = window_with_view(format);
    GLint list[] = {AGL_RGBA, AGL_DOUBLEBUFFER, AGL_FULLSCREEN, AGL_NONE};
    AGLPixelFormat agl_format = aglChoosePixelFormat(NULL, 0, list);
    AGLContext agl = aglCreateContext(agl_format, NULL);
    aglSetFullScreen(agl, 800, 600, 0, 0);
    aglSetCurrentContext(agl);
    void *cgl = NULL;
    aglGetCGLContext(agl, &cgl);
    look("AGL", cgl);
    aglSetCurrentContext(NULL);
    aglDestroyContext(agl);
    aglDestroyPixelFormat(agl_format);
    CGDisplayRelease(display);
    [w close];
    [w release];
    [pool drain];
    return 0;
}
