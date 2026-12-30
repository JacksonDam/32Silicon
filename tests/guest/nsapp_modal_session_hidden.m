// sdk: 10.6
// framework: Cocoa
// The tests run hidden: AppKit must not bring a window of a modal session to the screen.
#import <Cocoa/Cocoa.h>

extern CFArrayRef CGWindowListCopyWindowInfo(uint32_t option, uint32_t window);

static int seen(NSWindow *w)
{
    int number = (int)[w windowNumber], found = 0;
    if (number <= 0) return 0;
    CFArrayRef list = CGWindowListCopyWindowInfo(1 << 3, (uint32_t)number);
    for (NSDictionary *d in (NSArray *)list) {
        if ([[d objectForKey:@"kCGWindowNumber"] intValue] == number && [[d objectForKey:@"kCGWindowIsOnscreen"] boolValue] &&
            [[d objectForKey:@"kCGWindowAlpha"] floatValue] > 0)
            found = 1;
    }
    if (list) CFRelease(list);
    return found;
}

int main(void)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    [NSApplication sharedApplication];
    [NSApp finishLaunching];
    for (int kind = 0; kind < 2; ++kind) {
        NSWindow *w = [[(kind ? [NSPanel class] : [NSWindow class]) alloc] initWithContentRect:NSMakeRect(-4000, -4000, 1, 1)
                                                  styleMask:NSBorderlessWindowMask backing:NSBackingStoreBuffered defer:NO];
        printf("%s: alpha %.1f, clicks %s\n", kind ? "panel" : "window", [w alphaValue], [w ignoresMouseEvents] ? "ignored" : "taken");
        NSModalSession s = [NSApp beginModalSessionForWindow:w];
        int shown = 0;
        for (int k = 0; k < 3; ++k) {
            NSInteger r = [NSApp runModalSession:s];
            if (r != NSRunContinuesResponse) printf("answer %d\n", (int)r);
            shown |= seen(w);
        }
        printf("visible %d, on the user's screen %d\n", [w isVisible], shown);
        [w setAlphaValue:0.5];
        [w setIgnoresMouseEvents:YES];
        printf("alpha %.1f, clicks %s, on the user's screen %d\n", [w alphaValue], [w ignoresMouseEvents] ? "ignored" : "taken", seen(w));
        [NSApp endModalSession:s];
        [w orderOut:nil];
        printf("ordered out: visible %d, on the user's screen %d\n", [w isVisible], seen(w));
        [w release];
    }
    [pool drain];
    return 0;
}
