// framework: GameKit
#import <Foundation/Foundation.h>
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

/* A game that waits for Game Center before it begins, on the main thread and for a thread that called it there. */
@interface NSObject (Player)
+ (id)localPlayer;
- (BOOL)isAuthenticated;
- (void)authenticateWithCompletionHandler:(void (^)(NSError *error))handler;
- (void)setAuthenticateHandler:(void (^)(id controller, NSError *error))handler;
@end

static volatile int answered, finished;

static void wait_for(const char *what)
{
    double end = [NSDate timeIntervalSinceReferenceDate] + 10;
    while (!answered && [NSDate timeIntervalSinceReferenceDate] < end) {
        NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
        [[NSRunLoop currentRunLoop] runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.05]];
        [pool drain];
    }
    printf("%s: %s\n", what, answered ? "answered" : "still waiting");
    fflush(stdout);
}

@interface Service : NSObject
@end

@implementation Service
- (void)authenticate:(id)name
{
    id player = [NSClassFromString(@"GKLocalPlayer") localPlayer];
    answered = 0;
    [player authenticateWithCompletionHandler:^(NSError *error) {
        printf("main thread %d, %s %ld\n", [NSThread isMainThread], [[error domain] UTF8String], (long)[error code]);
        answered = 1;
    }];
    printf("answered before the call returns: %d\n", answered);
    wait_for([name UTF8String]);
    printf("signed in: %d\n", [player isAuthenticated]);
}
@end

static Service *service;

static void *game(void *unused)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [service performSelectorOnMainThread:@selector(authenticate:) withObject:@"for another thread" waitUntilDone:YES];
    finished = 1;
    [pool drain];
    return unused;
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    pthread_t thread;
    [[NSBundle bundleWithPath:@"/System/Library/Frameworks/GameKit.framework"] load];
    service = [[Service alloc] init];
    [service authenticate:@"on the main thread"];
    pthread_create(&thread, NULL, game, NULL);
    while (!finished) [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.05]];
    pthread_join(thread, NULL);
    answered = 0;
    [[NSClassFromString(@"GKLocalPlayer") localPlayer] setAuthenticateHandler:^(id controller, NSError *error) {
        printf("controller %d, %s %ld\n", controller != nil, [[error domain] UTF8String], (long)[error code]);
        answered = 1;
    }];
    wait_for("the newer handler");
    [pool drain];
    return 0;
}
