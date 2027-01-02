// sdk: 10.6
#import <Cocoa/Cocoa.h>

static int inked(NSBitmapImageRep *rep, int from, int to)
{
    int count = 0;
    for (int x = from; x < to; ++x)
        for (int y = 0; y < [rep pixelsHigh]; ++y) {
            CGFloat white = [[[rep colorAtX:x y:y] colorUsingColorSpaceName:NSCalibratedWhiteColorSpace] whiteComponent];
            CGFloat alpha = [[rep colorAtX:x y:y] alphaComponent];
            count += alpha > 0.5 && white < 0.6;
        }
    return count;
}

static void look(const char *what, NSTextField *field)
{
    NSBitmapImageRep *rep = [field bitmapImageRepForCachingDisplayInRect:[field bounds]];
    [field cacheDisplayInRect:[field bounds] toBitmapImageRep:rep];
    int wide = (int)[rep pixelsWide];
    printf("%s: left %d, right %d\n", what, inked(rep, 0, wide / 2) > 0, inked(rep, wide * 3 / 4, wide) > 0);
}

static void show(const char *what, NSString *text, CGFloat width, CGFloat height, NSFont *font)
{
    NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(100, 100, 300, 120) styleMask:NSTitledWindowMask backing:NSBackingStoreBuffered defer:NO];
    NSTextField *field = [[NSTextField alloc] initWithFrame:NSMakeRect(10, 20, width, height)];
    [field setBezeled:NO];
    [field setBordered:NO];
    [field setEditable:NO];
    [field setDrawsBackground:YES];
    [field setBackgroundColor:[NSColor whiteColor]];
    [field setTextColor:[NSColor blackColor]];
    [field setFont:font];
    [field setStringValue:text];
    [[window contentView] addSubview:field];
    look(what, field);
    [field setStringValue:@"Processor Architecture and Model:"];
    look("  another text", field);
    printf("  it wraps %d\n", [[field cell] wraps]);
    [window release];
}

int main(void)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    [NSApplication sharedApplication];
    NSFont *small = [NSFont boldSystemFontOfSize:11];
    show("fits", @"Operating System:", 136, 14, small);
    show("fitted before", @"Processor Architecture:", 136, 14, small);
    show("never fitted", @"Processor Architecture of this Mac:", 136, 14, small);
    show("two lines", @"Processor Architecture:", 136, 28, small);
    [pool drain];
    return 0;
}
