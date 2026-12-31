// sdk: 10.6
#import <AppKit/AppKit.h>
#include <OpenGL/gl.h>
#include <stdio.h>

/* A window in full screen gets the size of a display mode that is switched to, before it goes there or after. */
@interface NSWindow (Lion)
- (void)toggleFullScreen:(id)sender;
@end

static NSOpenGLContext *context;
static int entered, left;

@interface Watcher : NSObject
@end
@implementation Watcher
- (void)entered:(NSNotification *)note { entered = 1; }
- (void)left:(NSNotification *)note { left = 1; }
@end

static void wait_for(int *what)
{
    for (int k = 0; k < 300 && !*what; ++k) {
        NSEvent *e = [NSApp nextEventMatchingMask:NSAnyEventMask untilDate:[NSDate dateWithTimeIntervalSinceNow:0.02] inMode:NSDefaultRunLoopMode dequeue:YES];
        if (e) [NSApp sendEvent:e];
    }
    *what = 0;
}

static int drawn(int x, int y)
{
    unsigned char p[4] = {0, 0, 0, 0};
    glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
    return p[0] == 255 && p[1] == 0;
}

static void tell(const char *when, NSWindow *window)
{
    NSRect f = [window frame], b = [[window contentView] bounds], s = [[NSScreen mainScreen] frame];
    [context update];
    glClearColor(1, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    printf("%s: %.0f,%.0f %.0fx%.0f, view %.0fx%.0f, screen %.0fx%.0f, drawn %d %d\n", when, f.origin.x, f.origin.y, f.size.width, f.size.height,
           b.size.width, b.size.height, s.size.width, s.size.height, drawn(1, 1), drawn(s.size.width - 2, s.size.height - 2));
}

static void switch_to(int w, int h)
{
    CGDirectDisplayID display = CGMainDisplayID();
    CGDisplaySwitchToMode(display, CGDisplayBestModeForParameters(display, 32, w, h, NULL));
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    CFDictionaryRef desktop = CGDisplayCurrentMode(CGMainDisplayID());
    NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(100, 100, 640, 400) styleMask:NSTitledWindowMask | NSResizableWindowMask
                                                     backing:NSBackingStoreBuffered defer:NO];
    [window setReleasedWhenClosed:NO];
    [window setCollectionBehavior:1 << 7];
    NSOpenGLPixelFormatAttribute attributes[] = {NSOpenGLPFADoubleBuffer, NSOpenGLPFAColorSize, 24, 0};
    context = [[NSOpenGLContext alloc] initWithFormat:[[[NSOpenGLPixelFormat alloc] initWithAttributes:attributes] autorelease] shareContext:nil];
    [window makeKeyAndOrderFront:nil];
    [context setView:[window contentView]];
    [context makeCurrentContext];
    Watcher *watcher = [[Watcher alloc] init];
    [[NSNotificationCenter defaultCenter] addObserver:watcher selector:@selector(entered:) name:@"NSWindowDidEnterFullScreenNotification" object:window];
    [[NSNotificationCenter defaultCenter] addObserver:watcher selector:@selector(left:) name:@"NSWindowDidExitFullScreenNotification" object:window];
    NSRect before = [window frame];

    [window toggleFullScreen:nil];
    wait_for(&entered);
    switch_to(1024, 768);
    tell("full screen, then a mode", window);
    switch_to(800, 600);
    tell("another mode", window);
    [window toggleFullScreen:nil];
    wait_for(&left);
    printf("the old frame %d\n", NSEqualRects(before, [window frame]));

    switch_to(1024, 768);
    [window toggleFullScreen:nil];
    wait_for(&entered);
    tell("a mode, then full screen", window);
    [window toggleFullScreen:nil];
    wait_for(&left);
    printf("the old frame %d\n", NSEqualRects(before, [window frame]));

    [window toggleFullScreen:nil];
    wait_for(&entered);
    [window setFrame:NSMakeRect(0, 0, 1024, 768) display:YES];
    tell("its frame set", window);

    CGDisplaySwitchToMode(CGMainDisplayID(), desktop);
    [NSOpenGLContext clearCurrentContext];
    [context clearDrawable];
    [window orderOut:nil];
    [pool drain];
    return 0;
}
