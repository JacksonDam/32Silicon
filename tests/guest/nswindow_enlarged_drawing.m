#import <Foundation/Foundation.h>
#if !__OBJC2__
@class NSExtensionContext;
@interface NSItemProvider : NSObject
@end
#endif
#import <AppKit/AppKit.h>
#include <stdio.h>
#include "qt_decls.h"
extern CGrafPtr GetWindowPort(void *window);
extern void QDFlushPortBuffer(CGrafPtr port, RgnHandle region);
extern void GetPort(CGrafPtr *port);
extern void SetPort(CGrafPtr port);
extern CFDictionaryRef CGDisplayCurrentMode(CGDirectDisplayID);
extern CFDictionaryRef CGDisplayBestModeForParameters(CGDirectDisplayID, size_t, size_t, size_t, boolean_t *);
extern CGError CGDisplaySwitchToMode(CGDirectDisplayID, CFDictionaryRef);

/* A window that fills the screen of the mode the program switched to is shown larger. What the program paints straight into it,
   with QuickDraw or between lockFocus and unlockFocus, fills it all the same, and the port has the size the program knows. */

static NSWindow *window;
static void settle(void) { [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.2]]; }
/* What the window shows; x across and y down from the top left of its content. */
static void seen(const char *what, float x, float y)
{
    settle();
    NSView *all = [window contentView];
    [all lockFocus];
    NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithFocusedViewRect:NSMakeRect(x, [all bounds].size.height - y - 4, 4, 4)];
    [all unlockFocus];
    NSColor *c = [[rep colorAtX:1 y:1] colorUsingColorSpaceName:NSDeviceRGBColorSpace];
    printf("%s: %s%s%s\n", what, [c redComponent] > .6 ? "red " : "", [c greenComponent] > .6 ? "green " : "",
           [c blueComponent] > .6 ? "blue" : "");
    [rep release];
}

static void paint(int red, int green, int top, int left, int bottom, int right)
{
    RGBColor color = {red ? 0xffff : 0, green ? 0xffff : 0, 0};
    Rect r = {top, left, bottom, right};
    RGBForeColor(&color);
    PaintRect(&r);
}
static void port_size(const char *what, CGrafPtr port)
{
    Rect b;
    GetPortBounds(port, &b);
    printf("%s: port %d,%d to %d,%d\n", what, b.left, b.top, b.right, b.bottom);
}

/* All of the 800x600 screen red, its bottom right corner green */
static void picture(CGrafPtr port)
{
    CGrafPtr old;
    GetPort(&old);
    SetPort(port);
    paint(1, 0, 0, 0, 600, 800);
    paint(0, 1, 500, 700, 600, 800);
    SetPort(old);
    QDFlushPortBuffer(port, NULL);
}

@interface Blue : NSView
@end
@implementation Blue
- (void)drawRect:(NSRect)r
{
    (void)r;
    [[NSColor colorWithDeviceRed:0 green:0 blue:1 alpha:1] set];
    NSRectFill([self bounds]);
}
@end

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    CGDirectDisplayID display = CGMainDisplayID();
    CFDictionaryRef desktop = CGDisplayCurrentMode(display);
    window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 800, 600) styleMask:NSBorderlessWindowMask
                                           backing:NSBackingStoreBuffered defer:NO];
    [window setReleasedWhenClosed:NO];
    Blue *view = [[Blue alloc] initWithFrame:NSMakeRect(600, 100, 100, 100)]; /* 400 to 500 from the top */
    [[window contentView] addSubview:view];
    [window makeKeyAndOrderFront:nil];
    [window display];
    seen("the view", 650, 450);

    CGrafPtr port = GetWindowPort([window windowRef]);
    port_size("not switched", port);
    picture(port);
    CGDisplaySwitchToMode(display, CGDisplayBestModeForParameters(display, 32, 800, 600, NULL));
    seen("painted before, middle", 400, 300);
    seen("painted before, bottom right", 780, 580);
    port_size("switched", port);
    picture(port);
    seen("top left", 10, 10);
    seen("middle", 400, 300);
    seen("bottom right", 780, 580);

    [view lockFocus];
    [[NSColor colorWithDeviceRed:0 green:1 blue:0 alpha:1] set];
    NSRectFill(NSMakeRect(0, 0, 50, 100));
    [view unlockFocus];
    seen("lockFocus, painted half", 620, 450);
    seen("lockFocus, other half", 680, 450);
    seen("left of the view", 590, 450);
    seen("below the view", 620, 510);

    [view setNeedsDisplay:YES];
    seen("the view drew again", 620, 450);
    seen("left of it stays", 590, 450);
    seen("below it stays", 620, 510);

    CGDisplaySwitchToMode(display, desktop);
    settle();
    port_size("switched back", port);
    picture(port);
    seen("top left", 10, 10);
    seen("bottom right", 780, 580);

    [window orderOut:nil];
    [view release];
    [window release];

    /* one with a title bar, which lies above the screen */
    CGDisplaySwitchToMode(display, CGDisplayBestModeForParameters(display, 32, 800, 600, NULL));
    window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 800, 600) styleMask:NSTitledWindowMask
                                           backing:NSBackingStoreBuffered defer:NO];
    [window setReleasedWhenClosed:NO];
    [window makeKeyAndOrderFront:nil];
    picture(GetWindowPort([window windowRef]));
    seen("title bar, top left", 10, 10);
    seen("title bar, middle", 400, 300);
    seen("title bar, bottom right", 780, 580);
    [window orderOut:nil];
    [window release];
    [pool release];
    return 0;
}
