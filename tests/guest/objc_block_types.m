// sdk: 10.6
// framework: Foundation
// Blocks that take structures, long integers and floating point numbers, blocks that Cocoa keeps and gives back, and
// blocks of Cocoa's that a program calls.
#import <Foundation/Foundation.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

typedef struct { double a, b, c; } three;

@interface NSObject (Later)
+ (id)sessionWithConfiguration:(id)configuration delegate:(id)delegate delegateQueue:(NSOperationQueue *)queue;
+ (id)ephemeralSessionConfiguration;
- (id)dataTaskWithURL:(NSURL *)url;
- (void)resume;
- (void)invalidateAndCancel;
@end

@interface Taker : NSObject {
@public
    int finished;
}
- (void)take:(void (^)(int))block;
- (int)ask:(int (^)(NSString *, NSRange, double))block;
- (three)three:(three (^)(float))block;
- (void (^)(int))maker;
@end

@implementation Taker
- (void)take:(void (^)(int))block { block(5); }
- (int)ask:(int (^)(NSString *, NSRange, double))block { return block(@"asked", NSMakeRange(3, 4), 2.5); }
- (three)three:(three (^)(float))block { return block(1.5f); }
- (void (^)(int))maker
{
    int added = 10;
    return [[^(int x) { printf("made %d\n", x + added); } copy] autorelease];
}
- (void)URLSession:(id)session dataTask:(id)task didReceiveResponse:(NSURLResponse *)response completionHandler:(void (^)(NSInteger))handler
{
    printf("answer %d\n", (int)[response expectedContentLength]);
    void (^kept)(NSInteger) = [handler copy];
    kept(1);
    [kept release];
}
- (void)URLSession:(id)session dataTask:(id)task didReceiveData:(NSData *)data { printf("data %d\n", (int)[data length]); }
- (void)URLSession:(id)session task:(id)task didCompleteWithError:(NSError *)error
{
    printf("complete, error %d\n", error != nil);
    finished = 1;
}
@end

static void enumerations(NSString *text)
{
    [text enumerateSubstringsInRange:NSMakeRange(0, [text length]) options:NSStringEnumerationByWords
                          usingBlock:^(NSString *word, NSRange a, NSRange b, BOOL *stop) {
        printf("%s %d %d, %d %d\n", [word UTF8String], (int)a.location, (int)a.length, (int)b.location, (int)b.length);
        if (a.location > 9) *stop = YES;
    }];
    NSMutableIndexSet *set = [NSMutableIndexSet indexSetWithIndexesInRange:NSMakeRange(3, 4)];
    [set addIndexesInRange:NSMakeRange(20, 2)];
    [set enumerateIndexesUsingBlock:^(NSUInteger index, BOOL *stop) {
        printf("%d ", (int)index);
        if (index == 20) *stop = YES;
    }];
    printf("\n");
    [set enumerateRangesUsingBlock:^(NSRange r, BOOL *stop) { printf("(%d %d) ", (int)r.location, (int)r.length); }];
    printf("\nfirst over 5: %d\n", (int)[set indexPassingTest:^BOOL(NSUInteger index, BOOL *stop) { return index > 5; }]);
    NSMutableAttributedString *string = [[[NSMutableAttributedString alloc] initWithString:text] autorelease];
    [string addAttribute:@"A" value:@"one" range:NSMakeRange(0, 3)];
    [string addAttribute:@"A" value:@"two" range:NSMakeRange(4, 5)];
    [string enumerateAttribute:@"A" inRange:NSMakeRange(0, 12) options:0 usingBlock:^(id value, NSRange r, BOOL *stop) {
        printf("%s %d %d\n", value ? [value UTF8String] : "-", (int)r.location, (int)r.length);
    }];
}

static void kept_blocks(void)
{
    NSBlockOperation *operation = [NSBlockOperation blockOperationWithBlock:^{ printf("run\n"); }];
    [operation addExecutionBlock:^{ printf("run\n"); }];
    void (^complete)(void) = ^{ printf("complete\n"); };
    [operation setCompletionBlock:complete];
    void (^back)(void) = [operation completionBlock];
    back();
    printf("%d blocks\n", (int)[[operation executionBlocks] count]);
    ((void (^)(void))[[operation executionBlocks] objectAtIndex:0])();
    [operation setCompletionBlock:nil];
    [operation start];

    NSMutableDictionary *handlers = [NSMutableDictionary dictionary];
    [handlers setObject:[[^(int x) { printf("stored %d\n", x); } copy] autorelease] forKey:@"h"];
    void (^handler)(int) = [handlers objectForKey:@"h"];
    handler(9);
    int value = 5;
    NSArray *steps = [NSArray arrayWithObjects:[[^int(int x) { return x + 1; } copy] autorelease], [[^int(int x) { return x * 2; } copy] autorelease], nil];
    for (int (^step)(int) in steps) value = step(value);
    printf("steps %d\n", value);
    NSComparator backwards = ^NSComparisonResult(id a, id b) { return [b compare:a]; };
    NSSortDescriptor *order = [NSSortDescriptor sortDescriptorWithKey:@"self" ascending:YES comparator:backwards];
    NSArray *letters = [NSArray arrayWithObjects:@"a", @"c", @"b", nil];
    printf("%s", [[[letters sortedArrayUsingDescriptors:[NSArray arrayWithObject:order]] componentsJoinedByString:@""] UTF8String]);
    NSComparator same = [order comparator];
    printf(" %d %d\n", (int)same(@"a", @"b"), (int)same(@"b", @"a"));
}

