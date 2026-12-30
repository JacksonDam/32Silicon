// sdk: 10.6
#import <AppKit/AppKit.h>
#include <stdio.h>

/* A mode that a program switches to has one pixel a point, and a window that fills it has the mode's size in pixels, whatever the real display's shape is. */
@interface NSView (Lion)
- (NSRect)convertRectToBacking:(NSRect)r;
- (NSRect)convertRectFromBacking:(NSRect)r;
@end

static int differs(NSRect r, double w, double h) { return r.origin.x || r.origin.y || r.size.width != w || r.size.height != h; }

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    CGDirectDisplayID display = CGMainDisplayID();
    CFDictionaryRef desktop = CGDisplayCurrentMode(display);
    static const int sizes[][2] = {{640, 480}, {800, 600}, {1024, 640}, {1024, 768}, {1152, 864}, {1280, 720}, {1280, 800}, {1280, 960}, {1280, 1024}, {1344, 840},
                                   {1366, 768}, {1440, 900}, {1600, 900}, {1600, 1000}, {1600, 1200}, {1680, 1050}, {1920, 1080}, {1920, 1200}, {2560, 1440}, {2560, 1600}};
    int wrong = 0, n = sizeof(sizes) / sizeof(sizes[0]);
    CGDisplayCapture(display);
    for (int k = 0; k < n; ++k) {
        double w = sizes[k][0], h = sizes[k][1];
        CGDisplaySwitchToMode(display, CGDisplayBestModeForParameters(display, 32, sizes[k][0], sizes[k][1], NULL));
        NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, w, h) styleMask:NSBorderlessWindowMask backing:NSBackingStoreBuffered defer:NO];
        [window setReleasedWhenClosed:NO];
        [window orderFront:nil];
        NSView *view = [window contentView];
        NSRect all = NSMakeRect(0, 0, w, h), bounds = [view bounds], pixels = [view convertRectToBacking:bounds], base = [view convertRect:bounds toView:nil];
        NSRect back = [view convertRectFromBacking:all], from = [view convertRect:all fromView:nil];
        if (differs(bounds, w, h) || differs(pixels, w, h) || differs(base, w, h) || differs(back, w, h) || differs(from, w, h)) {
            ++wrong;
            printf("%.0fx%.0f: bounds %.3fx%.3f, %.3fx%.3f pixels and back %.3fx%.3f, in the window %.3fx%.3f and back %.3fx%.3f\n", w, h, bounds.size.width, bounds.size.height,
                   pixels.size.width, pixels.size.height, back.size.width, back.size.height, base.size.width, base.size.height, from.size.width, from.size.height);
        }
        [window orderOut:nil];
        [window release];
    }
    printf("%d modes, %d with another size\n", n, wrong);
    CGDisplaySwitchToMode(display, desktop);
    CGDisplayRelease(display);
    [pool release];
    return 0;
}
