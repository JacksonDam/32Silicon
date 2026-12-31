// link: -fno-objc-arc -framework Cocoa
// Enumerations that have other values for arm64: text alignment and the resizing of pictures.
#import <Cocoa/Cocoa.h>

@interface Cell : NSTextFieldCell {
    NSTextAlignment asked;
}
@end
@implementation Cell
- (void)setAlignment:(NSTextAlignment)a { printf("  cell gets %d\n", (int)a); asked = a; [super setAlignment:a]; }
- (NSTextAlignment)alignment { return asked; }
@end

@interface Stack : NSStackView
@end
@implementation Stack
- (void)setAlignment:(NSLayoutAttribute)a { printf("  stack gets %d\n", (int)a); [super setAlignment:a]; }
@end

@interface Other : NSObject {
    int alignment;
}
- (int)alignment;
- (void)setAlignment:(int)a;
@end
@implementation Other
- (int)alignment { return alignment; }
- (void)setAlignment:(int)a { alignment = a; }
@end

/* where the ink is: l, c or r */
static char side(NSTextAlignment a)
{
    int width = 200, from = width, to = 0;
    NSBitmapImageRep *rep = [[[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL pixelsWide:width pixelsHigh:20 bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO
                                                                 colorSpaceName:NSDeviceRGBColorSpace bytesPerRow:0 bitsPerPixel:0] autorelease];
    NSMutableParagraphStyle *style = [[NSMutableParagraphStyle new] autorelease];
    [style setAlignment:a];
    [NSGraphicsContext saveGraphicsState];
    [NSGraphicsContext setCurrentContext:[NSGraphicsContext graphicsContextWithBitmapImageRep:rep]];
    [@"ink" drawInRect:NSMakeRect(0, 0, width, 20) withAttributes:@{NSParagraphStyleAttributeName: style, NSFontAttributeName: [NSFont userFixedPitchFontOfSize:12]}];
    [NSGraphicsContext restoreGraphicsState];
    for (int y = 0; y < 20; ++y) for (int x = 0; x < width; ++x) if ([rep bitmapData][y * [rep bytesPerRow] + 4 * x + 3] > 60) {
        if (x < from) from = x;
        if (x > to) to = x;
    }
    return from < 20 ? 'l' : to > width - 20 ? 'r' : from > 60 && to < 140 ? 'c' : '?';
}

int main(void)
{
    @autoreleasepool {
        NSTextAlignment all[] = {NSTextAlignmentLeft, NSTextAlignmentRight, NSTextAlignmentCenter, NSTextAlignmentJustified, NSTextAlignmentNatural};
        for (int k = 0; k < 5; ++k) {
            NSTextField *field = [[[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, 100, 20)] autorelease];
            [field setAlignment:all[k]];
            NSTextView *view = [[[NSTextView alloc] initWithFrame:NSMakeRect(0, 0, 100, 20)] autorelease];
            [view setString:@"some text"];
            [view setAlignment:all[k] range:NSMakeRange(0, 4)];
            NSMutableAttributedString *text = [[[NSMutableAttributedString alloc] initWithString:@"text"] autorelease];
            [text setAlignment:all[k] range:NSMakeRange(0, 4)];
            NSParagraphStyle *style = [text attribute:NSParagraphStyleAttributeName atIndex:0 effectiveRange:NULL];
            NSTextTab *tab = [[[NSTextTab alloc] initWithTextAlignment:all[k] location:30 options:@{}] autorelease];
            printf("%d: field %d, its cell %d, text %d, tab %d, ink %c\n", (int)all[k], (int)[field alignment], (int)[[field cell] alignment], (int)[style alignment], (int)[tab alignment],
                   side(all[k]));
        }
        printf("tab of the old kind %d %d\n", (int)[[[[NSTextTab alloc] initWithType:NSRightTabStopType location:3] autorelease] alignment],
               (int)[[[[NSTextTab alloc] initWithType:NSCenterTabStopType location:3] autorelease] alignment]);

        NSTextField *field = [[[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, 100, 20)] autorelease];
        [field setCell:[[[Cell alloc] initTextCell:@"x"] autorelease]];
        [field setAlignment:NSTextAlignmentRight];
        printf("through the system %d\n", (int)[field alignment]);

        Stack *stack = [[[Stack alloc] initWithFrame:NSMakeRect(0, 0, 100, 20)] autorelease];
        [stack setOrientation:NSUserInterfaceLayoutOrientationVertical];
        [stack setAlignment:NSLayoutAttributeLeft];
        printf("stack %d\n", (int)[stack alignment]);
        [stack setAlignment:NSLayoutAttributeRight];
        printf("stack %d\n", (int)[stack alignment]);

        Other *other = [[Other new] autorelease];
        [other setAlignment:1];
        printf("a class of the program %d, by its key %d\n", [other alignment], [[other valueForKey:@"alignment"] intValue]);

        NSImage *image = [[[NSImage alloc] initWithSize:NSMakeSize(8, 8)] autorelease];
        printf("image %d", (int)[image resizingMode]);
        [image setResizingMode:NSImageResizingModeTile];
        printf(" %d", (int)[image resizingMode]);
        [image setResizingMode:NSImageResizingModeStretch];
        printf(" %d\n", (int)[image resizingMode]);
    }
    return 0;
}
