#import <Foundation/Foundation.h>

@interface S32Words : NSObject
+ (void)look;
@end

int main(void)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    [S32Words look];
    [pool release];
    return 0;
}
