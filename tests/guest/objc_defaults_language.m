// sdk: 10.6
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#import <Foundation/Foundation.h>
#include <stdio.h>
#include <unistd.h>

static void show(const char *place, NSString *key, id value)
{
    if ([value isKindOfClass:[NSArray class]]) {
        NSMutableArray *parts = [NSMutableArray array];
        for (id item in value) [parts addObject:[item isKindOfClass:[NSArray class]] ? [item componentsJoinedByString:@"+"] : [item description]];
        value = [parts componentsJoinedByString:@"|"];
    }
    printf("%s %s: %s\n", place, [key UTF8String], value ? [[value description] UTF8String] : "nothing");
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        char *const again[] = {argv[0], "-AppleLocale", "en_US", "-AppleLanguages", "(en)", NULL};
        execv(argv[0], again);
        return 1;
    }
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSUserDefaults *d = [NSUserDefaults standardUserDefaults];
    NSArray *keys = [NSArray arrayWithObjects:NSDecimalSeparator, NSThousandsSeparator, NSDecimalDigits, NSCurrencySymbol,
        NSInternationalCurrencyString, NSPositiveCurrencyFormatString, NSNegativeCurrencyFormatString, NSDateFormatString,
        NSTimeFormatString, NSTimeDateFormatString, NSShortDateFormatString, NSShortTimeDateFormatString, NSDateTimeOrdering,
        NSAMPMDesignation, NSWeekDayNameArray, NSShortWeekDayNameArray, NSMonthNameArray, NSShortMonthNameArray, NSHourNameDesignations,
        NSYearMonthWeekDesignations, NSEarlierTimeDesignations, NSLaterTimeDesignations, NSThisDayDesignations, NSNextDayDesignations,
        NSNextNextDayDesignations, NSPriorDayDesignations, nil];
    NSArray *names = [d volatileDomainNames];
    printf("volatile domains: %s\n", [[[names sortedArrayUsingSelector:@selector(compare:)] componentsJoinedByString:@" "] UTF8String]);
    NSDictionary *all = [d dictionaryRepresentation];
    int same = 1;
    for (NSString *key in keys) {
        show("defaults", key, [d objectForKey:key]);
        id a = [d objectForKey:key], b = [all objectForKey:key];
        if (a != b && ![a isEqual:b]) same = 0;
    }
    printf("the representation has them: %s\n", same ? "yes" : "no");
    printf("a string: %s\n", [[d stringForKey:NSDecimalSeparator] UTF8String]);
    [d setObject:@"#" forKey:NSDecimalSeparator];
    printf("the program's: %s\n", [[d stringForKey:NSDecimalSeparator] UTF8String]);
    [d removeObjectForKey:NSDecimalSeparator];
    [d registerDefaults:[NSDictionary dictionaryWithObject:@"%" forKey:NSDecimalSeparator]];
    printf("registered: %s\n", [[d stringForKey:NSDecimalSeparator] UTF8String]);
    [pool release];
    return 0;
}
