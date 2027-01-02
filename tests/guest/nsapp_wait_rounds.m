// sdk: 10.6
#import <Cocoa/Cocoa.h>
#include <pthread.h>
#include <dispatch/dispatch.h>
#include <sys/time.h>
#include <unistd.h>

/* A program whose main thread always waits for events, and a thread that ends the wait with an event whenever it needs work done there. */
enum { ROUNDS = 401, STOP = 12345, OTHER = 7 };
static dispatch_semaphore_t done;
static volatile int work, quits;
static double took[ROUNDS];
static int others;

static double now(void)
{
    struct timeval t;
    gettimeofday(&t, NULL);
    return t.tv_sec * 1000.0 + t.tv_usec / 1000.0;
}

static NSEvent *posted(int subtype)
{
    return [NSEvent otherEventWithType:NSApplicationDefined location:NSZeroPoint modifierFlags:0 timestamp:0 windowNumber:0 context:nil
                               subtype:subtype data1:0 data2:0];
}

static int shorter(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}

static void *asks(void *unused)
{
    int k;
    usleep(500000);
    for (k = 0; k < ROUNDS; ++k) {
        NSAutoreleasePool *pool = [NSAutoreleasePool new];
        double begin = now();
        if (k % 10 == 0) [NSApp postEvent:posted(OTHER) atStart:NO];
        __sync_fetch_and_add(&work, 1);
        [NSApp postEvent:posted(STOP) atStart:YES];
        dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
        took[k] = now() - begin;
        [pool release];
    }
    quits = 1;
    return NULL;
}

static NSEvent *next(unsigned kinds, double seconds)
{
    return [NSApp nextEventMatchingMask:kinds untilDate:[NSDate dateWithTimeIntervalSinceNow:seconds] inMode:NSDefaultRunLoopMode dequeue:YES];
}

@interface Loop : NSObject
@end

@implementation Loop
- (void)tick:(NSTimer *)timer { ++*(int *)[[timer userInfo] pointerValue]; }
- (void)inside:(NSTimer *)timer
{
    double begin = now();
    [NSApp postEvent:posted(OTHER) atStart:NO];
    while (now() - begin < 30) if (CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.03, false) == kCFRunLoopRunStopped) ++*(int *)[[timer userInfo] pointerValue];
}
- (void)run
{
    pthread_t thread;
    int ticks = 0, stops = 0;
    pthread_create(&thread, NULL, asks, NULL);
    while (!quits) {
        NSAutoreleasePool *pool = [NSAutoreleasePool new];
        NSEvent *event = next(NSAnyEventMask, 0.5);
        if (event && [event type] == NSApplicationDefined && [event subtype] == OTHER) ++others;
        while (work) {
            __sync_fetch_and_sub(&work, 1);
            dispatch_semaphore_signal(done);
        }
        [pool release];
    }
    pthread_join(thread, NULL);
    NSEvent *event;
    while ((event = next(NSAnyEventMask, 0.05))) if ([event type] == NSApplicationDefined && [event subtype] == OTHER) ++others;
    qsort(took, ROUNDS, sizeof took[0], shorter);
    if (took[ROUNDS / 2] < 3) printf("the main thread answers at once\n");
    else printf("the main thread answers after %.1f ms\n", took[ROUNDS / 2]);
    printf("%d other events\n", others);

    NSTimer *timer = [NSTimer scheduledTimerWithTimeInterval:0.02 target:self selector:@selector(tick:) userInfo:[NSValue valueWithPointer:&ticks] repeats:YES];
    double begin = now();
    event = next(NSAnyEventMask, 0.3);
    double waited = now() - begin;
    printf("no event: %s, waited %s, timers %s\n", event ? "one came" : "none", waited > 290 ? "to the end" : "too short", ticks > 3 ? "ran" : "did not run");

    [NSApp postEvent:posted(OTHER) atStart:NO];
    begin = now();
    event = next(NSKeyDownMask, 0.2);
    waited = now() - begin;
    printf("another kind: %s, waited %s\n", event ? "one came" : "none", waited > 190 ? "to the end" : "too short");
    event = next(NSAnyEventMask, 0.2);
    printf("it is still there: %s\n", event && [event subtype] == OTHER ? "yes" : "no");
    [timer invalidate];
    [NSTimer scheduledTimerWithTimeInterval:0.01 target:self selector:@selector(inside:) userInfo:[NSValue valueWithPointer:&stops] repeats:NO];
    event = next(NSAnyEventMask, 0.5);
    printf("a loop inside the wait: stopped %d times, then %s\n", stops, event && [event subtype] == OTHER ? "the event" : "no event");
    fflush(stdout);
    _exit(0);
}
@end

int main(void)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    done = dispatch_semaphore_create(0);
    [NSApplication sharedApplication];
    [[Loop new] performSelector:@selector(run) withObject:nil afterDelay:0.05];
    [NSApp run];
    [pool release];
    return 0;
}
