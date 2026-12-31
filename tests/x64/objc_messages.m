// link: -fno-objc-arc -framework Foundation
// also: -mmacosx-version-min=10.9
// also: -mmacosx-version-min=10.9 -Xclang -fobjc-dispatch-method=non-legacy
// also: -mmacosx-version-min=14.0
#import <Foundation/Foundation.h>
#import <objc/message.h>
#import <objc/runtime.h>

typedef struct { float a, b; } two_floats;
typedef struct { float a, b, c, d; } four_floats;
typedef struct { double a; long b; } mixed;
typedef struct { long a, b, c; } three;
typedef struct { char a[5]; } five;

@interface Shapes : NSObject
@end
@implementation Shapes
- (two_floats)two:(two_floats)x { return (two_floats){x.b, x.a}; }
- (four_floats)four:(four_floats)x with:(int)k { return (four_floats){x.d * k, x.c * k, x.b * k, x.a * k}; }
- (mixed)mixed:(mixed)x { return (mixed){x.a + 1, x.b + 1}; }
- (three)three:(three)x { return (three){x.c, x.b, x.a}; }
- (five)five:(five)x { five r = x; r.a[0] = x.a[4]; r.a[4] = x.a[0]; return r; }
- (long double)wide:(long double)x { return x / 3; }
- (float)half:(float)x { return x / 2; }
- (unsigned char)byte:(unsigned char)x { return (unsigned char)(x + 1); }
- (short)small:(short)x { return (short)(x - 1); }
- (long)many:(long)a b:(char)b c:(int)c d:(short)d e:(long)e f:(char)f g:(int)g h:(short)h i:(double)i { return a + b * 2 + c * 3 + d * 5 + e * 7 + f * 11 + g * 13 + h * 17 + (long)i; }
- (NSRange)range:(NSRange)r { return NSMakeRange(r.length, r.location); }
- (NSRect)rect:(NSRect)r by:(NSSize)s { return NSInsetRect(r, s.width, s.height); }
@end

@interface Forwards : NSObject { Shapes *shapes; } @end
@implementation Forwards
- (id)init { self = [super init]; shapes = [Shapes new]; return self; }
- (NSMethodSignature *)methodSignatureForSelector:(SEL)s { return [shapes methodSignatureForSelector:s] ?: [super methodSignatureForSelector:s]; }
- (void)forwardInvocation:(NSInvocation *)i { printf("forward %s: ", sel_getName([i selector])); [i invokeWithTarget:shapes]; }
@end

@interface Resolves : NSObject @end
static int resolved(id self, SEL _cmd, int x) { return x * 10; }
@implementation Resolves
+ (BOOL)resolveInstanceMethod:(SEL)s
{
    if (s != sel_registerName("later:")) return [super resolveInstanceMethod:s];
    class_addMethod(self, s, (IMP)resolved, "i@:i");
    return YES;
}
+ (void)initialize { printf("initialize while the arguments wait %s\n", [[NSString stringWithFormat:@"%d %g", 1, 2.5] UTF8String]); }
- (double)sum:(double)a and:(int)b and:(double)c { return a + b + c; }
+ (double)classSum:(double)a and:(int)b and:(double)c { return a * b + c; }
@end

static void show(id o)
{
    Shapes *s = o;
    two_floats a = [s two:(two_floats){1, 2}];
    printf("%g %g\n", a.a, a.b);
    four_floats b = [s four:(four_floats){1, 2, 3, 4} with:2];
    printf("%g %g %g %g\n", b.a, b.b, b.c, b.d);
    mixed c = [s mixed:(mixed){1.5, 7}];
    printf("%g %ld\n", c.a, c.b);
    three d = [s three:(three){1, 2, 3}];
    printf("%ld %ld %ld\n", d.a, d.b, d.c);
    five e = [s five:(five){"abcd"}];
    printf("%d %c %c %c %d\n", e.a[0], e.a[1], e.a[2], e.a[3], e.a[4]);
    printf("%.12Lg\n", [s wide:1.0L]);
    printf("%g %d %d\n", [s half:5], [s byte:255], [s small:-32767]);
    printf("%ld\n", [s many:1 b:-2 c:3 d:-4 e:5 f:-6 g:7 h:-8 i:9.9]);
    printf("%s %s\n", [NSStringFromRange([s range:NSMakeRange(1, 2)]) UTF8String], [NSStringFromRect([s rect:NSMakeRect(0, 0, 10, 20) by:NSMakeSize(1, 2)]) UTF8String]);
}

