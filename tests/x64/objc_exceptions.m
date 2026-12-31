// link: -fno-objc-arc -framework Foundation
// also: -mmacosx-version-min=10.9
// also: -mmacosx-version-min=14.0
#import <Foundation/Foundation.h>

@interface Thrower : NSObject @end
@implementation Thrower
- (NSComparisonResult)compare:(id)other { [NSException raise:@"Compared" format:@"by %d", 5]; return 0; }
- (void)deep:(int)n
{
    @try {
        if (!n) @throw [NSException exceptionWithName:@"Deep" reason:@"bottom" userInfo:nil];
        [self deep:n - 1];
    } @finally {
        printf("finally %d\n", n);
    }
}
@end

int main(void)
{
    @autoreleasepool {
        Thrower *t = [Thrower new];
        @try {
            [t deep:2];
        } @catch (NSException *e) {
            printf("%s %s\n", [[e name] UTF8String], [[e reason] UTF8String]);
        }
        @try {
            [[NSArray array] objectAtIndex:3];
            printf("not reached\n");
        } @catch (NSException *e) {
            printf("%s\n", [[e name] UTF8String]);
        }
        @try {
            [[NSArray arrayWithObjects:t, t, nil] sortedArrayUsingSelector:@selector(compare:)];
            printf("not reached\n");
        } @catch (NSException *e) {
            printf("%s %s\n", [[e name] UTF8String], [[e reason] UTF8String]);
        }
        @try {
            @throw @"a string";
        } @catch (NSException *e) {
            printf("wrong\n");
        } @catch (NSString *s) {
            printf("string %s\n", [s UTF8String]);
        }
        @try {
            @try {
                [t performSelector:NSSelectorFromString(@"nobodyHasThis")];
            } @catch (NSException *e) {
                printf("again\n");
                @throw;
            } @finally {
                printf("between\n");
            }
        } @catch (id e) {
            printf("%s\n", [[e name] UTF8String]);
        }
        for (int k = 0; k < 3; ++k) {
            @try {
                [[NSArray arrayWithObjects:@"x", nil] enumerateObjectsUsingBlock:^(id o, NSUInteger n, BOOL *stop) {
                    @throw [NSException exceptionWithName:@"Block" reason:[NSString stringWithFormat:@"%d", k] userInfo:nil];
                }];
            } @catch (NSException *e) {
                printf("%s %s\n", [[e name] UTF8String], [[e reason] UTF8String]);
            }
        }
        @synchronized(t) {
            printf("synchronized\n");
        }
    }
    return 0;
}
