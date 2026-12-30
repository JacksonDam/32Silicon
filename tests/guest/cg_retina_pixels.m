// sdk: 10.6
#import <AppKit/AppKit.h>
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>

/* A game of 10.8 and later finds a Retina display, switches to the largest mode there is and then takes a point for a pixel. */
@interface NSScreen (Lion)
- (CGFloat)backingScaleFactor;
- (NSRect)convertRectToBacking:(NSRect)r;
- (NSRect)convertRectFromBacking:(NSRect)r;
@end
@interface NSWindow (Lion)
- (CGFloat)backingScaleFactor;
- (NSRect)convertRectToBacking:(NSRect)r;
@end
@interface NSView (Lion)
- (NSRect)convertRectToBacking:(NSRect)r;
- (NSSize)convertSizeFromBacking:(NSSize)s;
@end

static void tell(const char *when)
{
    NSScreen *screen = [NSScreen mainScreen];
    NSRect frame = [screen frame], pixels = [screen convertRectToBacking:frame], back = [screen convertRectFromBacking:pixels];
    printf("%s: %.0f x %.0f at scale %.0f, %.0f x %.0f pixels, back to %.0f x %.0f\n", when, frame.size.width, frame.size.height, [screen backingScaleFactor],
           pixels.size.width, pixels.size.height, back.size.width, back.size.height);
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    CGDirectDisplayID display = CGMainDisplayID();
    CGDisplayModeRef desktop = CGDisplayCopyDisplayMode(display), largest = NULL;
    tell("desktop");
    CFArrayRef modes = CGDisplayCopyAllDisplayModes(display, NULL);
    for (CFIndex k = 0; k < CFArrayGetCount(modes); ++k) {
        CGDisplayModeRef m = (CGDisplayModeRef)CFArrayGetValueAtIndex(modes, k);
        if (!largest || CGDisplayModeGetWidth(m) * CGDisplayModeGetHeight(m) > CGDisplayModeGetWidth(largest) * CGDisplayModeGetHeight(largest)) largest = m;
    }
    printf("largest %d x %d\n", (int)CGDisplayModeGetWidth(largest), (int)CGDisplayModeGetHeight(largest));
    CGDisplayCapture(display);
    CGDisplaySetDisplayMode(display, largest, NULL);
    tell("switched");
    NSRect frame = [[NSScreen mainScreen] convertRectToBacking:[[NSScreen mainScreen] frame]];
    NSWindow *window = [[NSWindow alloc] initWithContentRect:frame styleMask:NSBorderlessWindowMask backing:NSBackingStoreBuffered defer:NO];
    NSView *view = [window contentView];
    NSRect w = [window convertRectToBacking:NSMakeRect(0, 0, 300, 200)], v = [view convertRectToBacking:[view bounds]];
    NSSize s = [view convertSizeFromBacking:NSMakeSize(640, 480)];
    printf("window at scale %.0f, 300 x 200 are %.0f x %.0f, its view has %.0f x %.0f pixels, 640 x 480 pixels are %.0f x %.0f\n", [window backingScaleFactor],
           w.size.width, w.size.height, v.size.width, v.size.height, s.width, s.height);
    CGDisplaySetDisplayMode(display, desktop, NULL);
    CGDisplayRelease(display);
    tell("back");
    CFRelease(modes);
    [pool release];
    return 0;
}
