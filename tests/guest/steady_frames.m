#import <Foundation/Foundation.h>
#if !__OBJC2__
@class NSExtensionContext;
@interface NSItemProvider : NSObject
@end
#endif
#import <AppKit/AppKit.h>
#include <OpenGL/gl.h>
#include <mach/mach_time.h>
#include <stdio.h>
#include <string.h>

/* A program with the names Doom 3's engine has: with the setting it is told to take one step per frame, and its frames
   come 60 times a second. */
const char *const names[] = {"com_fixedTic", "DoomConfig.cfg"};

int main(int argc, char **argv)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    int same = [[[NSProcessInfo processInfo] arguments] count] == (unsigned)argc;
    printf("%zu %zu, given", strlen(names[0]), strlen(names[1]));
    for (int k = 1; k < argc; ++k) {
        same &= !strcmp(argv[k], [[[[NSProcessInfo processInfo] arguments] objectAtIndex:k] UTF8String]);
        printf(" %s", argv[k]);
    }
    printf(", the same in NSProcessInfo %d\n", same);
    [NSApplication sharedApplication];
    NSOpenGLPixelFormatAttribute attributes[] = {NSOpenGLPFADoubleBuffer, NSOpenGLPFAColorSize, 24, 0};
    NSOpenGLPixelFormat *format = [[NSOpenGLPixelFormat alloc] initWithAttributes:attributes];
    NSOpenGLContext *context = [[NSOpenGLContext alloc] initWithFormat:format shareContext:nil];
    NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(50, 50, 320, 200) styleMask:NSBorderlessWindowMask
                                                     backing:NSBackingStoreBuffered defer:NO];
    GLint waits = 0;
    [context setView:[window contentView]];
    [context makeCurrentContext];
    [context setValues:&waits forParameter:NSOpenGLCPSwapInterval];
    uint64_t from = 0;
    for (int k = 0; k <= 60; ++k) {
        glClear(GL_COLOR_BUFFER_BIT);
        [context flushBuffer];
        if (!k) from = mach_absolute_time();
    }
    mach_timebase_info_data_t base;
    mach_timebase_info(&base);
    double took = (double)(mach_absolute_time() - from) * base.numer / base.denom / 1e9;
    printf("60 frames take %s\n", took < 0.9 ? "less than a second" : "a second");
    [pool release];
    return 0;
}
