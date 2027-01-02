// sdk: 10.6
#import <Cocoa/Cocoa.h>
#include <pthread.h>
#include <sys/time.h>
#include <unistd.h>

enum { MANY = 6000, WAITS = 400, WORK = 7, STOP = 12345 };
static int done, next = 1, wrong, stopped, late;

static double now(void)
{
    struct timeval t;
    gettimeofday(&t, NULL);
    return t.tv_sec + t.tv_usec / 1e6;
}

static NSEvent *posted(int subtype, int k)
{
    return [NSEvent otherEventWithType:NSApplicationDefined location:NSZeroPoint modifierFlags:0 timestamp:0 windowNumber:0 context:nil
                               subtype:subtype data1:k data2:0];
}

static void *stops(void *unused)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    [NSApp postEvent:posted(STOP, 0) atStart:YES];
    [pool release];
    return NULL;
}

/* A loop in the program that another thread ends with an event. */
static void wait_for_stop(int looks)
{
    double begin = now();
    pthread_t thread;
    pthread_create(&thread, NULL, stops, NULL);
    for (;;) {
        NSAutoreleasePool *pool = [NSAutoreleasePool new];
        NSEvent *event = [NSApp nextEventMatchingMask:NSAnyEventMask untilDate:looks ? [NSDate distantPast] : [NSDate dateWithTimeIntervalSinceNow:1]
                                               inMode:NSDefaultRunLoopMode dequeue:YES];
        int stop = event && [event type] == NSApplicationDefined && [event subtype] == STOP;
        if (event && !stop) [NSApp sendEvent:event];
        [pool release];
        if (stop) break;
        if (now() - begin > 1) {
            ++late;
            break;
        }
    }
    if (now() - begin <= 1) ++stopped;
    pthread_join(thread, NULL);
}

@interface App : NSApplication
@end

@implementation App
- (void)sendEvent:(NSEvent *)event
{
    if ([event type] != NSApplicationDefined || [event subtype] != WORK) {
        [super sendEvent:event];
        return;
    }
    if ([event data1] != next++) ++wrong;
    ++done;
}
- (void)waits:(NSTimer *)timer
{
    if (done < MANY) return;
    [timer invalidate];
    printf("%d events came, %d out of order\n", done, wrong);
    fflush(stdout);
    for (int k = 0; k < WAITS && late < 3; ++k) wait_for_stop(k & 1);
    printf("%d of %d loops stopped\n", stopped, WAITS);
    fflush(stdout);
    _exit(0);
}
@end

static void *floods(void *unused)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    usleep(300000);
    for (int k = 1; k <= MANY; ++k) [NSApp postEvent:posted(WORK, k) atStart:NO];
    [pool release];
    return NULL;
}

int main(void)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    pthread_t thread;
    [App sharedApplication];
    [NSTimer scheduledTimerWithTimeInterval:0.02 target:NSApp selector:@selector(waits:) userInfo:nil repeats:YES];
    pthread_create(&thread, NULL, floods, NULL);
    [NSApp run];
    [pool release];
    return 0;
}
