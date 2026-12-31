// link: -fno-objc-arc -framework Foundation
// also: -mmacosx-version-min=10.9
// also: -mmacosx-version-min=10.9 -Xclang -fobjc-dispatch-method=non-legacy
// also: -mmacosx-version-min=14.0
#import <Foundation/Foundation.h>
#import <objc/runtime.h>

static int (^global)(int) = ^(int x) { return x + 1; };

@interface Holder : NSObject { int value; } @end
@implementation Holder
- (int)value { return value; }
- (void)dealloc { printf("holder gone\n"); [super dealloc]; }
- (void)each:(void (^)(NSString *, NSUInteger, BOOL *))work { BOOL stop = NO; for (NSUInteger k = 0; k < 3 && !stop; ++k) work([NSString stringWithFormat:@"n%lu", (unsigned long)k], k, &stop); }
@end

int main(void)
{
    @autoreleasepool {
        printf("%d\n", global(1));
        __block int sum = 0;
        int factor = 3;
        [[NSArray arrayWithObjects:@"1", @"2", @"3", nil] enumerateObjectsUsingBlock:^(id o, NSUInteger k, BOOL *stop) {
            sum += [o intValue] * factor;
            if (k == 1) *stop = YES;
        }];
        printf("sum %d\n", sum);
        NSArray *sorted = [[NSArray arrayWithObjects:@"b", @"c", @"a", nil] sortedArrayUsingComparator:^NSComparisonResult(id a, id b) { return [b compare:a]; }];
        printf("%s\n", [[sorted componentsJoinedByString:@","] UTF8String]);

        Holder *h = [[Holder alloc] init];
        __block NSString *text = @"before";
        void (^inner)(void) = ^{ text = [NSString stringWithFormat:@"after %d", [h value]]; };
        void (^kept)(void) = [[^{ inner(); printf("kept\n"); } copy] autorelease];
        [h release];
        kept();
        printf("%s\n", [text UTF8String]);

        dispatch_group_t g = dispatch_group_create();
        dispatch_queue_t q = dispatch_queue_create("x64.test", NULL);
        __block double total = 0;
        for (int k = 0; k < 5; ++k) dispatch_group_async(g, q, ^{ total += k * 1.5; });
        dispatch_group_wait(g, DISPATCH_TIME_FOREVER);
        dispatch_sync(q, ^{ total += 100; });
        printf("total %g\n", total);
        static dispatch_once_t once;
        for (int k = 0; k < 2; ++k) dispatch_once(&once, ^{ printf("once\n"); });

        [h each:^(NSString *s, NSUInteger k, BOOL *stop) { printf("%s ", [s UTF8String]); *stop = k == 1; }];
        printf("\n");

        IMP code = imp_implementationWithBlock(^double(id self, int a, double b) { return a * b; });
        class_addMethod([Holder class], sel_registerName("times:by:"), code, "d@:id");
        printf("%g\n", ((double (*)(id, SEL, int, double))[h methodForSelector:sel_registerName("times:by:")])(h, sel_registerName("times:by:"), 4, 2.5));
        NSMethodSignature *s = [h methodSignatureForSelector:sel_registerName("times:by:")];
        NSInvocation *i = [NSInvocation invocationWithMethodSignature:s];
        int a = 5; double b = 1.5, r = 0;
        [i setSelector:sel_registerName("times:by:")];
        [i setArgument:&a atIndex:2];
        [i setArgument:&b atIndex:3];
        [i invokeWithTarget:h];
        [i getReturnValue:&r];
        printf("%g\n", r);

        NSRect (^rect)(NSRect, int) = ^(NSRect x, int by) { x.origin.x += by; return x; };
        printf("%s\n", [NSStringFromRect(rect(NSMakeRect(1, 2, 3, 4), 5)) UTF8String]);

        NSOperationQueue *queue = [[NSOperationQueue new] autorelease];
        NSBlockOperation *op = [NSBlockOperation blockOperationWithBlock:^{ sum = 1000; }];
        [op setCompletionBlock:^{ sum += 1; }];
        [queue addOperation:op];
        [queue waitUntilAllOperationsAreFinished];
        printf("sum %d\n", sum >= 1000);
        NSPredicate *p = [NSPredicate predicateWithBlock:^BOOL(id o, NSDictionary *d) { return (BOOL)([o length] & 2); }];
        printf("%s\n", [[[NSArray arrayWithObjects:@"a", @"bb", @"cccc", @"dd", nil] filteredArrayUsingPredicate:p] componentsJoinedByString:@","].UTF8String);
    }
    return 0;
}