static int begun;
@interface Begins : NSObject @end
@implementation Begins
+ (void)initialize { begun += (int)[[NSString stringWithFormat:@"%d %d %d %g %g", 1, 2, 3, 1.5, 2.5] length] > 0; }
+ (double)add:(int)a to:(double)b and:(NSString *)c { return a + b + [c length]; }
@end

static void made_and_disposed(void)
{
    int right = 0, again = 0;
    Class before = Nil;
    for (int k = 0; k < 200; ++k) {
        Class made = objc_allocateClassPair([Begins class], "Made", 0);
        objc_registerClassPair(made);
        right += [made add:k to:0.5 and:@"four"] == k + 4.5;
        again += made == before;
        before = made;
        objc_disposeClassPair(made);
    }
    printf("%d right, %d begun\n", right, begun);
    if (getenv("AGAIN")) fprintf(stderr, "%d at the address of the last one\n", again);
}

int main(void)
{
    @autoreleasepool {
        made_and_disposed();
        Shapes *s = [Shapes new];
        show(s);
        show([Forwards new]);
        printf("%g\n", [Resolves classSum:2.5 and:4 and:0.25]);
        Resolves *r = [Resolves new];
        printf("%g %d\n", [r sum:1.5 and:2 and:0.25], ((int (*)(id, SEL, int))objc_msgSend)(r, sel_registerName("later:"), 4));

        NSInvocation *i = [NSInvocation invocationWithMethodSignature:[s methodSignatureForSelector:@selector(rect:by:)]];
        NSRect rect = NSMakeRect(5, 6, 70, 80), result;
        NSSize size = NSMakeSize(10, 20);
        [i setSelector:@selector(rect:by:)];
        [i setArgument:&rect atIndex:2];
        [i setArgument:&size atIndex:3];
        [i invokeWithTarget:s];
        [i getReturnValue:&result];
        printf("%s\n", [NSStringFromRect(result) UTF8String]);

        Shapes *none = nil;
        printf("%ld %g %Lg\n", [none many:1 b:2 c:3 d:4 e:5 f:6 g:7 h:8 i:9], (double)[none half:3], [none wide:4]);
        printf("%s\n", [[NSString stringWithFormat:@"%d %s %@ %.2f %c %lld %g", 1, "two", @"three", 4.0, '5', 6LL, 7.5] UTF8String]);
        printf("%s\n", [[[NSArray arrayWithObjects:@"a", @"b", @"c", @"d", @"e", @"f", @"g", nil] componentsJoinedByString:@"-"] UTF8String]);
        NSDictionary *d = [NSDictionary dictionaryWithObjectsAndKeys:@"1", @"one", @"2", @"two", @"3", @"three", nil];
        for (NSString *k in [[d allKeys] sortedArrayUsingSelector:@selector(compare:)]) printf("%s=%s ", [k UTF8String], [[d objectForKey:k] UTF8String]);
        printf("\n");
        NSNumber *n = [NSNumber numberWithBool:(BOOL)0x10];
        printf("%d %s\n", [n boolValue], [[NSNumber numberWithChar:0x10] stringValue].UTF8String);
        printf("%d\n", [[NSString stringWithUTF8String:"x"] isEqualToString:@"x"]);
        [s performSelector:@selector(description) withObject:nil afterDelay:0];
        printf("%.1f\n", [[NSDate dateWithTimeIntervalSince1970:86400.5] timeIntervalSince1970]);
    }
    return 0;
}
