// link: -framework Foundation -framework CoreGraphics -fno-objc-arc
/* Messages whose result lies in memory, often enough that translated code sends them, and receivers that are blocks. */
#import <Foundation/Foundation.h>
#import <objc/message.h>

struct five { long v[5]; };

static int begun;

@interface Shape : NSObject { @public NSRect _frame; }
@property (nonatomic) NSRect frame;
@property NSRect kept;
@end
@implementation Shape
@synthesize frame = _frame, kept = _kept;
- (NSRect)moved:(double)x by:(int)n of:(id)other { NSRect r = _frame; r.origin.x += x * n; r.size.width += other == self; return r; }
- (struct five)five:(long)n { struct five f = {{n, n + 1, n + 2, n + 3, n + 4}}; return f; }
+ (NSRect)standard { return NSMakeRect(1, 2, 3, 4); }
- (id)itself:(id)x { return x; }
@end

@interface Wide : Shape
@end
@implementation Wide
+ (void)initialize { if (self == [Wide class]) { NSRect r = [Shape standard]; begun += (int)r.size.height; } }
- (NSRect)moved:(double)x by:(int)n of:(id)other { NSRect r = [super moved:x + 1 by:n of:other]; r.size.height *= 2; return r; }
- (struct five)five:(long)n { struct five f = [super five:n * 2]; f.v[4] = -1; return f; }
+ (NSRect)standard { NSRect r = [super standard]; r.origin.y = 20; return r; }
@end

@interface Later : Shape
@end
@implementation Later
+ (void)initialize { if (self == [Later class]) begun += 100; }
+ (NSRect)standard { return NSMakeRect(9, 9, 9, begun); }
@end

@interface Stand : NSObject { @public id target; }
@end
@implementation Stand
- (NSMethodSignature *)methodSignatureForSelector:(SEL)s { return [target methodSignatureForSelector:s]; }
- (void)forwardInvocation:(NSInvocation *)i { [i invokeWithTarget:target]; }
@end

int main(void)
{
    @autoreleasepool {
        Shape *plain = [Shape new], *wide = [Wide new], *nobody = nil;
        plain.frame = NSMakeRect(1, 2, 3, 4);
        wide.frame = NSMakeRect(5, 6, 7, 8);
        double sum = 0;
        long whole = 0;
        for (int k = 0; k < 3000; ++k) {
            Shape *s = k % 3 ? plain : wide;
            NSRect a = [s moved:k by:2 of:k & 1 ? s : nil], b = s.frame;
            struct five f = [s five:k];
            sum += a.origin.x + a.origin.y * 2 + a.size.width * 3 + a.size.height * 4 + b.origin.x + b.size.height;
            whole += f.v[0] + f.v[4] * 3;
            s.kept = a;
            sum += s.kept.size.width;
            NSRect none = [nobody moved:k by:2 of:s];
            struct five zero = [nobody five:k];
            sum += none.size.width;
            whole += zero.v[2];
            sum += [k & 1 ? [Shape class] : [Wide class] standard].origin.y;
        }
        printf("%.1f %ld, begun %d\n", sum, whole, begun);
        NSRect later = [Later standard];
        printf("%.0f %.0f\n", later.size.width, later.size.height);

        struct five there = {{7, 7, 7, 7, 7}};
        struct five *back = ((struct five *(*)(struct five *, id, SEL, long))objc_msgSend_stret)(&there, nil, @selector(five:), 3);
        printf("nil: %d %ld %ld\n", back == &there, there.v[0], there.v[4]);
        back = ((struct five *(*)(struct five *, id, SEL, long))objc_msgSend_stret)(&there, wide, @selector(five:), 3);
        printf("wide: %d %ld %ld\n", back == &there, there.v[0], there.v[4]);

        Stand *stand = [Stand new];
        stand->target = wide;
        double far = 0;
        for (int k = 0; k < 200; ++k) far += [(Shape *)stand moved:k by:3 of:nil].origin.x + [(Shape *)stand five:k].v[1];
        printf("forwarded %.1f\n", far);

        NSArray *values = @[[NSValue valueWithRect:NSMakeRect(1, 2, 3, 4)], [NSValue valueWithRect:NSMakeRect(5, 6, 7, 8)]];
        double native = 0;
        for (int k = 0; k < 2000; ++k) native += [values[k & 1] rectValue].size.width;
        printf("native %.1f\n", native);

        long same = 0, called = 0;
        for (int k = 0; k < 2000; ++k) {
            __block int inside = 0;
            void (^block)(void) = ^{ inside += k; };
            id receiver = k % 4 ? (id)plain : (id)block;
            same += [receiver performSelector:@selector(self)] == receiver;
            same += [plain performSelector:@selector(itself:) withObject:receiver] == receiver;
            void (^copy)(void) = [block performSelector:@selector(copy)];
            copy();
            called += inside;
            [copy release];
            same += [@(k) performSelector:@selector(self)] != nil;
        }
        printf("%ld %ld\n", same, called);
    }
    return 0;
}
