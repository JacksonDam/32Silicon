// Pictures in a window that is shown larger: their edges are blended, or hard where the settings ask for that (nswindow_sharp_pixels).
#import <Foundation/Foundation.h>
#if !__OBJC2__
@class NSExtensionContext;
@interface NSItemProvider : NSObject
@end
#endif
#import <AppKit/AppKit.h>
#include <stdio.h>

extern CFDictionaryRef CGDisplayBestModeForParameters(CGDirectDisplayID, size_t, size_t, size_t, boolean_t *);
extern CGError CGDisplaySwitchToMode(CGDirectDisplayID, CFDictionaryRef);

@interface Stripes : NSView { @public NSImage *image; }
@end
@implementation Stripes
- (void)drawRect:(NSRect)r
{
    [image drawInRect:[self bounds] fromRect:NSZeroRect operation:NSCompositeCopy fraction:1];
}
@end

static void tell(const char *what, NSView *view)
{
    /* Without the pixels a Retina display adds: there macOS blends the edges in every window. */
    NSBitmapImageRep *shown = [view bitmapImageRepForCachingDisplayInRect:[view bounds]];
    CGFloat scale = [[view window] backingScaleFactor];
    NSBitmapImageRep *rep = [[[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL pixelsWide:[shown pixelsWide] / scale
        pixelsHigh:[shown pixelsHigh] / scale bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO
        colorSpaceName:NSDeviceRGBColorSpace bytesPerRow:0 bitsPerPixel:0] autorelease];
    [rep setSize:[view bounds].size];
    [view cacheDisplayInRect:[view bounds] toBitmapImageRep:rep];
    int between = 0, across = (int)[rep pixelsWide];
    for (int x = 0; x < across; ++x) {
        CGFloat white = [[[rep colorAtX:x y:[rep pixelsHigh] / 2] colorUsingColorSpaceName:NSDeviceRGBColorSpace] redComponent];
        between += white > .1 && white < .9;
    }
    printf("%s: %s\n", what, between ? "blended" : "hard edges");
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL pixelsWide:64 pixelsHigh:64 bitsPerSample:8
        samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace bytesPerRow:256 bitsPerPixel:32];
    unsigned char *p = [rep bitmapData];
    for (int k = 0; k < 64 * 64; ++k, p += 4) p[0] = p[1] = p[2] = k & 1 ? 255 : 0, p[3] = 255;
    Stripes *view = [[Stripes alloc] initWithFrame:NSMakeRect(100, 100, 64, 64)];
    view->image = [[NSImage alloc] initWithSize:NSMakeSize(64, 64)];
    [view->image addRepresentation:rep];
    NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 800, 600) styleMask:NSBorderlessWindowMask
                                                     backing:NSBackingStoreBuffered defer:NO];
    [[window contentView] addSubview:view];
    [window orderFront:nil];
    tell("in a window", view);
    CGDirectDisplayID display = CGMainDisplayID();
    CGDisplaySwitchToMode(display, CGDisplayBestModeForParameters(display, 32, 800, 600, NULL));
    tell("full screen", view);
    [pool release];
    return 0;
}
