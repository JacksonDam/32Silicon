// link: -fno-objc-arc -fobjc-weak -framework AppKit
// also: -mmacosx-version-min=10.9
// also: -mmacosx-version-min=10.9 -Xclang -fobjc-dispatch-method=non-legacy
// also: -mmacosx-version-min=14.0
#import <Cocoa/Cocoa.h>
#import <objc/message.h>
#import <objc/runtime.h>

@protocol Speaks <NSObject>
- (NSString *)speak:(int)times;
@optional
- (void)maybe;
+ (int)classwide;
@property(readonly) int loudness;
@end

@protocol Louder <Speaks>
- (double)gain:(float)x;
@end

static int loads, starts;

@interface Base : NSObject <Speaks, NSCoding> {
    int number;
    NSString *title;
    NSRect box;
    __weak id friend_;
    char tail;
}
@property(nonatomic, copy) NSString *title;
@property int number;
@property(weak) id friend_;
@property(readonly) int loudness;
@property NSRect box;
@end

@implementation Base
@synthesize title, number, friend_, box;
+ (void)load { loads++; }
+ (void)initialize { printf("initialize %s\n", class_getName(self)); starts++; }
- (int)loudness { return 11; }
- (NSString *)speak:(int)n { return [NSString stringWithFormat:@"base %d", n]; }
- (void)encodeWithCoder:(NSCoder *)c
{
    [c encodeInt:number forKey:@"n"];
    [c encodeObject:title forKey:@"t"];
    [c encodeRect:box forKey:@"b"];
}
- (id)initWithCoder:(NSCoder *)c
{
    if ((self = [super init])) {
        number = [c decodeIntForKey:@"n"];
        self.title = [c decodeObjectForKey:@"t"];
        box = [c decodeRectForKey:@"b"];
    }
    return self;
}
- (void)dealloc
{
    printf("dealloc %s\n", object_getClassName(self));
    [title release];
    [super dealloc];
}
@end

@interface Sub : Base <Louder> {
    double extra;
    int more;
}
@property int more;
@end

@implementation Sub
@synthesize more;
- (NSString *)speak:(int)n { return [[super speak:n] stringByAppendingString:@" sub"]; }
- (double)gain:(float)x { extra = x * 2; return extra; }
@end

@interface MyView : NSView {
    int first;
    NSColor *second;
    NSRect third;
}
@end

@implementation MyView
- (id)initWithFrame:(NSRect)r
{
    if ((self = [super initWithFrame:r])) {
        first = 77;
        second = [NSColor redColor];
        third = NSInsetRect(r, 1, 1);
    }
    return self;
}
- (int)firstValue { return first; }
- (NSRect)thirdValue { return third; }
- (BOOL)isFlipped { return (BOOL)(first & 0x4c); }
- (void)drawRect:(NSRect)r { [second set]; NSRectFill(r); }
@end

@interface NSString (Extra)
- (int)extraLength;
+ (NSString *)extraClass;
@end
@implementation NSString (Extra)
- (int)extraLength { return (int)[self length] + 100; }
+ (NSString *)extraClass { return @"extra"; }
@end

@interface Base (Cat)
- (int)fromCategory;
@end
@implementation Base (Cat)
+ (void)load { loads += 10; }
- (int)fromCategory { return number * 3; }
@end

@interface Watch : NSObject { int seen; } @end
@implementation Watch
- (void)observeValueForKeyPath:(NSString *)k ofObject:(id)o change:(NSDictionary *)c context:(void *)x
{
    printf("changed %s to %s, context %ld\n", [k UTF8String], [[[c objectForKey:NSKeyValueChangeNewKey] description] UTF8String], (long)x);
}
@end

static double added(id self, SEL _cmd, float a, int b, double c) { return a + b + c; }
static NSString *replaced(id self, SEL _cmd, int n) { return [NSString stringWithFormat:@"replaced %d", n]; }

