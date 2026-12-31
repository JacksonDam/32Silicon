#import "shapes.h"

NSString *const ShapeName = @"shape name";
static int made;

@interface Hidden : NSObject @end
@implementation Hidden
+ (void)load { printf("library load\n"); }
@end

@implementation Shape
@synthesize owner;
+ (void)initialize { if (self == [Shape class]) printf("Shape begins\n"); }
+ (int)made { return made; }
- (id)initWithFrame:(NSRect)r
{
    if ((self = [super initWithFrame:r])) {
        corners = 4;
        weight = 2.5;
        ++made;
    }
    return self;
}
- (NSString *)title { return [NSString stringWithFormat:@"%d corners", corners]; }
- (void)change { if ([owner respondsToSelector:@selector(shape:changed:)]) [owner shape:self changed:[self frame]]; }
@end

@implementation NSView (Shapes)
- (NSString *)kindOfShape { return @"plain view"; }
@end

__attribute__((constructor)) static void begin(void) { printf("library begins\n"); }
