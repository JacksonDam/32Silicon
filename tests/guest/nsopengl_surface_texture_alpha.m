// sdk: 10.6
// framework: Cocoa
// framework: OpenGL
// The first picture of a surface that was only cleared, and its alpha, for each way to make the context.
#import <Cocoa/Cocoa.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <stdio.h>

enum { FORMAT, CGL_FROM_FORMAT, FORMAT_FROM_CGL, CGL, WAYS };
static const char *const ways[] = {"NSOpenGLPixelFormat", "its CGL format", "from a CGL format", "CGL only"};

static NSOpenGLContext *context(int way, int alpha)
{
    NSOpenGLPixelFormatAttribute cocoa[] = {NSOpenGLPFADoubleBuffer, NSOpenGLPFAColorSize, 24, alpha ? NSOpenGLPFAAlphaSize : 0, 8, 0};
    CGLPixelFormatAttribute plain[] = {kCGLPFADoubleBuffer, kCGLPFAColorSize, 24, alpha ? kCGLPFAAlphaSize : 0, 8, 0};
    CGLPixelFormatObj cgl = NULL;
    CGLContextObj made = NULL;
    GLint screens = 0;
    NSOpenGLPixelFormat *format = nil;
    if (way >= FORMAT_FROM_CGL) CGLChoosePixelFormat(plain, &cgl, &screens);
    if (way == FORMAT_FROM_CGL) format = [[NSOpenGLPixelFormat alloc] initWithCGLPixelFormatObj:cgl];
    else if (way != CGL) format = [[NSOpenGLPixelFormat alloc] initWithAttributes:cocoa];
    if (way == FORMAT || way == FORMAT_FROM_CGL) return [[NSOpenGLContext alloc] initWithFormat:format shareContext:nil];
    CGLCreateContext(way == CGL ? cgl : [format CGLPixelFormatObj], NULL, &made);
    return [[NSOpenGLContext alloc] initWithCGLContextObj:made];
}

static void clear_only(NSOpenGLContext *c, float red, float green, float blue)
{
    [c makeCurrentContext];
    glClearColor(red, green, blue, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    [c flushBuffer];
}

static void show(const char *what, NSOpenGLContext *c)
{
    GLubyte p[4];
    [c makeCurrentContext];
    glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_TEXTURE_2D);
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0), glVertex2f(-1, -1);
    glTexCoord2f(1, 0), glVertex2f(1, -1);
    glTexCoord2f(1, 1), glVertex2f(1, 1);
    glTexCoord2f(0, 1), glVertex2f(-1, 1);
    glEnd();
    glDisable(GL_TEXTURE_2D);
    glReadPixels(20, 20, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
    printf(" %s %02x%02x%02x alpha %02x", what, p[0], p[1], p[2], p[3]);
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    for (int k = 0; k < 2 * WAYS; ++k) {
        int way = k / 2, alpha = k % 2;
        NSRect r = {{0, 0}, {64, 64}};
        NSOpenGLContext *c[2];
        NSView *views[2];
        for (int j = 0; j < 2; ++j) {
            NSWindow *w = [[NSWindow alloc] initWithContentRect:r styleMask:NSBorderlessWindowMask backing:NSBackingStoreBuffered defer:NO];
            views[j] = [[[NSView alloc] initWithFrame:r] autorelease];
            [w setContentView:views[j]];
            c[j] = context(j ? way : FORMAT, j ? alpha : 1);
            [c[j] setView:views[j]];
        }
        printf("%s, %s:", ways[way], alpha ? "alpha" : "no alpha");
        clear_only(c[1], 1, .5f, 0);
        [c[0] makeCurrentContext];
        GLuint t;
        glGenTextures(1, &t);
        glBindTexture(GL_TEXTURE_2D, t);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        [c[0] createTexture:GL_TEXTURE_2D fromView:views[1] internalFormat:GL_RGBA];
        show("tied", c[0]);
        clear_only(c[1], 0, 1, 0);
        show("swapped", c[0]);
        printf("\n");
        [NSOpenGLContext clearCurrentContext];
        for (int j = 0; j < 2; ++j) [c[j] clearDrawable], [c[j] release];
    }
    [pool release];
    return 0;
}