int main(void)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    printf("loads %d, starts %d\n", loads, starts);
    Sub *s = [[Sub alloc] init];
    printf("starts %d\n", starts);
    printf("%s, %g\n", [[s speak:3] UTF8String], [s gain:1.5f]);
    printf("%d %d %d\n", [s conformsToProtocol:@protocol(Louder)], [s conformsToProtocol:@protocol(Speaks)], [s conformsToProtocol:@protocol(NSCopying)]);
    printf("%d %d\n", [s respondsToSelector:@selector(gain:)], [s respondsToSelector:@selector(maybe)]);
    s.number = 5;
    s.more = 6;
    s.title = @"hello";
    s.box = NSMakeRect(1, 2, 3, 4);
    printf("%d %d %s %s %d\n", s.number, s.more, [s.title UTF8String], [NSStringFromRect(s.box) UTF8String], [s fromCategory]);
    printf("%s %s\n", [[s valueForKey:@"number"] stringValue].UTF8String, [[s valueForKey:@"box"] description].UTF8String);

    Watch *w = [[Watch new] autorelease];
    [s addObserver:w forKeyPath:@"number" options:NSKeyValueObservingOptionNew context:(void *)7];
    s.number = 6;
    [s setValue:[NSNumber numberWithInt:8] forKey:@"number"];
    [s removeObserver:w forKeyPath:@"number"];
    s.number = 9;

    NSData *d = [NSKeyedArchiver archivedDataWithRootObject:s];
    Sub *back = [NSKeyedUnarchiver unarchiveObjectWithData:d];
    printf("%s %d %s %s\n", object_getClassName(back), back.number, [back.title UTF8String], [NSStringFromRect(back.box) UTF8String]);

    MyView *v = [[MyView alloc] initWithFrame:NSMakeRect(0, 0, 20, 10)];
    printf("%d %s %d\n", [v firstValue], [NSStringFromRect([v thirdValue]) UTF8String], [v isFlipped] != 0);
    printf("%s\n", [NSStringFromRect([v convertRect:NSMakeRect(1, 1, 2, 2) toView:nil]) UTF8String]);
    NSBitmapImageRep *rep = [v bitmapImageRepForCachingDisplayInRect:[v bounds]];
    [v cacheDisplayInRect:[v bounds] toBitmapImageRep:rep];
    printf("red %d\n", [[rep colorAtX:3 y:3] redComponent] > 0.9 && [[rep colorAtX:3 y:3] blueComponent] < 0.3);

    printf("%d %d %s\n", [@"abc" extraLength], [[NSMutableString stringWithString:@"ab"] extraLength], [[NSString extraClass] UTF8String]);
    printf("%d %s\n", NSClassFromString(@"MyView") == [MyView class], class_getName(class_getSuperclass(objc_getClass("Sub"))));

    Class made = objc_allocateClassPair([Sub class], "Made", 0);
    class_addIvar(made, "q", 8, 3, "q");
    printf("add %d\n", class_addMethod(made, sel_registerName("add:to:and:"), (IMP)added, "d@:fid"));
    objc_registerClassPair(made);
    Sub *m = [[made alloc] init];
    printf("%g\n", ((double (*)(id, SEL, float, int, double))objc_msgSend)(m, sel_registerName("add:to:and:"), 1.5f, 2, 3.25));
    Method speak = class_getInstanceMethod([Base class], @selector(speak:));
    IMP old = method_setImplementation(speak, (IMP)replaced);
    printf("%s\n", [[m speak:4] UTF8String]);
    printf("%s\n", [((NSString *(*)(id, SEL, int))old)(m, @selector(speak:), 5) UTF8String]);
    printf("same %d\n", method_getImplementation(speak) == (IMP)replaced);
    method_setImplementation(speak, old);
    printf("%s\n", [[m speak:6] UTF8String]);
    [m release];

    Base *f = [[Base alloc] init];
    s.friend_ = f;
    @autoreleasepool { printf("friend %d\n", s.friend_ == f); }
    [f release];
    printf("friend %d\n", s.friend_ != nil);
    objc_setAssociatedObject(s, &loads, @"tied", OBJC_ASSOCIATION_RETAIN);
    printf("%s\n", [objc_getAssociatedObject(s, &loads) UTF8String]);
    [v release];
    [s release];
    [pool drain];
    return 0;
}
