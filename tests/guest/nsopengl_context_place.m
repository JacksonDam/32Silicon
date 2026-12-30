// sdk: 10.6
#import <Cocoa/Cocoa.h>
#include <stdio.h>

/* A program gives its view's context to another view, as for a full screen of its making. The view takes it back when it is
   displayed, and displayIfNeeded, displayRect: and orderFront: only display what is marked, lies there or is new. */
static int prepared, number, shown;

@interface Canvas : NSOpenGLView
@end
@implementation Canvas
- (void)prepareOpenGL
{
    ++prepared;
    number = [[self window] windowNumber] > 0;
    shown = [[self window] screen] != nil;
}
- (void)drawRect:(NSRect)rect {}
@end

static void spin(double seconds)
{
    NSDate *end = [NSDate dateWithTimeIntervalSinceNow:seconds];
    while ([end timeIntervalSinceNow] > 0)
        [[NSRunLoop currentRunLoop] runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.02]];
}

static NSWindow *window(BOOL defer)
{
    NSWindow *made = [[NSWindow alloc] initWithContentRect:NSMakeRect(100, 100, 320, 200) styleMask:NSTitledWindowMask
                                                   backing:NSBackingStoreBuffered defer:defer];
    [made setReleasedWhenClosed:NO];
    return made;
}

static NSWindow *first, *second;
static Canvas *view;
static NSView *other;
static NSOpenGLContext *context;

static void after(const char *what)
{
    NSView *now = [context view];
    printf("%s: %s\n", what, now == view ? "the view" : now == other ? "the other view" : now ? "a third view" : "no view");
    spin(0.1);
    [context clearDrawable];
    [context setView:other];
    [first displayIfNeeded];
    spin(0.1);
    if ([context view] != other) printf("  not moved\n");
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSOpenGLPixelFormatAttribute attributes[] = {NSOpenGLPFADoubleBuffer, NSOpenGLPFAColorSize, 24, 0};
    [NSApplication sharedApplication];
    NSOpenGLPixelFormat *format = [[NSOpenGLPixelFormat alloc] initWithAttributes:attributes];
    first = window(YES);
    second = window(NO);
    printf("deferred: %s\n", [first windowNumber] > 0 ? "a number" : "no number");
    view = [[Canvas alloc] initWithFrame:NSMakeRect(0, 0, 160, 200) pixelFormat:format];
    other = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 320, 200)];
    context = [view openGLContext];
    NSView *content = [first contentView];
    NSRect beside = NSMakeRect(200, 0, 50, 50), over = NSMakeRect(100, 0, 100, 50);
    [content addSubview:view];
    [[second contentView] addSubview:other];
    [first orderFront:nil];
    printf("prepareOpenGL: %d, %s, %s\n", prepared, number ? "a number" : "no number", shown ? "a screen" : "no screen");
    spin(0.3);
    [second orderFront:nil];
    after("ordered in");

    printf("nothing marked\n");
    [first displayIfNeeded];
    after("  window displayIfNeeded");
    [content displayIfNeeded];
    after("  content displayIfNeeded");
    [view displayIfNeeded];
    after("  displayIfNeeded");
    [view displayIfNeededInRect:[view bounds]];
    after("  displayIfNeededInRect:");
    [view displayIfNeededIgnoringOpacity];
    after("  displayIfNeededIgnoringOpacity");
    [view displayIfNeededInRectIgnoringOpacity:[view bounds]];
    after("  displayIfNeededInRectIgnoringOpacity:");
    [context clearDrawable];
    [first displayIfNeeded];
    after("  taken off, window displayIfNeeded");
    [first orderOut:nil];
    [first orderFront:nil];
    after("  ordered out and in");
    [first orderOut:nil];
    spin(0.1);
    [first makeKeyAndOrderFront:nil];
    after("  ordered in later");
    [content displayRect:beside];
    after("  displayRect: beside it");
    [content displayRectIgnoringOpacity:beside];
    after("  displayRectIgnoringOpacity: beside it");

    printf("displayed\n");
    [view setNeedsDisplay:YES];
    [first displayIfNeeded];
    after("  marked, window displayIfNeeded");
    [view setNeedsDisplayInRect:NSMakeRect(1, 1, 5, 5)];
    [first displayIfNeeded];
    after("  a part marked, window displayIfNeeded");
    [view setNeedsDisplay:YES];
    [view displayIfNeeded];
    after("  marked, displayIfNeeded");
    [view setNeedsDisplay:YES];
    [content displayIfNeededInRect:over];
    after("  marked, content displayIfNeededInRect:");
    [view setNeedsDisplay:YES];
    spin(0.3);
    after("  marked, run loop");
    [view display];
    after("  display");
    [content displayRect:over];
    after("  content displayRect:");
    [first display];
    after("  window display");
    printf("prepareOpenGL: %d\n", prepared);
    [format release];
    [pool drain];
    return 0;
}
