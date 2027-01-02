// sdk: 10.6
// GarageBand 3 puts its tracks into rows by walking a dictionary with the keys 0, 1, 2 and so on, and counts on the order of these
// numbers, which no header promises. Other keys still give every object once.
#import <Foundation/Foundation.h>
#include <stdio.h>

@interface Odd : NSDictionary
@end
@implementation Odd
- (unsigned)count { return 3; }
- (id)objectForKey:(id)key { return [NSNumber numberWithInt:10 * [key intValue]]; }
- (NSEnumerator *)keyEnumerator
{
    return [[NSArray arrayWithObjects:[NSNumber numberWithInt:2], [NSNumber numberWithInt:3], [NSNumber numberWithInt:1], nil] objectEnumerator];
}
@end

static void line(const char *name, NSArray *a) { printf("%s: %s\n", name, [[a componentsJoinedByString:@" "] UTF8String]); }

static void add(const void *key, const void *value, void *to) { [(NSMutableArray *)to addObject:[NSString stringWithFormat:@"%@=%@", key, value]]; }

static void all_ways(const char *name, NSDictionary *d)
{
    printf("%s, %d\n", name, (int)[d count]);
    line("  keys", [d allKeys]);
    line("  values", [d allValues]);
    line("  key enumerator", [[d keyEnumerator] allObjects]);
    line("  object enumerator", [[d objectEnumerator] allObjects]);
    const void *keys[64], *values[64];
    CFIndex i, n = CFDictionaryGetCount((CFDictionaryRef)d);
    CFDictionaryGetKeysAndValues((CFDictionaryRef)d, keys, values);
    NSMutableArray *pairs = [NSMutableArray array];
    for (i = 0; i < n; ++i) add(keys[i], values[i], pairs);
    line("  keys and values", pairs);
    pairs = [NSMutableArray array];
    CFDictionaryApplyFunction((CFDictionaryRef)d, add, pairs);
    line("  function", pairs);
}

/* the row of each track as it is added: the number of tracks that come before it */
static void rows(int count)
{
    NSMutableDictionary *tracks = [NSMutableDictionary dictionary];
    int i;
    printf("rows:");
    for (i = 0; i < count; ++i) {
        NSString *track = [NSString stringWithFormat:@"track %d", i], *other;
        [tracks setObject:track forKey:[NSNumber numberWithLong:i]];
        NSEnumerator *e = [tracks objectEnumerator];
        int row = 0;
        while ((other = [e nextObject]) && ![other isEqualToString:track]) ++row;
        printf(" %d", row);
    }
    printf("\n");
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    int i, seen = 0;
    rows(40);
    NSMutableDictionary *d = [NSMutableDictionary dictionary];
    for (i = 9; i >= 0; --i) [d setObject:[NSString stringWithFormat:@"v%d", i] forKey:[NSNumber numberWithInt:i]];
    all_ways("numbers", d);
    all_ways("copy", [[d copy] autorelease]);
    CFMutableDictionaryRef cf = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    for (i = 12; i > 0; i -= 2) CFDictionarySetValue(cf, [NSNumber numberWithShort:i], [NSNumber numberWithInt:-i]);
    all_ways("CFDictionary", (NSDictionary *)cf);
    CFRelease(cf);
    all_ways("empty", [NSDictionary dictionary]);
    all_ways("one", [NSDictionary dictionaryWithObject:@"x" forKey:[NSNumber numberWithInt:7]]);

    NSEnumerator *e = [d objectEnumerator];
    NSMutableArray *list = [NSMutableArray array];
    NSString *value;
    while ((value = [e nextObject])) {
        [list addObject:value];
        if (++seen == 3) [d removeObjectForKey:[NSNumber numberWithInt:5]];
    }
    line("one is removed on the way", list);

    [d setObject:@"word" forKey:@"key"];
    line("mixed keys", [[d allValues] sortedArrayUsingSelector:@selector(compare:)]);
    NSMutableDictionary *parts = [NSMutableDictionary dictionary];
    for (i = 0; i < 5; ++i) [parts setObject:[NSNumber numberWithInt:i] forKey:[NSNumber numberWithDouble:i + 0.5]];
    line("fractions", [[parts allKeys] sortedArrayUsingSelector:@selector(compare:)]);
    Odd *odd = [[[Odd alloc] init] autorelease];
    line("a class of the program", [[odd objectEnumerator] allObjects]);
    line("its keys", [odd allKeys]);
    [pool release];
    return 0;
}
