// The main screen is the one of the window with the keyboard focus. While the program has the display's mode switched, it is
// that display. The window here is on no screen, as it is never shown in a headless run.
#import <Foundation/Foundation.h>
#if !__OBJC2__
@class NSExtensionContext;
@interface NSItemProvider : NSObject
@end
#endif
#import <AppKit/AppKit.h>
#include <stdio.h>

extern CFDictionaryRef CGDisplayBestModeForParameters(CGDirectDisplayID display, size_t depth, size_t width, size_t height, boolean_t *exact);
extern CGError CGDisplaySwitchToMode(CGDirectDisplayID display, CFDictionaryRef mode);

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(10, 10, 200, 100) styleMask:NSBorderlessWindowMask
                                                     backing:NSBackingStoreBuffered defer:NO];
    [window setReleasedWhenClosed:NO];
    [window makeKeyAndOrderFront:nil];
    CGDirectDisplayID display = CGMainDisplayID();
    CGDisplaySwitchToMode(display, CGDisplayBestModeForParameters(display, 32, 800, 600, NULL));
    NSScreen *screen = [NSScreen mainScreen];
    NSRect f = screen ? [screen frame] : NSZeroRect;
    printf("the display's %d, %.0fx%.0f\n", [screen isEqual:[[NSScreen screens] objectAtIndex:0]], f.size.width, f.size.height);
    [window orderOut:nil];
    [window release];
    [pool release];
    return 0;
}
