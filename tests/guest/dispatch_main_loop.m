// sdk: 10.6
// framework: Carbon
// framework: OpenGL
// framework: Cocoa
// A program may run its whole main loop inside work for the main queue. Windows and contexts stay usable from other threads
// meanwhile, and the program's other work for that queue waits.
#import <Cocoa/Cocoa.h>
#include <Carbon/Carbon.h>
#include <dispatch/dispatch.h>
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

static volatile int finished, later, after, fired, ordered, sync_done;
static NSWindow *window;

static void *use_windows(void *unused)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    WindowRef w = NULL;
    Rect r = {100, 100, 200, 300}, now = {0, 0, 0, 0};
    CreateNewWindow(kDocumentWindowClass, kWindowStandardDocumentAttributes, &r, &w);
    SizeWindow(w, 50, 40, 1);
    GetWindowBounds(w, kWindowContentRgn, &now);
    printf("window of another thread %d x %d\n", now.right - now.left, now.bottom - now.top);
    DisposeWindow(w);
    NSOpenGLPixelFormatAttribute attributes[] = {NSOpenGLPFADoubleBuffer, NSOpenGLPFAColorSize, 24, 0};
    NSOpenGLPixelFormat *format = [[[NSOpenGLPixelFormat alloc] initWithAttributes:attributes] autorelease];
    NSOpenGLContext *c = [[NSOpenGLContext alloc] initWithFormat:format shareContext:nil];
    [c setView:[window contentView]];
    printf("context of another thread has the view %d\n", [c view] == [window contentView]);
    [c clearDrawable];
    [c release];
    finished = 1;
    [pool drain];
    return NULL;
}

static void game(void *unused)
{
    pthread_t t;
    dispatch_group_t group = dispatch_group_create();
    dispatch_source_t source = dispatch_source_create(DISPATCH_SOURCE_TYPE_DATA_ADD, 0, 0, dispatch_get_main_queue());
    dispatch_source_set_event_handler(source, ^{ fired += dispatch_source_get_data(source); });
    dispatch_resume(source);
    dispatch_group_async(group, dispatch_get_main_queue(), ^{ later = ordered == 0 ? ordered = 1 : 0; });
    dispatch_async(dispatch_get_main_queue(), ^{ after = ordered == 1 ? ordered = 2 : 0; });
    dispatch_source_merge_data(source, 2);
    pthread_create(&t, NULL, use_windows, NULL);
    NSDate *end = [NSDate dateWithTimeIntervalSinceNow:4];
    while (!finished && [end timeIntervalSinceNow] > 0) {
        NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
        NSEvent *e = [NSApp nextEventMatchingMask:NSAnyEventMask untilDate:[NSDate dateWithTimeIntervalSinceNow:0.02]
                                           inMode:NSDefaultRunLoopMode dequeue:YES];
        if (e) [NSApp sendEvent:e];
        [pool drain];
    }
    dispatch_source_merge_data(source, 3);
    long left = dispatch_group_wait(group, dispatch_time(DISPATCH_TIME_NOW, 0));
    printf("during the loop: finished %d, other work %d %d, its group waits %d, source %d\n", finished, later, after, left != 0, fired);
    dispatch_group_notify(group, dispatch_get_main_queue(), ^{
        printf("group: other work %d %d\n", later, after);
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC / 10), dispatch_get_main_queue(), ^{
            printf("after it: source %d, sync returned %d\n", fired, sync_done);
            fflush(stdout);
            _exit(0);
        });
    });
}

static void *start(void *unused)
{
    dispatch_sync_f(dispatch_get_main_queue(), NULL, game);
    sync_done = 1;
    return NULL;
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    pthread_t t;
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyProhibited];
    window = [[NSWindow alloc] initWithContentRect:NSMakeRect(-3000, -3000, 200, 100) styleMask:0
                                           backing:NSBackingStoreBuffered defer:NO];
    [window setAlphaValue:0];
    [window orderBack:nil];
    pthread_create(&t, NULL, start, NULL);
    [NSApp run];
    [pool drain];
    return 0;
}
