#import <Foundation/Foundation.h>
#include <stdio.h>

@interface OtherFirst : NSObject
@end
@interface OtherSecond : NSObject
- (int)answer;
@end

@implementation OtherFirst
+ (void)load { printf("  first loads\n"); }
@end
@implementation OtherSecond
- (int)answer { return 43; }
@end

@interface NSString (Other)
- (int)alsoPlugged;
@end
@implementation NSString (Other)
- (int)alsoPlugged { return (int)[self length] + 100; }
@end

__attribute__((constructor)) static void start(void) { printf("  starts\n"); }
