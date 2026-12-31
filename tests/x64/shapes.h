#import <AppKit/AppKit.h>

__asm__(".linker_option \"-framework\", \"AppKit\"");

extern NSString *const ShapeName;

@protocol ShapeOwner <NSObject>
@optional
- (void)shape:(id)s changed:(NSRect)r;
@end

@interface Shape : NSView {
@protected
    int corners;
    __unsafe_unretained id<ShapeOwner> owner;
@public
    double weight;
}
@property(assign) id<ShapeOwner> owner;
- (NSString *)title;
- (void)change;
+ (int)made;
@end
