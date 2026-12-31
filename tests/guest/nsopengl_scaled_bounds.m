// sdk: 10.6
// framework: Cocoa
// framework: OpenGL
#import <Cocoa/Cocoa.h>
#include <OpenGL/gl.h>
#include <stdio.h>

static void show(NSOpenGLContext *context, const char *when)
{
    GLint v[4] = {0};
    [context makeCurrentContext];
    glGetIntegerv(GL_VIEWPORT, v);
    printf("%s: viewport %d %d %d %d\n", when, v[0], v[1], v[2], v[3]);
}

/* the surface of a view whose coordinates are scaled has the size the view takes up in the window */
int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(100, 100, 400, 300) styleMask:NSTitledWindowMask backing:NSBackingStoreBuffered defer:NO];
    NSView *view = [[NSView alloc] initWithFrame:NSMakeRect(10, 10, 300, 200)];
    [view setBounds:NSMakeRect(0, 0, 150, 50)];
    [[window contentView] addSubview:view];
    [window orderFront:nil];
    NSOpenGLPixelFormatAttribute list[] = {NSOpenGLPFAColorSize, 24, 0};
    NSOpenGLPixelFormat *format = [[NSOpenGLPixelFormat alloc] initWithAttributes:list];
    NSOpenGLContext *context = [[NSOpenGLContext alloc] initWithFormat:format shareContext:nil];
    [context setView:view];
    show(context, "scaled bounds");
    [view setBounds:NSMakeRect(0, 0, 600, 400)];
    [context update];
    [context clearDrawable];
    NSOpenGLContext *other = [[NSOpenGLContext alloc] initWithFormat:format shareContext:nil];
    [other setView:view];
    show(other, "other bounds");
    [pool release];
    return 0;
}
