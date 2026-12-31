// The pointer in a window that is never shown while a full screen context covers the switched display, as SDL 1.2 asks for it.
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

static void show(const char *what, NSWindow *window)
{
    NSPoint p = [NSEvent mouseLocation], base = [window convertScreenToBase:p], back = [window convertBaseToScreen:base];
    printf("%s: pointer %.0f,%.0f, in the window %.0f,%.0f, back %.0f,%.0f\n", what, p.x, p.y, base.x, base.y, back.x, back.y);
    NSRect r = [window convertRectFromScreen:NSMakeRect(p.x, p.y, 10, 5)], s = [window convertRectToScreen:r];
    printf("  rectangle %.0f,%.0f %.0fx%.0f, back %.0f,%.0f %.0fx%.0f\n", r.origin.x, r.origin.y, r.size.width, r.size.height,
           s.origin.x, s.origin.y, s.size.width, s.size.height);
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    CGDirectDisplayID display = CGMainDisplayID();
    CFDictionaryRef desktop = CGDisplayCurrentMode(display);
    CGCaptureAllDisplays();
    CGDisplaySwitchToMode(display, CGDisplayBestModeForParameters(display, 32, 800, 600, NULL));
    NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 800, 600) styleMask:NSWindowStyleMaskBorderless
                                                     backing:NSBackingStoreBuffered defer:YES];
    CGWarpMouseCursorPosition(CGPointMake(20, 50));
    show("top left", window);
    CGWarpMouseCursorPosition(CGPointMake(780, 590));
    show("bottom right", window);
    CGDisplaySwitchToMode(display, desktop);
    CGReleaseAllDisplays();
    [window release];
    [pool release];
    return 0;
}
