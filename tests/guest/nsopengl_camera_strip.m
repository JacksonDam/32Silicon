// sdk: 10.6
// A MacBook with a camera in its picture: AppKit's full screen window ends 32 points below the top of the display. A program that
// draws for the whole display, and takes the pointer's distance from the display's top for the one from its view's top as Unity
// does, needs a display that is as high as that window.
#import <AppKit/AppKit.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <stdio.h>

enum { WIDTH = 1512, HEIGHT = 982 - 32, FULL_SCREEN = 1 << 14 };

@interface NSWindow (Later)
- (void)toggleFullScreen:(id)sender;
@end

static void draw(NSOpenGLContext *context, int width, int height)
{
    for (int k = 0; k < 3; ++k) {
        glViewport(0, 0, width, height);
        glClearColor(1, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glColor3f(0, 0, 1);
        glRectf(-1, 0.8, 1, 1);
        glFinish();
        if (k == 2) {
            unsigned char column[HEIGHT][4];
            int row = 0;
            glReadPixels(width / 2, 0, 1, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, column);
            while (row < HEIGHT && column[row][2] < 128) ++row;
            printf("the blue bar goes from row %d to %d of the view\n", row, column[HEIGHT - 1][2] >= 128 ? HEIGHT : -1);
        }
        [context flushBuffer];
    }
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    NSOpenGLPixelFormatAttribute format[] = {NSOpenGLPFAColorSize, 24, NSOpenGLPFADoubleBuffer, 0};
    NSOpenGLContext *context = [[NSOpenGLContext alloc] initWithFormat:[[[NSOpenGLPixelFormat alloc] initWithAttributes:format] autorelease] shareContext:nil];
    NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 640, 480) styleMask:NSBorderlessWindowMask
                                                     backing:NSBackingStoreBuffered defer:NO];
    [window setCollectionBehavior:1 << 7];
    [window orderFront:nil];
    [context setView:[window contentView]];
    [context makeCurrentContext];
    [window toggleFullScreen:nil];
    [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.2]];
    [window setFrame:NSMakeRect(0, 0, WIDTH, HEIGHT) display:NO];
    [context update];
    CGRect display = CGDisplayBounds(CGMainDisplayID());
    NSRect view = [[window contentView] bounds], screen = [[NSScreen mainScreen] frame];
    printf("full screen %d, view %.0fx%.0f, display %.0fx%.0f, screen %.0fx%.0f\n", ([window styleMask] & FULL_SCREEN) != 0, view.size.width,
           view.size.height, display.size.width, display.size.height, screen.size.width, screen.size.height);
    draw(context, (int)display.size.width, (int)display.size.height);
    [pool drain];
    return 0;
}
