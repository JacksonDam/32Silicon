#import <Foundation/Foundation.h>
#if !__OBJC2__
@class NSExtensionContext;
@interface NSItemProvider : NSObject
@end
#endif
#import <AppKit/AppKit.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

/* A thread posts events faster than the program handles them. They come one after the other, in their order, and the program's
   timers run. */
static NSView *view;
static int events, draws, ticks, last = -1, disorder;

@interface View : NSView
@end
@implementation View
- (void)drawRect:(NSRect)rect
{
    ++draws;
    usleep(6000);
}
@end

@interface Game : NSApplication
@end
@implementation Game
- (void)tick:(NSTimer *)timer { ++ticks; }
- (void)sendEvent:(NSEvent *)event
{
    if ([event type] != NSApplicationDefined || [event subtype] != 7) {
        [super sendEvent:event];
        return;
    }
    if ([event data1] <= last) ++disorder;
    last = [event data1];
    [view setNeedsDisplay:YES];
    if (++events < 3000) return;
    printf("%d events, %s, %s, %s\n", events, disorder ? "out of order" : "in order", draws >= 10 ? "drawn again and again" : "hardly drawn",
           ticks >= 5 ? "timers run" : "timers wait");
    fflush(stdout);
    _exit(0);
}
@end

static void *post(void *unused)
{
    for (int n = 0;; ++n) {
        NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
        [NSApp postEvent:[NSEvent otherEventWithType:NSApplicationDefined location:NSZeroPoint modifierFlags:0 timestamp:0 windowNumber:0
                                             context:nil subtype:7 data1:n data2:0] atStart:NO];
        [pool drain];
        usleep(300);
    }
    return NULL;
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [Game sharedApplication];
    NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(100, 100, 320, 200) styleMask:NSTitledWindowMask
                                                     backing:NSBackingStoreBuffered defer:NO];
    view = [[View alloc] initWithFrame:NSMakeRect(0, 0, 320, 200)];
    [[window contentView] addSubview:view];
    [window orderFront:nil];
    [NSTimer scheduledTimerWithTimeInterval:0.02 target:NSApp selector:@selector(tick:) userInfo:nil repeats:YES];
    pthread_t thread;
    pthread_create(&thread, NULL, post, NULL);
    [NSApp run];
    [pool drain];
    return 0;
}
