// sdk: 10.6
// framework: Cocoa
// framework: OpenGL
#import <Cocoa/Cocoa.h>
#include <OpenGL/gl.h>
#include <stdio.h>

@interface TopDown : NSView
@end
@implementation TopDown
- (BOOL)isFlipped { return YES; }
@end

static NSOpenGLContext *context;

static void show(const char *when)
{
    GLint v[4] = {0};
    [context makeCurrentContext];
    [context update];
    glGetIntegerv(GL_VIEWPORT, v);
    printf("%s: viewport %d %d %d %d\n", when, v[0], v[1], v[2], v[3]);
}

static void attach(NSView *view, NSOpenGLPixelFormat *format, const char *when)
{
    [context clearDrawable];
    [context release];
    context = [[NSOpenGLContext alloc] initWithFormat:format shareContext:nil];
    [context setView:view];
    show(when);
}

/* the surface of a view that a clip view shows a part of */
int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(100, 100, 400, 300) styleMask:NSTitledWindowMask backing:NSBackingStoreBuffered defer:NO];
    NSOpenGLPixelFormatAttribute list[] = {NSOpenGLPFAColorSize, 24, 0};
    NSOpenGLPixelFormat *format = [[NSOpenGLPixelFormat alloc] initWithAttributes:list];
    NSScrollView *scroll = [[NSScrollView alloc] initWithFrame:NSMakeRect(20, 20, 200, 150)];
    TopDown *view = [[TopDown alloc] initWithFrame:NSMakeRect(0, 0, 200, 400)];
    [scroll setDocumentView:view];
    [[window contentView] addSubview:scroll];
    [window orderFront:nil];
    attach(view, format, "at the top");
    [view scrollPoint:NSMakePoint(0, 100)];
    show("scrolled");
    attach(view, format, "scrolled, another context");
    [scroll setFrame:NSMakeRect(20, 20, 200, 100)];
    show("smaller clip view");
    attach(view, format, "smaller clip view, another context");
    [view setBounds:NSMakeRect(0, 0, 100, 200)];
    attach(view, format, "scaled bounds");
    [pool release];
    return 0;
}
