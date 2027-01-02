// sdk: 10.6
#import <AppKit/AppKit.h>
#include <mach/mach_time.h>
#include <stdio.h>

/* A game asks to be in front, shows its window later and then loads for a while without looking at its events. It has to ask
   again with the window: macOS turned the first request down. host_front stands in for macOS, so nothing is on the screen. */
static void turn(double seconds)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSDate *until = [NSDate dateWithTimeIntervalSinceNow:seconds];
    NSEvent *event;
    while ((event = [NSApp nextEventMatchingMask:NSAnyEventMask untilDate:until inMode:NSDefaultRunLoopMode dequeue:YES])) [NSApp sendEvent:event];
    [pool drain];
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    [NSApp activateIgnoringOtherApps:YES];
    [NSApp finishLaunching];
    turn(0.1);
    NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(-20000, -20000, 320, 200) styleMask:NSTitledWindowMask
                                                     backing:NSBackingStoreBuffered defer:NO];
    [window setAlphaValue:0];
    [window makeKeyAndOrderFront:nil];
    printf("loading\n");
    fflush(stdout);
    mach_timebase_info_data_t base;
    mach_timebase_info(&base);
    uint64_t end = mach_absolute_time() + 1000000000ull * base.denom / base.numer;
    while (mach_absolute_time() < end) {}
    printf("loaded\n");
    fflush(stdout);
    turn(0.6);
    [window release];
    [pool drain];
    return 0;
}
