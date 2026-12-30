// sdk: 10.6
// A full screen window that ends below the camera of a MacBook, and a program that draws for the whole display as Unity does.
#import <AppKit/AppKit.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <stdio.h>

enum { STRIP = 33, FULL_SCREEN = 1 << 14 };

@interface NSWindow (Later)
- (void)toggleFullScreen:(id)sender;
@end

static void wait_a_moment(void)
{
    [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.2]];
}

/* draws a picture with a blue row at its top in the given height and says where that row is */
static void frames(const char *name, NSOpenGLContext *context, int width, int height, int blit)
{
    static GLuint framebuffer, texture;
    for (int k = 0; k < 4; ++k) {
        if (blit) {
            if (!framebuffer) {
                glGenFramebuffersEXT(1, &framebuffer);
                glGenTextures(1, &texture);
                glBindTexture(GL_TEXTURE_2D, texture);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 64, 32, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
                glBindTexture(GL_TEXTURE_2D, 0);
                glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, framebuffer);
                glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, texture, 0);
            }
            glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, framebuffer);
        }
        glViewport(0, 0, blit ? 64 : width, blit ? 32 : height);
        glClearColor(1, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glColor3f(0, 0, 1);
        glRectf(-1, 0.9, 1, 1);
        if (blit) {
            glBindFramebufferEXT(GL_DRAW_FRAMEBUFFER_EXT, 0);
            glBlitFramebufferEXT(0, 0, 64, 32, 0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
            glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
        }
        glFinish();
        if (k == 3) {
            unsigned char p[4] = {0};
            glReadPixels(width / 2, height - 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
            printf("%s: top row %02x%02x%02x", name, p[0], p[1], p[2]);
            glGetError();
        }
        [context flushBuffer];
    }
    printf("\n");
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    CGRect display = CGDisplayBounds(CGMainDisplayID());
    int width = (int)display.size.width, height = (int)display.size.height;
    NSOpenGLPixelFormatAttribute format[] = {NSOpenGLPFAColorSize, 24, NSOpenGLPFADoubleBuffer, 0};
    NSOpenGLContext *context = [[NSOpenGLContext alloc] initWithFormat:[[[NSOpenGLPixelFormat alloc] initWithAttributes:format] autorelease] shareContext:nil];
    NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 640, 480) styleMask:NSBorderlessWindowMask
                                                     backing:NSBackingStoreBuffered defer:NO];
    [window setCollectionBehavior:1 << 7];
    [window orderFront:nil];
    [context setView:[window contentView]];
    [context makeCurrentContext];
    frames("in a window", context, 640, 480, 0);
    [window toggleFullScreen:nil];
    wait_a_moment();
    [window setFrame:NSMakeRect(0, 0, width, height - STRIP) display:NO];
    [context update];
    printf("full screen %d, view short of the display by %d\n", ([window styleMask] & FULL_SCREEN) != 0, height - (int)[[window contentView] bounds].size.height);
    frames("drawn for the view", context, width, height - STRIP, 0);
    frames("drawn for the display", context, width, height, 0);
    frames("shown by a blit", context, width, height, 1);
    frames("for the view again", context, width, height - STRIP, 0);
    [window toggleFullScreen:nil];
    wait_a_moment();
    [window setFrame:NSMakeRect(0, 0, 640, 480) display:NO];
    [context update];
    frames("in a window again", context, 640, 480, 0);
    [pool drain];
    return 0;
}
