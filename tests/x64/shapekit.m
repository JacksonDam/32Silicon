#import "shapekit.h"
@implementation Shape
- (NSString *)note
{
    return [[NSBundle bundleForClass:[self class]] objectForInfoDictionaryKey:@"Note"];
}
@end
