#define GL_SILENCE_DEPRECATION
#import <Foundation/Foundation.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <objc/runtime.h>
#include <stdio.h>
#include <string.h>

/* Methods of NSObject that the program replaces, as Chromium does, run while OpenGL works for the program. They must not
   write over what is on the stack there. */

enum { SIZE = 64, LOCALS = 4096 };

static id (*old_alloc)(id, SEL, NSZone *);
static id (*old_init)(id, SEL);

static void __attribute__((noinline)) fill(int value)
{
    volatile char room[LOCALS];
    for (int k = 0; k < LOCALS; ++k) room[k] = (char)value;
}

static id new_alloc(id self, SEL sel, NSZone *zone)
{
    fill(1);
    return old_alloc(self, sel, zone);
}

static id new_init(id self, SEL sel)
{
    fill(2);
    return old_init(self, sel);
}

static GLuint pixels[SIZE * SIZE];

static int __attribute__((noinline)) textures(unsigned count)
{
    unsigned char locals[LOCALS];
    for (int k = 0; k < LOCALS; ++k) locals[k] = (unsigned char)(k * 7);
    GLuint names[32];
    void (*image)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *) = glTexImage2D;
    glGenTextures((int)count, names);
    int right = 0;
    for (unsigned t = 0; t < count; ++t) {
        for (int k = 0; k < SIZE * SIZE; ++k) pixels[k] = (GLuint)k * 99 + t;
        glBindTexture(GL_TEXTURE_2D, names[t]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        (t & 1 ? image : glTexImage2D)(GL_TEXTURE_2D, 0, GL_RGBA8, SIZE, SIZE, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, SIZE, SIZE, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        memset(pixels, 0, sizeof(pixels));
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        int same = 1;
        for (int k = 0; k < SIZE * SIZE; ++k) same &= pixels[k] == (GLuint)k * 99 + t;
        right += same;
    }
    glDeleteTextures((int)count, names);
    int kept = 1;
    for (int k = 0; k < LOCALS; ++k) kept &= locals[k] == (unsigned char)(k * 7);
    printf("textures %d of %u, stack %s\n", right, count, kept ? "kept" : "written over");
    return right;
}

static void from_the_system(const void *value, void *context)
{
    *(int *)context += textures((unsigned)(uintptr_t)value);
}

int main(void)
{
    CGLPixelFormatAttribute attributes[] = {kCGLPFAColorSize, 24, kCGLPFAAlphaSize, 8, 0};
    CGLPixelFormatObj format = NULL;
    CGLContextObj context;
    GLint screens = 0;
    CGLChoosePixelFormat(attributes, &format, &screens);
    CGLCreateContext(format, NULL, &context);
    CGLSetCurrentContext(context);

    Class root = [NSObject class];
    old_init = (id (*)(id, SEL))method_setImplementation(class_getInstanceMethod(root, @selector(init)), (IMP)new_init);
    old_alloc = (id (*)(id, SEL, NSZone *))method_setImplementation(class_getClassMethod(root, @selector(allocWithZone:)), (IMP)new_alloc);

    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    textures(3);
    const void *values[3] = {(void *)4, (void *)9, (void *)32};
    CFArrayRef list = CFArrayCreate(NULL, values, 3, NULL);
    int all = 0;
    CFArrayApplyFunction(list, CFRangeMake(0, 3), from_the_system, &all);
    CFRelease(list);
    printf("from the system %d\n", all);
    glFinish();
    printf("error %x\n", glGetError());
    [pool release];
    return 0;
}
