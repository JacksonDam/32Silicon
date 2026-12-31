// sdk: 10.6
#import <Cocoa/Cocoa.h>
#include <dispatch/dispatch.h>
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

#define MILLISECONDS 1000000ll

/* The main thread waits for a thread that prepares menus, buttons and views and changes a window on the screen. */
static NSCondition *condition;
static dispatch_semaphore_t semaphore;
static dispatch_group_t group;
static NSOperationQueue *queue;
static NSTextField *hidden, *shown;
static NSWindow *front;
static volatile int done, on_time;

static double now(void) { return [NSDate timeIntervalSinceReferenceDate]; }

static void change(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    const double start = now();
    usleep(20000);
    @try {
        NSMenu *menu = [[[NSMenu alloc] initWithTitle:@"m"] autorelease];
        for (int k = 0; k < 3; ++k) [menu addItem:[[[NSMenuItem alloc] initWithTitle:@"item" action:NULL keyEquivalent:@"i"] autorelease]];
        NSPopUpButton *button = [[[NSPopUpButton alloc] initWithFrame:NSMakeRect(0, 0, 50, 20) pullsDown:NO] autorelease];
        [button addItemsWithTitles:[NSArray arrayWithObjects:@"a", @"b", nil]];
        [button selectItemAtIndex:1];
        NSTextView *text = [[[NSTextView alloc] initWithFrame:NSMakeRect(0, 0, 50, 50)] autorelease];
        [text setString:@"text"];
        [text setSelectedRange:NSMakeRange(1, 2)];
        [hidden setStringValue:@"hidden"];
        [shown setStringValue:@"shown"];
        [front setTitle:@"title"];
        printf("%d items, %d %s, %s %d, %s %s %s", (int)[menu numberOfItems], (int)[button numberOfItems], [[button titleOfSelectedItem] UTF8String],
               [[text string] UTF8String], (int)[text selectedRange].length, [[hidden stringValue] UTF8String], [[shown stringValue] UTF8String],
               [[front title] UTF8String]);
        [hidden setStringValue:@""];
        [shown setStringValue:@""];
        [front setTitle:@""];
    } @catch (NSException *e) {
        printf("raised %s", [[e name] UTF8String]);
    }
    on_time = now() - start < 1.5;
    done = 1;
    [pool drain];
}

static void *by_condition(void *unused)
{
    change();
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [condition lock];
    [condition signal];
    [condition unlock];
    [pool drain];
    return unused;
}
static void by_semaphore(void *unused) { change(); dispatch_semaphore_signal(semaphore); }
static void by_group(void *unused) { change(); }

@interface Change : NSOperation
@end
@implementation Change
- (void)main { change(); }
@end

enum { CONDITION, CONDITION_LIMIT, SEMAPHORE, SEMAPHORE_LIMIT, GROUP, QUEUE, OPERATION, WAYS };
static const char *const names[] = {"NSCondition", "NSCondition with a limit", "dispatch semaphore", "dispatch semaphore with a limit",
                                    "dispatch group", "operation queue", "operation"};

static void wait_for(int way)
{
    dispatch_queue_t other = dispatch_get_global_queue(0, 0);
    dispatch_time_t limit = dispatch_time(DISPATCH_TIME_NOW, 20000 * MILLISECONDS);
    pthread_t thread;
    done = 0;
    switch (way) {
    case CONDITION:
    case CONDITION_LIMIT:
        [condition lock];
        pthread_create(&thread, NULL, by_condition, NULL);
        while (!done) {
            if (way == CONDITION) [condition wait];
            else if (![condition waitUntilDate:[NSDate dateWithTimeIntervalSinceNow:20]]) printf(", too late");
        }
        [condition unlock];
        pthread_join(thread, NULL);
        break;
    case SEMAPHORE:
        dispatch_async_f(other, NULL, by_semaphore);
        dispatch_semaphore_wait(semaphore, DISPATCH_TIME_FOREVER);
        break;
    case SEMAPHORE_LIMIT:
        dispatch_async_f(other, NULL, by_semaphore);
        if (dispatch_semaphore_wait(semaphore, limit)) printf(", too late");
        break;
    case GROUP:
        dispatch_group_async_f(group, other, NULL, by_group);
        dispatch_group_wait(group, DISPATCH_TIME_FOREVER);
        break;
    case QUEUE:
        [queue addOperation:[[[Change alloc] init] autorelease]];
        [queue waitUntilAllOperationsAreFinished];
        break;
    case OPERATION: {
        Change *operation = [[[Change alloc] init] autorelease];
        [queue addOperation:operation];
        [operation waitUntilFinished];
        break;
    }
    }
    printf(", %s%s\n", on_time ? "at once" : "late", done ? "" : ", but the wait ended early");
}

