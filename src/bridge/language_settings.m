/* what a language brings to the user defaults of a program: names, separators and formats in the form of Mac OS X 10.0,
   which every system up to 10.7 kept among them */
#include "objc_internal.h"
#import <Foundation/Foundation.h>

/* %A, %B %e for EEEE, MMMM d */
static NSString *old_format(NSString *pattern)
{
    static const struct { const char *symbol, *old; } rows[] = {
        {"EEEE", "%A"}, {"EEE", "%a"}, {"E", "%a"}, {"LLLL", "%B"}, {"MMMM", "%B"}, {"LLL", "%b"}, {"MMM", "%b"}, {"MM", "%m"}, {"M", "%1m"},
        {"dd", "%d"}, {"d", "%e"}, {"yyyy", "%Y"}, {"yy", "%y"}, {"y", "%y"}, {"HH", "%H"}, {"H", "%1H"}, {"hh", "%I"}, {"h", "%1I"},
        {"mm", "%M"}, {"m", "%1M"}, {"ss", "%S"}, {"s", "%1S"}, {"a", "%p"}, {"z", "%Z"},
    };
    NSMutableString *out = [NSMutableString string];
    const NSUInteger length = [pattern length];
    BOOL quoted = NO;
    for (NSUInteger k = 0; k < length;) {
        const unichar c = [pattern characterAtIndex:k];
        if (c == '\'') {
            if (k + 1 < length && [pattern characterAtIndex:k + 1] == '\'') {
                [out appendString:@"'"];
                ++k;
            } else {
                quoted = !quoted;
            }
            ++k;
            continue;
        }
        size_t row = 0, rows_count = sizeof(rows) / sizeof(rows[0]);
        if (!quoted) while (row < rows_count && [pattern compare:@(rows[row].symbol) options:NSLiteralSearch | NSAnchoredSearch
                                                          range:NSMakeRange(k, MIN(strlen(rows[row].symbol), length - k))] != NSOrderedSame) ++row;
        if (!quoted && row < rows_count) {
            [out appendString:@(rows[row].old)];
            k += strlen(rows[row].symbol);
        } else {
            [out appendFormat:@"%C", (unichar)(c == 0x202f ? ' ' : c)];
            ++k;
        }
    }
    return out;
}

static NSString *date_format(NSLocale *locale, NSDateFormatterStyle date, NSDateFormatterStyle time)
{
    NSDateFormatter *f = [[[NSDateFormatter alloc] init] autorelease];
    [f setFormatterBehavior:NSDateFormatterBehavior10_4];
    [f setLocale:locale];
    [f setDateStyle:date];
    [f setTimeStyle:time];
    return old_format([f dateFormat] ?: @"");
}

static NSDictionary *settings_of(NSLocale *locale)
{
    NSDateFormatter *f = [[[NSDateFormatter alloc] init] autorelease];
    [f setFormatterBehavior:NSDateFormatterBehavior10_4];
    [f setLocale:locale];
    NSNumberFormatter *money = [[[NSNumberFormatter alloc] init] autorelease];
    [money setFormatterBehavior:NSNumberFormatterBehavior10_4];
    [money setLocale:locale];
    [money setNumberStyle:NSNumberFormatterCurrencyStyle];
    NSString *gain = [[money positiveFormat] stringByReplacingOccurrencesOfString:@"\u00a4" withString:@"$"];
    NSString *loss = [[money negativeFormat] stringByReplacingOccurrencesOfString:@"\u00a4" withString:@"$"];
    if ([loss isEqualToString:gain]) loss = [@"-" stringByAppendingString:loss];
    NSString *day = date_format(locale, NSDateFormatterFullStyle, NSDateFormatterNoStyle);
    NSString *clock = date_format(locale, NSDateFormatterNoStyle, NSDateFormatterMediumStyle);
    NSString *numbers = date_format(locale, NSDateFormatterShortStyle, NSDateFormatterNoStyle);
    NSString *minutes = date_format(locale, NSDateFormatterNoStyle, NSDateFormatterShortStyle);
    return @{
        @"NSDecimalSeparator": [locale objectForKey:NSLocaleDecimalSeparator] ?: @".",
        @"NSThousandsSeparator": [locale objectForKey:NSLocaleGroupingSeparator] ?: @",",
        @"NSDecimalDigits": @[@"0", @"1", @"2", @"3", @"4", @"5", @"6", @"7", @"8", @"9"],
        @"NSCurrencySymbol": [locale objectForKey:NSLocaleCurrencySymbol] ?: @"$",
        @"NSInternationalCurrencyString": [locale objectForKey:NSLocaleCurrencyCode] ?: @"USD",
        @"NSPositiveCurrencyFormatString": gain ?: @"$#,##0.00",
        @"NSNegativeCurrencyFormatString": loss ?: @"-$#,##0.00",
        @"NSDateFormatString": day,
        @"NSTimeFormatString": clock,
        @"NSTimeDateFormatString": [NSString stringWithFormat:@"%@ %@ %%Z", day, clock],
        @"NSShortDateFormatString": numbers,
        @"NSShortTimeDateFormatString": [NSString stringWithFormat:@"%@ %@", numbers, minutes],
        @"NSDateTimeOrdering": @"MDYH",
        @"NSAMPMDesignation": @[[f AMSymbol] ?: @"AM", [f PMSymbol] ?: @"PM"],
        @"NSWeekDayNameArray": [f weekdaySymbols] ?: @[],
        @"NSShortWeekDayNameArray": [f shortWeekdaySymbols] ?: @[],
        @"NSMonthNameArray": [f monthSymbols] ?: @[],
        @"NSShortMonthNameArray": [f shortMonthSymbols] ?: @[],
        @"NSHourNameDesignations": @[@[@"0", @"midnight"], @[@"10", @"morning"], @[@"12", @"noon", @"lunch"], @[@"14", @"afternoon"], @[@"19", @"dinner"]],
        @"NSYearMonthWeekDesignations": @[@"year", @"month", @"week"],
        @"NSEarlierTimeDesignations": @[@"prior", @"last", @"past", @"ago"],
        @"NSLaterTimeDesignations": @[@"next"],
        @"NSThisDayDesignations": @[@"today", @"now"],
        @"NSNextDayDesignations": @[@"tomorrow"],
        @"NSNextNextDayDesignations": @[@"nextday"],
        @"NSPriorDayDesignations": @[@"yesterday"],
    };
}

CFDictionaryRef s32_language_settings(void)
{
    static NSDictionary *settings;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        NSString *given = (NSString *)CFDictionaryGetValue(s32_argument_domain(), CFSTR("AppleLocale"));
        NSLocale *locale = [given isKindOfClass:[NSString class]] ? [NSLocale localeWithLocaleIdentifier:given] : [NSLocale currentLocale];
        settings = [settings_of(locale) copy];
    });
    return (CFDictionaryRef)settings;
}
