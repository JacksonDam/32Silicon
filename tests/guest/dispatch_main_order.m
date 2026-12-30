// sdk: 10.6
// framework: Cocoa
// The order in which work given to the main queue runs: dispatch, sources and their cancel handlers, operations, groups,
// queues that hand their work on, and what a run loop started in there does and leaves.
#import <Foundation/Foundation.h>
#include <dispatch/dispatch.h>
#include <pthread.h>
#include <stdio.h>

static dispatch_queue_t main_queue, mine;

static void say(const char *text)
{
    printf("  %s\n", text);
    fflush(stdout);
}

static int run(double seconds) { return CFRunLoopRunInMode(kCFRunLoopDefaultMode, seconds, false); }

@interface Speaker : NSObject
@end
@implementation Speaker
- (void)say:(NSString *)text { say([text UTF8String]); }
- (void)loop:(NSString *)text
{
    say([text UTF8String]);
    dispatch_async(main_queue, ^{ say("work given in the operation"); });
    printf("  the run loop in it: %d\n", run(0.1));
}
@end

static void operate(Speaker *speaker, SEL selector, NSString *text)
{
    NSInvocationOperation *o = [[NSInvocationOperation alloc] initWithTarget:speaker selector:selector object:text];
    [[NSOperationQueue mainQueue] addOperation:o];
    [o release];
}

static void *wait_for_main(void *unused)
{
    dispatch_sync(main_queue, ^{ say("work a thread waits for"); });
    say("the thread goes on");
    return NULL;
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    Speaker *speaker = [[Speaker alloc] init];
    main_queue = dispatch_get_main_queue();

    puts("sources");
    dispatch_source_t s = dispatch_source_create(DISPATCH_SOURCE_TYPE_DATA_ADD, 0, 0, main_queue);
    dispatch_source_set_event_handler(s, ^{ printf("  event %lu\n", dispatch_source_get_data(s)); });
    dispatch_source_set_cancel_handler(s, ^{ say("cancelled"); });
    dispatch_resume(s);
    run(0.05);
    dispatch_async(main_queue, ^{ say("work before the event"); });
    dispatch_source_merge_data(s, 3);
    run(0.1);
    dispatch_source_merge_data(s, 4);
    dispatch_async(main_queue, ^{ say("work after the event"); });
    run(0.1);
    dispatch_async(main_queue, ^{ say("work before the cancel"); });
    dispatch_source_cancel(s);
    dispatch_async(main_queue, ^{ say("work after the cancel"); });
    run(0.1);

    puts("operations");
    dispatch_async(main_queue, ^{ say("work before it"); });
    operate(speaker, @selector(say:), @"operation");
    run(0.1);
    operate(speaker, @selector(say:), @"operation");
    dispatch_async(main_queue, ^{ say("work after it"); });
    run(0.1);

    puts("a queue on the main queue");
    mine = dispatch_queue_create("mine", NULL);
    dispatch_set_target_queue(mine, main_queue);
    dispatch_async(mine, ^{
        say("its first work suspends it");
        dispatch_suspend(mine);
    });
    dispatch_async(mine, ^{ say("its second"); });
    run(0.1);
    dispatch_async(main_queue, ^{
        say("resumed");
        dispatch_resume(mine);
    });
    run(0.1);

    puts("a group");
    dispatch_group_t group = dispatch_group_create();
    dispatch_group_async(group, main_queue, ^{ say("in the group"); });
    dispatch_group_notify(group, main_queue, ^{ say("the group is done"); });
    dispatch_async(main_queue, ^{ say("work after it"); });
    run(0.1);

    puts("work that gives work");
    dispatch_async(main_queue, ^{
        say("first");
        dispatch_async(main_queue, ^{ say("third"); });
    });
    dispatch_async(main_queue, ^{ say("second"); });
    run(0.1);

    puts("a run loop inside work");
    dispatch_source_t t = dispatch_source_create(DISPATCH_SOURCE_TYPE_DATA_ADD, 0, 0, main_queue);
    dispatch_source_set_event_handler(t, ^{ say("event"); });
    dispatch_resume(t);
    run(0.05);
    dispatch_async(main_queue, ^{
        say("work begins");
        dispatch_async(main_queue, ^{ say("other work"); });
        dispatch_source_merge_data(t, 1);
        operate(speaker, @selector(say:), @"operation");
        [speaker performSelectorOnMainThread:@selector(say:) withObject:@"selector" waitUntilDone:NO];
        CFRunLoopPerformBlock(CFRunLoopGetMain(), kCFRunLoopCommonModes, ^{ say("block of the run loop"); });
        printf("  the run loop in it: %d\n", run(0.1));
        say("work ends");
    });
    run(0.2);
    operate(speaker, @selector(loop:), @"operation begins");
    run(0.3);

    puts("how the run loop ends");
    dispatch_async(main_queue, ^{
        say("work stops it");
        CFRunLoopStop(CFRunLoopGetCurrent());
    });
    dispatch_async(main_queue, ^{ say("more work"); });
    printf("  %d\n", run(1));
    dispatch_async(main_queue, ^{ say("work for one turn"); });
    printf("  %d\n", CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0, true));
    run(0.1);

    puts("a thread");
    pthread_t thread;
    pthread_create(&thread, NULL, wait_for_main, NULL);
    run(0.2);
    pthread_join(thread, NULL);
    [pool drain];
    return 0;
}
