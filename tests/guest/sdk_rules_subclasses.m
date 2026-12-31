// sdk: 10.6
/* The answers for programs linked with old SDKs, where the program has a subclass: its methods are asked, and super gives the
   system's answer. */
#import <Foundation/Foundation.h>
#include <crt_externs.h>
#include <mach-o/dyld.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>

static int asked, depth;

#define PASS(type, call) \
    { \
        ++asked; \
        if (depth > 20) { \
            printf("endless\n"); \
            exit(0); \
        } \
        ++depth; \
        type answer = call; \
        --depth; \
        return answer; \
    }

@interface Numbers : NSNumberFormatter
@end
@implementation Numbers
- (BOOL)getObjectValue:(id *)value forString:(NSString *)text errorDescription:(NSString **)error PASS(BOOL, [super getObjectValue:value forString:text errorDescription:error])
- (NSNumber *)numberFromString:(NSString *)text PASS(NSNumber *, [super numberFromString:text])
@end

@interface Dates : NSDateFormatter
@end
@implementation Dates
- (BOOL)getObjectValue:(id *)value forString:(NSString *)text errorDescription:(NSString **)error PASS(BOOL, [super getObjectValue:value forString:text errorDescription:error])
- (NSDate *)dateFromString:(NSString *)text PASS(NSDate *, [super dateFromString:text])
@end

/* these read in their way, whatever the text */
@interface NinetyNine : NSNumberFormatter
@end
@implementation NinetyNine
- (BOOL)getObjectValue:(id *)value forString:(NSString *)text errorDescription:(NSString **)error
{
    ++asked;
    if (value) *value = [NSNumber numberWithInt:99];
    return YES;
}
@end

@interface Epoch : NSDateFormatter
@end
@implementation Epoch
- (BOOL)getObjectValue:(id *)value forString:(NSString *)text errorDescription:(NSString **)error
{
    ++asked;
    if (value) *value = [NSDate dateWithTimeIntervalSince1970:0];
    return YES;
}
@end

@interface Text : NSString {
    NSString *inner;
}
@end
@implementation Text
- (id)initWithString:(NSString *)text
{
    if ((self = [super init])) inner = [text copy];
    return self;
}
- (void)dealloc
{
    [inner release];
    [super dealloc];
}
- (NSUInteger)length { return [inner length]; }
- (unichar)characterAtIndex:(NSUInteger)k { return [inner characterAtIndex:k]; }
- (NSRange)rangeOfString:(NSString *)text options:(NSStringCompareOptions)options range:(NSRange)range PASS(NSRange, [super rangeOfString:text options:options range:range])
@end

@interface Bytes : NSData {
    char inner[8];
}
@end
@implementation Bytes
- (id)init
{
    if ((self = [super init])) strcpy(inner, "abcdef");
    return self;
}
- (NSUInteger)length { return 6; }
- (const void *)bytes { return inner; }
- (void)getBytes:(void *)buffer range:(NSRange)range
{
    ++asked;
    if (depth > 20) {
        printf("endless\n");
        exit(0);
    }
    ++depth;
    @try {
        [super getBytes:buffer range:range];
    } @finally {
        --depth;
    }
}
@end

static const char *text(id value) { return value ? [[value description] UTF8String] : "nil"; }

static void say(const char *what, id value)
{
    printf("  %s: %s, %s\n", what, text(value), asked ? "asked" : "not asked");
    asked = 0;
}

static void rules(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSLocale *us = [[[NSLocale alloc] initWithLocaleIdentifier:@"en_US"] autorelease];
    Class numbers[] = {[Numbers class], [NinetyNine class]}, dates[] = {[Dates class], [Epoch class]};
    for (int k = 0; k < 2; ++k) {
        NSNumberFormatter *number = [[[numbers[k] alloc] init] autorelease];
        [number setFormatterBehavior:NSNumberFormatterBehavior10_4];
        [number setLocale:us];
        id value = nil;
        NSString *error = nil;
        [number getObjectValue:&value forString:@"12" errorDescription:&error];
        say("12", value);
        say("12", [number numberFromString:@"12"]);
        value = nil;
        [number getObjectValue:&value forString:@"12abc" errorDescription:&error];
        say("12abc", value);
        say("12abc", [number numberFromString:@"12abc"]);
        say("abc", [number numberFromString:@"abc"]);

        NSDateFormatter *date = [[[dates[k] alloc] init] autorelease];
        [date setFormatterBehavior:NSDateFormatterBehavior10_4];
        [date setLocale:us];
        [date setTimeZone:[NSTimeZone timeZoneWithName:@"UTC"]];
        [date setDateFormat:@"yyyy-MM-dd"];
        say("a date", [date dateFromString:@"2009-03-04"]);
        value = nil;
        [date getObjectValue:&value forString:@"2009-03-04 and more" errorDescription:&error];
        say("a date and more", value);
        say("a date and more", [date dateFromString:@"2009-03-04 and more"]);
    }

    Text *words = [[[Text alloc] initWithString:@"some words"] autorelease];
    printf("  search: %u\n", (unsigned)[words rangeOfString:@"words" options:0 range:NSMakeRange(2, 8)].location);
    Bytes *bytes = [[[Bytes alloc] init] autorelease];
    char buffer[8] = ".......";
    [bytes getBytes:buffer range:NSMakeRange(1, 3)];
    printf("  bytes: %s\n", buffer);
    @try {
        [bytes getBytes:buffer range:NSMakeRange(2, 80)];
        printf("  bytes past the end: %s\n", buffer);
    } @catch (NSException *e) {
        printf("  bytes past the end: %s\n", [[e name] UTF8String]);
    }
    [pool drain];
}

int main(int argc, char **argv)
{
    if (argc > 1) return rules(), 0;
    char self[1024], variable[32];
    uint32_t size = sizeof(self);
    if (_NSGetExecutablePath(self, &size)) return 1;
    for (int sdk = 5; sdk <= 6; ++sdk) {
        snprintf(variable, sizeof(variable), "10.%d", sdk);
        setenv("S32_SDK_VERSION", variable, 1);
        printf("%s\n", variable);
        fflush(stdout);
        char *args[] = {self, "rules", NULL};
        pid_t child;
        int status = 0;
        if (posix_spawn(&child, self, NULL, NULL, args, *_NSGetEnviron()) || waitpid(child, &status, 0) != child || status) return 2;
    }
    return 0;
}
