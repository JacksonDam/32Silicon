// sdk: 10.6
#import <AppKit/AppKit.h>
#include <Carbon/Carbon.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <stdio.h>

/* Retina Mode: the program is told the panel's pixels as the size of its display. Its windows keep their size and stay on the real
   desktop, and what covers the larger display has the pointer everywhere on it. */
static CGDirectDisplayID display;

static int number(CFDictionaryRef mode, CFStringRef key)
{
    int value = 0;
    CFNumberGetValue(CFDictionaryGetValue(mode, key), kCFNumberIntType, &value);
    return value;
}

static void tell(const char *when)
{
    CGRect bounds = CGDisplayBounds(display);
    NSScreen *first = [[NSScreen screens] objectAtIndex:0];
    NSRect screen = [first frame], visible = [first visibleFrame];
    NSSize device = [[[first deviceDescription] objectForKey:NSDeviceSize] sizeValue];
    CGDisplayModeRef mode = CGDisplayCopyDisplayMode(display);
    CFDictionaryRef old = CGDisplayCurrentMode(display);
    Rect gd = (*GetMainDevice())->gdRect, room, grey;
    BitMap bits;
    GetAvailableWindowPositioningBounds(GetMainDevice(), &room);
    GetRegionBounds(GetGrayRgn(), &grey);
    GetQDGlobalsScreenBits(&bits);
    printf("%s: bounds %.0fx%.0f, pixels %dx%d, mode %dx%d, dictionary %dx%d\n", when, bounds.size.width, bounds.size.height, (int)CGDisplayPixelsWide(display),
           (int)CGDisplayPixelsHigh(display), (int)CGDisplayModeGetWidth(mode), (int)CGDisplayModeGetHeight(mode), number(old, kCGDisplayWidth), number(old, kCGDisplayHeight));
    printf("  screen %.0f,%.0f %.0fx%.0f, device %.0fx%.0f, graphics device %dx%d, screen bits %dx%d, grey region %dx%d\n", screen.origin.x, screen.origin.y,
           screen.size.width, screen.size.height, device.width, device.height, gd.right, gd.bottom, bits.bounds.right, bits.bounds.bottom, grey.right, grey.bottom);
    printf("  room for windows %dx%d, visible part inside %d\n", room.right, room.bottom, NSContainsRect(screen, visible));
    CGDisplayModeRelease(mode);
}

static void lists(void)
{
    CGRect b = CGDisplayBounds(display);
    int largest[2] = {0, 0}, newer[2] = {0, 0}, n = 0, between = 0;
    CFArrayRef modes = CGDisplayAvailableModes(display);
    for (CFIndex k = 0; k < CFArrayGetCount(modes); ++k) {
        CFDictionaryRef m = CFArrayGetValueAtIndex(modes, k);
        int w = number(m, kCGDisplayWidth), h = number(m, kCGDisplayHeight);
        if (w > largest[0]) largest[0] = w, largest[1] = h;
        between += number(m, kCGDisplayBitsPerPixel) == 32 && ((w == 1920 && h == 1080) || (w == 2560 && h == 1440));
    }
    modes = CGDisplayCopyAllDisplayModes(display, NULL);
    for (CFIndex k = 0; k < CFArrayGetCount(modes); ++k) {
        CGDisplayModeRef m = (CGDisplayModeRef)CFArrayGetValueAtIndex(modes, k);
        int w = CGDisplayModeGetWidth(m), h = CGDisplayModeGetHeight(m);
        if (w > newer[0]) newer[0] = w, newer[1] = h;
        if (w == b.size.width && h == b.size.height) ++n;
    }
    CFRelease(modes);
    printf("lists: up to %dx%d and %dx%d, %d sizes between, the display's size listed %d\n", largest[0], largest[1], newer[0], newer[1], between, n > 0);
}

static void pointer(const char *when, NSWindow *window, int x, int y)
{
    CGWarpMouseCursorPosition(CGPointMake(x, y));
    NSPoint p = [NSEvent mouseLocation], in = window ? [window convertScreenToBase:p] : NSZeroPoint;
    CGEventRef event = CGEventCreate(NULL);
    CGPoint cg = CGEventGetLocation(event);
    CFRelease(event);
    Point qd;
    GetGlobalMouse(&qd);
    printf("%s: pointer put at %d,%d is at %.0f,%.0f, Carbon %d,%d, from the bottom %.0f,%.0f", when, x, y, cg.x, cg.y, qd.h, qd.v, p.x, p.y);
    if (window) printf(", in the window %.0f,%.0f", in.x, in.y);
    printf("\n");
}

@interface Window : NSWindow
@end
@implementation Window
- (BOOL)canBecomeKeyWindow { return YES; }
- (void)setFrame:(NSRect)frame display:(BOOL)on
{
    printf("  the program's setFrame:display: gets %.0f,%.0f %.0fx%.0f\n", frame.origin.x, frame.origin.y, frame.size.width, frame.size.height);
    [super setFrame:frame display:on];
}
@end

static void place(const char *what, NSWindow *w)
{
    NSRect f = [w frame];
    printf("%s %.0f,%.0f %.0fx%.0f, from the top %.0f\n", what, f.origin.x, f.origin.y, f.size.width, f.size.height, CGDisplayBounds(display).size.height - NSMaxY(f));
}

