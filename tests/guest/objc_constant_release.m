// framework: Foundation
// Constant strings may be released as often as a program likes.
#import <Foundation/Foundation.h>
#include <stdio.h>
static NSString *const A = @"the first constant, long enough", *const B = @"another one, also long enough";
int main(void)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    setvbuf(stdout, NULL, _IONBF, 0);
    NSString *s = A;
    printf("count %d\n", [s retainCount] > 1000000);
    for (int k = 0; k < 10; ++k) [s release];
    printf("released: %s\n", [s UTF8String]);
    for (int k = 0; k < 10; ++k) [s autorelease];
    [pool drain];
    pool = [NSAutoreleasePool new];
    printf("autoreleased: %s\n", [s UTF8String]);
    NSString *c = [[NSString alloc] initWithString:B];
    printf("same %d\n", c == B);
    for (int k = 0; k < 10; ++k) [c release];
    c = [B copy];
    printf("same %d\n", c == B);
    for (int k = 0; k < 10; ++k) [c release];
    c = [NSString stringWithString:B];
    printf("same %d\n", c == B);
    for (int k = 0; k < 10; ++k) CFRelease((CFTypeRef)c);
    CFStringRef d = CFStringCreateCopy(NULL, (CFStringRef)B);
    printf("same %d\n", (NSString *)d == B);
    for (int k = 0; k < 10; ++k) CFRelease(d);
    printf("used: %s\n", [B UTF8String]);
    NSArray *list = [NSArray arrayWithObjects:A, B, nil];
    printf("in a list %d %d\n", [list objectAtIndex:0] == A, [list objectAtIndex:1] == B);
    for (int k = 0; k < 10; ++k) [[list objectAtIndex:1] release];
    printf("used: %s\n", [[list componentsJoinedByString:@"|"] UTF8String]);
    NSDictionary *names = [NSDictionary dictionaryWithObject:A forKey:B];
    for (id key in names) for (int k = 0; k < 10; ++k) [key release];
    printf("used: %s\n", [[names objectForKey:B] UTF8String]);
    CFStringRef e = CFSTR("made at run time, long enough"), f = __CFStringMakeConstantString("made at run time by a call");
    for (int k = 0; k < 10; ++k) { CFRelease(e); CFRelease(f); }
    printf("%s %s\n", [(NSString *)e UTF8String], [(NSString *)f UTF8String]);
    [pool drain];
    printf("end %s %s\n", [A UTF8String], [B UTF8String]);
    return 0;
}
