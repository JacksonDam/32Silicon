// sdk: 10.6
// framework: Cocoa
#import <Cocoa/Cocoa.h>
#include <stdio.h>
#include <unistd.h>

static int take(NSUInteger mask)
{
    int n = 0;
    while ([NSApp nextEventMatchingMask:mask untilDate:[NSDate distantPast] inMode:NSDefaultRunLoopMode dequeue:YES]) ++n;
    return n;
}

static void post(NSEventType type)
{
    NSTimeInterval now = [[NSProcessInfo processInfo] systemUptime];
    NSEvent *event = type == NSKeyDown
        ? [NSEvent keyEventWithType:type location:NSZeroPoint modifierFlags:0 timestamp:now windowNumber:0 context:nil
                         characters:@"a" charactersIgnoringModifiers:@"a" isARepeat:NO keyCode:0]
        : [NSEvent mouseEventWithType:type location:NSZeroPoint modifierFlags:0 timestamp:now windowNumber:0 context:nil
                          eventNumber:0 clickCount:1 pressure:1];
    [NSApp postEvent:event atStart:NO];
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    take(NSAnyEventMask);
    NSUInteger keys = NSKeyDownMask | NSKeyUpMask, buttons = NSRightMouseDownMask | NSRightMouseUpMask;
    int k = 0, b = 0;
    for (int n = 0; n < 20; ++n) {
        post(NSKeyDown);
        usleep(6000);
        take(NSAnyEventMask & ~keys);
        k += take(keys);
        post(NSRightMouseDown);
        usleep(6000);
        take(keys);
        b += take(buttons);
    }
    printf("keys after all other events: %d\nbuttons after keys: %d\n", k, b);
    [pool drain];
    return 0;
}
