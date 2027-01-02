// sdk: 10.6
#import <Cocoa/Cocoa.h>
#include <pthread.h>
#include <dispatch/dispatch.h>
#include <sys/time.h>
#include <unistd.h>

/* Timers and event handlers that throw while the main thread looks for events: the events after them still come at once. */
enum { ROUNDS = 201, THROWS = 6, WORK = 7, BAD = 8, TIMER = 9, STOP = 12345 };
static dispatch_semaphore_t done;
static double took[ROUNDS];
static volatile int thrown, bad, in_loop;

static double now(void)
{
    struct timeval t;
    gettimeofday(&t, NULL);
    return t.tv_sec * 1000.0 + t.tv_usec / 1000.0;
}

static int shorter(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}

static void post(int subtype, BOOL first)
{
    [NSApp postEvent:[NSEvent otherEventWithType:NSApplicationDefined location:NSZeroPoint modifierFlags:0 timestamp:0 windowNumber:0 context:nil
                                         subtype:subtype data1:0 data2:0] atStart:first];
}

static void rounds(const char *where)
{
    int k, came = 0;
    for (k = 0; k < ROUNDS; ++k) {
        NSAutoreleasePool *pool = [NSAutoreleasePool new];
        double begin = now();
        post(WORK, NO);
        if (!dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 2000000000LL))) ++came;
        took[k] = now() - begin;
        [pool release];
        if (k - came > 2) break;
    }
    qsort(took, ROUNDS, sizeof took[0], shorter);
    printf("%s: %d of %d events came, %s\n", where, came, ROUNDS, took[ROUNDS / 2] < 3 ? "at once" : "late");
    fflush(stdout);
}

static void faults(void)
{
    int k, n, timers = thrown, handlers = bad;
    for (k = 0; k < THROWS; ++k) {
        post(TIMER, NO);
        for (n = 0; n < 20; ++n) post(WORK, NO);
        for (n = 0; n < 2000 && thrown - timers <= k; ++n) usleep(1000);
        post(BAD, NO);
        for (n = 0; n < 2000 && bad - handlers <= k; ++n) usleep(1000);
    }
    usleep(100000);
    for (n = 0; !dispatch_semaphore_wait(done, DISPATCH_TIME_NOW); ++n) {}
    printf("%d timers and %d handlers threw, %d events came\n", thrown - timers, bad - handlers, n);
    fflush(stdout);
}

@interface App : NSApplication
@end

@implementation App
- (void)sendEvent:(NSEvent *)event
{
    int subtype = [event type] == NSApplicationDefined ? [event subtype] : 0;
    if (subtype == WORK) dispatch_semaphore_signal(done);
    else if (subtype == BAD) {
        ++bad;
        [NSException raise:@"Handler" format:@"event %d", bad];
    } else if (subtype == TIMER) {
        [NSTimer scheduledTimerWithTimeInterval:0 target:self selector:@selector(tick:) userInfo:nil repeats:NO];
    } else [super sendEvent:event];
}
- (void)tick:(NSTimer *)timer
{
    ++thrown;
    [NSException raise:@"Timer" format:@"tick %d", thrown];
}
- (void)loop
{
    int stop = 0;
    in_loop = 1;
    while (!stop) {
        NSAutoreleasePool *pool = [NSAutoreleasePool new];
        @try {
            NSEvent *event = [self nextEventMatchingMask:NSAnyEventMask untilDate:[NSDate dateWithTimeIntervalSinceNow:0.5]
                                                  inMode:NSDefaultRunLoopMode dequeue:YES];
            if (event && [event type] == NSApplicationDefined && [event subtype] == STOP) stop = 1;
            else if (event) [self sendEvent:event];
        } @catch (NSException *e) {
        }
        [pool release];
    }
    in_loop = 0;
}
@end

static void *asks(void *unused)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    usleep(500000);
    rounds("run");
    faults();
    rounds("run after them");

    [NSApp performSelectorOnMainThread:@selector(loop) withObject:nil waitUntilDone:NO];
    while (!in_loop) usleep(1000);
    rounds("loop");
    faults();
    rounds("loop after them");
    post(STOP, YES);
    while (in_loop) usleep(1000);
    rounds("run after the loop");
    fflush(stdout);
    _exit(0);
}

int main(void)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    pthread_t thread;
    done = dispatch_semaphore_create(0);
    [App sharedApplication];
    pthread_create(&thread, NULL, asks, NULL);
    for (;;) {
        @try {
            [NSApp run];
        } @catch (NSException *e) {
        }
    }
}
