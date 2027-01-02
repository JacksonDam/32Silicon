#import <AppKit/AppKit.h>
#include <objc/runtime.h>

#include "../../src/bridge/cgdisplay.h"

static NSCursor *shown;
static int hides, wrong;

static void set_cursor(NSCursor *self, SEL _cmd) { shown = self; }
static id current_cursor(id self, SEL _cmd) { return shown; }
static void hide(id self, SEL _cmd) { ++hides; }
static void unhide(id self, SEL _cmd) { --hides; }

static int empty(void)
{
    NSBitmapImageRep *bits = (NSBitmapImageRep *)[[[shown image] representations] firstObject];
    for (NSInteger y = 0; y < [bits pixelsHigh]; ++y)
        for (NSInteger x = 0; x < [bits pixelsWide]; ++x)
            if ([[bits colorAtX:x y:y] alphaComponent] > 0) return 0;
    return 1;
}

static void check(const char *what, int is)
{
    if (is) return;
    printf("wrong: %s\n", what);
    ++wrong;
}

int main(void)
{
    @autoreleasepool {
        Class cursor = [NSCursor class];
        method_setImplementation(class_getInstanceMethod(cursor, @selector(set)), (IMP)set_cursor);
        method_setImplementation(class_getClassMethod(cursor, @selector(currentCursor)), (IMP)current_cursor);
        method_setImplementation(class_getClassMethod(cursor, @selector(hide)), (IMP)hide);
        method_setImplementation(class_getClassMethod(cursor, @selector(unhide)), (IMP)unhide);
        s32_cursor_image_start();

        NSCursor *text = [NSCursor openHandCursor], *cross = [NSCursor crosshairCursor];
        [text set];
        check("the first one is shown", shown == text);
        s32_cursor_image_hide(1);
        check("empty while hidden", empty());
        check("the program still sees it", [NSCursor currentCursor] == text);
        [cross set];
        check("empty after another one is set", empty());
        check("the program sees the other one", [NSCursor currentCursor] == cross);
        [NSCursor hide];
        [NSCursor hide];
        s32_cursor_image_hide(0);
        check("still empty while AppKit hides it", empty());
        [NSCursor unhide];
        check("still empty after one of two", empty());
        [NSCursor unhide];
        check("the other one comes back", shown == cross && [NSCursor currentCursor] == cross);
        [NSCursor unhide];
        [NSCursor hide];
        check("one more show than hide changes nothing", empty() && hides == 0);
        [NSCursor unhide];
        [text set];
        check("the first one is shown again", shown == text);
    }
    printf("hidden pointer: %d wrong\n", wrong);
    return wrong != 0;
}
