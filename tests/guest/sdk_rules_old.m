// sdk: 10.6
/* What the 10.6 and 10.7 SDKs made stricter: programs linked with an older one get the old answer. */
#import <Cocoa/Cocoa.h>
#include <crt_externs.h>
#include <mach-o/dyld.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>

static const char *text(id value) { return value ? [[value description] UTF8String] : "nil"; }

#define TRY(what, ...) \
    @try { \
        __VA_ARGS__; \
    } @catch (NSException *e) { \
        printf("  %s: %s\n", what, [[e name] UTF8String]); \
    }

static void rules(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSData *data = [NSData dataWithBytes:"abc" length:3];
    char buffer[8] = ".......";
    TRY("bytes past the end", [data getBytes:buffer range:NSMakeRange(1, 5)]; printf("  bytes past the end: %s\n", buffer));
    TRY("bytes outside", [data getBytes:buffer range:NSMakeRange(4, 1)]; printf("  bytes outside: %s\n", buffer));
    TRY("search past the end", printf("  search past the end: %u\n", (unsigned)[@"abc" rangeOfString:@"c" options:0 range:NSMakeRange(1, 9)].location));

    NSLocale *us = [[[NSLocale alloc] initWithLocaleIdentifier:@"en_US"] autorelease];
    NSNumberFormatter *numbers = [[[NSNumberFormatter alloc] init] autorelease];
    [numbers setFormatterBehavior:NSNumberFormatterBehavior10_4];
    [numbers setLocale:us];
    id value = nil;
    NSString *error = nil;
    BOOL done = [numbers getObjectValue:&value forString:@"12abc" errorDescription:&error];
    printf("  12abc: %d %s, %s\n", done, text(value), text([numbers numberFromString:@"12abc"]));
    value = nil;
    done = [numbers getObjectValue:&value forString:@"abc" errorDescription:&error];
    printf("  abc: %d %s, %s\n", done, text(value), text([numbers numberFromString:@"abc"]));
    printf("  12: %s\n", text([numbers numberFromString:@"12"]));

    NSDateFormatter *dates = [[[NSDateFormatter alloc] init] autorelease];
    [dates setFormatterBehavior:NSDateFormatterBehavior10_4];
    [dates setLocale:us];
    [dates setTimeZone:[NSTimeZone timeZoneWithName:@"UTC"]];
    [dates setDateFormat:@"yyyy-MM-dd"];
    printf("  a date and more: %s\n", text([dates dateFromString:@"2009-03-04 and more"]));

    NSString *place = [NSString stringWithFormat:@"%s/nowhere", getenv("TMPDIR")], *none = nil;
    TRY("copy no file", printf("  copy no file: %d\n", [[NSFileManager defaultManager] copyItemAtPath:none toPath:place error:NULL]));
    TRY("move no file", printf("  move no file: %d\n", [[NSFileManager defaultManager] moveItemAtPath:none toPath:place error:NULL]));

    NSPasteboard *board = [NSPasteboard pasteboardWithUniqueName];
    [board declareTypes:[NSArray arrayWithObject:NSStringPboardType] owner:nil];
    TRY("no property list", printf("  no property list: %d\n", [board setPropertyList:numbers forType:NSStringPboardType]));
    [board releaseGlobally];
    [pool drain];
}

int main(int argc, char **argv)
{
    if (argc > 1) return rules(), 0;
    char self[1024], variable[32];
    uint32_t size = sizeof(self);
    if (_NSGetExecutablePath(self, &size)) return 1;
    for (int sdk = 5; sdk <= 7; ++sdk) {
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
