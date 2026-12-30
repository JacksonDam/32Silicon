// sdk: 10.6
// Objects in the formats of NSString: each describes itself, for the locale when there is one.
#import <Foundation/Foundation.h>
#include <stdio.h>
@interface T : NSObject @end
@implementation T
- (NSString *)description { return @"plain"; }
- (NSString *)descriptionWithLocale:(id)l { return l ? @"localized" : @"no locale"; }
@end
#define F(...) printf("%s\n", [[NSString stringWithFormat:__VA_ARGS__] UTF8String])
int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    F(@"[%10@][%-6@][%.2@][%010@]", @"abc", @"abc", @"abc", @"abc");
    F(@"%@ %@", [NSNumber numberWithLongLong:-5000000000LL], [NSNumber numberWithDouble:1.5]);
    F(@"%@ %@", [NSNumber numberWithBool:YES], [NSNumber numberWithFloat:0.1f]);
    F(@"%@", [NSURL URLWithString:@"http://a/b"]);
    F(@"%@", [NSURL URLWithString:@"c" relativeToURL:[NSURL URLWithString:@"http://a/b/"]]);
    F(@"%@", [NSDate dateWithTimeIntervalSince1970:0]);
    F(@"%@", [NSArray arrayWithObjects:@"a b", [NSNumber numberWithInt:3], [NSNumber numberWithBool:NO], nil]);
    F(@"%@", [NSDictionary dictionaryWithObject:[NSNull null] forKey:@"k"]);
    F(@"%@", [NSSet setWithObject:@"x"]);
    F(@"%@ %@", [[[T alloc] init] autorelease], nil);
    F(@"%@", [NSArray arrayWithObject:[[[T alloc] init] autorelease]]);
    F(@"%@", [NSDecimalNumber decimalNumberWithString:@"1.25"]);
    F(@"%@", [NSValue valueWithRange:NSMakeRange(1, 2)]);
    F(@"%@", [NSTimeZone timeZoneWithName:@"GMT"]);
    F(@"%@", [NSError errorWithDomain:@"d" code:3 userInfo:nil]);
    F(@"%@", [[[NSAttributedString alloc] initWithString:@"attr"] autorelease]);
    F(@"%@ %@", [NSNumber numberWithFloat:0.3f], [NSNumber numberWithFloat:16777216.f]);
    F(@"%@", [NSArray arrayWithObject:[NSNumber numberWithFloat:0.1f]]);
    F(@"%s %S %C %d%%", "c", (const unichar[]){'w', 0}, 'z', 5);
    F(@"%2$@ %1$@", @"one", @"two");
    F(@"%p", (void *)0x1234);
    F(@"%@", [NSException exceptionWithName:@"n" reason:@"because" userInfo:nil]);
    printf("%s\n", [[[[NSString alloc] initWithFormat:@"%@ %@" locale:[[[NSLocale alloc] initWithLocaleIdentifier:@"de_DE"] autorelease], [NSNumber numberWithDouble:1.5], [[[T alloc] init] autorelease]] autorelease] UTF8String]);
    printf("%s\n", [[NSString localizedStringWithFormat:@"%@", [[[T alloc] init] autorelease]] UTF8String]);
    NSMutableString *m = [NSMutableString string];
    [m appendFormat:@"%@", [NSNull null]];
    printf("%s\n", [m UTF8String]);
    printf("%s\n", [[@"a" stringByAppendingFormat:@"%@", [NSNull null]] UTF8String]);
    [pool release];
    return 0;
}
