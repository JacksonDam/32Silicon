/* macOS enlarges the pointer when the mouse is shaken, also for a program that has hidden it. It takes the image the program
   set last, so that is an empty one for as long as the pointer is hidden. */
#import <AppKit/AppKit.h>
#include <objc/runtime.h>

#include "cgdisplay.h"

static int hidden, hidden_by_app;
static NSCursor *empty, *wanted;
static void (*original_set)(id, SEL);
static void (*original_hide)(id, SEL);
static void (*original_unhide)(id, SEL);
static id (*original_current)(id, SEL);

static void set_cursor(NSCursor *self, SEL _cmd)
{
    @synchronized([NSCursor class]) {
        if (hidden && self != empty) {
            [self retain];
            [wanted release];
            wanted = self;
            self = empty;
        }
        original_set(self, _cmd);
    }
}

static id current_cursor(id self, SEL _cmd)
{
    @synchronized([NSCursor class]) {
        return hidden && wanted ? [[wanted retain] autorelease] : original_current(self, _cmd);
    }
}

static NSCursor *empty_cursor(void)
{
    NSBitmapImageRep *bits = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL pixelsWide:16 pixelsHigh:16 bitsPerSample:8
                                                                samplesPerPixel:4 hasAlpha:YES isPlanar:NO
                                                                 colorSpaceName:NSDeviceRGBColorSpace bytesPerRow:64 bitsPerPixel:32];
    memset([bits bitmapData], 0, 16 * 64);
    NSImage *image = [[NSImage alloc] initWithSize:NSMakeSize(16, 16)];
    [image addRepresentation:bits];
    NSCursor *cursor = [[NSCursor alloc] initWithImage:image hotSpot:NSZeroPoint];
    [image release];
    [bits release];
    return cursor;
}

void s32_cursor_image_hide(int hide)
{
    if (!original_set) return;
    @synchronized([NSCursor class]) {
        hidden += hide ? 1 : -1;
        if (hide && hidden == 1) {
            if (!empty) empty = empty_cursor();
            wanted = [original_current([NSCursor class], @selector(currentCursor)) retain];
            original_set(empty, @selector(set));
        } else if (!hidden) {
            NSCursor *back = wanted ? wanted : [NSCursor arrowCursor];
            if (back) original_set(back, @selector(set));
            [wanted release];
            wanted = nil;
        }
    }
}

static void hide_cursor(id self, SEL _cmd)
{
    @synchronized([NSCursor class]) {
        if (!hidden_by_app++) s32_cursor_image_hide(1);
    }
    original_hide(self, _cmd);
}

static void unhide_cursor(id self, SEL _cmd)
{
    original_unhide(self, _cmd);
    @synchronized([NSCursor class]) {
        if (hidden_by_app && !--hidden_by_app) s32_cursor_image_hide(0);
    }
}

void s32_cursor_image_start(void)
{
    Class cursor = [NSCursor class];
    original_current = (id (*)(id, SEL))method_setImplementation(class_getClassMethod(cursor, @selector(currentCursor)), (IMP)current_cursor);
    original_hide = (void (*)(id, SEL))method_setImplementation(class_getClassMethod(cursor, @selector(hide)), (IMP)hide_cursor);
    original_unhide = (void (*)(id, SEL))method_setImplementation(class_getClassMethod(cursor, @selector(unhide)), (IMP)unhide_cursor);
    original_set = (void (*)(id, SEL))method_setImplementation(class_getInstanceMethod(cursor, @selector(set)), (IMP)set_cursor);
    /* What a program sets while another one is in front doesn't count. */
    [[NSNotificationCenter defaultCenter] addObserverForName:NSApplicationDidBecomeActiveNotification object:nil queue:nil
                                                  usingBlock:^(NSNotification *note) {
        @synchronized([NSCursor class]) {
            if (hidden) original_set(empty, @selector(set));
        }
    }];
}
