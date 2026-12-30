// target: 10.8
// Objects of a program that frameworks keep on other threads, and let go of there while the program lets go of them here.
#import <Foundation/Foundation.h>
#include <dispatch/dispatch.h>
#include <libkern/OSAtomic.h>
#include <objc/runtime.h>
#include <stdio.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

static volatile int32_t alive, ended, touched;
static void born(void) { OSAtomicIncrement32(&alive); }
static void gone(void) { OSAtomicDecrement32(&alive); OSAtomicIncrement32(&ended); }
static void touch(void) { OSAtomicIncrement32(&touched); }

static void report(const char *what)
{
    for (int k = 0; k < 3000 && alive; ++k) usleep(10000);
    printf("%-22s touched %d, ended %d, left %d\n", what, touched, ended, alive);
    touched = ended = 0;
}

@interface Plain : NSObject {
@public
    NSString *text;
}
@end
@implementation Plain
- (id)init { if ((self = [super init])) { born(); text = [[NSString alloc] initWithFormat:@"%p is where this one lives", self]; } return self; }
- (void)dealloc { gone(); [text release]; [super dealloc]; }
- (void)work:(id)o { if ([o length] > 5) touch(); }
- (void)work { if ([text length] > 5) touch(); }
- (id)give { touch(); return text; }
- (void)news:(NSNotification *)n { if ([n object] == self) touch(); }
@end

@interface Counted : NSObject { volatile int32_t count; }
@end
@implementation Counted
- (id)init { if ((self = [super init])) { born(); count = 1; } return self; }
- (id)retain { OSAtomicIncrement32(&count); return self; }
- (oneway void)release { if (!OSAtomicDecrement32(&count)) [self dealloc]; }
- (NSUInteger)retainCount { return count; }
- (void)dealloc { gone(); [super dealloc]; }
- (void)work:(id)o { touch(); }
@end

@interface Job : NSOperation { Plain *part; }
@end
@implementation Job
- (id)initWithPart:(Plain *)p { if ((self = [super init])) { born(); part = [p retain]; } return self; }
- (void)main { [part work]; }
- (void)dealloc { gone(); [part release]; [super dealloc]; }
@end

@interface Slow : NSOperation { BOOL running, over; }
@end
@implementation Slow
- (id)init { if ((self = [super init])) born(); return self; }
- (BOOL)isConcurrent { return YES; }
- (BOOL)isExecuting { return running; }
- (BOOL)isFinished { return over; }
- (void)start
{
    [self willChangeValueForKey:@"isExecuting"];
    running = YES;
    [self didChangeValueForKey:@"isExecuting"];
    [NSThread detachNewThreadSelector:@selector(finish) toTarget:self withObject:nil];
}
- (void)finish
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    touch();
    [self willChangeValueForKey:@"isExecuting"];
    [self willChangeValueForKey:@"isFinished"];
    running = NO;
    over = YES;
    [self didChangeValueForKey:@"isExecuting"];
    [self didChangeValueForKey:@"isFinished"];
    [pool drain];
}
- (void)dealloc { gone(); [super dealloc]; }
@end

@interface Loader : NSObject { NSMutableData *data; dispatch_semaphore_t done; }
@end
@implementation Loader
- (id)initWithSemaphore:(dispatch_semaphore_t)s { if ((self = [super init])) { born(); data = [NSMutableData new]; done = s; dispatch_retain(s); } return self; }
- (void)connection:(NSURLConnection *)c didReceiveData:(NSData *)d { [data appendData:d]; }
- (void)connection:(NSURLConnection *)c didFailWithError:(NSError *)e { dispatch_semaphore_signal(done); }
- (void)connectionDidFinishLoading:(NSURLConnection *)c { if ([data length] == 9) touch(); dispatch_semaphore_signal(done); }
- (void)dealloc { gone(); [data release]; dispatch_release(done); [super dealloc]; }
@end

static void operations(void)
{
    @autoreleasepool {
        NSOperationQueue *queue = [NSOperationQueue new];
        for (int k = 0; k < 300; ++k) {
            @autoreleasepool {
                Plain *part = [Plain new];
                Job *job = [[Job alloc] initWithPart:part];
                [queue addOperation:job];
                [job release];
                NSInvocationOperation *call = [[NSInvocationOperation alloc] initWithTarget:part selector:@selector(work:) object:part->text];
                [queue addOperation:call];
                [call release];
                [part release];
            }
        }
        for (int k = 0; k < 40; ++k) {
            Slow *slow = [Slow new];
            [queue addOperation:slow];
            [slow release];
        }
        [queue waitUntilAllOperationsAreFinished];
        [queue release];
    }
    report("operations");
}

