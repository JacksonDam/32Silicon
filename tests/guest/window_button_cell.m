// sdk: 10.6
// Programs put a copy of a window button's cell (NSWindow.h: standardWindowButton:forStyleMask:) in a plain button to draw the
// window's buttons where they want them (NSControl.h: setCell:).
#import <Cocoa/Cocoa.h>

@interface PlainButton : NSButton
@end
@implementation PlainButton
@end

static int clicks;
@interface Target : NSObject
@end
@implementation Target
- (void)clicked:(id)sender { ++clicks; }
@end

static int inked(NSView *view)
{
    NSBitmapImageRep *rep = [view bitmapImageRepForCachingDisplayInRect:[view bounds]];
    [view cacheDisplayInRect:[view bounds] toBitmapImageRep:rep];
    int count = 0, x, y;
    for (y = 0; y < [rep pixelsHigh]; ++y)
        for (x = 0; x < [rep pixelsWide]; ++x)
            if ([[rep colorAtX:x y:y] alphaComponent] > 0.1) ++count;
    return count;
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    unsigned style = NSTitledWindowMask | NSClosableWindowMask | NSMiniaturizableWindowMask | NSResizableWindowMask;
    NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 300, 200) styleMask:style backing:NSBackingStoreBuffered defer:YES];
    Target *target = [[Target alloc] init];
    static const char *names[] = {"close", "miniaturize", "zoom"};
    NSWindowButton kinds[] = {NSWindowCloseButton, NSWindowMiniaturizeButton, NSWindowZoomButton};
    int k;
    for (k = 0; k < 3; ++k) {
        NSButton *standard = [NSWindow standardWindowButton:kinds[k] forStyleMask:style];
        NSRect frame = [standard frame];
        PlainButton *button = [[[PlainButton alloc] initWithFrame:NSMakeRect(20 + 30 * k, 20, frame.size.width, frame.size.height)] autorelease];
        NSCell *cell = [[[standard cell] copy] autorelease];
        NS_DURING
            [button setCell:cell];
            [button setTarget:target];
            [button setAction:@selector(clicked:)];
            [[window contentView] addSubview:button];
            int before = clicks;
            [button sendAction:[button action] to:[button target]];
            printf("%s: cell set %d, drawn %d, action %d\n", names[k], [button cell] == cell, inked(button) > 20, clicks - before);
        NS_HANDLER
            printf("%s: %s\n", names[k], [[localException name] UTF8String]);
        NS_ENDHANDLER
    }
    [pool release];
    return 0;
}
