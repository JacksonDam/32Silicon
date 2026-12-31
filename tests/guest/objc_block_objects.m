// framework: Foundation
// sdk: 10.6
#import <Foundation/Foundation.h>
#include <Block.h>
#include <stdio.h>

typedef int (^Adder)(int);
static int gone;

@interface Kept : NSObject
@end
@implementation Kept
- (void)dealloc
{
    ++gone;
    [super dealloc];
}
@end

@interface Runner : NSObject
- (void)run:(Adder)block;
@end
@implementation Runner
- (void)run:(Adder)block
{
    printf("performed %d\n", block(1));
}
@end

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSMutableArray *queue = [NSMutableArray array];
    for (int k = 0; k < 3; ++k) {
        Adder block = ^int(int x) { return 100 * k + x; };
        [queue addObject:[[block copy] autorelease]];
    }
    int sum = 0;
    for (Adder block in queue) sum += block(1);
    printf("%lu blocks, %d\n", (unsigned long)[queue count], sum);
    Adder second = [queue objectAtIndex:1];
    printf("again %d, at %lu, same %d\n", second(5), (unsigned long)[queue indexOfObject:second], [queue objectAtIndex:1] == second);
    [queue removeObject:second];
    printf("left %lu, last %d\n", (unsigned long)[queue count], ((Adder)[queue lastObject])(0));

    Adder global = ^int(int x) { return x * 3; };
    NSDictionary *named = [NSDictionary dictionaryWithObject:global forKey:@"times"];
    printf("global %d, %d\n", ((Adder)[named objectForKey:@"times"])(7), [named objectForKey:@"times"] == (id)global);

    Runner *runner = [[[Runner alloc] init] autorelease];
    int four = 4;
    Adder add = [[^int(int x) { return x + four; } copy] autorelease];
    [runner performSelector:@selector(run:) withObject:add];

    NSAutoreleasePool *inner = [[NSAutoreleasePool alloc] init];
    Kept *marker = [[Kept alloc] init];
    void (^holds)(void) = Block_copy(^{ [marker description]; });
    [marker release];
    NSMutableArray *list = [[NSMutableArray alloc] init];
    for (int k = 0; k < 1000; ++k) {
        [list addObject:holds];
        if (k % 3) [list removeLastObject];
    }
    Block_release(holds);
    [inner release];
    printf("held %lu, gone %d\n", (unsigned long)[list count], gone);
    [list release];
    printf("gone %d\n", gone);
    [pool release];
    return 0;
}
