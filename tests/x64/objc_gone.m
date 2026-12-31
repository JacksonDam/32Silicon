// link: -framework Foundation -Wl,-U,_OBJC_CLASS_$_NSGoneForever -Wl,-U,_OBJC_METACLASS_$_NSGoneForever -Wl,-U,_OBJC_EHTYPE_$_NSGoneForever
// The expected output is written by hand, for the system's loader stops at this: a class that a program needs and the system does not have.
#import <Foundation/Foundation.h>
#import <objc/runtime.h>

@interface NSGoneForever : NSObject { int inner; } @end
@interface Needs : NSGoneForever { int value; } @end
@implementation Needs
- (id)init { if ((self = [super init])) value = 3; return self; }
- (int)value { return value; }
@end

int main(void)
{
    @autoreleasepool {
        printf("%d\n", [[Needs new] value]);
        @try { [NSGoneForever performSelector:@selector(makeSomething)]; }
        @catch (NSException *e) { printf("%s\n", [[[[e reason] componentsSeparatedByString:@" 0x"] objectAtIndex:0] UTF8String]); }
        @try { [[NSGoneForever new] performSelector:@selector(length)]; }
        @catch (NSGoneForever *g) { printf("wrong\n"); }
        @catch (id e) { printf("%s\n", [[e name] UTF8String]); }
    }
    return 0;
}
