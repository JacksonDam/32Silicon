// sdk: 10.6
// framework: Carbon
// framework: Cocoa
// The program's main loop runs inside work from the main queue, given in each way there is. A second thread makes windows meanwhile.
#import <Cocoa/Cocoa.h>
#include <Carbon/Carbon.h>
#include <dispatch/dispatch.h>
#include <pthread.h>
#include <stdio.h>

enum { WINDOWS = 3 };

static volatile int made, other;
static int poll;
static dispatch_source_t timer;

static void *use_windows(void *unused)
{
    for (int k = 0; k < WINDOWS; ++k) {
        WindowRef w = NULL;
        Rect r = {100, 100, 200, 300}, now = {0, 0, 0, 0};
        CreateNewWindow(kDocumentWindowClass, kWindowStandardDocumentAttributes, &r, &w);
        SizeWindow(w, 50 + k, 40, 1);
        GetWindowBounds(w, kWindowContentRgn, &now);
        DisposeWindow(w);
        if (now.right - now.left == 50 + k) ++made;
    }
    made = -made;
    return NULL;
}

static void main_loop(const char *how)
{
    pthread_t t;
    double end = CFAbsoluteTimeGetCurrent() + 30;
    made = other = 0;
    dispatch_async(dispatch_get_main_queue(), ^{ other = 1; });
    pthread_create(&t, NULL, use_windows, NULL);
    while (made >= 0 && CFAbsoluteTimeGetCurrent() < end) {
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, poll ? 0 : 0.5, poll);
        if (poll) usleep(1000);
    }
    printf("%s%s: windows %d, other work %d\n", how, poll ? ", polled" : "", -made, other);
    fflush(stdout);
    if (made < 0) pthread_join(t, NULL);
    else _exit(1);
}

@interface Starter : NSObject
@end
@implementation Starter
- (void)start:(NSString *)how { main_loop([how UTF8String]); }
@end

static void with_function(void *how) { main_loop(how); }

static void *start(void *unused)
{
    dispatch_sync_f(dispatch_get_main_queue(), "dispatch_sync of a thread", with_function);
    return NULL;
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    Starter *starter = [[Starter alloc] init];
    [NSApplication sharedApplication];
    for (poll = 0; poll < 2; ++poll) {
        pthread_t t;
        pthread_create(&t, NULL, start, NULL);
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.2, false);
        pthread_join(t, NULL);
        dispatch_async(dispatch_get_main_queue(), ^{ main_loop("dispatch_async"); });
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.2, false);
        timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
        dispatch_source_set_timer(timer, dispatch_time(DISPATCH_TIME_NOW, 0), 60 * NSEC_PER_SEC, 0);
        dispatch_source_set_event_handler(timer, ^{ main_loop("timer"); });
        dispatch_resume(timer);
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.2, false);
        dispatch_source_cancel(timer);
        [[NSOperationQueue mainQueue] addOperation:[[[NSInvocationOperation alloc] initWithTarget:starter selector:@selector(start:)
                                                                                          object:@"operation"] autorelease]];
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.2, false);
    }
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.1, false);
    printf("other work in the end %d\n", other);
    [pool drain];
    return 0;
}
