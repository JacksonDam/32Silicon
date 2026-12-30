#import <Foundation/Foundation.h>
#if !__OBJC2__
@class NSExtensionContext;
@interface NSItemProvider : NSObject
@end
#endif
#import <AppKit/AppKit.h>
#include <pthread.h>
#include <stdio.h>

/* A view that needs to be drawn is drawn before displayIfNeeded returns, also when an OpenGL view asks for both while it draws,
   and when another thread has marked the view. */
static NSView *label;
static int draws, busy, scene;

@interface Label : NSView
@end
@implementation Label
- (void)drawRect:(NSRect)rect { ++draws; }
@end

static void show_marked(const char *when)
{
    int before = draws;
    [label setNeedsDisplay:YES];
    [label displayIfNeeded];
    int all = draws - before;
    before = draws;
    [label setNeedsDisplayInRect:NSMakeRect(0, 0, 10, 10)];
    [label displayIfNeeded];
    printf("%s: drawn %d, a part %d\n", when, all, draws - before);
}

@interface OpenGL : NSOpenGLView
@end
@implementation OpenGL
- (void)drawRect:(NSRect)rect
{
    if (!busy) return;
    busy = 0;
    ++scene;
    show_marked("in drawRect");
}
@end

static void *mark(void *unused)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [label setNeedsDisplay:YES];
    [pool drain];
    return NULL;
}

static void spin(void) { [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.2]]; }

static NSWindow *show(NSView *view)
{
    NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(100, 100, 320, 200) styleMask:NSTitledWindowMask
                                                     backing:NSBackingStoreBuffered defer:NO];
    [[window contentView] addSubview:view];
    [window orderFront:nil];
    return window;
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    label = [[Label alloc] initWithFrame:NSMakeRect(0, 0, 100, 100)];
    OpenGL *view = [[OpenGL alloc] initWithFrame:NSMakeRect(0, 0, 320, 200)];
    show(label);
    NSWindow *window = show(view);
    spin();
    show_marked("outside");

    busy = 1;
    [view setNeedsDisplay:YES];
    spin();
    busy = 1;
    [view display];

    [label removeFromSuperview];
    [[window contentView] addSubview:label];
    spin();
    printf("in one window\n");
    busy = 1;
    [view setNeedsDisplay:YES];
    spin();
    printf("%d times\n", scene);

    draws = 0;
    pthread_t thread;
    pthread_create(&thread, NULL, mark, NULL);
    pthread_join(thread, NULL);
    [label displayIfNeeded];
    printf("marked by a thread: drawn %d\n", draws);
    [pool drain];
    return 0;
}
