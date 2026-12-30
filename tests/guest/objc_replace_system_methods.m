/* methods of the system's classes replaced by the program, which goes on calling the old code */
#import <Foundation/Foundation.h>
#include <objc/runtime.h>
#include <stdarg.h>
#include <stdio.h>

@interface NSString (Mine)
- (NSString *)mine_uppercaseString;
+ (NSString *)mine_stringWithString:(NSString *)text;
@end
@implementation NSString (Mine)
- (NSString *)mine_uppercaseString { return [[self mine_uppercaseString] stringByAppendingString:@"!"]; }
+ (NSString *)mine_stringWithString:(NSString *)text { return [self mine_stringWithString:[text lowercaseString]]; }
@end

static NSString *(*old_capital)(id, SEL);
static NSString *new_capital(id self, SEL sel) { return [NSString stringWithFormat:@"<%@>", old_capital(self, sel)]; }

static NSPoint (*old_point)(id, SEL, NSPoint);
static NSPoint new_point(id self, SEL sel, NSPoint p)
{
    p = old_point(self, sel, p);
    p.x += 100;
    return p;
}

static IMP old_struct;
static NSAffineTransformStruct new_struct(id self, SEL sel)
{
    NSAffineTransformStruct s = ((NSAffineTransformStruct (*)(id, SEL))old_struct)(self, sel);
    s.tY = -s.tY;
    return s;
}

static double (*old_double)(id, SEL);
static double new_double(id self, SEL sel) { return old_double(self, sel) * 2; }

static id (*old_format)(id, SEL, NSString *, ...);
static id new_format(id self, SEL sel, NSString *format, ...)
{
    return old_format(self, sel, @"[%@ %d %.1f]", format, 7, 2.5);
}

static const char *text(NSString *s) { return s ? [s UTF8String] : "(null)"; }

int main(void)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    Class string = [NSString class], meta = object_getClass(string), transform = [NSAffineTransform class];
    NSArray *words = [NSArray arrayWithObjects:@"ab", @"a longer text than fits", nil];

    Method upper = class_getInstanceMethod(string, @selector(uppercaseString));
    Method mine = class_getInstanceMethod(string, @selector(mine_uppercaseString));
    method_exchangeImplementations(upper, mine);
    printf("%s, %s\n", text([@"abc" uppercaseString]), text([@"abc" mine_uppercaseString]));
    printf("from the system %s\n", text([[words valueForKey:@"uppercaseString"] componentsJoinedByString:@","]));
    method_exchangeImplementations(upper, mine);
    printf("back %s\n", text([@"abc" uppercaseString]));

    Method with = class_getClassMethod(string, @selector(stringWithString:));
    Method lower = class_getClassMethod(string, @selector(mine_stringWithString:));
    method_exchangeImplementations(with, lower);
    printf("%s, ", text([NSString stringWithString:@"ABC"]));
    printf("%s\n", text([NSString mine_stringWithString:@"ABC"]));
    method_exchangeImplementations(with, lower);
    printf("%s\n", text([NSString stringWithString:@"ABC"]));

    old_capital = (NSString *(*)(id, SEL))class_replaceMethod(string, @selector(capitalizedString), (IMP)new_capital, "@@:");
    printf("%s\n", text([@"one two" capitalizedString]));

    printf("add %d\n", class_addMethod(string, @selector(lowercaseString), (IMP)new_capital, "@@:"));
    printf("%s\n", text([@"One" lowercaseString]));

    NSAffineTransform *t = [NSAffineTransform transform];
    [t translateXBy:3 yBy:4];
    old_point = (NSPoint (*)(id, SEL, NSPoint))method_setImplementation(class_getInstanceMethod(transform, @selector(transformPoint:)), (IMP)new_point);
    NSPoint p = [t transformPoint:NSMakePoint(1, 2)];
    printf("point %g %g\n", p.x, p.y);
    old_struct = method_setImplementation(class_getInstanceMethod(transform, @selector(transformStruct)), (IMP)new_struct);
    NSAffineTransformStruct s = [t transformStruct];
    printf("struct %g %g %g %g\n", s.m11, s.m22, s.tX, s.tY);

    Method value = class_getInstanceMethod(string, @selector(doubleValue));
    old_double = (double (*)(id, SEL))method_getImplementation(value);
    method_setImplementation(value, (IMP)new_double);
    printf("double %g\n", [@"1.25" doubleValue]);
    method_setImplementation(value, (IMP)old_double);
    printf("double %g\n", [@"1.25" doubleValue]);

    old_format = (id (*)(id, SEL, NSString *, ...))class_replaceMethod(meta, @selector(stringWithFormat:), (IMP)new_format, "@@:@");
    printf("%s\n", text([NSString stringWithFormat:@"text"]));
    [pool drain];
    return 0;
}
