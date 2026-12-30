#import <Foundation/Foundation.h>
#if !__OBJC2__
@class NSExtensionContext;
@interface NSItemProvider : NSObject
@end
#endif
#import <AppKit/AppKit.h>
#include <OpenGL/gl.h>
#include <stdio.h>

/* Two contexts draw in one view. It gets another size while one of them has a drawing that was never shown; after its update each has
   all of the view. */
int main(void)
{
    static const int sizes[] = {100, 150, 40, 190};
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSOpenGLPixelFormatAttribute attributes[] = {NSOpenGLPFADoubleBuffer, NSOpenGLPFAColorSize, 24, 0};
    [NSApplication sharedApplication];
    NSOpenGLPixelFormat *format = [[NSOpenGLPixelFormat alloc] initWithAttributes:attributes];
    NSOpenGLContext *contexts[2];
    NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(50, 50, 200, 200) styleMask:NSBorderlessWindowMask
                                                     backing:NSBackingStoreBuffered defer:NO];
    NSView *view = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 100, 100)];
    [[window contentView] addSubview:view];
    for (int k = 0; k < 2; ++k) {
        contexts[k] = [[NSOpenGLContext alloc] initWithFormat:format shareContext:nil];
        [contexts[k] setView:view];
    }
    for (int n = 0; n < 4; ++n) {
        int size = sizes[n];
        [view setFrameSize:NSMakeSize(size, size)];
        for (int k = 0; k < 2; ++k) {
            unsigned char p[4] = {0};
            [contexts[k] makeCurrentContext];
            [contexts[k] update];
            glClearColor(k, 1, 0, 1);
            glClear(GL_COLOR_BUFFER_BIT);
            glReadPixels(size - 2, size - 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
            printf("%d, context %d: %d %d %d, error %d\n", size, k, p[0], p[1], p[2], (int)glGetError());
        }
    }
    [pool drain];
    return 0;
}
