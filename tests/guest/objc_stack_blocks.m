// target: 10.8
// retain, release and autorelease leave a block that is still on the stack alone, and also what lies there later.
#import <Foundation/Foundation.h>
#include <stdio.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

typedef void (^Work)(void);

static int disposed;
@interface Held : NSObject
@end
@implementation Held
- (void)dealloc { ++disposed; [super dealloc]; }
@end

__attribute__((noinline)) static Work pass(Work w) { return [[w retain] autorelease]; }

__attribute__((noinline)) static void use(int n)
{
    Held *h = [Held new];
    Work w = ^{ if (n == 77) printf("%p\n", h); };
    Work same = pass(w);
    [w retain];
    [w release];
    [w release];
    printf("same %d", same == w);
    Work kept = [[w copy] autorelease];
    printf(", a copy %d, again %d", kept != w, pass(kept) == kept);
    [h release];
    printf(", disposed %d\n", disposed);
}

/* a function whose variables lie where that block was */
__attribute__((noinline)) static void drain_over(NSAutoreleasePool *pool, unsigned value)
{
    volatile unsigned room[1024];
    for (int k = 0; k < 1024; ++k) room[k] = value;
    [pool drain];
    int changed = 0;
    for (int k = 0; k < 1024; ++k) changed += room[k] != value;
    printf("changed %d, disposed %d\n", changed, disposed);
}

int main(void)
{
    static const unsigned values[] = {0x01000006, 0x01000002, 0x03000002, 0};
    for (int k = 0; k < 4; ++k) {
        NSAutoreleasePool *pool = [NSAutoreleasePool new];
        use(k);
        drain_over(pool, values[k]);
    }
    return 0;
}
