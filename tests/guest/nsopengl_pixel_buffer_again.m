// sdk: 10.6
// A pixel buffer that is drawn into again still has its picture, whatever its context or another one drew into in between.
#import <Cocoa/Cocoa.h>
#import <OpenGL/OpenGL.h>
#import <OpenGL/gl.h>
#import <OpenGL/glext.h>
#include <stdio.h>

static NSOpenGLContext *a, *b;

static void clear_to(float red, float green, float blue)
{
    glClearColor(red, green, blue, 1);
    glClear(GL_COLOR_BUFFER_BIT);
}

static void corner(float red, float green, float blue)
{
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, 0, 4, 4);
    clear_to(red, green, blue);
}

static void pixels(const char *what)
{
    GLubyte p[2][4] = {{0}};
    glReadPixels(2, 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p[0]);
    glReadPixels(6, 6, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p[1]);
    printf("  %s: %02x%02x%02x %02x%02x%02x error %x\n", what, p[0][0], p[0][1], p[0][2], p[1][0], p[1][1], p[1][2], glGetError());
}

static NSOpenGLPixelBuffer *buffer(GLenum target, GLenum format, int level, int size)
{
    return [[[NSOpenGLPixelBuffer alloc] initWithTextureTarget:target textureInternalFormat:format textureMaxMipMapLevel:level
                                                    pixelsWide:size pixelsHigh:size] autorelease];
}

static void into(NSOpenGLContext *context, NSOpenGLPixelBuffer *pb, GLenum face, int level)
{
    [context setPixelBuffer:pb cubeMapFace:face mipMapLevel:level currentVirtualScreen:[context currentVirtualScreen]];
    [context makeCurrentContext];
}

static void texture(const char *what, NSOpenGLContext *context, NSOpenGLPixelBuffer *pb, GLenum source)
{
    GLuint name;
    GLubyte p[16 * 16 * 4] = {0};
    [context makeCurrentContext];
    glGenTextures(1, &name);
    glBindTexture(GL_TEXTURE_2D, name);
    [context setTextureImageToPixelBuffer:pb colorBuffer:source];
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, p);
    const GLubyte *one = p + 4 * (2 * 16 + 2), *two = p + 4 * (6 * 16 + 6);
    printf("  %s: %02x%02x%02x %02x%02x%02x error %x\n", what, one[0], one[1], one[2], two[0], two[1], two[2], glGetError());
    glDeleteTextures(1, &name);
}

