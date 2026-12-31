// sdk: 10.6
/* What macOS kept for programs linked with an older SDK, each with the SDK that ended it. */
#import <Cocoa/Cocoa.h>
#include <crt_externs.h>
#include <mach-o/dyld.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>

@interface NSTextView (Later)
- (BOOL)isAutomaticQuoteSubstitutionEnabled;
- (BOOL)isAutomaticDashSubstitutionEnabled;
@end

static void rules(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    printf("  %s\n", [[[NSURL fileURLWithPath:@"/bin/ls"] absoluteString] UTF8String]);
    NSLocale *us = [[[NSLocale alloc] initWithLocaleIdentifier:@"en_US"] autorelease];
    NSLocale *german = [[[NSLocale alloc] initWithLocaleIdentifier:@"de_DE"] autorelease];
    printf("  %s\n", [[[[NSString alloc] initWithFormat:@"%d %+d %u %lld %.2f %x %@" locale:us, 1234567, -4321, 98765u, 123456789012LL, 1234.5, 1234567,
                                                [NSNumber numberWithInt:7654321]] autorelease] UTF8String]);
    printf("  %s\n", [[[[NSString alloc] initWithFormat:@"%d %.1f" locale:german, 1234567, 1234.5] autorelease] UTF8String]);
    printf("  %s\n", [[NSString stringWithFormat:@"%d %.1f", 1234567, 1234.5] UTF8String]);
    printf("  %s\n", [[[NSNumber numberWithDouble:7654321.5] descriptionWithLocale:german] UTF8String]);
    CFStringRef made = CFStringCreateWithFormat(NULL, (CFDictionaryRef)us, CFSTR("%d"), 1234567);
    printf("  %s\n", [(NSString *)made UTF8String]);
    CFRelease(made);

    NSTextView *text = [[[NSTextView alloc] initWithFrame:NSMakeRect(0, 0, 100, 60)] autorelease];
    printf("  quotes %d dashes %d\n", [text isAutomaticQuoteSubstitutionEnabled], [text isAutomaticDashSubstitutionEnabled]);
    NSTableView *table = [[[NSTableView alloc] initWithFrame:NSMakeRect(0, 0, 100, 60)] autorelease];
    printf("  header %g row %g\n", [[table headerView] frame].size.height, [table rowHeight]);
    NSAnimation *out = [[[NSAnimation alloc] initWithDuration:1 animationCurve:NSAnimationEaseOut] autorelease];
    NSAnimation *in = [[[NSAnimation alloc] initWithDuration:1 animationCurve:NSAnimationEaseIn] autorelease];
    [out setCurrentProgress:0.25];
    [in setCurrentProgress:0.25];
    printf("  ease in %.2f out %.2f\n", [in currentValue], [out currentValue]);
    [pool drain];
}

int main(int argc, char **argv)
{
    if (argc > 1) return rules(), 0;
    char self[1024], variable[32];
    uint32_t size = sizeof(self);
    if (_NSGetExecutablePath(self, &size)) return 1;
    for (int sdk = 7; sdk <= 12; ++sdk) {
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
