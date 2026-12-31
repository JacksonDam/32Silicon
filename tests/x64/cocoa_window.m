// link: -fno-objc-arc -framework AppKit
// also: -mmacosx-version-min=14.0
// A window that is never shown, with a button and a text field, and a running application.
#import <Cocoa/Cocoa.h>

static int arrived;

@interface Canvas : NSView {
    int drawn;
    NSTrackingArea *area;
}
@property(readonly) int drawn;
@end

@implementation Canvas
@synthesize drawn;
- (BOOL)isOpaque { return YES; }
- (BOOL)acceptsFirstResponder { return YES; }
- (void)drawRect:(NSRect)r
{
    ++drawn;
    [[NSColor colorWithCalibratedRed:0 green:0 blue:1 alpha:1] set];
    NSRectFill(self.bounds);
    NSBezierPath *p = [NSBezierPath bezierPathWithOvalInRect:NSInsetRect(self.bounds, 5, 5)];
    [[NSColor whiteColor] setFill];
    [p fill];
    [@"text" drawAtPoint:NSMakePoint(10, 10) withAttributes:@{NSFontAttributeName : [NSFont systemFontOfSize:12]}];
}
- (void)mouseDown:(NSEvent *)e
{
    NSPoint p = [self convertPoint:[e locationInWindow] fromView:nil];
    printf("mouse %g %g clicks %ld\n", p.x, p.y, (long)[e clickCount]);
}
- (void)keyDown:(NSEvent *)e { printf("key %s\n", [[e characters] UTF8String]); }
@end

@interface Controller : NSObject <NSApplicationDelegate, NSWindowDelegate, NSTextFieldDelegate, NSTableViewDataSource> {
    NSWindow *window;
    NSButton *button;
    NSTextField *field;
    Canvas *canvas;
    int ticks;
}
@end

@implementation Controller
- (NSInteger)numberOfRowsInTableView:(NSTableView *)t { return 3; }
- (id)tableView:(NSTableView *)t objectValueForTableColumn:(NSTableColumn *)c row:(NSInteger)r { return [NSString stringWithFormat:@"%@%ld", c.identifier, (long)r]; }
- (void)pressed:(id)sender
{
    printf("pressed %s, field says %s\n", [[sender title] UTF8String], [[field stringValue] UTF8String]);
    [field setStringValue:@"changed"];
}
- (NSSize)windowWillResize:(NSWindow *)w toSize:(NSSize)s { printf("asks %g %g\n", s.width, s.height); return s; }
- (void)windowDidResize:(NSNotification *)n { printf("resized %s\n", [NSStringFromSize([[window contentView] frame].size) UTF8String]); }
- (BOOL)windowShouldClose:(id)w { printf("should close\n"); return YES; }
- (void)windowWillClose:(NSNotification *)n { printf("closes\n"); }

- (void)applicationDidFinishLaunching:(NSNotification *)n
{
    printf("launched\n");
    window = [[NSWindow alloc] initWithContentRect:NSMakeRect(-9000, -9000, 300, 200)
                                         styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskResizable
                                           backing:NSBackingStoreBuffered
                                             defer:YES];
    [window setReleasedWhenClosed:NO];
    [window setTitle:@"Test"];
    [window setDelegate:self];
    button = [[NSButton alloc] initWithFrame:NSMakeRect(10, 10, 100, 30)];
    [button setTitle:@"Press"];
    [button setTarget:self];
    [button setAction:@selector(pressed:)];
    field = [[NSTextField alloc] initWithFrame:NSMakeRect(10, 50, 200, 24)];
    [field setStringValue:@"empty"];
    [field setDelegate:self];
    canvas = [[Canvas alloc] initWithFrame:NSMakeRect(10, 90, 100, 100)];
    for (NSView *v in @[button, field, canvas]) [[window contentView] addSubview:v];
    printf("%lu views, title %s\n", (unsigned long)[[[window contentView] subviews] count], [[window title] UTF8String]);

    NSTableView *table = [[NSTableView alloc] initWithFrame:NSMakeRect(0, 0, 100, 100)];
    NSTableColumn *column = [[NSTableColumn alloc] initWithIdentifier:@"c"];
    [table addTableColumn:column];
    [table setDataSource:self];
    [table reloadData];
    printf("table %ld\n", (long)[table numberOfRows]);

    NSMenu *menu = [[NSMenu alloc] initWithTitle:@"M"];
    NSMenuItem *item = [menu addItemWithTitle:@"Do" action:@selector(chosen:) keyEquivalent:@"d"];
    [item setTarget:self];
    [menu performActionForItemAtIndex:0];
    [NSTimer scheduledTimerWithTimeInterval:0.01 target:self selector:@selector(tick:) userInfo:@"info" repeats:YES];
}
- (BOOL)validateMenuItem:(NSMenuItem *)i { printf("validate %s\n", [[i title] UTF8String]); return YES; }
- (void)chosen:(id)sender { printf("chosen %s\n", [[sender title] UTF8String]); }

