// sdk: 10.6
#import <Cocoa/Cocoa.h>
#include <pthread.h>
#include <mach/mach.h>
#include <mach/semaphore.h>
#include <mach/task.h>
#include <sys/time.h>
#include <unistd.h>

static semaphore_t answered;
static int next = 1, wrong, current_wrong, looped, stolen;

enum { PLAIN = 77, LOOP = 78, INSIDE = 79 };

@interface App : NSApplication
@end

@implementation App
- (void)sendEvent:(NSEvent *)event
{
    if ([event type] != NSApplicationDefined || [event subtype] < PLAIN || [event subtype] > INSIDE) {
        [super sendEvent:event];
        return;
    }
    if ([event subtype] == INSIDE) {
        ++stolen;
        semaphore_signal(answered);
        return;
    }
    if ([event subtype] == LOOP) {
        while (looped + stolen < 40) {
            NSEvent *inside = [self nextEventMatchingMask:NSAnyEventMask untilDate:[NSDate dateWithTimeIntervalSinceNow:2]
                                                   inMode:NSDefaultRunLoopMode dequeue:YES];
            if (!inside) break;
            if ([inside type] == NSApplicationDefined && [inside subtype] == INSIDE) {
                ++looped;
                semaphore_signal(answered);
            }
        }
        return;
    }
    if ([event data1] != next++) ++wrong;
    if ([self currentEvent] != event && [[self currentEvent] data1] != [event data1]) ++current_wrong;
    semaphore_signal(answered);
}
@end

static NSEvent *posted_as(int subtype, int k)
{
    return [NSEvent otherEventWithType:NSApplicationDefined location:NSZeroPoint modifierFlags:0 timestamp:0 windowNumber:0 context:nil
                               subtype:subtype data1:k data2:0];
}

static NSEvent *posted(int k) { return posted_as(PLAIN, k); }

static double now(void)
{
    struct timeval t;
    gettimeofday(&t, NULL);
    return t.tv_sec * 1000.0 + t.tv_usec / 1000.0;
}

static void *work(void *unused)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    usleep(300000);
    double start = now();
    for (int k = 1; k <= 200; ++k) {
        [NSApp postEvent:posted(k) atStart:NO];
        semaphore_wait(answered);
    }
    double each = (now() - start) / 200;
    for (int k = 201; k <= 260; ++k) [NSApp postEvent:posted(k) atStart:NO];
    for (int k = 201; k <= 260; ++k) semaphore_wait(answered);
    [NSApp postEvent:posted_as(LOOP, 0) atStart:NO];
    for (int k = 0; k < 40; ++k) {
        [NSApp postEvent:posted_as(INSIDE, k) atStart:NO];
        semaphore_wait(answered);
    }
    printf("a loop in the program got %d of 40\n", looped);
    [NSApp postEvent:posted(261) atStart:NO];
    semaphore_wait(answered);
    printf("fast %d, out of order %d, current event wrong %d\n", each < 2, wrong, current_wrong);
    fprintf(stderr, "%.3f ms for each event\n", each);
    fflush(stdout);
    [pool release];
    _exit(0);
}

int main(void)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    pthread_t thread;
    [App sharedApplication];
    semaphore_create(mach_task_self(), &answered, SYNC_POLICY_FIFO, 0);
    pthread_create(&thread, NULL, work, NULL);
    [NSApp run];
    [pool release];
    return 0;
}
