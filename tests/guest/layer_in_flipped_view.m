// sdk: 10.6
// framework: QuartzCore
#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>
#include <stdio.h>

@interface Flipped : NSView
@end
@implementation Flipped
- (BOOL)isFlipped { return YES; }
@end

static void show(const char *what, NSView *v, NSWindow *w)
{
    CALayer *l = [v layer];
    NSRect r = NSMakeRect(10, 20, 30, 40), b = [v convertRectToBase:r], f = [v convertRectFromBase:r];
    CATransform3D t = [l sublayerTransform];
    printf("%s: flipped %d %d, sublayers %g %g, to base %g %g %g %g, from base %g %g %g %g\n", what, (int)[l isGeometryFlipped],
           (int)[l contentsAreFlipped], t.m22, t.m42, b.origin.x, b.origin.y, b.size.width, b.size.height, f.origin.x, f.origin.y,
           f.size.width, f.size.height);
    CALayer *root = l, *inner = [CALayer layer];
    while ([root superlayer]) root = [root superlayer];
    [l addSublayer:inner];
    CGPoint low = [inner convertPoint:CGPointMake(0, 0) toLayer:root], high = [inner convertPoint:CGPointMake(0, 10) toLayer:root];
    printf("  counts %s\n", (high.y > low.y) != [root contentsAreFlipped] ? "up" : "down");
    [inner removeFromSuperlayer];
}

static void look(NSView *v, NSWindow *w)
{
    [w display];
    [CATransaction flush];
    NSBitmapImageRep *rep = [v bitmapImageRepForCachingDisplayInRect:[v bounds]];
    [v cacheDisplayInRect:[v bounds] toBitmapImageRep:rep];
}

static NSView *view(BOOL flipped, BOOL layer, NSView *into)
{
    NSView *v = [[flipped ? [Flipped class] : [NSView class] alloc] initWithFrame:NSMakeRect(20, 10, 200, 100)];
    if (layer) {
        [v setLayer:[CALayer layer]];
        [v setWantsLayer:YES];
    }
    [into addSubview:v];
    return [v autorelease];
}

static void base(const char *what, NSView *v)
{
    NSPoint p = NSMakePoint(10, 20), a = [v convertPointToBase:p], b = [v convertPointFromBase:p];
    NSSize s = NSMakeSize(30, 40), c = [v convertSizeToBase:s], d = [v convertSizeFromBase:s];
    NSRect r = NSMakeRect(10, 20, 30, 40), e = [v convertRectToBase:r], f = [v convertRectFromBase:r];
    printf("%s: point %g %g / %g %g, size %g %g / %g %g, rect %g %g %g %g / %g %g %g %g\n", what, a.x, a.y, b.x, b.y, c.width, c.height,
           d.width, d.height, e.origin.x, e.origin.y, e.size.width, e.size.height, f.origin.x, f.origin.y, f.size.width, f.size.height);
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    for (int flipped = 0; flipped < 2; ++flipped) {
        for (int way = 0; way < 4; ++way) {
            NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 200, 100) styleMask:NSTitledWindowMask
                                                        backing:NSBackingStoreBuffered defer:NO];
            NSView *v = [[flipped ? [Flipped class] : [NSView class] alloc] initWithFrame:NSMakeRect(0, 0, 200, 100)];
            CALayer *l = [CALayer layer];
            if (way == 2) [[w contentView] addSubview:v];
            if (way < 3) [v setLayer:l];
            [v setWantsLayer:YES];
            if (way == 1) {
                NSScrollView *s = [[NSScrollView alloc] initWithFrame:[[w contentView] bounds]];
                [v setFrame:NSMakeRect(0, 0, 200, 400)];
                [s setDocumentView:v];
                [[w contentView] addSubview:s];
                [s release];
            } else if (way != 2) {
                [[w contentView] addSubview:v];
            }
            look(v, w);
            static const char *const ways[] = {"a layer of the program's", "in a scroll view", "given later", "AppKit's layer"};
            char what[80];
            snprintf(what, sizeof(what), "%s, %s", flipped ? "flipped view" : "plain view", ways[way]);
            show(what, v, w);
            [w close];
        }
    }
    NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 300, 200) styleMask:NSTitledWindowMask
                                                backing:NSBackingStoreBuffered defer:NO];
    for (int flipped = 0; flipped < 2; ++flipped) {
        for (int layer = 0; layer < 2; ++layer) {
            printf("%s, %s\n", flipped ? "flipped" : "plain", layer ? "with a layer" : "without a layer");
            NSView *v = view(flipped, layer, [w contentView]);
            base(" as it is", v);
            [v setBoundsOrigin:NSMakePoint(5, 7)];
            base(" moved", v);
            [v setBounds:NSMakeRect(0, 0, 100, 25)];
            base(" scaled", v);
            [v setBounds:NSMakeRect(4, 6, 100, 25)];
            base(" both", v);
            [v removeFromSuperview];
        }
    }
    Flipped *v = (Flipped *)view(YES, NO, [w contentView]);
    CALayer *l = [CALayer layer], *inner = [CALayer layer];
    [l setGeometryFlipped:YES];
    [l addSublayer:inner];
    [v setLayer:l];
    [v setWantsLayer:YES];
    look(v, w);
    printf("a flipped layer: %d %d, inside it %d %d\n", (int)[l isGeometryFlipped], (int)[l contentsAreFlipped],
           (int)[inner isGeometryFlipped], (int)[inner contentsAreFlipped]);
    [l setGeometryFlipped:NO];
    look(v, w);
    printf("turned back: %d %d, inside it %d %d\n", (int)[l isGeometryFlipped], (int)[l contentsAreFlipped],
           (int)[inner isGeometryFlipped], (int)[inner contentsAreFlipped]);
    base("with a flipped layer", v);
    [pool release];
    return 0;
}
