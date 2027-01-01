// sdk: 10.6
// NSArray.h: objectEnumerator and reverseObjectEnumerator of a mutable array that changes while it is walked over. Programs for
// 10.4 do this; the enumerator goes on with the object at the next index.
#import <Foundation/Foundation.h>
#include <stdio.h>

static int gone;
@interface Counted : NSObject
@end
@implementation Counted
- (void)dealloc
{
    ++gone;
    [super dealloc];
}
@end

enum { LEAVE, REPLACE, REMOVE, APPEND, INSERT };
static const char *names[] = {"leave", "replace", "remove", "append", "insert"};

static void walk(int count, int change, BOOL reverse)
{
    NSMutableArray *array = [NSMutableArray array];
    int i, seen = 0, fresh = 0, sum = 0;
    for (i = 0; i < count; ++i) [array addObject:[NSMutableString stringWithFormat:@"%d", i]];
    NSEnumerator *e = reverse ? [array reverseObjectEnumerator] : [array objectEnumerator];
    NSString *item;
    NS_DURING
        while ((item = [e nextObject]) && seen < 1000) {
            ++seen;
            sum += [item intValue];
            if ([item hasPrefix:@"0x"]) {
                ++fresh;
                continue;
            }
            NSString *more = [NSMutableString stringWithFormat:@"0x%d", seen];
            if (change == REPLACE || (change == APPEND && seen % 4 == 0)) [array addObject:more];
            if (change == INSERT && seen % 4 == 0) [array insertObject:more atIndex:[array count] - 1];
            if (change == REPLACE || change == REMOVE) [array removeObject:item];
        }
        printf("%d %s%s: saw %d, %d new, sum %d, left %d, then %d\n", count, names[change], reverse ? " in reverse" : "", seen, fresh, sum,
               (int)[array count], [e nextObject] != nil);
    NS_HANDLER
        printf("%d %s%s: %s\n", count, names[change], reverse ? " in reverse" : "", [[localException name] UTF8String]);
    NS_ENDHANDLER
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    int counts[] = {0, 3, 10, 40}, i, change;
    for (i = 0; i < 4; ++i)
        for (change = LEAVE; change <= INSERT; ++change) walk(counts[i], change, NO);
    walk(40, LEAVE, YES);
    walk(40, REMOVE, YES);

    NSMutableArray *array = [NSMutableArray arrayWithObjects:@"a", @"b", @"c", @"d", nil];
    NSEnumerator *e = [array objectEnumerator];
    [e nextObject];
    printf("the rest: %s\n", [[[e allObjects] componentsJoinedByString:@" "] UTF8String]);
    NSEnumerator *alone = [[[NSMutableArray arrayWithObject:@"kept"] objectEnumerator] retain];
    [pool release];
    pool = [[NSAutoreleasePool alloc] init];
    printf("the array is %s\n", [[alone nextObject] UTF8String]);
    [alone release];
    array = [NSMutableArray array];
    for (i = 0; i < 40; ++i) [array addObject:[NSMutableString stringWithFormat:@"%d", i]];
    int sum = 0, seen = 0;
    e = [array objectEnumerator];
    for (NSString *item in e) {
        ++seen;
        sum += [item intValue];
        if (seen % 2) [array addObject:@"100"];
        if (seen == 60) break;
    }
    printf("for in over the enumerator: saw %d, sum %d, then %s\n", seen, sum, [[e nextObject] UTF8String]);

    Counted *item = [[Counted alloc] init];
    NSMutableArray *held = [[NSMutableArray alloc] initWithObjects:item, item, item, nil];
    [item release];
    NSAutoreleasePool *inner = [[NSAutoreleasePool alloc] init];
    e = [[held objectEnumerator] retain];
    [e nextObject];
    [held release];
    [inner release];
    printf("the array lives with its enumerator: %d gone\n", gone);
    [e release];
    printf("the enumerator is let go of early: %d gone\n", gone);
    printf("other collections: %d %d\n", (int)[[[[NSMutableDictionary dictionaryWithObject:@"x" forKey:@"y"] objectEnumerator] allObjects] count],
           (int)[[[[NSMutableSet setWithObject:@"x"] objectEnumerator] allObjects] count]);
    [pool release];
    return 0;
}
