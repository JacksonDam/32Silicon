// sdk: 10.6
// A context of AppKit draws with the samples its pixel format asks for: in a window, which is never shown here, and in a pixel buffer.
#import <Cocoa/Cocoa.h>
#import <OpenGL/OpenGL.h>
#import <OpenGL/gl.h>
#import <OpenGL/glext.h>
#include <stdio.h>

enum { SIZE = 64 };

static void triangle(const char *what)
{
    static GLubyte p[SIZE * SIZE * 4];
    GLint buffers = -1, samples = -1, depth = -1, stencil = -1;
    int between = 0;
    glGetIntegerv(GL_SAMPLE_BUFFERS, &buffers), glGetIntegerv(GL_SAMPLES, &samples);
    glGetIntegerv(GL_DEPTH_BITS, &depth), glGetIntegerv(GL_STENCIL_BITS, &stencil);
    glViewport(0, 0, SIZE, SIZE);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glColor3f(1, 1, 1);
    glBegin(GL_TRIANGLES);
    glVertex2f(-0.9f, -0.8f), glVertex2f(0.95f, -0.6f), glVertex2f(-0.6f, 0.9f);
    glEnd();
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, SIZE, SIZE, GL_RGBA, GL_UNSIGNED_BYTE, p);
    for (int k = 0; k < SIZE * SIZE; ++k) between += p[4 * k] != 0 && p[4 * k] != 255;
    printf("  %s: buffers %d samples %d, depth %d stencil %d, smooth edge %d, error %x\n", what, buffers, samples, depth > 0, stencil > 0, between > 20, glGetError());
}

static void run(const char *name, const NSOpenGLPixelFormatAttribute *list)
{
    NSOpenGLPixelFormat *format = [[NSOpenGLPixelFormat alloc] initWithAttributes:list];
    NSOpenGLContext *context = [[NSOpenGLContext alloc] initWithFormat:format shareContext:nil];
    NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(100, 100, SIZE, SIZE) styleMask:NSBorderlessWindowMask
                                                     backing:NSBackingStoreBuffered defer:NO];
    puts(name);
    [context setView:[window contentView]];
    [context makeCurrentContext];
    triangle("window");
    [context flushBuffer];
    triangle("next picture");
    [window setContentSize:NSMakeSize(SIZE + 20, SIZE + 10)];
    [context update];
    triangle("another size");
    [context clearDrawable];
    NSOpenGLPixelBuffer *pixels = [[NSOpenGLPixelBuffer alloc] initWithTextureTarget:GL_TEXTURE_2D textureInternalFormat:GL_RGBA
                                                               textureMaxMipMapLevel:0 pixelsWide:SIZE pixelsHigh:SIZE];
    [context setPixelBuffer:pixels cubeMapFace:0 mipMapLevel:0 currentVirtualScreen:[context currentVirtualScreen]];
    [context makeCurrentContext];
    triangle("pixel buffer");
    glFlush();
    glFinish();
    [NSOpenGLContext clearCurrentContext];
    [context release];
    [window release];
}

int main(void)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    [NSApplication sharedApplication];
    static const NSOpenGLPixelFormatAttribute plain[] = {NSOpenGLPFADoubleBuffer, NSOpenGLPFAColorSize, 24, 0},
        four[] = {NSOpenGLPFADoubleBuffer, NSOpenGLPFAColorSize, 24, NSOpenGLPFADepthSize, 24, NSOpenGLPFASampleBuffers, 1, NSOpenGLPFASamples, 4, 0},
        single[] = {NSOpenGLPFAColorSize, 24, NSOpenGLPFADepthSize, 24, NSOpenGLPFAStencilSize, 8, NSOpenGLPFASampleBuffers, 1, NSOpenGLPFASamples, 2, 0};
    run("two buffers", plain);
    run("two buffers, four samples", four);
    run("one buffer, two samples", single);
    [pool release];
    return 0;
}
