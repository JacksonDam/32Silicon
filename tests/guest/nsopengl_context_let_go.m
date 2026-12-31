// CGLReleaseContext leaves the picture to an NSOpenGLContext that holds the context too. CGLDestroyContext and CGLClearDrawable
// take it away, until that object is told to update.
#import <Foundation/Foundation.h>
#if !__OBJC2__
@class NSExtensionContext;
@interface NSItemProvider : NSObject
@end
#endif
#import <AppKit/AppKit.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <stdio.h>

static NSOpenGLContext *object;
static CGLContextObj context;

static void says(const char *what)
{
    GLint drawable = -1, viewport[4] = {0};
    unsigned char p[4] = {0};
    CGLGetParameter(context, kCGLCPHasDrawable, &drawable);
    printf("%s: drawable %d, view %d", what, (int)drawable, [object view] != nil);
    if (drawable) {
        glClearColor(0, 1, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glGetIntegerv(GL_VIEWPORT, viewport);
        glReadPixels(5, 5, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
        printf(", at %d %d %d %d, %02x%02x%02x, error %x", (int)viewport[0], (int)viewport[1], (int)viewport[2], (int)viewport[3], p[0], p[1], p[2],
               (int)glGetError());
        [object flushBuffer];
    }
    puts("");
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    CGLPixelFormatAttribute attributes[] = {kCGLPFADoubleBuffer, kCGLPFAColorSize, (CGLPixelFormatAttribute)24, (CGLPixelFormatAttribute)0};
    CGLPixelFormatObj format;
    GLint screens;
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyProhibited];
    CGLChoosePixelFormat(attributes, &format, &screens);
    for (int destroy = 0; destroy < 2; ++destroy) {
        NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(-3000, -3000, 200, 100) styleMask:NSBorderlessWindowMask
                                                         backing:NSBackingStoreBuffered defer:NO];
        NSView *view = [window contentView];
        NSAutoreleasePool *inner = [[NSAutoreleasePool alloc] init];
        CGLCreateContext(format, NULL, &context);
        object = [[NSOpenGLContext alloc] initWithCGLContextObj:context];
        [object makeCurrentContext];
        says("no view");
        [object setView:view];
        says("a view");
        if (destroy) glViewport(1, 2, 30, 40), CGLDestroyContext(context);
        else CGLReleaseContext(context);
        says(destroy ? "destroyed" : "released");
        [object makeCurrentContext];
        says("current again");
        [object update];
        says("updated");
        [object setView:view];
        says("the same view");
        glViewport(1, 2, 30, 40);
        CGLClearDrawable(context);
        says("cleared");
        [view setFrameSize:NSMakeSize(120, 60)];
        says("resized");
        [object update];
        says("updated");
        [object clearDrawable];
        says("no view again");
        [object update];
        says("updated");
        [object setView:view];
        says("a view again");
        [NSOpenGLContext clearCurrentContext];
        CGLRetainContext(context);
        [object release];
        object = nil;
        [inner drain];
        says("without the object");
        printf("%d views in the view\n", (int)[[view subviews] count]);
        CGLReleaseContext(context);
        [window close];
    }
    CGLDestroyPixelFormat(format);
    [pool drain];
    return 0;
}
