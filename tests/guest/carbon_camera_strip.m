// sdk: 10.6
#import <AppKit/AppKit.h>
#include <Carbon/Carbon.h>
#include <dlfcn.h>
#include <math.h>
#include <stdio.h>

/* From the top of the display and from its bottom, the pointer and a window are at the same place. */
static void pointer(const char *when)
{
    double cg = 0, qd = 0;
    int high = (int)CGDisplayPixelsHigh(CGMainDisplayID());
    for (int k = 0; k < 50; ++k) { /* the real one may move between two questions */
        CGEventRef event = CGEventCreate(NULL);
        Point p;
        NSPoint before = [NSEvent mouseLocation];
        cg = CGEventGetLocation(event).y;
        GetGlobalMouse(&p);
        qd = p.v;
        CFRelease(event);
        cg += before.y;
        qd += before.y;
        if (fabs(cg - high) <= 1 && fabs(qd - high) <= 2) break;
        [NSThread sleepForTimeInterval:0.02];
    }
    printf("%s: events %s, Carbon %s\n", when, fabs(cg - high) <= 1 ? "agree" : "differ", fabs(qd - high) <= 2 ? "agrees" : "differs");
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyProhibited];
    CGDirectDisplayID display = CGMainDisplayID();
    pointer("desktop");
    CGDisplayModeRef mode = CGDisplayCopyDisplayMode(display);
    size_t (*wide)(CGDisplayModeRef) = dlsym(RTLD_DEFAULT, "CGDisplayModeGetPixelWidth"), (*high_)(CGDisplayModeRef) = dlsym(RTLD_DEFAULT, "CGDisplayModeGetPixelHeight");
    double across = wide ? (double)wide(mode) / CGDisplayModeGetWidth(mode) : 1, down = high_ ? (double)high_(mode) / CGDisplayModeGetHeight(mode) : 1;
    printf("pixels are square: %d\n", fabs(across - down) < 0.01);
    CGDisplayModeRelease(mode);
    Rect r = {100, 100, 300, 500};
    WindowRef window;
    CreateNewWindow(kOverlayWindowClass, kWindowStandardHandlerAttribute, &r, &window);
    NSWindow *same = [[NSWindow alloc] initWithWindowRef:window];
    NSRect content = [same contentRectForFrameRect:[same frame]];
    int high = (int)CGDisplayPixelsHigh(display);
    printf("window: from the top %.0f, from the left %.0f\n", high - NSMaxY(content), content.origin.x);
    MoveWindow(window, 50, 60, 0);
    content = [same contentRectForFrameRect:[same frame]];
    printf("moved: from the top %.0f, from the left %.0f\n", high - NSMaxY(content), content.origin.x);
    [same setFrameOrigin:NSMakePoint(30, high - 300)];
    GetWindowBounds(window, kWindowStructureRgn, &r);
    printf("moved by AppKit: %d,%d\n", r.left, r.top);
    [pool release];
    return 0;
}
