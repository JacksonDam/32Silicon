// A context that comes to another view draws to all of it, whatever viewport the program had set.
#import <Foundation/Foundation.h>
#if !__OBJC2__
@class NSExtensionContext;
@interface NSItemProvider : NSObject
@end
#endif
#import <AppKit/AppKit.h>
#include <OpenGL/gl.h>
#include <stdio.h>

static NSWindow *window(double w, double h)
{
    NSWindow *n = [[NSWindow alloc] initWithContentRect:NSMakeRect(-3000, -3000, w, h) styleMask:0
                                                backing:NSBackingStoreBuffered defer:NO];
    [n setAlphaValue:0];
    [n orderBack:nil];
    return n;
}

static NSOpenGLContext *context(void)
{
    NSOpenGLPixelFormatAttribute attributes[] = {NSOpenGLPFADoubleBuffer, NSOpenGLPFAColorSize, 24, 0};
    NSOpenGLPixelFormat *format = [[[NSOpenGLPixelFormat alloc] initWithAttributes:attributes] autorelease];
    return [[NSOpenGLContext alloc] initWithFormat:format shareContext:nil];
}

static void mine(void)
{
    glViewport(1, 2, 30, 40);
    glScissor(3, 4, 50, 60);
}

static void report(const char *name)
{
    GLint v[4], s[4];
    glGetIntegerv(GL_VIEWPORT, v);
    glGetIntegerv(GL_SCISSOR_BOX, s);
    printf("%s: %d %d %d %d, %d %d %d %d\n", name, v[0], v[1], v[2], v[3], s[0], s[1], s[2], s[3]);
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyProhibited];
    NSWindow *a = window(200, 100), *b = window(300, 150);
    for (int engine = 0; engine < 2; ++engine) {
        NSOpenGLContext *c = context(), *other = context();
        CGLContextObj cgl = [c CGLContextObj];
        if (engine) CGLEnable(cgl, kCGLCEMPEngine);
        [c makeCurrentContext];
        mine();
        [c setView:[a contentView]];
        report("first view");
        mine();
        [c setView:[a contentView]];
        [c update];
        report("same view");
        [c setView:[b contentView]];
        report("another view");
        mine();
        [c clearDrawable];
        report("no view");
        [c setView:[b contentView]];
        report("that view again");
        mine();
        [other makeCurrentContext];
        [c setView:[a contentView]];
        [c makeCurrentContext];
        report("set while another context is current");
        mine();
        GLint size[2] = {64, 32};
        CGLSetParameter(cgl, kCGLCPSurfaceBackingSize, size);
        CGLEnable(cgl, kCGLCESurfaceBackingSize);
        [c update];
        report("surface of another size");
        [c setView:[b contentView]];
        report("another view with it");
        [NSOpenGLContext clearCurrentContext];
        [c clearDrawable];
        [c release];
        [other release];
    }
    [a orderOut:nil];
    [b orderOut:nil];
    [pool drain];
    return 0;
}