- (void)tick:(NSTimer *)t
{
    if (ticks == 5 && !arrived) return;
    switch (++ticks) {
    case 1:
        [button performClick:nil];
        printf("field %s\n", [[field stringValue] UTF8String]);
        break;
    case 2: {
        NSBitmapImageRep *rep = [canvas bitmapImageRepForCachingDisplayInRect:[canvas bounds]];
        [canvas cacheDisplayInRect:[canvas bounds] toBitmapImageRep:rep];
        NSColor *corner = [[rep colorAtX:1 y:1] colorUsingColorSpaceName:NSCalibratedRGBColorSpace];
        NSColor *middle = [[rep colorAtX:[rep pixelsWide] / 2 y:[rep pixelsHigh] / 2] colorUsingColorSpaceName:NSCalibratedRGBColorSpace];
        printf("drawn %d corner blue %d middle white %d\n", [canvas drawn], [corner blueComponent] > 0.8 && [corner redComponent] < 0.3, [middle redComponent] > 0.9);
        break;
    }
    case 3:
        [window setContentSize:NSMakeSize(320, 240)];
        break;
    case 4: {
        NSEvent *e = [NSEvent mouseEventWithType:NSEventTypeLeftMouseDown location:NSMakePoint(20, 100) modifierFlags:0 timestamp:0
                                    windowNumber:[window windowNumber] context:nil eventNumber:0 clickCount:2 pressure:1];
        [canvas mouseDown:e];
        [canvas keyDown:[NSEvent keyEventWithType:NSEventTypeKeyDown location:NSZeroPoint modifierFlags:0 timestamp:0 windowNumber:0 context:nil
                                       characters:@"k" charactersIgnoringModifiers:@"k" isARepeat:NO keyCode:40]];
        break;
    }
    case 5:
        [NSApp postEvent:[NSEvent otherEventWithType:NSEventTypeApplicationDefined location:NSZeroPoint modifierFlags:0 timestamp:0 windowNumber:0
                                             context:nil subtype:7 data1:8 data2:9] atStart:NO];
        break;
    case 6:
        @try {
            [self performSelector:@selector(nobodyHasThis:) withObject:self];
        } @catch (NSException *e) {
            printf("%s\n", [[e name] UTF8String]);
        }
        break;
    case 7:
        [window performClose:nil];
        [window close];
        [t invalidate];
        [NSApp terminate:nil];
    }
}
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)a { printf("may end\n"); return NSTerminateNow; }
- (void)applicationWillTerminate:(NSNotification *)n { printf("ends\n"); }
@end

@interface Application : NSApplication @end
@implementation Application
- (void)sendEvent:(NSEvent *)e
{
    if ([e type] == NSEventTypeApplicationDefined && [e subtype] == 7) {
        printf("event %ld %ld\n", (long)[e data1], (long)[e data2]);
        arrived = 1;
    }
    [super sendEvent:e];
}
@end

int main(void)
{
    @autoreleasepool {
        [Application sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyProhibited];
        [NSApp setDelegate:[Controller new]];
        [NSApp run];
    }
    printf("not reached\n");
    return 0;
}
