// sdk: 10.6
#import <AppKit/AppKit.h>
#include <stdio.h>

/* A window keeps its distance from the top of the display, so one that was put in the top left corner fills the smaller mode of its size. */
static void tell(const char *when, NSWindow *window)
{
    NSRect f = [window frame];
    printf("%s: %.0f,%.0f %.0fx%.0f\n", when, f.origin.x, f.origin.y, f.size.width, f.size.height);
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    CGDirectDisplayID display = CGMainDisplayID();
    CFDictionaryRef desktop = CGDisplayCurrentMode(display);
    NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 1024, 768) styleMask:NSBorderlessWindowMask backing:NSBackingStoreBuffered defer:NO];
    [window setReleasedWhenClosed:NO];
    [window setFrameTopLeftPoint:NSMakePoint(0, CGDisplayPixelsHigh(display))];
    [window orderFront:nil];
    CGDisplayCapture(display);
    CGDisplaySwitchToMode(display, CGDisplayBestModeForParameters(display, 32, 1024, 768, NULL));
    tell("1024x768", window);
    NSPoint p = [window convertBaseToScreen:NSMakePoint(10, 20)];
    printf("a point of it %.0f,%.0f\n", p.x, p.y);
    CGDisplaySwitchToMode(display, desktop);
    CGDisplayRelease(display);
    [window orderOut:nil];
    [pool release];
    return 0;
}
