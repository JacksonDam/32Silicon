// sdk: 10.6
// The front buffer of a window, first used when the next picture is begun, holds the picture on the screen. The window is never shown.
#import <Cocoa/Cocoa.h>
#import <OpenGL/OpenGL.h>
#import <OpenGL/gl.h>
#include <stdio.h>

static void clear_to(int x, int width, float red, float green, float blue)
{
    glEnable(GL_SCISSOR_TEST);
    glScissor(x, 0, width, 30);
    glClearColor(red, green, blue, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
}

static void show(const char *what, GLenum from)
{
    static const int at[3][2] = {{5, 5}, {30, 5}, {30, 25}};
    printf("%s:", what);
    glReadBuffer(from);
    for (int k = 0; k < 3; ++k) {
        GLubyte p[4] = {0};
        glReadPixels(at[k][0], at[k][1], 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
        printf(" %02x%02x%02x", p[0], p[1], p[2]);
    }
    printf(" error %x\n", glGetError());
}

int main(void)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    [NSApplication sharedApplication];
    for (int samples = 0; samples <= 4; samples += 4) {
        NSOpenGLPixelFormatAttribute list[] = {NSOpenGLPFADoubleBuffer, NSOpenGLPFAColorSize, 24, samples ? NSOpenGLPFASampleBuffers : 0, 1,
                                               NSOpenGLPFASamples, samples, 0};
        NSOpenGLPixelFormat *format = [[NSOpenGLPixelFormat alloc] initWithAttributes:list];
        NSOpenGLContext *context = [[NSOpenGLContext alloc] initWithFormat:format shareContext:nil];
        NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(100, 100, 40, 30) styleMask:NSBorderlessWindowMask
                                                         backing:NSBackingStoreBuffered defer:NO];
        printf("%d samples\n", samples);
        [context setView:[window contentView]];
        [context makeCurrentContext];
        glDrawBuffer(GL_BACK);
        clear_to(0, 40, 0, 0, 1);
        glEnable(GL_SCISSOR_TEST), glScissor(20, 20, 20, 10);
        glClearColor(1, 1, 1, 1), glClear(GL_COLOR_BUFFER_BIT);
        [context flushBuffer];
        clear_to(0, 40, 1, 0, 0);
        glDrawBuffer(GL_FRONT);
        clear_to(0, 20, 0, 1, 0);
        glFlush();
        show("front", GL_FRONT);
        show("back", GL_BACK);
        glDrawBuffer(GL_BACK);
        [context flushBuffer];
        show("front, handed over", GL_FRONT);
        [NSOpenGLContext clearCurrentContext];
        [context release];
    }
    [pool release];
    return 0;
}
