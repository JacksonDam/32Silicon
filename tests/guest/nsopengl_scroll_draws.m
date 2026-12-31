// sdk: 10.6
// framework: Cocoa
// framework: OpenGL
#import <Cocoa/Cocoa.h>
#include <OpenGL/gl.h>
#include <stdio.h>

@interface Page : NSView {
@public
    int quiet;
}
@end
@implementation Page
- (BOOL)isFlipped { return YES; }
- (BOOL)isOpaque { return YES; }
- (void)drawRect:(NSRect)rect
{
    if (quiet) return;
    NSRect v = [self visibleRect];
    printf("  draw %g %g %g %g, visible %g %g %g %g\n", rect.origin.x, rect.origin.y, rect.size.width, rect.size.height, v.origin.x, v.origin.y,
           v.size.width, v.size.height);
}
@end

static void turn(void)
{
    [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.1]];
}

/* what a scrolled view that OpenGL draws in is asked to draw */
int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(100, 100, 400, 300) styleMask:NSTitledWindowMask backing:NSBackingStoreBuffered defer:NO];
    NSOpenGLPixelFormatAttribute list[] = {NSOpenGLPFAColorSize, 24, 0};
    NSOpenGLPixelFormat *format = [[NSOpenGLPixelFormat alloc] initWithAttributes:list];
    NSScrollView *scroll = [[NSScrollView alloc] initWithFrame:NSMakeRect(20, 20, 200, 150)];
    Page *page = [[Page alloc] initWithFrame:NSMakeRect(0, 0, 200, 600)];
    page->quiet = 1;
    [scroll setDocumentView:page];
    [[window contentView] addSubview:scroll];
    [window orderFront:nil];
    NSOpenGLContext *context = [[NSOpenGLContext alloc] initWithFormat:format shareContext:nil];
    [context setView:page];
    [window display];
    page->quiet = 0;
    printf("shown\n");
    [window display];
    turn();
    for (int k = 0; k < 2; ++k) {
        [[scroll contentView] setCopiesOnScroll:k == 0];
        printf("%s\n", k ? "without copying" : "with copying");
        [page scrollPoint:NSMakePoint(0, 20)];
        turn();
        printf("on\n");
        [page scrollPoint:NSMakePoint(0, 400)];
        turn();
        printf("back\n");
        [page scrollPoint:NSMakePoint(0, 390)];
        turn();
        printf("same\n");
        [page scrollPoint:NSMakePoint(0, 390)];
        turn();
        [page scrollPoint:NSMakePoint(0, 0)];
        turn();
    }
    [pool release];
    return 0;
}
