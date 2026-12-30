// target: 10.8
// What a block holds lives as long as the last copy of the block, whoever has that copy and whichever thread lets it go.
#import <Foundation/Foundation.h>
#include <dispatch/dispatch.h>
#include <libkern/OSAtomic.h>
#include <objc/runtime.h>
#include <stdio.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

static volatile int32_t alive, ended, touched;

@interface Item : NSObject {
@public
    int number;
}
@end

@implementation Item
- (id)initWithNumber:(int)n
{
    if ((self = [super init])) {
        number = n;
        OSAtomicIncrement32(&alive);
    }
    return self;
}
- (void)touch { if (number >= 0) OSAtomicIncrement32(&touched); }
- (void)dealloc
{
    number = -1000;
    OSAtomicDecrement32(&alive);
    OSAtomicIncrement32(&ended);
    [super dealloc];
}
@end

static Item *item(int n) { return [[[Item alloc] initWithNumber:n] autorelease]; }

static void report(const char *what)
{
    for (int k = 0; k < 500 && alive; ++k) usleep(10000);
    printf("%-24s touched %d, ended %d, left %d\n", what, touched, ended, alive);
    touched = ended = 0;
}

typedef void (^Work)(void);

/* an object, one that is not held, a host object, a block that holds a third object, a structure and a number */
static Work work(int n)
{
    Item *held = item(n);
    __block Item *loose = held;
    __block int calls = 0;
    NSString *text = [NSString stringWithFormat:@"a string of the host's, long enough to live on the heap, %d", n];
    Item *deeper = item(n + 1);
    Work inner = ^{ [deeper touch]; };
    struct { double d; char c; } mixed = {n + 0.5, (char)n};
    Work made = ^{
        ++calls;
        [held touch];
        [loose touch];
        inner();
        if (mixed.d != n + 0.5 || mixed.c != (char)n || ![text hasSuffix:[NSString stringWithFormat:@" %d", n]] || !calls) printf("  wrong values in %d\n", n);
    };
    return [[made copy] autorelease];
}

static void queues(void)
{
    @autoreleasepool {
        dispatch_group_t group = dispatch_group_create();
        dispatch_queue_t serial = dispatch_queue_create("serial", NULL), wide = dispatch_get_global_queue(0, 0);
        for (int k = 0; k < 200; ++k) {
            @autoreleasepool { dispatch_group_async(group, k % 3 ? wide : serial, work(k)); }
        }
        dispatch_group_wait(group, DISPATCH_TIME_FOREVER);
        dispatch_semaphore_t done = dispatch_semaphore_create(0);
        Item *last = item(7);
        dispatch_group_notify(group, wide, ^{ [last touch]; dispatch_semaphore_signal(done); });
        dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
        dispatch_release(group);
        dispatch_release(serial);
    }
    report("groups");
    @autoreleasepool {
        dispatch_queue_t both = dispatch_queue_create("both", DISPATCH_QUEUE_CONCURRENT);
        for (int k = 0; k < 40; ++k) {
            dispatch_async(both, work(k));
            dispatch_barrier_async(both, work(k));
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW, k * NSEC_PER_MSEC), both, work(k));
            dispatch_sync(both, work(k));
        }
        dispatch_apply(20, both, ^(size_t k) { @autoreleasepool { work((int)k)(); } });
        dispatch_release(both);
    }
    report("queues");
    @autoreleasepool {
        dispatch_source_t timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_global_queue(0, 0));
        dispatch_semaphore_t done = dispatch_semaphore_create(0);
        Item *event = item(1), *other = item(2), *end = item(3);
        __block int fired = 0;
        dispatch_source_set_timer(timer, DISPATCH_TIME_NOW, NSEC_PER_MSEC, 0);
        dispatch_source_set_event_handler(timer, ^{ [other touch]; });
        dispatch_source_set_event_handler(timer, ^{ if (++fired == 5) { [event touch]; dispatch_semaphore_signal(done); } });
        dispatch_source_set_cancel_handler(timer, ^{ [end touch]; dispatch_semaphore_signal(done); });
        dispatch_resume(timer);
        dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
        dispatch_source_cancel(timer);
        dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
        dispatch_release(timer);
    }
    report("a source");
}

static void operations(void)
{
    @autoreleasepool {
        NSOperationQueue *queue = [[NSOperationQueue alloc] init];
        for (int k = 0; k < 60; ++k) {
            @autoreleasepool {
                [queue addOperationWithBlock:work(k)];
                NSBlockOperation *op = [NSBlockOperation blockOperationWithBlock:work(k)];
                [op addExecutionBlock:work(k)];
                [op setCompletionBlock:work(k)];
                if (k % 2) [queue addOperation:op];
                else if (k % 4) [op start];
            }
        }
        [queue waitUntilAllOperationsAreFinished];
        [queue release];
    }
    report("operations");
}

