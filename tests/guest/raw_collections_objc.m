#import <Foundation/Foundation.h>
#include <stdio.h>
/* Collections with callbacks of the program answer messages as well as CoreFoundation calls. */

static int retains, releases;

static const void *keep(CFAllocatorRef a, const void *v)
{
    ++retains;
    return CFRetain(v);
}

static void drop(CFAllocatorRef a, const void *v)
{
    ++releases;
    CFRelease(v);
}

static Boolean same(const void *x, const void *y)
{
    return CFStringCompare(x, y, kCFCompareCaseInsensitive) == kCFCompareEqualTo;
}

static CFHashCode hash(const void *v) { return (CFHashCode)CFStringGetLength(v); }

static const char *text(id o) { return o ? [[o description] UTF8String] : "nil"; }

static NSString *fresh(const char *s) { return [NSString stringWithFormat:@"%s", s]; }

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    CFDictionaryKeyCallBacks keys = {0, keep, drop, CFCopyDescription, same, hash};
    CFDictionaryValueCallBacks values = {0, keep, drop, CFCopyDescription, CFEqual};
    CFMutableDictionaryRef d = CFDictionaryCreateMutable(NULL, 0, &keys, &values);
    NSMutableDictionary *m = (NSMutableDictionary *)d;

    CFDictionarySetValue(d, fresh("alpha"), fresh("one"));
    printf("set by function: function %s, message %s, other capitals %s\n", text((id)CFDictionaryGetValue(d, fresh("alpha"))),
           text([m objectForKey:fresh("alpha")]), text([m objectForKey:fresh("ALPHA")]));
    [m setObject:fresh("two") forKey:fresh("delta1")];
    printf("set by message: function %s, message %s, other capitals %s\n", text((id)CFDictionaryGetValue(d, fresh("delta1"))),
           text([m objectForKey:fresh("delta1")]), text((id)CFDictionaryGetValue(d, fresh("DELTA1"))));
    printf("missing: function %s, message %s\n", text((id)CFDictionaryGetValue(d, fresh("no"))), text([m objectForKey:fresh("no")]));
    printf("count %u %ld, kept more than %d\n", (unsigned)[m count], (long)CFDictionaryGetCount(d), retains >= 4 ? 3 : retains);
    NSArray *all = [[m allKeys] sortedArrayUsingSelector:@selector(compare:)];
    printf("allKeys %s %s\n", text([all objectAtIndex:0]), text([all objectAtIndex:1]));
    all = [[m allValues] sortedArrayUsingSelector:@selector(compare:)];
    printf("allValues %s %s\n", text([all objectAtIndex:0]), text([all objectAtIndex:1]));
    int seen = 0;
    NSEnumerator *e = [m keyEnumerator];
    for (id k; (k = [e nextObject]);) seen += (int)[k length];
    printf("keyEnumerator letters %d\n", seen);
    seen = 0;
    for (NSString *k in m) seen += (int)[[m objectForKey:k] length];
    printf("for in letters %d\n", seen);
    NSDictionary *copy = [NSDictionary dictionaryWithDictionary:m];
    printf("copied %u %s\n", (unsigned)[copy count], text([copy objectForKey:@"alpha"]));
    [m removeObjectForKey:fresh("Alpha")];
    printf("removed: count %u, %s\n", (unsigned)[m count], text([m objectForKey:@"alpha"]));

    CFArrayCallBacks list = {0, keep, drop, CFCopyDescription, same};
    CFMutableArrayRef a = CFArrayCreateMutable(NULL, 0, &list);
    NSMutableArray *n = (NSMutableArray *)a;
    CFArrayAppendValue(a, fresh("first"));
    [n addObject:fresh("second")];
    printf("array: %s %s, by function %s, index %d, contains %d\n", text([n objectAtIndex:0]), text([n lastObject]),
           text((id)CFArrayGetValueAtIndex(a, 1)), (int)[n indexOfObject:fresh("second")],
           (int)CFArrayContainsValue(a, CFRangeMake(0, 2), fresh("SECOND")));
    printf("joined %s\n", text([n componentsJoinedByString:@"+"]));

    CFSetCallBacks members = {0, keep, drop, CFCopyDescription, same, hash};
    CFMutableSetRef s = CFSetCreateMutable(NULL, 0, &members);
    NSMutableSet *t = (NSMutableSet *)s;
    CFSetAddValue(s, fresh("uno"));
    [t addObject:fresh("three")];
    [t addObject:fresh("UNO")];
    printf("set: count %u, member %s, by function %d\n", (unsigned)[t count], text([t member:fresh("Uno")]),
           (int)CFSetContainsValue(s, fresh("THREE")));
    CFRelease(s);
    CFRelease(a);
    CFRelease(d);
    printf("all let go %d\n", retains == releases);
    [pool drain];
    return 0;
}
