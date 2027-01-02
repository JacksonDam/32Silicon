// sdk: 10.6
#import <Cocoa/Cocoa.h>
#include <Carbon/Carbon.h>
#include <pthread.h>

/* An event posted to AppKit ends RunCurrentEventLoop and stays in the queue. */

typedef void (*action)(void);

static NSEvent *event(NSEventType type, int subtype)
{
    if (type == NSKeyDown)
        return [NSEvent keyEventWithType:type location:NSZeroPoint modifierFlags:0 timestamp:0 windowNumber:0 context:nil characters:@"a"
             charactersIgnoringModifiers:@"a" isARepeat:NO keyCode:0];
    return [NSEvent otherEventWithType:type location:NSZeroPoint modifierFlags:0 timestamp:0 windowNumber:0 context:nil subtype:subtype
                                 data1:0 data2:0];
}

static void after(double delay, action function);

static void post_last(void) { [NSApp postEvent:event(NSApplicationDefined, 7) atStart:NO]; }
static void post_first(void) { [NSApp postEvent:event(NSApplicationDefined, 7) atStart:YES]; }
static void post_key(void) { [NSApp postEvent:event(NSKeyDown, 0) atStart:NO]; }
static void stop_modal(void) { [NSApp stopModal]; }
static void stop_modal_with_code(void) { [NSApp stopModalWithCode:3]; }
static void abort_modal(void) { [NSApp abortModal]; }
static void stop_app(void) { [NSApp stop:nil]; }
static void nothing(void) {}

static void *poster(void *unused)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    post_last();
    [pool release];
    return NULL;
}

static void post_from_thread(void)
{
    pthread_t thread;
    pthread_create(&thread, NULL, poster, NULL);
    pthread_join(thread, NULL);
}

static void post_carbon(void)
{
    EventRef e;
    CreateEvent(NULL, 'test', 1, 0, 0, &e);
    PostEventToQueue(GetMainEventQueue(), e, kEventPriorityStandard);
    ReleaseEvent(e);
}

static int inner;

static void loop_inside(void)
{
    after(0.05, post_last);
    inner = (int)RunCurrentEventLoop(1);
}

static void next_event_inside(void)
{
    after(0.05, post_last);
    NSEvent *e = [NSApp nextEventMatchingMask:NSAnyEventMask untilDate:[NSDate dateWithTimeIntervalSinceNow:1] inMode:NSDefaultRunLoopMode
                                      dequeue:YES];
    inner = e ? [e subtype] : -1;
}

static void fire(CFRunLoopTimerRef timer, void *function) { ((action)function)(); }

static void after(double delay, action function)
{
    CFRunLoopTimerContext context = {0, (void *)function, NULL, NULL, NULL};
    CFRunLoopTimerRef timer = CFRunLoopTimerCreate(NULL, CFAbsoluteTimeGetCurrent() + delay, 0, 0, 0, fire, &context);
    CFRunLoopAddTimer(CFRunLoopGetMain(), timer, kCFRunLoopDefaultMode);
    CFRelease(timer);
}

static void left(void)
{
    NSEvent *e;
    printf(", left:");
    while ((e = [NSApp nextEventMatchingMask:NSAnyEventMask untilDate:nil inMode:NSDefaultRunLoopMode dequeue:YES]))
        if ([e type] == NSKeyDown) printf(" key");
        else if ([e type] == NSApplicationDefined) printf(" %d", (int)[e subtype]);
        else if ([e type] == NSAppKitDefined && [e subtype] == 6) printf(" modal");
    printf("\n");
}

static void run(const char *name, action function)
{
    after(0.05, function);
    double start = CFAbsoluteTimeGetCurrent();
    int status = (int)RunCurrentEventLoop(0.4);
    printf("%s: %d%s", name, status, CFAbsoluteTimeGetCurrent() - start < 0.35 ? " early" : "");
    left();
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSApplicationLoad();
    for (int k = 0; k < 6; ++k) RunCurrentEventLoop(0.05); /* what a start brings */
    while ([NSApp nextEventMatchingMask:NSAnyEventMask untilDate:nil inMode:NSDefaultRunLoopMode dequeue:YES]) continue;

    run("nothing", nothing);
    run("posted last", post_last);
    run("posted first", post_first);
    run("a key", post_key);
    run("stopModal", stop_modal);
    run("stopModalWithCode", stop_modal_with_code);
    run("abortModal", abort_modal);
    run("stop", stop_app);
    run("another thread", post_from_thread);
    run("a Carbon event", post_carbon);

    post_last();
    printf("posted before: %d\n", (int)RunCurrentEventLoop(0.2));
    while ([NSApp nextEventMatchingMask:NSAnyEventMask untilDate:nil inMode:NSDefaultRunLoopMode dequeue:YES]) continue;

    after(0.05, post_last);
    printf("once: %d", (int)RunCurrentEventLoop(0.3));
    printf(", then %d\n", (int)RunCurrentEventLoop(0.2));

    after(0.05, loop_inside);
    printf("a loop inside: %d", (int)RunCurrentEventLoop(0.4));
    printf(", itself %d\n", inner);
    while ([NSApp nextEventMatchingMask:NSAnyEventMask untilDate:nil inMode:NSDefaultRunLoopMode dequeue:YES]) continue;
    run("nextEvent inside", next_event_inside);
    printf("itself %d\n", inner);

    EventRef e = NULL;
    after(0.05, post_last);
    OSStatus status = ReceiveNextEvent(0, NULL, 0.3, true, &e);
    printf("ReceiveNextEvent: %d", (int)status);
    left();
    [pool release];
    return 0;
}