static void calls(Taker *taker)
{
    [taker take:^(int x) { printf("took %d\n", x); }];
    printf("%d\n", [taker ask:^int(NSString *a, NSRange r, double d) {
        printf("%s %d %d %g\n", [a UTF8String], (int)r.location, (int)r.length, d);
        return (int)(d * 2);
    }]);
    three t = [taker three:^three(float x) { return (three){x, x * 2, x * 3}; }];
    printf("%g %g %g\n", t.a, t.b, t.c);
    [taker maker](3);
    [taker performSelector:@selector(take:) withObject:[[^(int x) { printf("performed %d\n", x); } copy] autorelease]];
    NSInvocation *invocation = [NSInvocation invocationWithMethodSignature:[taker methodSignatureForSelector:@selector(take:)]];
    void (^argument)(int) = ^(int x) { printf("invoked %d\n", x); };
    [invocation setTarget:taker];
    [invocation setSelector:@selector(take:)];
    [invocation setArgument:&argument atIndex:2];
    [invocation retainArguments];
    [invocation invoke];
}

@interface NSData (Later)
- (void)enumerateByteRangesUsingBlock:(void (^)(const void *bytes, NSRange range, BOOL *stop))block;
@end

static void as_objects(void)
{
    int from = 3;
    void (^block)(void) = [[^{ printf("ran %d\n", from); } copy] autorelease], (^plain)(void) = ^{ printf("ran\n"); };
    NSMutableArray *list = [NSMutableArray arrayWithObjects:@"a", block, plain, nil];
    printf("contains %d, at %d and %d", [list containsObject:block], (int)[list indexOfObject:block], (int)[list indexOfObject:plain]);
    printf(", the same %d\n", [list objectAtIndex:1] == (id)block);
    [list removeObject:block];
    NSMutableSet *set = [NSMutableSet setWithObject:block];
    [set addObject:block];
    printf("left %d, in the set %d\n", (int)[list count], (int)[set count]);
    ((void (^)(void))[set anyObject])();
    for (int round = 0; round < 3; ++round) {
        NSAutoreleasePool *pool = [NSAutoreleasePool new];
        int sum = 0;
        for (int k = 0; k < 200; ++k) {
            int (^add)(int) = [^(int x) { return x + k; } copy];
            [list addObject:add];
            sum += ((int (^)(int))[list lastObject])(1);
            [list removeObject:add];
            [add release];
        }
        [pool release];
        printf("%d%s", sum, round < 2 ? " " : "");
    }
    printf(", left %d\n", (int)[list count]);

    [[NSData dataWithBytes:"hello" length:5] enumerateByteRangesUsingBlock:^(const void *bytes, NSRange range, BOOL *stop) {
        printf("bytes %d to %d: %.*s\n", (int)range.location, (int)NSMaxRange(range), (int)range.length, (const char *)bytes);
    }];
}

static void of_cocoa(Taker *taker)
{
    char path[] = "/tmp/objc_block_types.XXXXXX";
    int fd = mkstemp(path);
    write(fd, "some bytes", 10);
    close(fd);
    id configuration = [NSClassFromString(@"NSURLSessionConfiguration") ephemeralSessionConfiguration];
    id session = [NSClassFromString(@"NSURLSession") sessionWithConfiguration:configuration delegate:taker delegateQueue:[NSOperationQueue mainQueue]];
    [[session dataTaskWithURL:[NSURL fileURLWithPath:[NSString stringWithUTF8String:path]]] resume];
    NSDate *end = [NSDate dateWithTimeIntervalSinceNow:20];
    while (!taker->finished && [end timeIntervalSinceNow] > 0)
        [[NSRunLoop currentRunLoop] runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.2]];
    [session invalidateAndCancel];
    unlink(path);
}

int main(void)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    setvbuf(stdout, NULL, _IONBF, 0);
    Taker *taker = [Taker new];
    enumerations(@"The quick brown fox");
    kept_blocks();
    calls(taker);
    as_objects();
    of_cocoa(taker);
    [pool drain];
    return 0;
}
