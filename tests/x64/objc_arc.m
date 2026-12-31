// link: -framework Foundation
// also: -mmacosx-version-min=14.0
#import <Foundation/Foundation.h>
#import <objc/runtime.h>

@interface Node : NSObject
@property(strong) Node *next;
@property(weak) Node *back;
@property(copy, nonatomic) NSString *name;
@property(copy) int (^work)(int);
@property(assign) NSRect box;
@property(class, strong) Node *root;
@end

@implementation Node {
    NSMutableArray *_log;
}
static Node *root;
+ (Node *)root { return root; }
+ (void)setRoot:(Node *)n { root = n; }
+ (instancetype)named:(NSString *)n { Node *x = [self new]; x.name = n; return x; }
- (instancetype)init { if ((self = [super init])) _log = [NSMutableArray array]; return self; }
- (Node *)chain:(int)n
{
    if (!n) return self;
    Node *x = [Node named:[NSString stringWithFormat:@"%@.%d", self.name, n]];
    self.next = x;
    x.back = self;
    return [x chain:n - 1];
}
- (void)log:(id)x { [_log addObject:x]; }
- (NSUInteger)logged { return _log.count; }
- (void)dealloc { printf("gone %s\n", _name.UTF8String); }
@end

@interface Pair<A, B> : NSObject
@property A a;
@property B b;
@end
@implementation Pair
@end

static NSString *made(int k) { return [@"made " stringByAppendingFormat:@"%d", k]; }

int main(void)
{
    @autoreleasepool {
        Node *first = [Node named:@"n"];
        Node *last = [first chain:3];
        printf("%s back %s\n", last.name.UTF8String, last.back.name.UTF8String);
        __weak Node *w = last;
        __weak Node *middle = first.next;
        int by = 7;
        last.work = ^(int x) { return x * by; };
        printf("%d\n", last.work(6));
        @autoreleasepool {
            last = nil;
            printf("still %d\n", w != nil);
        }
        first.next = nil;
        printf("middle %d last %d\n", middle != nil, w != nil);
        first.box = NSMakeRect(1, 2, 3, 4);
        printf("%s\n", NSStringFromRect(first.box).UTF8String);
        Node.root = first;
        first = nil;
        printf("root %s\n", Node.root.name.UTF8String);
        Node.root = nil;

        NSMutableDictionary *d = [NSMutableDictionary dictionary];
        for (int k = 0; k < 4; ++k) d[@(k)] = made(k);
        int sum = 0;
        for (NSNumber *k in d) sum += k.intValue;
        printf("%d %s\n", sum, [d[@2] UTF8String]);
        NSArray *list = @[@"z", @"y", @"x"];
        for (id o in [list reverseObjectEnumerator]) printf("%s ", [o UTF8String]);
        printf("\n");

        Node *busy = [Node named:@"busy"];
        dispatch_group_t g = dispatch_group_create();
        for (int k = 0; k < 8; ++k)
            dispatch_group_async(g, dispatch_get_global_queue(0, 0), ^{
                @synchronized(busy) { [busy log:made(k)]; }
            });
        dispatch_group_wait(g, DISPATCH_TIME_FOREVER);
        printf("logged %lu\n", (unsigned long)busy.logged);

        Pair<NSString *, NSNumber *> *p = [Pair new];
        p.a = @"a";
        p.b = @1.5;
        printf("%s %g\n", p.a.UTF8String, p.b.doubleValue);
        id __autoreleasing error = nil;
        printf("%d %s\n", [NSData dataWithContentsOfFile:@"/nowhere/x" options:0 error:&error] == nil, [error domain].UTF8String);
        NSThread *t = [[NSThread alloc] initWithBlock:^{ printf("thread %d\n", [NSThread isMainThread]); dispatch_group_leave(g); }];
        dispatch_group_enter(g);
        [t start];
        dispatch_group_wait(g, DISPATCH_TIME_FOREVER);
        for (int k = 0; k < 2; ++k) {
            @try {
                Node *lost = [Node named:@"lost"];
                [lost log:[@[] objectAtIndex:(NSUInteger)k]];
            } @catch (NSException *e) {
                printf("%s\n", e.name.UTF8String);
            }
        }
        printf("%s\n", [[@[@3, @1, @2] sortedArrayUsingSelector:@selector(compare:)] componentsJoinedByString:@" "].UTF8String);
    }
    printf("end\n");
    return 0;
}
