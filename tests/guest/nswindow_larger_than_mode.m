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

/* A window of the desktop's size on the smaller screen of a mode: the screen shows its lower left part, point for point. */
static NSWindow *window;

static void show(const char *what)
{
    NSRect f = [window frame], b = [[window contentView] bounds];
    CGWarpMouseCursorPosition(CGPointMake(20, 50));
    NSPoint p = [NSEvent mouseLocation], base = [window convertScreenToBase:p];
    NSRect r = [window convertRectFromScreen:NSMakeRect(p.x, p.y, 10, 5)];
    printf("%s: frame %.0f,%.0f %.0fx%.0f, view %.0fx%.0f, pointer at %.0f,%.0f, in the window %.0f,%.0f, 10x5 there %.0fx%.0f\n", what, f.origin.x, f.origin.y,
           f.size.width, f.size.height, b.size.width, b.size.height, p.x, p.y, base.x, base.y, r.size.width, r.size.height);
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    CGDirectDisplayID display = CGMainDisplayID();
    CFDictionaryRef desktop = CGDisplayCurrentMode(display);
    CGCaptureAllDisplays();
    CGDisplaySwitchToMode(display, CGDisplayBestModeForParameters(display, 32, 800, 600, NULL));
    window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 800, 600) styleMask:NSWindowStyleMaskBorderless
                                           backing:NSBackingStoreBuffered defer:NO];
    [window orderFront:nil];
    show("as large");
    [window setFrame:NSMakeRect(0, 0, 2560, 1440) display:NO];
    show("larger");
    [window setFrame:NSMakeRect(-100, -50, 1000, 700) display:NO];
    show("over all edges");
    [window setFrame:NSMakeRect(0, 0, 800, 600) display:NO];
    show("as large again");
    CGDisplaySwitchToMode(display, desktop);
    CGReleaseAllDisplays();
    [window release];
    [pool release];
    return 0;
}