static void selectors(void)
{
    @autoreleasepool {
        for (int k = 0; k < 60; ++k) {
            Plain *p = [Plain new];
            Counted *c = [Counted new];
            [p performSelectorInBackground:@selector(work:) withObject:p->text];
            [NSThread detachNewThreadSelector:@selector(work:) toTarget:c withObject:p];
            [p performSelectorOnMainThread:@selector(work) withObject:nil waitUntilDone:NO];
            [c performSelector:@selector(work:) withObject:p afterDelay:0];
            [p release];
            [c release];
        }
        for (int k = 0; k < 3000 && touched < 240; ++k) [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.01]];
    }
    report("selectors");
}

/* containers of the system's that go away on another thread with what they hold */
static void containers(void)
{
    @autoreleasepool {
        dispatch_group_t group = dispatch_group_create();
        dispatch_queue_t wide = dispatch_get_global_queue(0, 0);
        for (int k = 0; k < 200; ++k) {
            Plain *p = [Plain new];
            Counted *c = [Counted new];
            NSArray *list = [[NSArray alloc] initWithObjects:p, c, p->text, nil];
            NSDictionary *names = [[NSDictionary alloc] initWithObjectsAndKeys:p, @"p", list, @"list", nil];
            NSNotification *note = [[NSNotification notificationWithName:@"n" object:p userInfo:names] retain];
            [p release];
            [c release];
            for (int j = 0; j < 4; ++j) {
                [list retain];
                dispatch_group_async(group, wide, ^{
                  @autoreleasepool {
                      if ([[[list objectAtIndex:0] give] isEqual:[list objectAtIndex:2]]) touch();
                      [[[list objectAtIndex:1] retain] autorelease];
                  }
                  [list release];
                });
            }
            dispatch_group_async(group, wide, ^{ [names release]; });
            dispatch_group_async(group, wide, ^{ [note release]; });
            [list release];
        }
        dispatch_group_wait(group, DISPATCH_TIME_FOREVER);
        dispatch_release(group);
    }
    report("containers");
}

static void centers(void)
{
    @autoreleasepool {
        NSNotificationCenter *center = [NSNotificationCenter defaultCenter];
        dispatch_apply(200, dispatch_get_global_queue(0, 0), ^(size_t k) {
          @autoreleasepool {
              Plain *p = [Plain new];
              [center addObserver:p selector:@selector(news:) name:@"news" object:p];
              [center postNotificationName:@"news" object:p];
              [center removeObserver:p];
              static char key;
              objc_setAssociatedObject(p, &key, [[Counted new] autorelease], OBJC_ASSOCIATION_RETAIN);
              objc_setAssociatedObject([[NSObject new] autorelease], &key, p, OBJC_ASSOCIATION_RETAIN);
              [p release];
          }
        });
    }
    report("centers");
}

static void loading(void)
{
    @autoreleasepool {
        NSString *path = [NSTemporaryDirectory() stringByAppendingPathComponent:@"objc_objects_on_threads.txt"];
        [@"some text" writeToFile:path atomically:YES encoding:NSUTF8StringEncoding error:NULL];
        dispatch_semaphore_t done = dispatch_semaphore_create(0);
        NSOperationQueue *queue = [[NSOperationQueue new] autorelease];
        for (int k = 0; k < 30; ++k) {
            Loader *loader = [[Loader alloc] initWithSemaphore:done];
            NSURLConnection *c = [[NSURLConnection alloc] initWithRequest:[NSURLRequest requestWithURL:[NSURL fileURLWithPath:path]] delegate:loader startImmediately:NO];
            [c setDelegateQueue:queue];
            [c start];
            [loader release];
            [c release];
        }
        for (int k = 0; k < 30; ++k) dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC));
        [queue waitUntilAllOperationsAreFinished];
        dispatch_release(done);
        [[NSFileManager defaultManager] removeItemAtPath:path error:NULL];
    }
    report("loading");
}

int main(void)
{
    operations();
    selectors();
    containers();
    centers();
    loading();
    return 0;
}
