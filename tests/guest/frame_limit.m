// sdk: 10.6
// framework: AGL
// framework: AppKit
// framework: Carbon
// framework: DrawSprocket
// framework: GLUT
// framework: OpenGL
// The settings' frame limit counts for each way to show frames, for each picture by itself, and also for one that comes a little late.
#include <AGL/agl.h>
#import <AppKit/AppKit.h>
#include <Carbon/Carbon.h>
#include <DrawSprocket/DrawSprocket.h>
#include <GLUT/glut.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <mach/mach_time.h>
#include <math.h>
#include <stdio.h>
#include <unistd.h>

enum { FRAMES = 40 };

static NSOpenGLContext *cocoa, *second;
static CGLContextObj cgl;
static AGLContext agl;
static DSpContextReference sprocket;

static double now(void)
{
    static mach_timebase_info_data_t base;
    if (!base.denom) mach_timebase_info(&base);
    return (double)mach_absolute_time() * base.numer / base.denom / 1e9;
}

static void flush_cocoa(void) { [cocoa flushBuffer]; }
static void flush_cgl(void) { CGLFlushDrawable(cgl); }
static void flush_agl(void) { aglSwapBuffers(agl); }
static void flush_sprocket(void) { DSpContext_SwapBuffers(sprocket, NULL, NULL); }

static void flush_two(void)
{
    [cocoa makeCurrentContext];
    [cocoa flushBuffer];
    [second makeCurrentContext];
    [second flushBuffer];
}

static void flush_busy(void)
{
    static int k;
    usleep(++k % 5 ? 1000 : 12000);
    [cocoa flushBuffer];
}

static void measure(const char *what, void (*flush)(void))
{
    double took = 0;
    for (int again = 0; again < 8 && fabs(took - 0.4) > 0.008; ++again) { /* the Mac may have other things to do */
        double from = 0;
        for (int k = -5; k <= FRAMES; ++k) {
            flush();
            if (!k) from = now();
        }
        took = now() - from;
    }
    printf("%s: %s\n", what, took < 0.392 ? "more than 100 a second" : took <= 0.408 ? "100 a second" : "fewer");
}

static NSOpenGLContext *in_window(NSOpenGLPixelFormat *format)
{
    NSOpenGLContext *context = [[NSOpenGLContext alloc] initWithFormat:format shareContext:nil];
    NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(50, 50, 320, 200) styleMask:NSBorderlessWindowMask
                                                     backing:NSBackingStoreBuffered defer:NO];
    [context setView:[window contentView]];
    return context;
}

static void draw(void) {}

int main(int argc, char **argv)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    NSOpenGLPixelFormatAttribute attributes[] = {NSOpenGLPFADoubleBuffer, NSOpenGLPFAColorSize, 24, 0};
    NSOpenGLPixelFormat *format = [[NSOpenGLPixelFormat alloc] initWithAttributes:attributes];
    cocoa = in_window(format);
    second = in_window(format);
    [cocoa makeCurrentContext];
    measure("NSOpenGLContext", flush_cocoa);
    measure("a slow frame now and then", flush_busy);
    measure("two contexts by turns", flush_two);

    CGLPixelFormatAttribute full[] = {kCGLPFADoubleBuffer, kCGLPFAFullScreen, kCGLPFADisplayMask,
                                      CGDisplayIDToOpenGLDisplayMask(CGMainDisplayID()), 0};
    CGLPixelFormatObj pixels = NULL;
    GLint count;
    CGLChoosePixelFormat(full, &pixels, &count);
    CGLCreateContext(pixels, NULL, &cgl);
    CGLSetFullScreen(cgl);
    CGLSetCurrentContext(cgl);
    measure("CGL in full screen", flush_cgl);
    CGLSetCurrentContext(NULL);
    CGLDestroyContext(cgl);

    const GLint wanted[] = {AGL_RGBA, AGL_DOUBLEBUFFER, AGL_FULLSCREEN, AGL_NONE};
    GDHandle device = GetMainDevice();
    agl = aglCreateContext(aglChoosePixelFormat(&device, 1, wanted), NULL);
    aglSetFullScreen(agl, 640, 480, 0, 0);
    aglSetCurrentContext(agl);
    measure("AGL in full screen", flush_agl);
    aglDestroyContext(agl);

    glutInit(&argc, argv);
    glutInitDisplayMode(GLUT_RGBA | GLUT_DOUBLE);
    glutCreateWindow("limit");
    glutDisplayFunc(draw);
    measure("GLUT", glutSwapBuffers);

    DSpContextAttributes a = {.displayWidth = 640, .displayHeight = 480, .colorNeeds = kDSpColorNeeds_Require, .contextOptions = kDSpContextOption_DontSyncVBL,
                              .displayDepthMask = 32, .backBufferDepthMask = 32, .displayBestDepth = 32, .backBufferBestDepth = 32, .pageCount = 2};
    DSpStartup();
    DSpFindBestContext(&a, &sprocket);
    DSpContext_Reserve(sprocket, &a);
    DSpContext_SetState(sprocket, kDSpContextState_Active);
    measure("DrawSprocket", flush_sprocket);
    DSpContext_SetState(sprocket, kDSpContextState_Inactive);
    DSpContext_Release(sprocket);
    [pool release];
    return 0;
}