static void run(int samples)
{
    NSOpenGLPixelFormatAttribute list[] = {NSOpenGLPFADoubleBuffer, NSOpenGLPFAColorSize, 24, NSOpenGLPFAAlphaSize, 8, NSOpenGLPFADepthSize, 24,
                                           samples ? NSOpenGLPFASampleBuffers : 0, 1, NSOpenGLPFASamples, samples, 0};
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    NSOpenGLPixelFormat *format = [[[NSOpenGLPixelFormat alloc] initWithAttributes:list] autorelease];
    a = [[[NSOpenGLContext alloc] initWithFormat:format shareContext:nil] autorelease];
    b = [[[NSOpenGLContext alloc] initWithFormat:format shareContext:a] autorelease];
    NSOpenGLPixelBuffer *p = buffer(GL_TEXTURE_2D, GL_RGBA, 1, 16), *q = buffer(GL_TEXTURE_2D, GL_RGBA, 0, 16), *small = buffer(GL_TEXTURE_2D, GL_RGBA, 0, 8),
                        *cube = buffer(GL_TEXTURE_CUBE_MAP, GL_RGBA, 0, 16), *depth = buffer(GL_TEXTURE_2D, GL_DEPTH_COMPONENT, 0, 16),
                        *other = buffer(GL_TEXTURE_2D, GL_DEPTH_COMPONENT, 0, 16);
    printf("%d samples\n", samples);

    into(a, p, 0, 0);
    clear_to(0, 1, 0);
    into(a, q, 0, 0);
    clear_to(1, 0, 0);
    into(a, p, 0, 0);
    pixels("green again");
    texture("its texture", a, p, GL_BACK);
    corner(0, 0, 1);
    glDisable(GL_SCISSOR_TEST);
    pixels("with a blue corner");
    into(a, small, 0, 0);
    clear_to(1, 1, 1);
    into(a, q, 0, 0);
    pixels("red again");
    corner(1, 1, 0);
    into(a, p, 0, 0);
    pixels("the scissor is on");
    glDisable(GL_SCISSOR_TEST);
    into(a, p, 0, 1);
    clear_to(0, 1, 1);
    into(a, p, 0, 0);
    pixels("after its next level");
    into(a, p, 0, 1);
    pixels("the next level");

    for (int k = 0; k < 6; ++k) into(a, cube, GL_TEXTURE_CUBE_MAP_POSITIVE_X + k, 0), clear_to(k & 1, k >> 1 & 1, k >> 2 & 1);
    for (int k = 0; k < 6; k += 5) into(a, cube, GL_TEXTURE_CUBE_MAP_POSITIVE_X + k, 0), pixels(k ? "last side" : "first side");

    into(a, p, 0, 0);
    into(b, p, 0, 0);
    pixels("another context");
    corner(1, 0, 1);
    glDisable(GL_SCISSOR_TEST);
    into(a, p, 0, 0);
    pixels("and back");
    into(a, p, 0, 0);
    pixels("twice the same");
    [a flushBuffer];
    corner(0, 0, 0);
    glDisable(GL_SCISSOR_TEST);
    into(a, q, 0, 0);
    texture("the other one's front", a, q, GL_FRONT);
    texture("what was left", a, p, GL_BACK);

    GLfloat d[3] = {-1, -1, -1};
    into(a, depth, 0, 0);
    glClearDepth(0.25), glClear(GL_DEPTH_BUFFER_BIT);
    into(a, other, 0, 0);
    glClearDepth(0.75), glClear(GL_DEPTH_BUFFER_BIT);
    into(a, depth, 0, 0);
    glReadPixels(3, 3, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, d);
    glEnable(GL_SCISSOR_TEST), glScissor(0, 0, 4, 4);
    glClearDepth(0.5), glClear(GL_DEPTH_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
    into(a, other, 0, 0);
    glReadPixels(3, 3, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, d + 1);
    into(a, depth, 0, 0);
    glReadPixels(8, 8, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, d + 2);
    printf("  depths %.2f %.2f %.2f error %x\n", d[0], d[1], d[2], glGetError());

    NSWindow *window = [[[NSWindow alloc] initWithContentRect:NSMakeRect(100, 100, 40, 30) styleMask:NSBorderlessWindowMask
                                                      backing:NSBackingStoreBuffered defer:NO] autorelease];
    [window setReleasedWhenClosed:NO];
    for (int k = 0; k < 2; ++k) {
        GLubyte far[4] = {0};
        if (k) into(b, q, 0, 0), clear_to(1, 0, 0);
        [a setView:[window contentView]];
        [a makeCurrentContext];
        glViewport(0, 0, 40, 30);
        clear_to(0.2f, 0.4f, 0.6f);
        glReadPixels(39, 29, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, far);
        printf("  window: %02x%02x%02x error %x\n", far[0], far[1], far[2], glGetError());
        [a flushBuffer];
        into(a, q, 0, 0);
        pixels("after the window");
        clear_to(0, 0, 1);
    }
    [NSOpenGLContext clearCurrentContext];
    [pool release];
}

static void window_first(void)
{
    NSOpenGLPixelFormatAttribute list[] = {NSOpenGLPFADoubleBuffer, NSOpenGLPFAColorSize, 24, 0};
    NSOpenGLPixelFormat *format = [[[NSOpenGLPixelFormat alloc] initWithAttributes:list] autorelease];
    NSOpenGLContext *context = [[[NSOpenGLContext alloc] initWithFormat:format shareContext:nil] autorelease];
    NSWindow *window = [[[NSWindow alloc] initWithContentRect:NSMakeRect(100, 100, 40, 30) styleMask:NSBorderlessWindowMask
                                                      backing:NSBackingStoreBuffered defer:NO] autorelease];
    GLint box[4] = {0};
    [window setReleasedWhenClosed:NO];
    [context setView:[window contentView]];
    [context makeCurrentContext];
    glViewport(2, 3, 30, 20);
    into(context, buffer(GL_TEXTURE_2D, GL_RGBA, 0, 16), 0, 0);
    glGetIntegerv(GL_VIEWPORT, box);
    printf("viewport of the window %d %d %d %d\n", box[0], box[1], box[2], box[3]);
    [NSOpenGLContext clearCurrentContext];
}

int main(void)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    [NSApplication sharedApplication];
    window_first();
    run(0);
    run(4);
    [pool release];
    return 0;
}