static void notifications(void)
{
    @autoreleasepool {
        NSNotificationCenter *center = [NSNotificationCenter defaultCenter];
        NSOperationQueue *queue = [[[NSOperationQueue alloc] init] autorelease];
        Item *one = item(1), *two = item(2);
        id a = [center addObserverForName:@"news" object:nil queue:nil usingBlock:^(NSNotification *n) {
            if ([[n name] isEqualToString:@"news"]) [one touch];
        }];
        id b = [center addObserverForName:@"news" object:nil queue:queue usingBlock:^(NSNotification *n) {
            if ([[[n userInfo] objectForKey:@"k"] intValue] == 3) [two touch];
        }];
        for (int k = 0; k < 10; ++k)
            [center postNotificationName:@"news" object:nil userInfo:[NSDictionary dictionaryWithObject:[NSNumber numberWithInt:3] forKey:@"k"]];
        [queue waitUntilAllOperationsAreFinished];
        [center removeObserver:a];
        [center removeObserver:b];
    }
    report("notifications");
}

/* blocks as objects: kept in collections, associated with others, given out again */
static void objects(void)
{
    @autoreleasepool {
        NSMutableArray *list = [NSMutableArray array];
        NSMutableDictionary *names = [NSMutableDictionary dictionary];
        for (int k = 0; k < 10; ++k) {
            [list addObject:work(k)];
            [names setObject:work(k) forKey:[NSString stringWithFormat:@"%d", k]];
        }
        for (Work w in list) w();
        for (NSString *key in names) ((Work)[names objectForKey:key])();
        printf("  same block back %d, class %d\n", [list objectAtIndex:3] == [[list copy] autorelease][3],
               [[list objectAtIndex:0] isKindOfClass:NSClassFromString(@"NSBlock")]);
        [list makeObjectsPerformSelector:@selector(self)];
        [list removeAllObjects];
    }
    report("collections");
    @autoreleasepool {
        static char key;
        NSObject *host = [[NSObject alloc] init];
        Item *mine = item(1);
        objc_setAssociatedObject(host, &key, ^{ [mine touch]; }, OBJC_ASSOCIATION_COPY);
        objc_setAssociatedObject(mine, &key, work(4), OBJC_ASSOCIATION_RETAIN);
        ((Work)objc_getAssociatedObject(host, &key))();
        ((Work)objc_getAssociatedObject(mine, &key))();
        [host release];
    }
    report("associated");
    @autoreleasepool {
        NSBlockOperation *op = [[NSBlockOperation alloc] init];
        [op setCompletionBlock:work(5)];
        Work back = [op completionBlock];
        back();
        [op setCompletionBlock:nil];
        [op release];
        NSThread *thread = [[NSThread alloc] initWithTarget:[[work(6) copy] autorelease] selector:@selector(self) object:nil];
        [thread start];
        while (![thread isFinished]) usleep(1000);
        [thread release];
    }
    report("given back");
}

