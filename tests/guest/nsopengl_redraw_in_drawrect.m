#import <Foundation/Foundation.h>
#if !__OBJC2__
@class NSExtensionContext;
@interface NSItemProvider : NSObject
@end
#endif
#import <AppKit/AppKit.h>
#include <stdio.h>
#include <stdlib.h>

/* An OpenGL view that asks for its next picture while it draws one goes on for ever, and leaves the program its events and timers. */
static int draws, ticks, limit;

static void drawn(NSView *view)
{
    if (++draws > limit) {
        printf("draws without end\n");
        exit(1);
    }
    [view setNeedsDisplay:YES];
}

@interface OpenGL : NSOpenGLView
@end
@implementation OpenGL
- (void)drawRect:(NSRect)rect { drawn(self); }
@end

@interface Part : NSOpenGLView
@end
@implementation Part
- (void)drawRect:(NSRect)rect
{
    drawn([self superview]);
    [self setNeedsDisplayInRect:NSMakeRect(0, 0, 10, 10)];
}
@end

@interface Clock : NSObject
@end
@implementation Clock
+ (void)tick:(NSTimer *)timer { ++ticks; }
@end

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    [NSTimer scheduledTimerWithTimeInterval:0.02 target:[Clock class] selector:@selector(tick:) userInfo:nil repeats:YES];
    Class kinds[] = {[OpenGL class], [Part class]};
    for (int k = 0; k < 2; ++k) {
        NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(100, 100, 320, 200) styleMask:NSTitledWindowMask
                                                         backing:NSBackingStoreBuffered defer:NO];
        [window setReleasedWhenClosed:NO];
        NSView *view = [[[kinds[k] alloc] initWithFrame:NSMakeRect(0, 0, 320, 200)] autorelease];
        [[window contentView] addSubview:view];
        draws = ticks = 0;
        limit = 20000;
        [window orderFront:nil];
        for (int n = 0; n < 200 && (draws < 5 || ticks < 5); ++n)
            [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.05]];
        printf("%s: %s, %s\n", object_getClassName((id)kinds[k]), draws >= 5 ? "draws again and again" : "hardly draws",
               ticks >= 5 ? "timers run" : "timers wait");
        fflush(stdout);
        [view removeFromSuperview];
        [window orderOut:nil];
        [window release];
    }
    [pool drain];
    return 0;
}
