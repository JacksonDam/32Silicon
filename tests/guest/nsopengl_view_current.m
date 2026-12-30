#import <Foundation/Foundation.h>
#if !__OBJC2__
@class NSExtensionContext;
@interface NSItemProvider : NSObject
@end
#endif
#import <AppKit/AppKit.h>
#include <OpenGL/gl.h>
#include <stdio.h>

/* On Mac OS X an OpenGL view's context is current once the view was drawn, and stays so: its lockFocus makes it current. Many
   games load their textures right after they have shown their window, and never make the context current. */
static int freed;

@interface Plain : NSOpenGLView
@end
@implementation Plain
- (void)dealloc
{
    ++freed;
    [super dealloc];
}
- (void)drawRect:(NSRect)rect
{
}
@end

@interface Prepared : Plain
@end
@implementation Prepared
- (void)prepareOpenGL
{
    [super prepareOpenGL];
    glClearColor(0, 0, 1, 1);
}
@end

static NSOpenGLPixelFormat *format;
static NSOpenGLContext *other;
static NSOpenGLView *view, *second;

static void spin(void) { [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.2]]; }

static void say(const char *when)
{
    NSOpenGLContext *now = [NSOpenGLContext currentContext];
    printf("  %s: %s\n", when, !now ? "none" : now == [view openGLContext] ? "the view's" : now == [second openGLContext] ? "the second view's" :
           now == other ? "another" : "unknown");
}

static NSWindow *window(Class kind)
{
    NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(100, 100, 320, 200) styleMask:NSTitledWindowMask
                                                backing:NSBackingStoreBuffered defer:NO];
    [w setReleasedWhenClosed:NO];
    view = [[[kind alloc] initWithFrame:NSMakeRect(0, 0, 320, 200) pixelFormat:format] autorelease];
    [[w contentView] addSubview:view];
    return w;
}

static void finish(NSWindow *w)
{
    [NSOpenGLContext clearCurrentContext];
    [view removeFromSuperview];
    [w orderOut:nil];
    [w release];
    view = second = nil;
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSOpenGLPixelFormatAttribute attributes[] = {NSOpenGLPFADoubleBuffer, NSOpenGLPFAColorSize, 24, 0};
    [NSApplication sharedApplication];
    format = [[NSOpenGLPixelFormat alloc] initWithAttributes:attributes];
    other = [[NSOpenGLContext alloc] initWithFormat:format shareContext:nil];

    Class kinds[] = {[Plain class], [Prepared class]};
    for (int k = 0; k < 2; ++k) {
        printf("%s\n", object_getClassName((id)kinds[k]));
        NSWindow *w = window(kinds[k]);
        say("in a hidden window");
        [w makeKeyAndOrderFront:nil];
        say("window shown");
        GLuint texture = 0;
        unsigned char white[16] = {0}, back[16] = {0};
        memset(white, 200, sizeof(white));
        glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
        [NSOpenGLContext clearCurrentContext];
        spin();
        say("drawn");
        glBindTexture(GL_TEXTURE_2D, texture);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, back);
        printf("  its texture: %s\n", texture && back[0] == 200 ? "kept" : "lost");
        [NSOpenGLContext clearCurrentContext];
        [view display];
        say("displayed");
        spin();
        [other makeCurrentContext];
        spin();
        say("nothing to draw");
        [view setNeedsDisplay:YES];
        spin();
        say("drawn over another context");
        finish(w);
    }

    printf("hidden view\n");
    NSWindow *w = window([Plain class]);
    [view setHidden:YES];
    [w makeKeyAndOrderFront:nil];
    spin();
    say("window shown");
    finish(w);

    printf("view freed while its context is current\n");
    for (int k = 0; k < 2; ++k) {
        NSAutoreleasePool *inner = [[NSAutoreleasePool alloc] init];
        freed = 0;
        w = window([Plain class]);
        [w makeKeyAndOrderFront:nil];
        spin();
        say("window shown");
        [view removeFromSuperview];
        [[view openGLContext] setView:nil];
        view = nil;
        [w orderOut:nil];
        [w release];
        [inner drain];
        spin();
        printf("  freed: %d\n", freed);
        glFinish();
    }

    [other release];
    [format release];
    [pool drain];
    return 0;
}
