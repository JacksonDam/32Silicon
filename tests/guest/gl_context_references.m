// sdk: 10.6
// framework: Cocoa
// framework: OpenGL
// CGLDestroyContext clears the drawable and lets go of one reference: who has another one goes on with the context.
#import <Cocoa/Cocoa.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <stdio.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

static CGLContextObj context;

static void says(const char *what)
{
    GLint size = 0;
    if (CGLGetCurrentContext()) glGetIntegerv(GL_MAX_TEXTURE_SIZE, &size);
    printf("%s: current %d, works %d\n", what, CGLGetCurrentContext() == context, size > 0);
}

int main(void)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    CGLPixelFormatAttribute attributes[] = {kCGLPFAColorSize, (CGLPixelFormatAttribute)24, (CGLPixelFormatAttribute)0};
    CGLPixelFormatObj format;
    GLint screens;
    CGLChoosePixelFormat(attributes, &format, &screens);
    CGLCreateContext(format, NULL, &context);
    CGLRetainContext(context);
    CGLSetCurrentContext(context);
    says("retained");
    printf("destroyed %d\n", CGLDestroyContext(context));
    says("destroyed once");
    printf("references %d\n", (int)CGLGetContextRetainCount(context));
    CGLSetCurrentContext(NULL);
    printf("set again %d\n", CGLSetCurrentContext(context));
    says("set again");
    CGLReleaseContext(context);
    printf("released, current %d\n", CGLGetCurrentContext() != NULL);

    CGLCreateContext(format, NULL, &context);
    NSOpenGLContext *object = [[NSOpenGLContext alloc] initWithCGLContextObj:context];
    [object makeCurrentContext];
    printf("destroyed %d\n", CGLDestroyContext(context));
    says("with an object");
    printf("the object is current %d, its context %d\n", [NSOpenGLContext currentContext] == object, [object CGLContextObj] == context);
    [NSOpenGLContext clearCurrentContext];
    [object makeCurrentContext];
    says("current again");
    [NSOpenGLContext clearCurrentContext];
    printf("current %d\n", CGLGetCurrentContext() != NULL);
    [object release];
    CGLDestroyPixelFormat(format);
    [pool release];
    puts("done");
    return 0;
}
