// link: -fno-objc-arc -framework Foundation
// Formats that are strings of a class of the program: its methods run while the arguments are being looked at.
#import <Foundation/Foundation.h>
#include <stdarg.h>

@interface Text : NSString {
    NSString *inner;
    int asked;
}
- (id)initWithText:(NSString *)t;
@end
@implementation Text
- (id)initWithText:(NSString *)t { if ((self = [super init])) inner = [t copy]; return self; }
- (void)dealloc { [inner release]; [super dealloc]; }
- (NSUInteger)length { ++asked; return [inner length]; }
- (unichar)characterAtIndex:(NSUInteger)k { double d = asked * 1.5; asked += d > 0; return [inner characterAtIndex:k]; }
- (void)getCharacters:(unichar *)to range:(NSRange)r { ++asked; [inner getCharacters:to range:r]; }
@end

static NSString *through(NSString *format, ...)
{
    va_list list;
    va_start(list, format);
    NSString *s = [[[NSString alloc] initWithFormat:format locale:nil arguments:list] autorelease];
    va_end(list);
    return s;
}

int main(void)
{
    @autoreleasepool {
        NSString *format = [[[Text alloc] initWithText:@"a %d b %.2f c %@ d %s e %lld f %.1f g %c"] autorelease];
        printf("%s\n", [[NSString stringWithFormat:format, 1, 2.5, @"three", "four", 5ll, 6.5, '7'] UTF8String]);
        printf("%s\n", [through(format, 1, 2.5, @"three", "four", 5ll, 6.5, '7') UTF8String]);
        NSMutableString *all = [NSMutableString stringWithString:@"> "];
        [all appendFormat:format, 1, 2.5, @"three", "four", 5ll, 6.5, '7'];
        printf("%s\n", [all UTF8String]);
        CFStringRef made = CFStringCreateWithFormat(NULL, NULL, (CFStringRef)format, 1, 2.5, @"three", "four", 5ll, 6.5, '7');
        printf("%s\n", [(NSString *)made UTF8String]);
        CFRelease(made);
        @try {
            [NSException raise:@"Name" format:format, 1, 2.5, @"three", "four", 5ll, 6.5, '7'];
        } @catch (NSException *e) {
            printf("%s\n", [[e reason] UTF8String]);
        }
        NSPredicate *p = [NSPredicate predicateWithFormat:[[[Text alloc] initWithText:@"x > %d and name == %@"] autorelease], 3, @"n"];
        printf("%s\n", [[p description] UTF8String]);
    }
    return 0;
}
