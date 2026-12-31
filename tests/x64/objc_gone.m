// framework: Foundation
// Only for ours: a class that a program needs and the system does not have.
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
        @catch (NSException *e) { printf("%s\n", [[e reason] UTF8String]); }
        @try { [[NSGoneForever new] performSelector:@selector(length)]; }
        @catch (NSGoneForever *g) { printf("wrong\n"); }
        @catch (id e) { printf("%s\n", [[e name] UTF8String]); }
    }
    return 0;
}
