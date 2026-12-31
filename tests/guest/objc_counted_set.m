// sdk: 10.6
#import <Foundation/Foundation.h>
#include <stdio.h>
#include <malloc/malloc.h>

/* a counted set that compares addresses, as iWork makes it: the CFBag of the superclass is replaced */
@interface PointerSet : NSCountedSet
@end

@implementation PointerSet
- (id)initWithCapacity:(NSUInteger)capacity
{
    *(CFMutableBagRef *)((char *)self + 4) = CFBagCreateMutable(NULL, capacity, NULL);
    return self;
}
@end

@interface PatientSet : NSCountedSet
@end

@implementation PatientSet
- (id)initWithCapacity:(NSUInteger)capacity
{
    if ((self = [super initWithCapacity:capacity])) {
        CFMutableBagRef *table = (CFMutableBagRef *)((char *)self + 4);
        if (*table) CFRelease(*table);
        *table = CFBagCreateMutable(NULL, capacity, NULL);
    }
    return self;
}
@end

/* and as iWork does it */
@interface DictionarySet : NSCountedSet
@end

@implementation DictionarySet
- (id)initWithCapacity:(NSUInteger)capacity
{
    static CFDictionaryKeyCallBacks keys;
    keys = kCFTypeDictionaryKeyCallBacks;
    keys.equal = NULL;
    keys.hash = NULL;
    *(CFMutableDictionaryRef *)((char *)self + 4) = CFDictionaryCreateMutable(NULL, 0, &keys, NULL);
    return self;
}
@end

static void use(Class cls)
{
    NSCountedSet *set = [[cls alloc] init];
    NSMutableString *a = [NSMutableString stringWithString:@"same"], *b = [NSMutableString stringWithString:@"same"];
    [set addObject:a];
    [set addObject:a];
    [set addObject:b];
    printf("%s: %d members, %d and %d times", [[cls description] UTF8String], (int)[set count], (int)[set countForObject:a], (int)[set countForObject:b]);
    [set removeObject:a];
    int n = 0;
    for (id item in set) n += [item isEqual:@"same"];
    printf(", then %d, enumerates %d, holds the strings %s\n", (int)[set countForObject:a], n, [a retainCount] > 1 ? "yes" : "no");
    [set release];
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    use([NSCountedSet class]);
    use([PointerSet class]);
    use([PatientSet class]);
    use([DictionarySet class]);
    for (int k = 0; k < 20000; ++k) {
        NSAutoreleasePool *inner = [[NSAutoreleasePool alloc] init];
        PointerSet *set = [[PointerSet alloc] init];
        [set addObject:@"x"];
        [set release];
        [inner release];
    }
    printf("done\n");
    [pool release];
    return 0;
}
