// sdk: 10.6
// framework: Foundation
// Blocks as older compilers made them, without a signature that says what they take.
#import <Foundation/Foundation.h>
#include <stdio.h>

struct plain {
    void *isa;
    int flags, reserved;
    void *invoke;
    const void *descriptor;
    int *count;
};
static const struct { unsigned long reserved, size; } about = {0, sizeof(struct plain)};
extern void *_NSConcreteStackBlock[];

static int calls;
static void each(struct plain *block, id object, NSUInteger index, BOOL *stop)
{
    printf("%lu %s, stop %d\n", (unsigned long)index, [[object description] UTF8String], *stop);
    ++*block->count;
    if (index == 2) *stop = YES;
}
static void pair(struct plain *block, id key, id object, BOOL *stop)
{
    printf("%s is %s, stop %d\n", [key UTF8String], [[object description] UTF8String], *stop);
    ++*block->count;
}
static void nothing(struct plain *block) { ++*block->count; }
static void one(struct plain *block, id object)
{
    printf("one: %s\n", [[object name] UTF8String]);
    ++*block->count;
}
static int order(struct plain *block, id a, id b) { ++*block->count; return [b compare:a]; }

static id make(void *invoke)
{
    struct plain block = {_NSConcreteStackBlock, 0, 0, invoke, &about, &calls};
    return [[(id)&block copy] autorelease];
}

int main(void)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    NSArray *list = [NSArray arrayWithObjects:@"a", [NSNumber numberWithInt:7], [NSArray class], @"never", nil];
    [list enumerateObjectsUsingBlock:make(each)];
    [[NSDictionary dictionaryWithObject:@"value" forKey:@"key"] enumerateKeysAndObjectsUsingBlock:make(pair)];
    NSArray *sorted = [[NSArray arrayWithObjects:@"b", @"c", @"a", nil] sortedArrayUsingComparator:make(order)];
    printf("sorted %s\n", [[sorted componentsJoinedByString:@" "] UTF8String]);
    calls = 0;
    NSOperationQueue *queue = [[NSOperationQueue new] autorelease];
    for (int i = 0; i < 200; ++i) [queue addOperationWithBlock:make(nothing)];
    [queue setMaxConcurrentOperationCount:1];
    [queue waitUntilAllOperationsAreFinished];
    printf("queue done\n");
    id center = [NSNotificationCenter defaultCenter];
    id token = [center addObserverForName:@"Told" object:nil queue:nil usingBlock:make(one)];
    [center postNotificationName:@"Told" object:nil];
    [center removeObserver:token];
    [pool drain];
    return 0;
}