static void windows(void)
{
    NSRect s = [[[NSScreen screens] objectAtIndex:0] frame];
    NSRect middle = NSMakeRect((s.size.width - 1000) / 2, (s.size.height - 600) / 2, 1000, 600);
    Window *w = [[Window alloc] initWithContentRect:middle styleMask:NSBorderlessWindowMask backing:NSBackingStoreBuffered defer:NO];
    [w setReleasedWhenClosed:NO];
    place("made in the middle:", w);
    [w setFrameOrigin:NSMakePoint(100, s.size.height - 700)];
    place("moved to 100,100:", w);
    [w setFrame:middle display:NO];
    place("moved to the middle:", w);
    [w setFrameTopLeftPoint:NSMakePoint(s.size.width - 1000, s.size.height)];
    place("top right:", w);
    [w setFrameOrigin:NSMakePoint(5000, -5000)];
    place("out of sight:", w);
    [w setFrameOrigin:NSMakePoint(10, s.size.height - 610)];
    [w makeKeyAndOrderFront:nil];
    pointer("in a window", w, 30, 50);
    pointer("beyond the desktop", w, s.size.width - 1, s.size.height - 1);
    [w setFrame:s display:YES];
    place("as large as the display:", w);
    NSRect v = [[w contentView] bounds];
    printf("  its view %.0fx%.0f\n", v.size.width, v.size.height);
    pointer("everywhere", w, s.size.width - 5, s.size.height - 7);
    [w setFrame:middle display:YES];
    place("in the middle again:", w);
    [w orderOut:nil];
    [w setFrame:s display:NO];
    [w makeKeyAndOrderFront:nil];
    place("covers the display:", w);
    pointer("everywhere", w, s.size.width - 5, s.size.height - 7);
    [w orderOut:nil];
    pointer("without it", nil, s.size.width - 5, s.size.height - 7);
    [w close];
    [w release];
}

static void carbon(void)
{
    CGRect s = CGDisplayBounds(display);
    int x = (s.size.width - 1000) / 2, y = (s.size.height - 600) / 2;
    Rect r = {y, x, y + 600, x + 1000};
    WindowRef w;
    CreateNewWindow(kPlainWindowClass, kWindowStandardHandlerAttribute, &r, &w);
    GetWindowBounds(w, kWindowContentRgn, &r);
    printf("Carbon, made in the middle: %d,%d %dx%d\n", r.left, r.top, r.right - r.left, r.bottom - r.top);
    MoveWindow(w, 20, 90, 0);
    GetWindowBounds(w, kWindowContentRgn, &r);
    printf("Carbon, moved to 20,90: %d,%d %dx%d\n", r.left, r.top, r.right - r.left, r.bottom - r.top);
    MoveWindow(w, x, y, 0);
    GetWindowBounds(w, kWindowContentRgn, &r);
    printf("Carbon, moved to the middle: %d,%d %dx%d\n", r.left, r.top, r.right - r.left, r.bottom - r.top);
    SetRect(&r, 0, 0, s.size.width, s.size.height);
    SetWindowBounds(w, kWindowContentRgn, &r);
    ShowWindow(w);
    GetWindowBounds(w, kWindowContentRgn, &r);
    printf("Carbon, as large as the display: %d,%d %dx%d\n", r.left, r.top, r.right - r.left, r.bottom - r.top);
    pointer("everywhere", nil, s.size.width - 5, s.size.height - 7);
    SetRect(&r, x, y, x + 1000, y + 600);
    SetWindowBounds(w, kWindowContentRgn, &r);
    GetWindowBounds(w, kWindowContentRgn, &r);
    printf("Carbon, in the middle again: %d,%d %dx%d\n", r.left, r.top, r.right - r.left, r.bottom - r.top);
    DisposeWindow(w);
}

static void full_screen(void)
{
    CGRect s = CGDisplayBounds(display);
    CGLPixelFormatAttribute a[] = {kCGLPFAFullScreen, kCGLPFADisplayMask, CGDisplayIDToOpenGLDisplayMask(display), kCGLPFADoubleBuffer, kCGLPFAColorSize, 24, 0};
    CGLPixelFormatObj format = NULL;
    CGLContextObj context = NULL;
    GLint n = 0, box[4] = {0, 0, 0, 0};
    CGDisplayCapture(display);
    CGLChoosePixelFormat(a, &format, &n);
    CGLCreateContext(format, NULL, &context);
    CGLSetCurrentContext(context);
    printf("CGLSetFullScreen %d", CGLSetFullScreen(context));
    glGetIntegerv(GL_VIEWPORT, box);
    printf(", viewport %dx%d\n", box[2], box[3]);
    pointer("captured", nil, s.size.width - 5, s.size.height - 7);
    CGLClearDrawable(context);
    CGLSetCurrentContext(NULL);
    CGLDestroyContext(context);
    CGLDestroyPixelFormat(format);
    CGDisplayRelease(display);
    pointer("released", nil, s.size.width - 5, s.size.height - 7);
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    display = CGMainDisplayID();
    CFDictionaryRef desktop = CGDisplayCurrentMode(display);
    tell("desktop");
    lists();
    windows();
    carbon();
    full_screen();
    CGDisplayCapture(display);
    CGDisplaySwitchToMode(display, CGDisplayBestModeForParameters(display, 32, 1024, 768, NULL));
    tell("switched");
    pointer("switched", nil, 1020, 760);
    CGDisplaySwitchToMode(display, desktop);
    CGDisplayRelease(display);
    tell("back");
    NSView *view = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 100, 100)];
    [view enterFullScreenMode:[NSScreen mainScreen] withOptions:nil];
    printf("full screen view %.0fx%.0f\n", [view frame].size.width, [view frame].size.height);
    [view exitFullScreenModeWithOptions:nil];
    [view release];
    [pool release];
    return 0;
}