/* a wait that nobody ends takes as long as it should */
static void limits(void)
{
    double start = now();
    [condition lock];
    int told = [condition waitUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.1]];
    [condition unlock];
    double took = now() - start;
    printf("NSCondition: told %d, %s\n", told, took > 0.095 && took < 1 ? "on time" : "not on time");
    start = now();
    int late = dispatch_semaphore_wait(semaphore, dispatch_time(DISPATCH_TIME_NOW, 100 * MILLISECONDS)) != 0;
    took = now() - start;
    printf("semaphore: late %d, %s\n", late, took > 0.095 && took < 1 ? "on time" : "not on time");
    printf("semaphore now: late %d, a past date: told %d\n", dispatch_semaphore_wait(semaphore, DISPATCH_TIME_NOW) != 0,
           ([condition lock], told = [condition waitUntilDate:[NSDate distantPast]], [condition unlock], told));
    dispatch_semaphore_signal(semaphore);
    late = dispatch_semaphore_wait(semaphore, dispatch_walltime(NULL, 1000 * MILLISECONDS)) != 0;
    printf("wall clock: late %d\n", late);
}

/* one signal, while the main thread is out of its wait to do such work */
@interface Slow : NSObject
@end
@implementation Slow
- (void)resized:(NSNotification *)note { usleep(100000); }
@end
static volatile int signalled;
static void *signals(void *unused)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    usleep(50000);
    signalled = 1;
    [condition signal];
    [pool drain];
    return unused;
}
static void *resizes(void *unused)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    pthread_t thread;
    usleep(20000);
    pthread_create(&thread, NULL, signals, NULL);
    [front setFrame:NSMakeRect(0, 0, 320, 240) display:NO];
    pthread_join(thread, NULL);
    [pool drain];
    return unused;
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    setvbuf(stdout, NULL, _IONBF, 0);
    [NSApplication sharedApplication];
    condition = [[NSCondition alloc] init];
    semaphore = dispatch_semaphore_create(0);
    group = dispatch_group_create();
    queue = [[NSOperationQueue alloc] init];
    NSWindow *back = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 200, 100) styleMask:NSTitledWindowMask backing:NSBackingStoreBuffered defer:NO];
    [[back contentView] addSubview:hidden = [[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, 90, 20)]];
    front = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 200, 100) styleMask:NSTitledWindowMask backing:NSBackingStoreBuffered defer:NO];
    [[front contentView] addSubview:shown = [[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, 90, 20)]];
    [front orderFront:nil];
    for (int launched = 0; launched < 2; ++launched) {
        if (launched) {
            [NSApp finishLaunching];
            printf("after the launch\n");
        }
        for (int way = 0; way < WAYS; ++way) {
            NSAutoreleasePool *inner = [[NSAutoreleasePool alloc] init];
            printf("%s: ", names[way]);
            wait_for(way);
            [inner drain];
        }
    }
    limits();

    [[NSNotificationCenter defaultCenter] addObserver:[[Slow alloc] init] selector:@selector(resized:) name:NSWindowDidResizeNotification object:front];
    pthread_t thread;
    [condition lock];
    pthread_create(&thread, NULL, resizes, NULL);
    while (!signalled) [condition wait];
    [condition unlock];
    pthread_join(thread, NULL);
    printf("signalled during the change: %d\n", signalled);
    [pool drain];
    return 0;
}
