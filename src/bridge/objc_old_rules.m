/* What Foundation and AppKit do otherwise for programs linked with an old SDK. The runtime counts as a new program for them,
   so the old answers are given here. docs/bridges/system-release.md lists them with their sources. */
#include "objc_internal.h"

#import <Cocoa/Cocoa.h>

/* Before the 10.6 SDK a value was read from the beginning of a text, whatever followed it. */
static BOOL read_beginning(id formatter, id *value, NSString *text)
{
    if (s32_sdk_release() >= 6 || ![text isKindOfClass:[NSString class]]) return NO;
    NSRange range = NSMakeRange(0, [text length]);
    id found = nil;
    if (![formatter getObjectValue:&found forString:text range:&range error:NULL] || !found) return NO;
    if (value) *value = found;
    return YES;
}

/* The other two methods read with this one: if the program has one of its kind, that is asked, not the rule. */
static BOOL program_reads(id formatter)
{
    const SEL sel = @selector(getObjectValue:forString:errorDescription:);
    return [formatter methodForSelector:sel] != objc_native_imp(formatter, sel);
}

@implementation NSNumberFormatter (S32OldRules)
- (BOOL)s32_guestGetObjectValue:(id *)value forString:(NSString *)text errorDescription:(NSString **)error
{
    return read_beginning(self, value, text) || [self getObjectValue:value forString:text errorDescription:error];
}

- (NSNumber *)s32_guestNumberFromString:(NSString *)text
{
    id value = nil;
    return !program_reads(self) && read_beginning(self, &value, text) ? value : [self numberFromString:text];
}
@end

@implementation NSDateFormatter (S32OldRules)
- (BOOL)s32_guestGetObjectValue:(id *)value forString:(NSString *)text errorDescription:(NSString **)error
{
    return read_beginning(self, value, text) || [self getObjectValue:value forString:text errorDescription:error];
}

- (NSDate *)s32_guestDateFromString:(NSString *)text
{
    id value = nil;
    return !program_reads(self) && read_beginning(self, &value, text) ? value : [self dateFromString:text];
}
@end

/* Before the 10.6 SDK a range that goes past the end was cut off instead of being refused. */
static NSRange cut(NSRange range, NSUInteger length)
{
    if (s32_sdk_release() < 6 && range.location <= length && range.length > length - range.location) range.length = length - range.location;
    return range;
}

@implementation NSData (S32OldRules)
- (void)s32_guestGetBytes:(void *)buffer range:(NSRange)range { [self getBytes:buffer range:cut(range, [self length])]; }
@end

@implementation NSString (S32OldRules)
- (NSRange)s32_guestRangeOfString:(NSString *)text options:(NSStringCompareOptions)options range:(NSRange)range
{
    return [self rangeOfString:text options:options range:cut(range, [self length])];
}
@end

/* Before the 10.7 SDK an object that is no property list was not taken, and nothing said so. */
@implementation NSPasteboard (S32OldRules)
- (BOOL)s32_guestSetPropertyList:(id)list forType:(NSString *)type
{
    if (s32_sdk_release() >= 7) return [self setPropertyList:list forType:type];
    @try {
        return [self setPropertyList:list forType:type];
    } @catch (NSException *e) {
        return YES;
    }
}
@end
