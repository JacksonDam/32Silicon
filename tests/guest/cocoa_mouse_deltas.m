// sdk: 10.6
#import <Cocoa/Cocoa.h>
#include <stdio.h>

static void post_move(int dx, int dy)
{
    CGEventRef e = CGEventCreateMouseEvent(NULL, kCGEventMouseMoved, CGPointMake(300, 300), kCGMouseButtonLeft);
    CGEventSetIntegerValueField(e, kCGMouseEventDeltaX, dx);
    CGEventSetIntegerValueField(e, kCGMouseEventDeltaY, dy);
    CGEventPost(kCGHIDEventTap, e);
    CFRelease(e);
}

int main(void)
{
    [NSAutoreleasePool new];
    [NSApplication sharedApplication];
    NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(100, 100, 600, 500) styleMask:NSTitledWindowMask
                                                backing:NSBackingStoreBuffered defer:NO];
    [w setAcceptsMouseMovedEvents:YES];
    [w makeKeyAndOrderFront:nil];
    [NSApp finishLaunching];
    NSDate *end = [NSDate dateWithTimeIntervalSinceNow:10];
    int seen = 0;
    while (seen < 2) {
        NSEvent *e = [NSApp nextEventMatchingMask:NSAnyEventMask untilDate:end inMode:NSDefaultRunLoopMode dequeue:YES];
        if (!e) break;
        [NSApp sendEvent:e];
        if ([e type] != NSMouseMoved || (![e deltaX] && ![e deltaY])) continue;
        printf("moved by %g,%g\n", [e deltaX], [e deltaY]);
        if (++seen == 1) post_move(-7, 21);
    }
    return 0;
}
