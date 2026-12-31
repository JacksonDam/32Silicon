/* AppKit refreshes a window's cursor rectangles while it draws, and stops the program when that asks for ever new rounds.
   Up to 10.6 a rectangle given up meanwhile waited for the next event. */
#import <AppKit/AppKit.h>
#include <objc/runtime.h>

static int refreshing;
static void (*refresh)(id, SEL);

static void refresh_counted(id self, SEL _cmd)
{
    ++refreshing;
    @try {
        refresh(self, _cmd);
    } @finally {
        --refreshing;
    }
}

static void count_refreshes(void)
{
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        Method m = class_getInstanceMethod(objc_lookUpClass("_NSTrackingAreaAKManager"), sel_registerName("displayCycleUpdateStructuralRegions"));
        if (m) refresh = (void (*)(id, SEL))method_setImplementation(m, (IMP)refresh_counted);
    });
}

@interface NSWindow (S32CursorRects)
@end

@implementation NSWindow (S32CursorRects)
- (void)s32_guestInvalidateCursorRectsForView:(NSView *)view
{
    count_refreshes();
    if (!refreshing || ![NSThread isMainThread]) {
        [self invalidateCursorRectsForView:view];
        return;
    }
    static __unsafe_unretained NSView *last;
    static NSTimeInterval event;
    const NSTimeInterval now = [[NSApp currentEvent] timestamp];
    if (last == view && event == now) return;
    last = view;
    event = now;
    CFRunLoopPerformBlock(CFRunLoopGetMain(), kCFRunLoopCommonModes, ^{ [self invalidateCursorRectsForView:view]; });
}
@end
