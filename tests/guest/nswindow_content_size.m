// sdk: 10.6
// framework: Cocoa
#import <Cocoa/Cocoa.h>
#include <stdio.h>

static void show(const char *what, NSWindow *window, NSRect before)
{
    NSRect now = [window frame];
    printf("%s: left %s, bottom %s, top %s\n", what, NSMinX(now) == NSMinX(before) ? "stays" : "moves", NSMinY(now) == NSMinY(before) ? "stays" : "moves",
           NSMaxY(now) == NSMaxY(before) ? "stays" : "moves");
}

int main(void)
{
    [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    static const struct { const char *name; NSUInteger style; } kinds[] = {{"without a title bar", NSBorderlessWindowMask},
        {"titled", NSTitledWindowMask}, {"titled, resizable", NSTitledWindowMask | NSClosableWindowMask | NSMiniaturizableWindowMask | NSResizableWindowMask}};
    for (int k = 0; k < 3; ++k) for (int shown = 0; shown < 2; ++shown) {
        NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(100, 200, 320, 240) styleMask:kinds[k].style backing:NSBackingStoreBuffered defer:!shown];
        if (shown) [window orderFront:nil];
        printf("%s%s\n", kinds[k].name, shown ? ", on the screen" : "");
        [window setFrameOrigin:NSMakePoint(150, 180)];
        NSRect before = [window frame];
        [window setContentSize:NSMakeSize(400, 300)];
        show("  larger", window, before);
        before = [window frame];
        [window setContentSize:NSMakeSize(200, 100)];
        show("  smaller", window, before);
        [window orderOut:nil];
    }
    NSRect visible = [[NSScreen mainScreen] visibleFrame];
    for (int shown = 0; shown < 2; ++shown) {
        NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(100, 200, 320, 240) styleMask:NSTitledWindowMask backing:NSBackingStoreBuffered defer:!shown];
        if (shown) [window orderFront:nil];
        [window setFrameTopLeftPoint:NSMakePoint(150, NSMaxY(visible))];
        NSRect before = [window frame];
        [window setContentSize:NSMakeSize(400, 300)];
        printf("at the top of the screen%s: title bar %s\n", shown ? ", on the screen" : "", NSMaxY([window frame]) > NSMaxY(visible) ? "above it" : "below the menu bar");
        show("  larger", window, before);
        [window orderOut:nil];
    }
    return 0;
}
