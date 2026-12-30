// sdk: 10.6
#import <AppKit/AppKit.h>
#include <stdio.h>
#include "real_mouse.h"

/* Clicks in a window that is larger than the display mode and does not start at 0,0. Beside the picture they are at its edge: a pointer cannot leave the display. */
static int clicked;

@interface View : NSView
@end
@implementation View
- (void)mouseDown:(NSEvent *)e
{
    NSPoint p = [e locationInWindow], v = [self convertPoint:p fromView:nil], on = [[e window] convertBaseToScreen:p];
    printf("in the window %.0f,%.0f, in the view %.0f,%.0f, on the screen %.0f,%.0f\n", p.x, p.y, v.x, v.y, on.x, on.y);
    clicked = 1;
}
@end

static void click(double x, double y)
{
    const RealMouse steps[] = {{kCGEventLeftMouseDown, x, y}, {kCGEventLeftMouseUp, x, y}};
    printf("click at %.0f,%.0f from the top left: ", x, y);
    clicked = 0;
    real_mouse(2, steps);
    for (int k = 0; k < 200 && (!clicked || k < 5); ++k) {
        NSEvent *e = [NSApp nextEventMatchingMask:NSAnyEventMask untilDate:[NSDate dateWithTimeIntervalSinceNow:0.03] inMode:NSDefaultRunLoopMode dequeue:YES];
        if (e) [NSApp sendEvent:e];
    }
    if (!clicked) printf("lost\n");
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    [NSApp finishLaunching];
    CGDirectDisplayID display = CGMainDisplayID();
    CFDictionaryRef desktop = CGDisplayCurrentMode(display);
    CGDisplayCapture(display);
    CGDisplaySwitchToMode(display, CGDisplayBestModeForParameters(display, 32, 800, 600, NULL));
    NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 800, 600) styleMask:NSBorderlessWindowMask backing:NSBackingStoreBuffered defer:NO];
    [window setContentView:[[[View alloc] init] autorelease]];
    [window makeKeyAndOrderFront:nil];
    static const NSRect frames[] = {{{0, 0}, {800, 600}}, {{-100, -50}, {1000, 700}}, {{0, -300}, {900, 900}}};
    static const int points[][2] = {{20, 550}, {790, 10}, {400, 300}, {400, 40}, {-30, 300}, {830, 300}};
    for (int k = 0; k < 3; ++k) {
        NSRect f = frames[k];
        [window setFrame:f display:NO];
        printf("window at %.0f,%.0f of %.0fx%.0f\n", f.origin.x, f.origin.y, f.size.width, f.size.height);
        for (int j = 0; j < 6; ++j) click(points[j][0], points[j][1]);
    }
    CGDisplaySwitchToMode(display, desktop);
    CGReleaseAllDisplays();
    [pool release];
    return 0;
}
