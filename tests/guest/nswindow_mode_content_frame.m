// sdk: 10.6
#import <AppKit/AppKit.h>
#include <stdio.h>

@interface NSView (Lion)
- (NSRect)convertRectToBacking:(NSRect)r;
@end

/* The content view of a window that fills a switched mode keeps the mode's size when the program sets it once more. */
static void tell(const char *when, NSView *view)
{
    NSRect f = [view frame], b = [view bounds];
    NSPoint p = [view convertPoint:NSMakePoint(200, 100) toView:nil];
    printf("%s: frame %.0f,%.0f %.0fx%.0f bounds %.0f,%.0f %.0fx%.0f, 200,100 in the window %.0f,%.0f\n", when, f.origin.x, f.origin.y, f.size.width, f.size.height,
           b.origin.x, b.origin.y, b.size.width, b.size.height, p.x, p.y);
}

static NSWindow *window(double w, double h)
{
    NSWindow *n = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, w, h) styleMask:NSBorderlessWindowMask backing:NSBackingStoreBuffered defer:NO];
    [n setReleasedWhenClosed:NO];
    [n setContentView:[[[NSView alloc] initWithFrame:NSMakeRect(0, 0, w, h)] autorelease]];
    [n orderFront:nil];
    return n;
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    CGDirectDisplayID display = CGMainDisplayID();
    CFDictionaryRef desktop = CGDisplayCurrentMode(display);
    CGDisplaySwitchToMode(display, CGDisplayBestModeForParameters(display, 32, 1024, 768, NULL));
    NSWindow *w = window(1024, 768);
    NSView *view = [w contentView];
    tell("shown", view);
    [view setFrame:NSMakeRect(0, 0, 1024, 768)];
    tell("setFrame:", view);
    [view setFrame:[view convertRectToBacking:NSMakeRect(0, 0, 1024, 768)]];
    tell("setFrame: in pixels", view);
    [view setFrameSize:NSMakeSize(1024, 768)];
    tell("setFrameSize:", view);
    [view setFrameOrigin:NSZeroPoint];
    tell("setFrameOrigin:", view);
    CGDisplaySwitchToMode(display, desktop);
    tell("the old mode", view);
    [w orderOut:nil];
    [pool drain];
    return 0;
}