static void collections(void)
{
    @autoreleasepool {
        Item *seen = item(1);
        NSArray *words = [NSArray arrayWithObjects:@"pear", @"fig", @"banana", @"kiwi", nil];
        [words enumerateObjectsWithOptions:NSEnumerationConcurrent usingBlock:^(id o, NSUInteger k, BOOL *stop) { [seen touch]; }];
        [words enumerateObjectsWithOptions:NSEnumerationReverse usingBlock:^(id o, NSUInteger k, BOOL *stop) { [seen touch]; *stop = k == 2; }];
        [[NSSet setWithArray:words] enumerateObjectsUsingBlock:^(id o, BOOL *stop) { [seen touch]; }];
        [[NSDictionary dictionaryWithObjects:words forKeys:words] enumerateKeysAndObjectsUsingBlock:^(id k, id o, BOOL *stop) { if (k == o) [seen touch]; }];
        [[NSIndexSet indexSetWithIndexesInRange:NSMakeRange(4, 3)] enumerateIndexesUsingBlock:^(NSUInteger k, BOOL *stop) { if (k >= 4 && k < 7) [seen touch]; }];
        [[NSIndexSet indexSetWithIndexesInRange:NSMakeRange(4, 3)] enumerateRangesUsingBlock:^(NSRange r, BOOL *stop) { if (r.location == 4 && r.length == 3) [seen touch]; }];
        [@"one\ntwo\nthree" enumerateLinesUsingBlock:^(NSString *line, BOOL *stop) { [seen touch]; }];
        [@"one two three" enumerateSubstringsInRange:NSMakeRange(0, 13) options:NSStringEnumerationByWords usingBlock:^(NSString *s, NSRange r, NSRange e, BOOL *stop) {
            if ([s length] == r.length && e.length >= r.length) [seen touch];
        }];
        NSRegularExpression *two = [NSRegularExpression regularExpressionWithPattern:@"[aeiou]" options:0 error:NULL];
        [two enumerateMatchesInString:@"one two" options:0 range:NSMakeRange(0, 7) usingBlock:^(NSTextCheckingResult *r, NSMatchingFlags f, BOOL *stop) {
            if ([r range].length == 1) [seen touch];
        }];
        printf("  sorted %s\n", [[[words sortedArrayWithOptions:NSSortConcurrent usingComparator:^NSComparisonResult(id a, id b) {
            [seen touch];
            return [a compare:b];
        }] componentsJoinedByString:@" "] UTF8String]);
        touched = 0;
        NSMutableArray *more = [NSMutableArray arrayWithArray:words];
        [more sortUsingComparator:^NSComparisonResult(id a, id b) { return [b compare:a]; }];
        NSSortDescriptor *by = [NSSortDescriptor sortDescriptorWithKey:@"length" ascending:NO comparator:^NSComparisonResult(id a, id b) { [seen touch]; return [a compare:b]; }];
        [more sortUsingDescriptors:[NSArray arrayWithObject:by]];
        printf("  %s, %d\n", [[more componentsJoinedByString:@" "] UTF8String], touched > 0);
        NSPredicate *longer = [NSPredicate predicateWithBlock:^BOOL(id o, NSDictionary *b) { [seen touch]; return [o length] > 4; }];
        printf("  %s\n", [[[words filteredArrayUsingPredicate:longer] componentsJoinedByString:@" "] UTF8String]);
        touched = 0;
    }
    report("collections with blocks");
}

static void loops(void)
{
    @autoreleasepool {
        CFRunLoopRef loop = CFRunLoopGetCurrent();
        CFRunLoopPerformBlock(loop, kCFRunLoopDefaultMode, work(1));
        dispatch_async(dispatch_get_main_queue(), work(2));
        CFRunLoopTimerRef timer = CFRunLoopTimerCreateWithHandler(NULL, CFAbsoluteTimeGetCurrent(), 0, 0, 0, ^(CFRunLoopTimerRef t) { work(3)(); CFRunLoopStop(loop); });
        CFRunLoopAddTimer(loop, timer, kCFRunLoopDefaultMode);
        CFRunLoopObserverRef observer = CFRunLoopObserverCreateWithHandler(NULL, kCFRunLoopEntry, false, 0, ^(CFRunLoopObserverRef o, CFRunLoopActivity a) { work(4)(); });
        CFRunLoopAddObserver(loop, observer, kCFRunLoopDefaultMode);
        CFRelease(timer);
        CFRelease(observer);
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 5, false);
        while (CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, true) == kCFRunLoopRunHandledSource) {}
    }
    report("run loops");
}

static void loading(void)
{
    @autoreleasepool {
        NSString *path = [NSTemporaryDirectory() stringByAppendingPathComponent:@"objc_block_lifetimes.txt"];
        [@"some text" writeToFile:path atomically:YES encoding:NSUTF8StringEncoding error:NULL];
        dispatch_semaphore_t done = dispatch_semaphore_create(0);
        NSOperationQueue *queue = [[[NSOperationQueue alloc] init] autorelease];
        for (int k = 0; k < 5; ++k) {
            Item *seen = item(k);
            NSURLRequest *request = [NSURLRequest requestWithURL:[NSURL fileURLWithPath:path]];
            [NSURLConnection sendAsynchronousRequest:request queue:queue completionHandler:^(NSURLResponse *r, NSData *d, NSError *e) {
                if ([d length] == 9 && !e) [seen touch];
                dispatch_semaphore_signal(done);
            }];
        }
        for (int k = 0; k < 5; ++k) dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC));
        [queue waitUntilAllOperationsAreFinished];
        Item *seen = item(9);
        NSError *error = nil;
        [[[[NSFileCoordinator alloc] initWithFilePresenter:nil] autorelease] coordinateReadingItemAtURL:[NSURL fileURLWithPath:path] options:0 error:&error
                                                                                              byAccessor:^(NSURL *url) { if ([url isFileURL]) [seen touch]; }];
        [[NSFileManager defaultManager] removeItemAtPath:path error:NULL];
    }
    report("loading");
}

int main(void)
{
    queues();
    operations();
    notifications();
    objects();
    collections();
    loops();
    loading();
    return 0;
}
