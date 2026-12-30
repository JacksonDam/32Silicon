// sdk: 10.6
// A program takes the content view out of its full screen window, as one does that goes back to a window, and switches the display's mode again.
#import <AppKit/AppKit.h>
#include <stdio.h>

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    CFDictionaryRef before = CGDisplayCurrentMode(kCGDirectMainDisplay), mode = CGDisplayBestModeForParameters(kCGDirectMainDisplay, 32, 800, 600, NULL);
    CGDisplaySwitchToMode(kCGDirectMainDisplay, mode);
    NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 800, 600) styleMask:NSBorderlessWindowMask
                                                     backing:NSBackingStoreBuffered defer:NO];
    [[window contentView] removeFromSuperview];
    CGDisplaySwitchToMode(kCGDirectMainDisplay, before);
    CGDisplaySwitchToMode(kCGDirectMainDisplay, mode);
    printf("mode %dx%d, window %.0fx%.0f\n", (int)CGDisplayPixelsWide(kCGDirectMainDisplay), (int)CGDisplayPixelsHigh(kCGDirectMainDisplay),
           [window frame].size.width, [window frame].size.height);
    CGDisplaySwitchToMode(kCGDirectMainDisplay, before);
    [pool drain];
    return 0;
}
