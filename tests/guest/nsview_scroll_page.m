// sdk: 10.6
// framework: Cocoa
#import <Cocoa/Cocoa.h>
#include <stdio.h>

@interface Page : NSView
@end
@implementation Page
- (BOOL)isFlipped { return YES; }
@end

/* the clip view of Pages '09 has a method of its class's in place of this step of scrolling */
@interface Pinned : NSClipView {
@public
    int asked, tall;
}
@end
@implementation Pinned
- (void)_pinDocRect
{
    ++asked;
    _docRect = [[self documentView] frame];
    if (tall) _docRect.size.height += 100;
}
- (NSRect)pinned { return _docRect; }
@end

static void show(NSScrollView *scroll, const char *when)
{
    NSRect r = [[scroll documentView] visibleRect], b = [[scroll contentView] bounds];
    printf("%s: visible %g %g %g %g, clip %g %g %g %g\n", when, r.origin.x, r.origin.y, r.size.width, r.size.height, b.origin.x, b.origin.y,
           b.size.width, b.size.height);
}

static void steps(NSScrollView *scroll, NSView *page)
{
    show(scroll, "before");
    printf("page scroll %g %g, line scroll %g %g\n", [scroll verticalPageScroll], [scroll pageScroll], [scroll verticalLineScroll], [scroll lineScroll]);
    NSSize size = [page convertSize:NSMakeSize(0, [scroll verticalPageScroll]) fromView:scroll];
    printf("in the page %g %g\n", size.width, size.height);
    printf("scrolled %d\n", [page scrollRectToVisible:NSMakeRect(0, 300, 10, 10)]);
    show(scroll, "to a rectangle");
    [page scrollPoint:NSMakePoint(0, 40)];
    show(scroll, "to a point");
    [page scrollPoint:NSMakePoint(0, 4000)];
    show(scroll, "past the end");
    [scroll pageUp:nil];
    show(scroll, "a page up");
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(100, 100, 400, 300) styleMask:NSTitledWindowMask backing:NSBackingStoreBuffered defer:NO];
    for (int k = 0; k < 4; ++k) {
        printf("%s\n", k == 0 ? "plain" : k == 1 ? "scaled" : k == 2 ? "pinned" : "pinned to a larger rectangle");
        NSScrollView *scroll = [[NSScrollView alloc] initWithFrame:NSMakeRect(20, 20, 200, 150)];
        Pinned *pinned = nil;
        if (k >= 2) {
            pinned = [[Pinned alloc] initWithFrame:NSMakeRect(0, 0, 200, 150)];
            pinned->tall = k == 3;
            [scroll setContentView:pinned];
        }
        Page *page = [[Page alloc] initWithFrame:NSMakeRect(0, 0, 200, 400)];
        if (k == 1) [page setBoundsSize:NSMakeSize(160, 320)];
        [scroll setDocumentView:page];
        [[window contentView] addSubview:scroll];
        steps(scroll, page);
        if (pinned) printf("asked %s, pinned to %s\n", pinned->asked ? "yes" : "no", [NSStringFromRect([pinned pinned]) UTF8String]);
        [scroll removeFromSuperview];
    }
    [pool release];
    return 0;
}
