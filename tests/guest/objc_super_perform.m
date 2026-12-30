// sdk: 10.6
// framework: AppKit
// A class that passes performSelector:withObject: on to super gets its method called, and what no class has goes the
// usual way through forwardInvocation:, also when an instance variable has the name. A nib sets an outlet that has no method.
#import <AppKit/AppKit.h>
#include <objc/runtime.h>
#include <stdio.h>

@interface Base : NSObject
@end

@implementation Base
- (void)setSecond:(id)value { printf("the superclass's setSecond: %s\n", [value UTF8String]); }
@end

@interface Keeper : Base {
@public
    id first, second, third, fifth;
}
@end

@implementation Keeper
- (void)setFirst:(id)value { first = value; printf("setFirst: %s\n", [value UTF8String]); }
- (void)setSecond:(id)value { second = value; printf("setSecond: %s\n", [value UTF8String]); }
- (id)none { return @"nothing given"; }
- (id)two:(id)a more:(id)b { return [NSString stringWithFormat:@"%@ and %@", a, b]; }
- (BOOL)respondsToSelector:(SEL)sel { return [super respondsToSelector:sel]; }
- (id)performSelector:(SEL)sel { return [super performSelector:sel]; }
- (id)performSelector:(SEL)sel withObject:(id)value { return [super performSelector:sel withObject:value]; }
- (id)performSelector:(SEL)sel withObject:(id)value withObject:(id)more { return [super performSelector:sel withObject:value withObject:more]; }
- (NSMethodSignature *)methodSignatureForSelector:(SEL)sel
{
    if (sel == @selector(sixth)) return [NSMethodSignature signatureWithObjCTypes:"i@:"];
    if (sel == @selector(seventh)) return [NSMethodSignature signatureWithObjCTypes:"@@:"];
    if (sel == @selector(setFourth:) || sel == @selector(setFifth:)) return [NSMethodSignature signatureWithObjCTypes:"v@:@"];
    return [super methodSignatureForSelector:sel];
}
- (void)forwardInvocation:(NSInvocation *)invocation
{
    id value = nil;
    int six = 600;
    if ([invocation selector] == @selector(sixth) || [invocation selector] == @selector(seventh)) {
        value = @"seven";
        [invocation setReturnValue:[invocation selector] == @selector(sixth) ? (void *)&six : (void *)&value];
        return;
    }
    [invocation getArgument:&value atIndex:2];
    if ([value length]) printf("forwarded %s %s\n", [NSStringFromSelector([invocation selector]) UTF8String], [value UTF8String]);
}
@end

@interface Window : NSWindowController {
@public
    id drawer, sheet;
}
@end

@implementation Window
- (void)setDrawer:(id)value { drawer = value; printf("setDrawer: %s\n", [value UTF8String]); }
- (BOOL)respondsToSelector:(SEL)sel { return [super respondsToSelector:sel]; }
- (id)performSelector:(SEL)sel withObject:(id)value { return [super performSelector:sel withObject:value]; }
@end

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    Keeper *k = [[Keeper alloc] init];
    [k performSelector:@selector(setFirst:) withObject:@"one"];
    [k performSelector:@selector(setSecond:) withObject:@"two"];
    printf("%s\n", [[k performSelector:@selector(none)] UTF8String]);
    printf("%s\n", [[k performSelector:@selector(two:more:) withObject:@"a" withObject:@"b"] UTF8String]);
    for (int i = 0; i < 200; ++i) [k performSelector:@selector(setFourth:) withObject:i ? @"" : @"four"];
    printf("%d %s\n", (int)(long)[k performSelector:@selector(sixth)], [[k performSelector:@selector(seventh)] UTF8String]);
    NSView *view = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 10, 10)];
    for (int i = 0; i < 200; ++i) {
        [view performSelector:@selector(display)];
        [view performSelector:@selector(setNeedsDisplay:) withObject:nil];
        [view performSelector:@selector(removeFromSuperview)];
    }
    @try {
        [k performSelector:@selector(setThird:) withObject:@"three"];
    } @catch (NSException *e) {
        printf("%s\n", [[e name] UTF8String]);
    }
    [k performSelector:@selector(setFifth:) withObject:@"five"];
    [(id)k setFifth:@"direct"];
    printf("the variable is %s\n", k->fifth ? "set" : "left alone");
    @try {
        [(id)k setThird:@"direct"];
    } @catch (NSException *e) {
        printf("%s\n", [[e name] UTF8String]);
    }
    printf("a method %d %d, a signature %d\n", class_respondsToSelector([Keeper class], @selector(setThird:)),
           class_getInstanceMethod([Keeper class], @selector(setThird:)) != NULL, [k methodSignatureForSelector:@selector(setThird:)] != nil);
    [k setValue:@"by its key" forKey:@"third"];
    printf("%s\n", [k->third UTF8String]);
    Window *w = [[Window alloc] initWithWindow:nil];
    printf("responds %d\n", [w respondsToSelector:@selector(setDrawer:)]);
    [w performSelector:@selector(setDrawer:) withObject:@"drawer"];
    id connector = [[NSClassFromString(@"NSNibOutletConnector") alloc] init];
    [connector setSource:w];
    [connector setDestination:@"from a nib"];
    [connector setLabel:@"drawer"];
    [connector establishConnection];
    printf("responds without a method %d %d\n", [w respondsToSelector:@selector(setSheet:)], [Window instancesRespondToSelector:@selector(setSheet:)]);
    connector = [[NSClassFromString(@"NSNibOutletConnector") alloc] init];
    [connector setSource:w];
    [connector setDestination:@"sheet from a nib"];
    [connector setLabel:@"sheet"];
    [connector establishConnection];
    printf("%s\n", [w->sheet UTF8String]);
    [w setValue:@"by its key" forKey:@"sheet"];
    printf("%s\n", [w->sheet UTF8String]);
    [pool drain];
    return 0;
}
