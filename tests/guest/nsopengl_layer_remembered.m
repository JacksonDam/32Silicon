// sdk: 10.6
#import <AppKit/AppKit.h>
#include <OpenGL/gl.h>
#include <pthread.h>
#include <stdio.h>

/* A thread shows pictures in one view and then in another while the main thread computes, as a game does that changes its
   size while it loads. host_overlay asks for the first picture's layer with every later one, as Steam's overlay does. */
static NSOpenGLPixelFormat *format;
static NSView *views[2];
static volatile int finished;
static volatile unsigned sum;

static void show(NSOpenGLContext *context, int pictures)
{
    [context makeCurrentContext];
    for (int k = 0; k < pictures; ++k) {
        glClearColor(k & 1, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        [context flushBuffer];
    }
    glFinish();
    [NSOpenGLContext clearCurrentContext];
}

static void *load(void *unused)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSOpenGLContext *context = [[NSOpenGLContext alloc] initWithFormat:format shareContext:nil];
    for (int k = 0; k < 4; ++k) {
        [context setView:views[k & 1]];
        show(context, 20);
        [context clearDrawable];
    }
    [context release];
    [pool drain];
    finished = 1;
    return unused;
}

static void turn(double seconds)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSDate *until = [NSDate dateWithTimeIntervalSinceNow:seconds];
    NSEvent *event;
    while ((event = [NSApp nextEventMatchingMask:NSAnyEventMask untilDate:until inMode:NSDefaultRunLoopMode dequeue:YES])) [NSApp sendEvent:event];
    [pool drain];
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    [NSApp finishLaunching];
    turn(0.3);
    NSOpenGLPixelFormatAttribute attributes[] = {NSOpenGLPFADoubleBuffer, NSOpenGLPFAColorSize, 24, 0};
    format = [[NSOpenGLPixelFormat alloc] initWithAttributes:attributes];
    NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(100, 100, 640, 200) styleMask:NSTitledWindowMask
                                                     backing:NSBackingStoreBuffered defer:NO];
    for (int k = 0; k < 2; ++k) {
        views[k] = [[NSView alloc] initWithFrame:NSMakeRect(320 * k, 0, 320, 200)];
        [[window contentView] addSubview:views[k]];
    }
    for (int round = 0; round < 3; ++round) {
        pthread_t thread;
        finished = 0;
        pthread_create(&thread, NULL, load, NULL);
        while (!finished) sum = sum * 31 + 7;
        pthread_join(thread, NULL);
        turn(0.1);
        NSOpenGLContext *next = [[NSOpenGLContext alloc] initWithFormat:format shareContext:nil];
        [next setView:views[1]];
        show(next, 20);
        turn(0.1);
        [next clearDrawable];
        [next release];
        printf("round %d: shown\n", round);
        fflush(stdout);
        turn(1.2);
    }
    return 0;
}
