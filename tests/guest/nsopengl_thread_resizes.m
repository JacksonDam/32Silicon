#import <Foundation/Foundation.h>
#if !__OBJC2__
@class NSExtensionContext;
@interface NSItemProvider : NSObject
@end
#endif
#import <AppKit/AppKit.h>
#include <OpenGL/gl.h>
#include <pthread.h>
#include <stdio.h>

/* The thread that draws an OpenGL view gives it another size, and draws all of it at once. One of the views leaves its subviews alone. */
@interface Stays : NSView
@end
@implementation Stays
- (void)resizeSubviewsWithOldSize:(NSSize)size { (void)size; }
@end

static NSOpenGLContext *context;

static void draw(NSView *view)
{
    int w = (int)[view bounds].size.width, h = (int)[view bounds].size.height;
    unsigned char p[4] = {0};
    [context update];
    glViewport(0, 0, w, h);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glColor3f(0, 1, 0);
    glRectf(-1, -1, 1, 1);
    glReadPixels(w - 5, h - 5, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
    printf("%dx%d: %d %d %d, error %d\n", w, h, p[0], p[1], p[2], (int)glGetError());
    [context flushBuffer];
}

static void *work(void *view)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [context makeCurrentContext];
    draw(view);
    [(NSView *)view setFrameSize:NSMakeSize(600, 450)];
    draw(view);
    [(NSView *)view setFrameSize:NSMakeSize(200, 150)];
    draw(view);
    [(NSView *)view setFrameSize:NSMakeSize(640, 480)];
    draw(view);
    [NSOpenGLContext clearCurrentContext];
    [pool drain];
    return NULL;
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSOpenGLPixelFormatAttribute attributes[] = {NSOpenGLPFADoubleBuffer, NSOpenGLPFAColorSize, 24, 0};
    [NSApplication sharedApplication];
    NSOpenGLPixelFormat *format = [[NSOpenGLPixelFormat alloc] initWithAttributes:attributes];
    context = [[NSOpenGLContext alloc] initWithFormat:format shareContext:nil];
    NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(50, 50, 700, 500) styleMask:NSBorderlessWindowMask
                                                     backing:NSBackingStoreBuffered defer:NO];
    Class kinds[] = {[NSView class], [Stays class]};
    for (int k = 0; k < 2; ++k) {
        printf("%s\n", object_getClassName((id)kinds[k]));
        NSView *view = [[[kinds[k] alloc] initWithFrame:NSMakeRect(0, 0, 320, 200)] autorelease];
        pthread_t thread;
        [[window contentView] addSubview:view];
        [context setView:view];
        pthread_create(&thread, NULL, work, view);
        pthread_join(thread, NULL);
        [context clearDrawable];
        [view removeFromSuperview];
    }
    [pool drain];
    return 0;
}
