// link: -fno-objc-arc -framework AppKit
// Objects that go from method to method within the system must stay in balance, and a list of objects and numbers.
#import <AppKit/AppKit.h>

static void show(const char *what, NSGradient *g)
{
    printf("%s, %ld stops:", what, (long)[g numberOfColorStops]);
    for (int k = 0; k < [g numberOfColorStops]; ++k) {
        NSColor *color;
        CGFloat at;
        [g getColor:&color location:&at atIndex:k];
        color = [color colorUsingColorSpace:[NSColorSpace sRGBColorSpace]];
        printf(" %g (%.2f %.2f %.2f)", at, [color redComponent], [color greenComponent], [color blueComponent]);
    }
    printf("\n");
}

int main(void)
{
    for (int k = 0; k < 24; ++k) {
        @autoreleasepool {
            NSColor *a = [NSColor colorWithCalibratedWhite:0.5 alpha:1], *b = [NSColor colorWithDeviceRed:1 green:0 blue:0 alpha:1], *c = [NSColor redColor];
            NSGradient *g = nil;
            CGFloat at[] = {0, 0.4, 1};
            switch (k % 6) {
            case 0: g = [[NSGradient alloc] initWithStartingColor:a endingColor:b]; break;
            case 1: g = [[NSGradient alloc] initWithColors:@[a, b, c]]; break;
            case 2: g = [[NSGradient alloc] initWithColors:@[a, b, c] atLocations:at colorSpace:[NSColorSpace genericRGBColorSpace]]; break;
            case 3: g = [[NSGradient alloc] initWithColorsAndLocations:a, 0.0, b, 0.3, c, 1.0, nil]; break;
            case 4: g = [[NSGradient alloc] initWithColorsAndLocations:a, 0.0, a, 0.1, b, 0.2, b, 0.3, c, 0.4, c, 0.5, a, 0.6, b, 0.7, c, 0.8, a, 1.0, nil]; break;
            case 5: continue;
            }
            show("gradient", g);
            [g autorelease];
        }
        @autoreleasepool {
            NSColor *b = [NSColor colorWithDeviceRed:1 green:0 blue:0 alpha:1];
            NSBitmapImageRep *picture = [[[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL pixelsWide:20 pixelsHigh:20 bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO
                                                                             colorSpaceName:NSDeviceRGBColorSpace bytesPerRow:0 bitsPerPixel:0] autorelease];
            [NSGraphicsContext saveGraphicsState];
            [NSGraphicsContext setCurrentContext:[NSGraphicsContext graphicsContextWithBitmapImageRep:picture]];
            [[NSColor colorWithDeviceRed:0 green:0 blue:1 alpha:1] set];
            NSRectFill(NSMakeRect(0, 0, 10, 20));
            [b set];
            [[NSBezierPath bezierPathWithRect:NSMakeRect(10, 0, 10, 10)] fill];
            [NSGraphicsContext restoreGraphicsState];
            unsigned char *p = [picture bitmapData];
            long row = [picture bytesPerRow];
            printf("%d %d %d, %d %d %d, %d\n", p[20], p[21], p[22], p[row * 15 + 60], p[row * 15 + 61], p[row * 15 + 62], p[row * 5 + 63]);
        }
    }
    return 0;
}
