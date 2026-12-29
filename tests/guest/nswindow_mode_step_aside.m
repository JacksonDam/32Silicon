// A window above the others that fills the screen of the mode the program switched to makes room while another program is in front.
#import <Foundation/Foundation.h>
#if !__OBJC2__
@class NSExtensionContext;
@interface NSItemProvider : NSObject
@end
#endif
#import <AppKit/AppKit.h>
#include <stdio.h>

extern CFDictionaryRef CGDisplayCurrentMode(CGDirectDisplayID display);
extern CFDictionaryRef CGDisplayBestModeForParameters(CGDirectDisplayID display, size_t depth, size_t width, size_t height, boolean_t *exact);
extern CGError CGDisplaySwitchToMode(CGDirectDisplayID display, CFDictionaryRef mode);

static NSWindow *full, *small;

static NSWindow *window(NSRect frame)
{
    NSWindow *w = [[NSWindow alloc] initWithContentRect:frame styleMask:NSBorderlessWindowMask backing:NSBackingStoreBuffered defer:NO];
    [w setReleasedWhenClosed:NO];
    [w setLevel:NSFloatingWindowLevel];
    [w orderFront:nil];
    return w;
}

static void active(BOOL yes)
{
    [[NSNotificationCenter defaultCenter] postNotificationName:yes ? NSApplicationDidBecomeActiveNotification : NSApplicationDidResignActiveNotification
                                                        object:NSApp];
}

static void tell(const char *when) { printf("%s: full %d, small %d\n", when, (int)[full level], (int)[small level]); }

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    CGDirectDisplayID display = CGMainDisplayID();
    CFDictionaryRef desktop = CGDisplayCurrentMode(display);
    CGDisplaySwitchToMode(display, CGDisplayBestModeForParameters(display, 32, 800, 600, NULL));
    full = window(NSMakeRect(0, 0, 800, 600));
    small = window(NSMakeRect(10, 10, 100, 100));
    tell("switched");
    active(NO);
    tell("another program in front");
    active(YES);
    tell("back in front");
    active(NO);
    [full setLevel:NSStatusWindowLevel];
    active(YES);
    tell("level set meanwhile");
    active(NO);
    [full setLevel:NSNormalWindowLevel];
    active(YES);
    tell("left full screen meanwhile");
    [full setLevel:NSStatusWindowLevel];
    CGDisplaySwitchToMode(display, desktop);
    active(NO);
    tell("mode switched back, another program in front");
    [full orderOut:nil];
    [small orderOut:nil];
    [full release];
    [small release];
    [pool release];
    return 0;
}
