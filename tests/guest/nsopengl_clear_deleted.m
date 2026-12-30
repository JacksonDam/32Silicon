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

/* What is drawn into is deleted right after a glClear, and the program goes on with its window. */
int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSOpenGLPixelFormatAttribute attributes[] = {NSOpenGLPFADoubleBuffer, NSOpenGLPFAColorSize, 24, 0};
    [NSApplication sharedApplication];
    NSOpenGLPixelFormat *format = [[NSOpenGLPixelFormat alloc] initWithAttributes:attributes];
    NSOpenGLContext *context = [[NSOpenGLContext alloc] initWithFormat:format shareContext:nil];
    NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(50, 50, 200, 200) styleMask:NSBorderlessWindowMask
                                                     backing:NSBackingStoreBuffered defer:NO];
    [context setView:[window contentView]];
    [context makeCurrentContext];
    int good = 0;
    for (int k = 0; k < 40; ++k) {
        GLuint texture, frame, depth;
        unsigned char p[4] = {0};
        glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        glBindTexture(GL_TEXTURE_2D, 0);
        glGenRenderbuffersEXT(1, &depth);
        glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, depth);
        glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_DEPTH_COMPONENT24, 64, 64);
        glGenFramebuffersEXT(1, &frame);
        glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, frame);
        glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, texture, 0);
        glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_DEPTH_ATTACHMENT_EXT, GL_RENDERBUFFER_EXT, depth);
        glClearColor(1, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        if (k & 1) glRectf(-1, -1, 1, 1);
        glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
        glDeleteFramebuffersEXT(1, &frame);
        glDeleteTextures(1, &texture);
        if (k & 2) glDeleteRenderbuffersEXT(1, &depth);
        glColor3f(0, 1, 0);
        glRectf(-1, -1, 1, 1);
        glReadPixels(100, 100, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
        good += !p[0] && p[1] == 255 && !p[2] && !glGetError();
        [context flushBuffer];
        if (!(k & 2)) glDeleteRenderbuffersEXT(1, &depth);
    }
    printf("%d of 40 good\n", good);
    [pool drain];
    return 0;
}
