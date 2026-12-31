// sdk: 10.6
// framework: Cocoa
#import <Cocoa/Cocoa.h>
#include <stdio.h>

static int counting;

@interface NSView (Old)
- (NSRect)_dirtyRect;
- (void)_recursiveDisplayRectIfNeededIgnoringOpacity:(NSRect)rect isVisibleRect:(BOOL)visible rectIsVisibleRectForView:(NSView *)view topView:(BOOL)top;
- (void)_recursiveDisplayAllDirtyWithLockFocus:(BOOL)lock visRect:(NSRect)rect;
- (void)_drawRect:(NSRect)rect clip:(BOOL)clip;
@end

static void dirty(NSView *view)
{
    NSRect r = [view _dirtyRect];
    if ([view needsDisplay]) printf("; needs %g %g %g %g\n", r.origin.x, r.origin.y, r.size.width, r.size.height);
    else printf("; needs nothing\n");
}

static void say(NSView *view, const char *what)
{
    if (!counting) return;
    printf("  %s", what);
    dirty(view);
}

static void rect(NSView *view, const char *what, NSRect r, int flag)
{
    if (!counting) return;
    printf("  %s %g %g %g %g, %d", what, r.origin.x, r.origin.y, r.size.width, r.size.height, flag);
    dirty(view);
}

@interface StepView : NSView
@end

@implementation StepView
- (void)_recursiveDisplayRectIfNeededIgnoringOpacity:(NSRect)r isVisibleRect:(BOOL)v rectIsVisibleRectForView:(NSView *)w topView:(BOOL)t
{
    rect(self, "if needed", r, v);
    [super _recursiveDisplayRectIfNeededIgnoringOpacity:r isVisibleRect:v rectIsVisibleRectForView:w topView:t];
    say(self, "if needed ends");
}
- (void)_recursiveDisplayAllDirtyWithLockFocus:(BOOL)l visRect:(NSRect)r
{
    rect(self, "all dirty", r, l);
    [super _recursiveDisplayAllDirtyWithLockFocus:l visRect:r];
    say(self, "all dirty ends");
}
- (void)_drawRect:(NSRect)r clip:(BOOL)c
{
    rect(self, "draw", r, c);
    [super _drawRect:r clip:c];
    say(self, "draw ends");
}
- (void)lockFocus { say(self, "lockFocus"); [super lockFocus]; }
- (void)unlockFocus { say(self, "unlockFocus"); [super unlockFocus]; }
- (void)drawRect:(NSRect)r { rect(self, "drawRect:", r, 0); [[NSColor redColor] set]; NSRectFill([self bounds]); }
@end

/* gives the drawing step up */
@interface SilentView : StepView
@end

@implementation SilentView
- (void)_drawRect:(NSRect)r clip:(BOOL)c { say(self, "nothing drawn"); }
@end

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(100, 100, 200, 200) styleMask:NSTitledWindowMask backing:NSBackingStoreBuffered defer:NO];
    StepView *view = [[StepView alloc] initWithFrame:NSMakeRect(20, 20, 100, 100)];
    SilentView *silent = [[SilentView alloc] initWithFrame:NSMakeRect(130, 20, 50, 50)];
    [[window contentView] addSubview:view];
    [[window contentView] addSubview:silent];
    [window orderFront:nil];
    [window display];
    counting = 1;
    printf("all marked\n");
    [view setNeedsDisplay:YES];
    [view displayIfNeeded];
    printf("a part marked\n");
    [view setNeedsDisplayInRect:NSMakeRect(5, 5, 10, 10)];
    [view displayIfNeeded];
    printf("a view that gives up a step\n");
    [silent setNeedsDisplay:YES];
    [silent displayIfNeeded];
    counting = 0;
    [pool release];
    return 0;
}
