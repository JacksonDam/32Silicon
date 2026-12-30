// A category on NSObject answers keys that nothing else does, for the program's classes as well.
#import <Foundation/Foundation.h>

@interface NSObject (Keys)
@end
@implementation NSObject (Keys)
- (id)valueForUndefinedKey:(NSString *)key { return [@"no " stringByAppendingString:key]; }
- (void)setValue:(id)value forUndefinedKey:(NSString *)key { printf("%s stays away, ", [key UTF8String]); }
@end

@interface Lamp : NSObject {
    int watts;
}
@end
@implementation Lamp
@end

@interface Torch : Lamp
@end
@implementation Torch
- (id)valueForUndefinedKey:(NSString *)key { return [@"torch: " stringByAppendingString:[super valueForUndefinedKey:key]]; }
@end

int main(void)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    for (Class each in [NSArray arrayWithObjects:[Lamp class], [Torch class], [NSObject class], nil]) {
        id object = [[each new] autorelease];
        [object setValue:@"red" forKey:@"colour"];
        printf("%s", [[object valueForKey:@"colour"] UTF8String]);
        if ([object isMemberOfClass:[Lamp class]]) {
            [object setValue:[NSNumber numberWithInt:60] forKey:@"watts"];
            printf(", watts %d", [[object valueForKey:@"watts"] intValue]);
        }
        printf("\n");
    }
    [pool release];
    return 0;
}
