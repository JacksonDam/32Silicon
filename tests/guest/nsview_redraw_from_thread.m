#import <Foundation/Foundation.h>
#if !__OBJC2__
@class NSExtensionContext;
@interface NSItemProvider : NSObject
@end
#endif
#import <AppKit/AppKit.h>
#include <CoreVideo/CoreVideo.h>
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

/* Games ask for their next picture from a thread or a display link. Each request is heard while that thread goes on. */
static volatile int running, way, draws;
static float narrow;

@interface View : NSView
@end
@implementation View
- (void)drawRect:(NSRect)rect
{
    if (!running) return;
    ++draws;
    if (rect.size.width < narrow) narrow = rect.size.width;
}
@end

@interface Asking : View
@end
@implementation Asking
- (void)setNeedsDisplay:(BOOL)flag { [super setNeedsDisplay:flag]; }
@end

static View *view;

static void ask(void)
{
    if (way == 1) [view setNeedsDisplayInRect:NSMakeRect(10, 20, 30, 40)];
    else [view setNeedsDisplay:YES];
    if (way == 2) [view displayIfNeeded];
    if (way == 3) [[view window] displayIfNeeded];
}

static void *thread(void *unused)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    while (running) {
        ask();
        usleep(10000);
    }
    [pool drain];
    return unused;
}

static CVReturn linked(CVDisplayLinkRef l, const CVTimeStamp *now, const CVTimeStamp *then, CVOptionFlags in, CVOptionFlags *out, void *data)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    if (running) ask();
    [pool drain];
    return kCVReturnSuccess;
}

static void turn(double seconds) { [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:seconds]]; }

static void run(const char *name, Class kind, int how, int link)
{
    NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(100, 100, 320, 200) styleMask:NSTitledWindowMask
                                                backing:NSBackingStoreBuffered defer:NO];
    view = [[kind alloc] initWithFrame:NSMakeRect(0, 0, 320, 200)];
    [w setReleasedWhenClosed:NO];
    [[w contentView] addSubview:view];
    [w orderFront:nil];
    turn(0.2);
    draws = 0;
    narrow = 320;
    way = how;
    running = 1;
    pthread_t t;
    CVDisplayLinkRef l = NULL;
    if (link) {
        CVDisplayLinkCreateWithActiveCGDisplays(&l);
        CVDisplayLinkSetOutputCallback(l, linked, NULL);
        CVDisplayLinkStart(l);
    } else {
        pthread_create(&t, NULL, thread, NULL);
    }
    for (int k = 0; k < 400 && draws < 5; ++k) turn(0.05);
    int seen = draws;
    running = 0;
    if (link) {
        CVDisplayLinkStop(l);
        CVDisplayLinkRelease(l);
    } else {
        pthread_join(t, NULL);
    }
    printf("%s: %s", name, seen >= 5 ? "drawn again and again" : "hardly drawn");
    if (seen >= 5 && how == 1) printf(", %s of it", narrow < 320 ? "a part" : "all");
    printf("\n");
    turn(0.1);
    [w orderOut:nil];
    [view removeFromSuperview];
    [view release];
    [w release];
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    run("a thread", [View class], 0, 0);
    run("a thread, a part", [View class], 1, 0);
    run("a thread that displays it too", [View class], 2, 0);
    run("a thread that displays the window", [View class], 3, 0);
    run("a view that passes the request on", [Asking class], 0, 0);
    run("a display link", [View class], 0, 1);

    running = 1;
    view = [[View alloc] initWithFrame:NSMakeRect(0, 0, 10, 10)];
    pthread_t t;
    way = 0;
    pthread_create(&t, NULL, thread, NULL);
    usleep(50000);
    running = 0;
    pthread_join(t, NULL);
    [view release];
    turn(0.1);
    printf("a view gone before the main thread looks: fine\n");
    [pool drain];
    return 0;
}
