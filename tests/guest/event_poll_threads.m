// sdk: 10.6
/* While the main thread only polls for events, what other threads ask of it is done at the next polls. */
#import <Cocoa/Cocoa.h>
#import <Carbon/Carbon.h>
#include <pthread.h>
#include <stdlib.h>
#include <unistd.h>

#define ASKS 61

static volatile int polls, over;
static dispatch_semaphore_t done;

@interface Asked : NSObject @end
@implementation Asked
- (void)nothing {}
@end

static void timer_done(CFRunLoopTimerRef t, void *info) { dispatch_semaphore_signal(done); }

static void ask(int way)
{
    if (way == 0) dispatch_sync(dispatch_get_main_queue(), ^{});
    if (way == 1) [[[Asked new] autorelease] performSelectorOnMainThread:@selector(nothing) withObject:nil waitUntilDone:YES];
    if (way == 2) {
        CFRunLoopTimerRef t = CFRunLoopTimerCreate(NULL, CFAbsoluteTimeGetCurrent(), 0, 0, 0, timer_done, NULL);
        CFRunLoopAddTimer(CFRunLoopGetMain(), t, kCFRunLoopCommonModes);
        dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
        CFRelease(t);
    }
}

static int compare(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }

static void *asker(void *name)
{
    static const char *ways[] = {"the main queue", "performSelectorOnMainThread", "a run loop timer"};
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    for (int way = 0; way < 3; ++way) {
        int took[ASKS];
        for (int k = 0; k < ASKS; ++k) {
            usleep(300);
            int from = polls;
            ask(way);
            took[k] = polls - from;
        }
        qsort(took, ASKS, sizeof(int), compare);
        int middle = took[ASKS / 2];
        if (middle <= 4) printf("%s, %s: at once\n", (const char *)name, ways[way]);
        else printf("%s, %s: after %d polls\n", (const char *)name, ways[way], middle);
    }
    [pool release];
    over = 1;
    return NULL;
}

int main(void)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    [NSApplication sharedApplication];
    [NSApp finishLaunching];
    done = dispatch_semaphore_create(0);
    for (int carbon = 0; carbon < 2; ++carbon) {
        pthread_t t;
        over = 0;
        pthread_create(&t, NULL, asker, carbon ? "Carbon" : "Cocoa");
        while (!over) {
            NSAutoreleasePool *inner = [NSAutoreleasePool new];
            EventRef e;
            if (carbon) while (ReceiveNextEvent(0, NULL, 0, true, &e) == noErr) ReleaseEvent(e);
            else while ([NSApp nextEventMatchingMask:NSAnyEventMask untilDate:nil inMode:NSDefaultRunLoopMode dequeue:YES]) {}
            [inner release];
            usleep(100);
            ++polls;
        }
        pthread_join(t, NULL);
    }
    [pool release];
    return 0;
}
