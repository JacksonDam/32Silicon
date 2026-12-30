#import <Foundation/Foundation.h>
#include <stdio.h>

@interface PlugFirst : NSObject
@end
@interface PlugSecond : NSObject
- (int)answer;
@end

@implementation PlugFirst
+ (void)load { printf("  first loads\n"); }
@end
@implementation PlugSecond
- (int)answer { return 42; }
@end

@interface NSString (Plug)
- (int)plugged;
@end
@implementation NSString (Plug)
- (int)plugged { return (int)[self length] + 100; }
@end

__attribute__((constructor)) static void start(void) { printf("  starts\n"); }
