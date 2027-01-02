// sdk: 10.6
/* SDL 1.2.14 makes its full screen window with a rectangle that it never filled in, so whatever the stack held is its place and size. */
#import <Cocoa/Cocoa.h>
#include <math.h>
#include <stdio.h>

static void show(const char *what, NSWindow *w, void (*change)(NSWindow *, float), float value)
{
    @try {
        change(w, value);
        NSRect f = [w frame];
        int sane = isfinite(f.origin.x) && isfinite(f.origin.y) && fabsf(f.origin.x) < 1e9 && fabsf(f.origin.y) < 1e9 &&
                   f.size.width >= 0 && f.size.width < 1e9 && f.size.height >= 0 && f.size.height < 1e9;
        printf("%s %g: %s\n", what, value, sane ? "taken" : "a wild frame");
    } @catch (NSException *e) {
        printf("%s %g: %s\n", what, value, [[e name] UTF8String]);
    }
    [w setFrame:NSMakeRect(20, 30, 200, 100) display:NO];
}

static void origin(NSWindow *w, float v) { [w setFrameOrigin:NSMakePoint(5, v)]; }
static void corner(NSWindow *w, float v) { [w setFrameTopLeftPoint:NSMakePoint(v, 5)]; }
static void size(NSWindow *w, float v) { [w setContentSize:NSMakeSize(300, v)]; }
static void frame(NSWindow *w, float v) { [w setFrame:NSMakeRect(5, v, 300, 200) display:NO]; }
static void made(NSWindow *w, float v)
{
    NSWindow *n = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, v, 0, 0) styleMask:NSBorderlessWindowMask backing:NSBackingStoreBuffered defer:YES];
    [w setFrame:[n frame] display:NO];
    [n release];
}
static void made_large(NSWindow *w, float v)
{
    NSWindow *n = [[NSWindow alloc] initWithContentRect:NSMakeRect(1, 2, v, v) styleMask:NSBorderlessWindowMask backing:NSBackingStoreBuffered defer:YES screen:nil];
    [w setFrame:[n frame] display:NO];
    [n release];
}

int main(void)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    [NSApplication sharedApplication];
    NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(20, 30, 200, 100) styleMask:NSBorderlessWindowMask backing:NSBackingStoreBuffered defer:YES];
    const float wild[] = {-1.5805352605700583e+29f, 3e+9f, NAN, INFINITY};
    for (int k = 0; k < 4; ++k) {
        show("made at", w, made, wild[k]);
        show("made as large as", w, made_large, wild[k]);
        show("frame", w, frame, wild[k]);
        show("origin", w, origin, wild[k]);
        show("top left", w, corner, wild[k]);
        show("content size", w, size, wild[k]);
    }
    NSRect f = [w frame];
    printf("%g %g %g %g\n", f.origin.x, f.origin.y, f.size.width, f.size.height);
    [w release];
    [pool release];
    return 0;
}
