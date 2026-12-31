#import <Foundation/Foundation.h>
#include <stdio.h>
/* There is one local time zone, and it outlives every release. Programs release it without having retained it. */

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSTimeZone *z = [NSTimeZone localTimeZone];
    unsigned before = (unsigned)[z retainCount];
    for (int k = 0; k < 20; ++k) {
        NSAutoreleasePool *inner = [[NSAutoreleasePool alloc] init];
        [[NSTimeZone localTimeZone] release];
        [[NSTimeZone localTimeZone] autorelease];
        CFRelease([NSTimeZone localTimeZone]);
        [inner drain];
    }
    printf("still there %d, same count %d, the same one %d\n", [[z name] length] > 0, before == (unsigned)[z retainCount],
           z == [NSTimeZone localTimeZone]);
    NSTimeZone *kept = [z retain], *copy = [z copy];
    printf("retained %d, copied %d\n", kept == z, copy != nil);
    NSDateFormatter *f = [[NSDateFormatter alloc] init];
    [f setTimeZone:z];
    printf("in a formatter %d\n", [[[f timeZone] name] isEqualToString:[z name]]);
    [f release];
    NSTimeZone *paris = [[NSTimeZone alloc] initWithName:@"Europe/Paris"];
    [paris retain];
    unsigned two = (unsigned)[paris retainCount];
    [paris release];
    printf("others are counted %d\n", two - (unsigned)[paris retainCount]);
    [paris release];
    [pool drain];
    return 0;
}
