// A block that a program builds in its memory, and later one of another kind in the same place.
#import <Foundation/Foundation.h>
#include <stdlib.h>
#include <string.h>

struct block {
    void *isa;
    int flags, reserved;
    void *invoke, *descriptor;
};

static int sum;

int main(void)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    NSArray *array = [NSArray arrayWithObjects:@"b", @"a", nil];
    void (^each)(id, NSUInteger, BOOL *) = ^(id object, NSUInteger k, BOOL *stop) { sum += (int)[object length]; };
    NSComparisonResult (^order)(id, id) = ^NSComparisonResult(id left, id right) { return [left compare:right]; };
    void (^bytes)(const void *, NSRange, BOOL *) = ^(const void *at, NSRange range, BOOL *stop) {
        sum += 100 * (int)range.length + ((const char *)at)[1];
    };
    struct block *made = malloc(sizeof(*made));
    memcpy(made, (void *)each, sizeof(*made));
    [array enumerateObjectsUsingBlock:(id)made];
    [array enumerateObjectsUsingBlock:(id)made];
    printf("each %d\n", sum);
    memcpy(made, (void *)order, sizeof(*made));
    printf("first %s\n", [[[array sortedArrayUsingComparator:(id)made] objectAtIndex:0] UTF8String]);
    sum = 0;
    memcpy(made, (void *)bytes, sizeof(*made));
    [[NSData dataWithBytes:"xyz" length:3] enumerateByteRangesUsingBlock:(id)made];
    printf("bytes %d\n", sum);
    [pool release];
    return 0;
}
