// sdk: 10.6
// framework: Cocoa
// framework: OpenGL
// -[NSOpenGLContext createTexture:fromView:internalFormat:]: a texture of one view's context shows another view.
#import <Cocoa/Cocoa.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <stdio.h>

static void fill(NSOpenGLContext *context, float red, float green, float blue, float upper)
{
    [context makeCurrentContext];
    glClearColor(red, green, blue, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, 32, 64, 32);
    glClearColor(upper, upper, upper, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
    [context flushBuffer];
}

static void show(const char *what, NSOpenGLContext *context, GLenum target, float size)
{
    GLubyte low[4], high[4];
    [context makeCurrentContext];
    glEnable(target);
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0), glVertex2f(-1, -1);
    glTexCoord2f(size, 0), glVertex2f(1, -1);
    glTexCoord2f(size, size), glVertex2f(1, 1);
    glTexCoord2f(0, size), glVertex2f(-1, 1);
    glEnd();
    glDisable(target);
    glReadPixels(20, 20, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, low);
    glReadPixels(20, 80, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, high);
    printf("%s: %d %d %d, above %d %d %d\n", what, low[0], low[1], low[2], high[0], high[1], high[2]);
    [context flushBuffer];
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    NSOpenGLPixelFormatAttribute attributes[] = {NSOpenGLPFADoubleBuffer, NSOpenGLPFAColorSize, 24, 0};
    NSOpenGLPixelFormat *format = [[NSOpenGLPixelFormat alloc] initWithAttributes:attributes];
    NSRect big = {{0, 0}, {100, 100}}, small = {{0, 0}, {64, 64}};
    NSWindow *window = [[NSWindow alloc] initWithContentRect:big styleMask:NSTitledWindowMask backing:NSBackingStoreBuffered defer:NO];
    NSWindow *hidden = [[NSWindow alloc] initWithContentRect:small styleMask:NSBorderlessWindowMask backing:NSBackingStoreBuffered defer:NO];
    NSOpenGLView *view = [[NSOpenGLView alloc] initWithFrame:big pixelFormat:format];
    NSView *plain = [[NSView alloc] initWithFrame:small];
    [window setContentView:view];
    [hidden setContentView:plain];
    NSOpenGLContext *reader = [view openGLContext], *drawn = [[NSOpenGLContext alloc] initWithFormat:format shareContext:nil];
    [drawn setView:plain];
    fill(drawn, 1, 0, 0, 1);

    GLuint t[2];
    GLenum targets[2] = {GL_TEXTURE_2D, GL_TEXTURE_RECTANGLE_EXT};
    [reader makeCurrentContext];
    glGenTextures(2, t);
    for (int k = 0; k < 2; ++k) {
        [reader makeCurrentContext];
        glBindTexture(targets[k], t[k]);
        glTexParameteri(targets[k], GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(targets[k], GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        [reader createTexture:targets[k] fromView:plain internalFormat:GL_RGBA];
        show(k ? "rectangle" : "2D", reader, targets[k], k ? 64 : 1);
        fill(drawn, 0, k, 1, .2f);
        show("after flushBuffer", reader, targets[k], k ? 64 : 1);
    }

    [NSOpenGLContext clearCurrentContext];
    [drawn clearDrawable];
    [drawn release];
    [pool release];
    return 0;
}
