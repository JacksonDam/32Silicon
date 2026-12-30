// sdk: 10.6
// What a context draws into the faces and levels of a pixel buffer stays there and is the texture of another context.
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

static void pixel(const char *what, int x, int y)
{
    GLubyte p[4] = {0};
    glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
    printf("  %s %02x%02x%02x%02x error %x\n", what, p[0], p[1], p[2], p[3], glGetError());
}

static void triangle_strip(GLenum target, float size)
{
    clear_to(0, 0, 0);
    glEnable(target);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glBegin(GL_TRIANGLE_STRIP);
    for (int k = 0; k < 4; ++k) glTexCoord2f((k & 1) * size, (k >> 1) * size), glVertex2i((k & 1) * 2 - 1, (k >> 1) * 2 - 1);
    glEnd();
    glDisable(target);
}

static NSOpenGLPixelBuffer *buffer(GLenum target, GLenum format, int level, int width, int height)
{
    return [[NSOpenGLPixelBuffer alloc] initWithTextureTarget:target textureInternalFormat:format textureMaxMipMapLevel:level
                                                   pixelsWide:width pixelsHigh:height];
}

static void into(NSOpenGLContext *context, NSOpenGLPixelBuffer *pb, GLenum face, int level)
{
    [context setPixelBuffer:pb cubeMapFace:face mipMapLevel:level currentVirtualScreen:[context currentVirtualScreen]];
    [context makeCurrentContext];
    glViewport(0, 0, [pb pixelsWide] >> level, [pb pixelsHigh] >> level);
}

static GLuint texture_of(NSOpenGLPixelBuffer *pb, GLint min)
{
    GLuint name;
    GLenum target = [pb textureTarget];
    [a makeCurrentContext];
    glGenTextures(1, &name);
    glBindTexture(target, name);
    glTexParameteri(target, GL_TEXTURE_MIN_FILTER, min);
    glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    [a setTextureImageToPixelBuffer:pb colorBuffer:GL_BACK];
    return name;
}

