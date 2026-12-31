// sdk: 10.6
#import <AppKit/AppKit.h>
#include <math.h>
#include <stdio.h>

static void show(const char *what, NSView *v)
{
    NSRect f = [v frame], b = [v bounds];
    printf("%s: frame %g %g %g %g, bounds %g %g %g %g\n", what, fabsf(f.origin.x), fabsf(f.origin.y), fabsf(f.size.width), fabsf(f.size.height),
           fabsf(b.origin.x), fabsf(b.origin.y), fabsf(b.size.width), fabsf(b.size.height));
}

static NSView *fresh(NSView *into)
{
    NSView *v = [[[NSView alloc] initWithFrame:NSMakeRect(10, 20, 100, 50)] autorelease];
    [into addSubview:v];
    return v;
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 300, 200) styleMask:NSTitledWindowMask
                                                backing:NSBackingStoreBuffered defer:YES];
    NSView *top = [w contentView], *v;
    const float odd[] = {NAN, INFINITY};
    for (int k = 0; k < 2; ++k) {
        const float x = odd[k];
        printf("%s\n", k ? "infinite" : "not a number");
        @try {
            v = fresh(top), [v setFrameSize:NSMakeSize(x, 30)], show(" setFrameSize width", v);
            v = fresh(top), [v setFrameSize:NSMakeSize(40, x)], show(" setFrameSize height", v);
            v = fresh(top), [v setFrameSize:NSMakeSize(x, x)], show(" setFrameSize both", v);
            v = fresh(top), [v setFrameOrigin:NSMakePoint(x, 30)], show(" setFrameOrigin", v);
            v = fresh(top), [v setFrame:NSMakeRect(x, 1, x, 30)], show(" setFrame", v);
            v = fresh(top), [v setBoundsOrigin:NSMakePoint(x, 30)], show(" setBoundsOrigin", v);
            v = fresh(top), [v setBoundsSize:NSMakeSize(x, 30)], show(" setBoundsSize", v);
            v = fresh(top), [v setBounds:NSMakeRect(1, x, 30, x)], show(" setBounds", v);
            v = [[[NSView alloc] initWithFrame:NSMakeRect(x, 1, 2, x)] autorelease], show(" initWithFrame", v);
            v = fresh(top), [v setFrameSize:NSMakeSize(x, x)], [v setFrameSize:NSMakeSize(60, 70)], show(" mended", v);
        } @catch (NSException *e) {
            printf("%s\n", [[e name] UTF8String]);
        }
    }
    [pool release];
    return 0;
}
