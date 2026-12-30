#import <Foundation/Foundation.h>
#if !__OBJC2__
@class NSExtensionContext;
@interface NSItemProvider : NSObject
@end
#endif
#import <AppKit/AppKit.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <stdio.h>

/* What is drawn into gets another size after a glClear and before anything is drawn: the drawing covers the new size.
   So it does when a texture gets another size that was drawn into. */
static void show(const char *what, const int at[][2], int n)
{
    printf("%s:", what);
    for (int k = 0; k < n; ++k) {
        unsigned char p[4] = {0};
        glReadPixels(at[k][0], at[k][1], 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
        printf(" %d %d %d", p[0], p[1], p[2]);
    }
    printf(", error %d\n", (int)glGetError());
}

static void clear(float r, float g, float b)
{
    glClearColor(r, g, b, 1);
    glClear(GL_COLOR_BUFFER_BIT);
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSOpenGLPixelFormatAttribute attributes[] = {NSOpenGLPFADoubleBuffer, NSOpenGLPFAColorSize, 24, 0};
    static const int sizes[][2] = {{640, 400}, {300, 150}, {800, 600}, {640, 480}};
    [NSApplication sharedApplication];
    NSOpenGLPixelFormat *format = [[NSOpenGLPixelFormat alloc] initWithAttributes:attributes];
    NSOpenGLContext *context = [[NSOpenGLContext alloc] initWithFormat:format shareContext:nil];
    NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(50, 50, 900, 700) styleMask:NSBorderlessWindowMask
                                                     backing:NSBackingStoreBuffered defer:NO];
    NSView *view = [[[NSView alloc] initWithFrame:NSMakeRect(0, 0, 320, 200)] autorelease];
    [[window contentView] addSubview:view];
    [context setView:view];
    [context makeCurrentContext];
    clear(1, 0, 0);
    [context flushBuffer];
    for (int k = 0; k < 4; ++k) {
        int w = sizes[k][0], h = sizes[k][1];
        const int at[3][2] = {{5, 5}, {w - 5, h - 5}, {w / 2, h / 2}};
        char what[64];
        clear(1, 0, 0);
        [view setFrameSize:NSMakeSize(w, h)];
        [context update];
        glViewport(0, 0, w, h);
        glColor3f(0, 1, 0);
        glRectf(-1, -1, 1, 1);
        glColor3f(0, 0, 1);
        glRectf(-0.5f, -0.5f, 0.5f, 0.5f);
        snprintf(what, sizeof(what), "view %dx%d", w, h);
        show(what, at, 3);
        [context flushBuffer];
        clear(0, 0.2f, 1);
        glRectf(-0.5f, -0.5f, 0.5f, 0.5f);
        show("  the next frame", at, 2);
        [context flushBuffer];
    }

    GLuint texture, frame;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glGenFramebuffersEXT(1, &frame);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, frame);
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, texture, 0);
    static const int edges[] = {256, 100, 512};
    for (int k = 0; k < 6; ++k) {
        int edge = edges[k % 3];
        const int at[2][2] = {{5, 5}, {edge - 5, edge - 5}};
        char what[64];
        clear(1, 0, 0);
        if (k >= 3) glRectf(-1, -1, 1, 1);
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, edge, edge, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        glBindTexture(GL_TEXTURE_2D, 0);
        glViewport(0, 0, edge, edge);
        glColor3f(0, 1, 0);
        glRectf(-1, -1, 1, 1);
        snprintf(what, sizeof(what), "texture %dx%d after a %s", edge, edge, k < 3 ? "clear" : "drawing");
        show(what, at, 2);
        glColor3f(0, 0, 1);
    }
    [pool drain];
    return 0;
}
