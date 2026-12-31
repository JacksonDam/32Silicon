// sdk: 10.6
// framework: AppKit
// framework: Carbon
// 640x480 stretched over a display of 2560x1440: a Carbon window's content is four times as wide, and the pointer stays at the program's place.
#import <AppKit/AppKit.h>
#include <Carbon/Carbon.h>
#include <stdio.h>

static NSWindow *same;

static void at(int x, int y)
{
    Point p = {-1, -1};
    CGWarpMouseCursorPosition(CGPointMake(x, y));
    GetGlobalMouse(&p);
    NSPoint cocoa = [NSEvent mouseLocation], base = [same convertScreenToBase:cocoa];
    printf("pointer %d,%d: Carbon %d,%d Cocoa %.0f,%.0f, %.0f points from the window's left\n", x, y, p.h, p.v, cocoa.x, cocoa.y, base.x);
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    CGDirectDisplayID display = CGMainDisplayID();
    Rect r = {0, 0, 480, 640};
    WindowRef window = NULL;
    CreateNewWindow(kDocumentWindowClass, kWindowCloseBoxAttribute | kWindowStandardHandlerAttribute, &r, &window);
    ShowWindow(window);
    same = [[NSWindow alloc] initWithWindowRef:window];
    at(20, 50);
    CGDisplayCapture(display);
    CGDisplaySwitchToMode(display, CGDisplayBestModeForParameters(display, 32, 640, 480, NULL));
    printf("switched to %dx%d\n", (int)CGDisplayPixelsWide(display), (int)CGDisplayPixelsHigh(display));
    at(20, 50);
    at(320, 240);
    at(620, 470);
    GetWindowBounds(window, kWindowContentRgn, &r);
    printf("content %d,%d %dx%d\n", r.left, r.top, r.right - r.left, r.bottom - r.top);
    CGDisplayRelease(display);
    at(20, 50);
    [pool release];
    return 0;
}