int main(void)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    NSOpenGLPixelFormatAttribute list[] = {NSOpenGLPFADoubleBuffer, NSOpenGLPFAColorSize, 24, NSOpenGLPFAAlphaSize, 8,
                                           NSOpenGLPFADepthSize, 24, 0};
    NSOpenGLPixelFormat *format = [[NSOpenGLPixelFormat alloc] initWithAttributes:list];
    a = [[NSOpenGLContext alloc] initWithFormat:format shareContext:nil];
    b = [[NSOpenGLContext alloc] initWithFormat:format shareContext:a];

    NSOpenGLPixelBuffer *screen = buffer(GL_TEXTURE_2D, GL_RGBA, 0, 64, 32), *one = buffer(GL_TEXTURE_2D, GL_RGBA, 1, 16, 16),
                        *two = buffer(GL_TEXTURE_RECTANGLE_EXT, GL_RGB, 0, 24, 8), *cube = buffer(GL_TEXTURE_CUBE_MAP, GL_RGBA, 0, 8, 8),
                        *depth = buffer(GL_TEXTURE_2D, GL_DEPTH_COMPONENT, 0, 16, 16);
    printf("screen %d %d target %x format %x levels %d\n", [screen pixelsWide], [screen pixelsHigh], (int)[screen textureTarget],
           (int)[screen textureInternalFormat], [screen textureMaxMipMapLevel]);
    printf("one levels %d, cube %x, rectangle %x %x\n", [one textureMaxMipMapLevel], (int)[cube textureTarget],
           (int)[two textureTarget], (int)[two textureInternalFormat]);
    printf("no size %d, uneven cube %d\n", buffer(GL_TEXTURE_2D, GL_RGBA, 0, 0, 16) != nil,
           buffer(GL_TEXTURE_CUBE_MAP, GL_RGBA, 0, 8, 16) != nil);

    printf("before %d\n", [b pixelBuffer] != nil);
    into(b, one, 0, 1);
    printf("after %d face %x level %d\n", [b pixelBuffer] == one, (int)[b pixelBufferCubeMapFace], [b pixelBufferMipMapLevel]);
    clear_to(0, 0, 1);
    into(b, one, 0, 0);
    clear_to(1, 0.5f, 0);
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, 0, 8, 16);
    clear_to(0, 1, 0);
    glDisable(GL_SCISSOR_TEST);
    into(b, two, 0, 0);
    clear_to(1, 0, 1);
    for (int face = 0; face < 6; ++face) {
        into(b, cube, GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, 0);
        clear_to(face & 1, face >> 1 & 1, face >> 2 & 1);
    }
    printf("cube face %x\n", (int)[b pixelBufferCubeMapFace]);
    into(b, depth, 0, 0);
    glClearDepth(0.25);
    glClear(GL_DEPTH_BUFFER_BIT);

    into(a, screen, 0, 0);
    puts("one");
    texture_of(one, GL_NEAREST);
    triangle_strip(GL_TEXTURE_2D, 1);
    pixel("left", 10, 16);
    pixel("right", 50, 16);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 1);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 1);
    triangle_strip(GL_TEXTURE_2D, 1);
    pixel("next level", 10, 16);
    puts("two");
    texture_of(two, GL_NEAREST);
    triangle_strip(GL_TEXTURE_RECTANGLE_EXT, 8);
    pixel("middle", 32, 16);
    puts("cube");
    texture_of(cube, GL_NEAREST);
    for (int face = 0; face < 6; ++face) {
        GLubyte texels[8 * 8 * 4];
        glGetTexImage(GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
        printf("  %d %02x%02x%02x%02x\n", face, texels[0], texels[1], texels[2], texels[3]);
    }
    puts("depth");
    texture_of(depth, GL_NEAREST);
    GLfloat values[16 * 16];
    glGetTexImage(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT, GL_FLOAT, values);
    printf("  %.3f error %x\n", values[17], glGetError());

    puts("drawn again");
    into(b, one, 0, 0);
    clear_to(1, 1, 1);
    texture_of(one, GL_NEAREST);
    triangle_strip(GL_TEXTURE_2D, 1);
    pixel("left", 10, 16);
    puts("the drawing context is gone");
    into(b, one, 0, 0);
    clear_to(0, 1, 1);
    [NSOpenGLContext clearCurrentContext];
    [b release];
    texture_of(one, GL_NEAREST);
    triangle_strip(GL_TEXTURE_2D, 1);
    pixel("left", 10, 16);

    CGLPBufferObj raw = [one CGLPBufferObj];
    GLsizei width = 0, height = 0;
    GLenum target = 0, internal = 0;
    GLint levels = -1;
    CGLError error = CGLDescribePBuffer(raw, &width, &height, &target, &internal, &levels);
    printf("raw error %d: %d %d %x %x %d\n", error, width, height, (int)target, (int)internal, levels);
    NSOpenGLPixelBuffer *same = [[NSOpenGLPixelBuffer alloc] initWithCGLPBufferObj:raw];
    [one release];
    printf("same %d %d\n", [same pixelsWide], [same CGLPBufferObj] == raw);
    [same release];

    NSOpenGLContext *c = [[NSOpenGLContext alloc] initWithFormat:format shareContext:nil];
    [a makeCurrentContext];
    glClearColor(0.25f, 0.5f, 0.75f, 1);
    glEnable(GL_BLEND);
    glPointSize(5);
    [c copyAttributesFromContext:a withMask:GL_COLOR_BUFFER_BIT];
    [c makeCurrentContext];
    GLfloat color[4], size;
    glGetFloatv(GL_COLOR_CLEAR_VALUE, color);
    glGetFloatv(GL_POINT_SIZE, &size);
    printf("copied %.2f %.2f %.2f blend %d point %.0f\n", color[0], color[1], color[2], glIsEnabled(GL_BLEND), size);
    [NSOpenGLContext clearCurrentContext];
    [pool release];
    return 0;
}
