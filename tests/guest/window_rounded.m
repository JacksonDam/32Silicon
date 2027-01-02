// sdk: 10.6
#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>

extern int _NSShapeRoundedWindow(int number, NSRect *frame, int, float top, int, float bottom, int, int);

static void corners(const char *when, NSWindow *window)
{
    enum { W = 120, H = 80 };
    static unsigned char pixels[W * H * 4];
    memset(pixels, 0, sizeof pixels);
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGContextRef context = CGBitmapContextCreate(pixels, W, H, 8, W * 4, space, kCGImageAlphaPremultipliedLast);
    NSView *all = [[window contentView] superview];
    [all display];
    [[all layer] renderInContext:context];
#define SEEN(x, y) (pixels[((H - 1 - (y)) * W + (x)) * 4 + 3] > 128)
    printf("%s: at the corners %d %d %d %d, three points in %d, beside them %d %d, in the middle %d\n", when, SEEN(0, 0), SEEN(W - 1, 0), SEEN(0, H - 1),
           SEEN(W - 1, H - 1), SEEN(3, 1), SEEN(12, 1), SEEN(1, 12), SEEN(W / 2, H / 2));
    CGContextRelease(context);
    CGColorSpaceRelease(space);
}

@interface Plain : NSView
@end
@implementation Plain
- (void)drawRect:(NSRect)dirty
{
    [[NSColor redColor] set];
    NSRectFill([self bounds]);
}
@end

int main(void)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    [NSApplication sharedApplication];
    NSRect frame = NSMakeRect(100, 100, 120, 80);
    NSWindow *window = [[NSWindow alloc] initWithContentRect:frame styleMask:NSBorderlessWindowMask backing:NSBackingStoreBuffered defer:NO];
    [window setOpaque:NO];
    [window setContentView:[[[Plain alloc] initWithFrame:NSMakeRect(0, 0, 120, 80)] autorelease]];
    [window orderFront:nil];
    [[[window contentView] superview] setWantsLayer:YES];
    corners("before", window);
    _NSShapeRoundedWindow((int)[window windowNumber], &frame, 0, 10, 0, 10, 0, 1);
    corners("rounded", window);
    _NSShapeRoundedWindow((int)[window windowNumber], &frame, 0, 0, 0, 0, 0, 1);
    corners("square", window);
    _NSShapeRoundedWindow(0x7fffff, &frame, 0, 10, 0, 10, 0, 1);
    printf("no such window\n");
    [window close];
    [pool release];
    return 0;
}
