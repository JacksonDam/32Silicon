// sdk: 10.6
#import <Cocoa/Cocoa.h>
#include <stdio.h>
#include <string.h>

/* A program that starts all of itself in prepareOpenGL: a window with settings, an event loop until the player goes on. A Mac
   sends it as the window is ordered in:
     prepareOpenGL < setView: < lockFocusIfCanDraw < displayIfNeeded < orderWindow:relativeTo: */
static char said[200];

static void say(const char *what)
{
    strcat(strcat(said, " "), what);
}

static void after(const char *what)
{
    printf("  %s:%s\n", what, said[0] ? said : " nothing");
    said[0] = 0;
}

enum { PLAIN, CF_LOOP, APP_LOOP, BY_HAND };
static int loop, ready, painted, early, rounds;

@interface Painter : NSView
@end
@implementation Painter
- (void)drawRect:(NSRect)rect { painted = 1; }
@end

static NSOpenGLPixelFormat *format;
static NSView *view;

@interface Inner : NSOpenGLView
@end
@implementation Inner
- (void)prepareOpenGL { say("inner"); }
@end

static NSWindow *window(void)
{
    NSWindow *made = [[NSWindow alloc] initWithContentRect:NSMakeRect(100, 100, 320, 200) styleMask:NSTitledWindowMask
                                                   backing:NSBackingStoreBuffered defer:NO];
    [made setReleasedWhenClosed:NO];
    return made;
}

@interface Canvas : NSOpenGLView
@end
@implementation Canvas
- (void)again:(NSTimer *)timer
{
    [self setNeedsDisplay:YES];
    if (loop != APP_LOOP || (!painted && ++rounds < 100)) return;
    [NSApp stop:nil];
    [NSApp postEvent:[NSEvent otherEventWithType:NSApplicationDefined location:NSZeroPoint modifierFlags:0 timestamp:0
                                    windowNumber:0 context:nil subtype:0 data1:0 data2:0] atStart:YES];
}
- (void)prepareOpenGL
{
    say("prepare");
    if ([NSOpenGLContext currentContext] != [self openGLContext]) say("(not current)");
    if (loop == PLAIN) {
        ready = 1;
        return;
    }
    NSWindow *settings = window();
    [[settings contentView] addSubview:[[[Painter alloc] initWithFrame:NSMakeRect(0, 0, 100, 100)] autorelease]];
    [[settings contentView] addSubview:[[[Inner alloc] initWithFrame:NSMakeRect(100, 0, 100, 100) pixelFormat:format] autorelease]];
    [settings makeKeyAndOrderFront:nil];
    painted = rounds = 0;
    NSTimer *timer = [NSTimer scheduledTimerWithTimeInterval:0.02 target:self selector:@selector(again:) userInfo:nil repeats:YES];
    if (loop == CF_LOOP) {
        while (!painted && ++rounds < 100) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, true);
    } else if (loop == APP_LOOP) {
        [NSApp run];
    } else {
        while (!painted && ++rounds < 100) {
            NSEvent *event = [NSApp nextEventMatchingMask:NSAnyEventMask untilDate:[NSDate dateWithTimeIntervalSinceNow:0.05]
                                                   inMode:NSDefaultRunLoopMode dequeue:YES];
            if (event) [NSApp sendEvent:event];
        }
    }
    say(painted ? "settings-painted" : "settings-empty");
    say([settings isVisible] ? "shown" : "not-shown");
    [timer invalidate];
    [settings orderOut:nil];
    [settings release];
    [[self openGLContext] makeCurrentContext];
    ready = 1;
}
- (void)reshape { say("reshape"); }
- (void)drawRect:(NSRect)rect
{
    if (self != view) return;
    if (!ready) ++early;
    else if (!strstr(said, "draw")) say("draw");
}
@end

static void spin(double seconds)
{
    NSDate *end = [NSDate dateWithTimeIntervalSinceNow:seconds];
    while ([end timeIntervalSinceNow] > 0 && !strstr(said, "draw"))
        [[NSRunLoop currentRunLoop] runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.02]];
}

static NSWindow *shown;

static void begin(const char *name)
{
    printf("%s\n", name);
    shown = window();
    view = [[Canvas alloc] initWithFrame:NSMakeRect(0, 0, 320, 200) pixelFormat:format];
    said[0] = 0;
    ready = early = 0;
}

static void finish(void)
{
    if (!ready) printf("  not ready\n");
    if (early) printf("  drawn before it was ready\n");
    [view release];
    view = nil;
    [shown orderOut:nil];
    [shown release];
    said[0] = 0;
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSOpenGLPixelFormatAttribute attributes[] = {NSOpenGLPFADoubleBuffer, NSOpenGLPFAColorSize, 24, 0};
    [NSApplication sharedApplication];
    format = [[NSOpenGLPixelFormat alloc] initWithAttributes:attributes];

    static const char *const ways[] = {"orderFront:", "makeKeyAndOrderFront:", "orderFrontRegardless", "orderWindow:relativeTo:"};
    for (int k = 0; k < 4; ++k) {
        begin(ways[k]);
        [[shown contentView] addSubview:view];
        after("added");
        if (k == 0) [shown orderFront:nil];
        else if (k == 1) [shown makeKeyAndOrderFront:nil];
        else if (k == 2) [shown orderFrontRegardless];
        else [shown orderWindow:NSWindowAbove relativeTo:0];
        printf("  ready once ordered in: %s\n", ready ? "yes" : "no");
        finish();
    }

    begin("hidden view");
    [view setHidden:YES];
    [[shown contentView] addSubview:view];
    [shown orderFront:nil];
    printf("  ready once ordered in: %s\n", ready ? "yes" : "no");
    [view setHidden:NO];
    spin(3);
    after("shown later");
    finish();

    begin("displayed in a visible window");
    [shown orderFront:nil];
    spin(0.1);
    [[shown contentView] addSubview:view];
    after("added");
    [view display];
    printf("  ready once displayed: %s\n", ready ? "yes" : "no");
    spin(3);
    after("displayed");
    finish();

    static const char *const loops[] = {"", "run loop", "NSApp run", "events by hand"};
    for (loop = CF_LOOP; loop <= BY_HAND; ++loop) {
        begin(loops[loop]);
        [[shown contentView] addSubview:view];
        [shown makeKeyAndOrderFront:nil];
        printf("  ready once ordered in: %s\n", ready ? "yes" : "no");
        spin(3);
        after("ordered in");
        finish();

        begin("in a visible window");
        [shown makeKeyAndOrderFront:nil];
        spin(0.1);
        [[shown contentView] addSubview:view];
        spin(5);
        after("added");
        finish();
    }
    [format release];
    [pool drain];
    return 0;
}
