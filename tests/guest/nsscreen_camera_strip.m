// sdk: 10.6
#import <AppKit/AppKit.h>
#include <Carbon/Carbon.h>
#include <stdio.h>

/* No display of the time had a camera in its picture: a program's display is the part below it, and all ways to ask for its size agree. */
static int number(CFDictionaryRef mode, CFStringRef key)
{
    int value = 0;
    CFNumberGetValue(CFDictionaryGetValue(mode, key), kCFNumberIntType, &value);
    return value;
}

static void tell(const char *when)
{
    CGDirectDisplayID display = CGMainDisplayID();
    CGRect bounds = CGDisplayBounds(display);
    NSRect screen = [[[NSScreen screens] objectAtIndex:0] frame], visible = [[NSScreen mainScreen] visibleFrame];
    NSSize device = [[[[NSScreen mainScreen] deviceDescription] objectForKey:NSDeviceSize] sizeValue];
    CGDisplayModeRef mode = CGDisplayCopyDisplayMode(display);
    CFDictionaryRef old = CGDisplayCurrentMode(display);
    Rect gd = (*GetMainDevice())->gdRect, room;
    GetAvailableWindowPositioningBounds(GetMainDevice(), &room);
    printf("%s: bounds %.0f,%.0f %.0fx%.0f, pixels %dx%d, mode %dx%d, dictionary %dx%d, device %d,%d %dx%d\n", when, bounds.origin.x, bounds.origin.y,
           bounds.size.width, bounds.size.height, (int)CGDisplayPixelsWide(display), (int)CGDisplayPixelsHigh(display), (int)CGDisplayModeGetWidth(mode),
           (int)CGDisplayModeGetHeight(mode), number(old, kCGDisplayWidth), number(old, kCGDisplayHeight), gd.left, gd.top, gd.right, gd.bottom);
    printf("  screen %.0f,%.0f %.0fx%.0f, its device size %.0fx%.0f, visible part inside %d, room for windows inside %d\n", screen.origin.x, screen.origin.y,
           screen.size.width, screen.size.height, device.width, device.height, NSContainsRect(screen, visible), room.top >= 0 && room.bottom <= gd.bottom);
    CGDisplayModeRelease(mode);
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    CGDirectDisplayID display = CGMainDisplayID();
    CFDictionaryRef desktop = CGDisplayCurrentMode(display);
    tell("desktop");
    int listed = 0, higher = 0;
    CFArrayRef modes = CGDisplayAvailableModes(display);
    for (CFIndex k = 0; k < CFArrayGetCount(modes); ++k) {
        int w = number(CFArrayGetValueAtIndex(modes, k), kCGDisplayWidth), h = number(CFArrayGetValueAtIndex(modes, k), kCGDisplayHeight);
        listed |= w == 1670 && h == 1040;
        higher |= w == 1670 && h != 1040;
    }
    printf("listed %d, with the camera's place %d\n", listed, higher);
    CGDisplayCapture(display);
    CGDisplaySwitchToMode(display, CGDisplayBestModeForParameters(display, 32, 1024, 768, NULL));
    tell("switched");
    CGDisplaySwitchToMode(display, desktop);
    CGDisplayRelease(display);
    tell("back");
    NSView *view = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 100, 100)];
    [view enterFullScreenMode:[NSScreen mainScreen] withOptions:nil];
    printf("full screen view %.0fx%.0f\n", [view frame].size.width, [view frame].size.height);
    [view exitFullScreenModeWithOptions:nil];
    [pool release];
    return 0;
}
