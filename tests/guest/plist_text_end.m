// sdk: 10.6
// Text whose length counts its terminator: the list it is in is still written as XML, and reads back up to there.
#import <Foundation/Foundation.h>
#include <stdio.h>

static void show(const char *name, NSData *data)
{
    NSDictionary *back = data ? [NSPropertyListSerialization propertyListFromData:data mutabilityOption:NSPropertyListImmutable
                                                                           format:NULL errorDescription:NULL] : nil;
    const char *text = [[back objectForKey:@"LastUser"] UTF8String];
    printf("%s: %s, other value %d\n", name, text ? text : "nothing", [[back objectForKey:@"HiRes"] intValue]);
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSString *text = [NSString stringWithCString:"Test\0left" length:9];
    NSDictionary *list = [NSDictionary dictionaryWithObjectsAndKeys:text, @"LastUser", [NSNumber numberWithInt:1], @"HiRes", nil];
    NSString *why = nil;
    show("old call", [NSPropertyListSerialization dataFromPropertyList:list format:NSPropertyListXMLFormat_v1_0
                                                      errorDescription:&why]);
    show("new call", [NSPropertyListSerialization dataWithPropertyList:list format:NSPropertyListXMLFormat_v1_0
                                                               options:0 error:NULL]);
    NSDictionary *bad = [NSDictionary dictionaryWithObject:[NSNull null] forKey:@"LastUser"];
    printf("not a list: %s\n", [NSPropertyListSerialization dataFromPropertyList:bad format:NSPropertyListXMLFormat_v1_0
                                                                errorDescription:&why] ? "written" : "refused");
    [pool drain];
    return 0;
}
