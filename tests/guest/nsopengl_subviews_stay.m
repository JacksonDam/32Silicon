#import <Foundation/Foundation.h>
#if !__OBJC2__
@class NSExtensionContext;
@interface NSItemProvider : NSObject
@end
#endif
#import <AppKit/AppKit.h>
#include <OpenGL/gl.h>
#include <stdio.h>

/* An OpenGL view that leaves its subviews alone is resized, and moved from its window to a larger one, as games do that go to
   full screen. All of the view shows the drawing. */
@interface Stays : NSView
@end
@implementation Stays
- (void)resizeSubviewsWithOldSize:(NSSize)size { (void)size; }
@end

static NSOpenGLContext *context;

static void draw(const char *when, NSView *view)
{
    int w = (int)[view bounds].size.width, h = (int)[view bounds].size.height;
    int at[2][2] = {{5, 5}, {w - 5, h - 5}};
    GLint size[4];
    [context update];
    glViewport(0, 0, w, h);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glColor3f(0, 1, 0);
    glRectf(-1, -1, 1, 1);
    glGetIntegerv(GL_VIEWPORT, size);
    printf("%s, %dx%d:", when, size[2], size[3]);
    for (int k = 0; k < 2; ++k) {
        unsigned char p[4] = {0};
        glReadPixels(at[k][0], at[k][1], 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
        printf(" %d %d %d", p[0], p[1], p[2]);
    }
    printf(", error %d\n", (int)glGetError());
    [context flushBuffer];
}

static NSWindow *window(int width, int height, NSUInteger style)
{
    return [[NSWindow alloc] initWithContentRect:NSMakeRect(50, 50, width, height) styleMask:style backing:NSBackingStoreBuffered defer:NO];
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSOpenGLPixelFormatAttribute attributes[] = {NSOpenGLPFADoubleBuffer, NSOpenGLPFAColorSize, 24, 0};
    [NSApplication sharedApplication];
    NSOpenGLPixelFormat *format = [[NSOpenGLPixelFormat alloc] initWithAttributes:attributes];
    context = [[NSOpenGLContext alloc] initWithFormat:format shareContext:nil];
    Class kinds[] = {[NSView class], [Stays class]};
    for (int k = 0; k < 2; ++k) {
        printf("%s\n", object_getClassName((id)kinds[k]));
        NSWindow *small = window(320, 200, NSTitledWindowMask), *large = window(700, 500, NSBorderlessWindowMask);
        NSView *view = [[[kinds[k] alloc] initWithFrame:[[small contentView] bounds]] autorelease];
        [small setContentView:view];
        [context setView:view];
        [context makeCurrentContext];
        draw("in its window", view);
        [small setContentSize:NSMakeSize(400, 300)];
        draw("larger window", view);
        [view removeFromSuperview];
        [large setContentView:view];
        draw("another window", view);
        [view removeFromSuperview];
        [small setContentView:view];
        draw("back again", view);
        [view removeFromSuperview];
        [context clearDrawable];
    }
    [pool drain];
    return 0;
}
