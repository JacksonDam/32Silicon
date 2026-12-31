/* The layer that a program gives to a view counts from the bottom up to 10.7, also in a flipped view. Today AppKit turns
   its geometry over to match the view. */
#include "objc_internal.h"
#include "cocoa_display.h"
#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>
#include <objc/runtime.h>

static char hosted;
static void (*set_flipped)(id, SEL, BOOL);

/* flipped: what the program itself has asked for */
@interface S32HostedLayer : NSObject {
@public
    BOOL flipped;
    id view;
}
@end
@implementation S32HostedLayer
- (void)dealloc
{
    objc_storeWeak(&view, nil);
    [super dealloc];
}
@end

static S32HostedLayer *hosting(CALayer *layer)
{
    return set_flipped && layer ? objc_getAssociatedObject(layer, &hosted) : nil;
}

/* AppKit always sets it when a view gets its layer or its place among the others */
static void appkit_sets_flipped(CALayer *self, SEL _cmd, BOOL flipped)
{
    S32HostedLayer *h = hosting(self);
    NSView *view = h ? objc_loadWeak(&h->view) : nil;
    if (view && [view layer] == self) flipped = !flipped != !([view isFlipped] != h->flipped);
    set_flipped(self, _cmd, flipped);
}

static void host_layer(NSView *view, CALayer *layer)
{
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        Method m = class_getInstanceMethod([CALayer class], @selector(setGeometryFlipped:));
        set_flipped = (void (*)(id, SEL, BOOL))method_getImplementation(m);
        method_setImplementation(m, (IMP)appkit_sets_flipped);
    });
    S32HostedLayer *h = hosting(layer);
    if (!h) {
        h = [[S32HostedLayer alloc] init];
        h->flipped = [layer isGeometryFlipped];
        objc_setAssociatedObject(layer, &hosted, h, OBJC_ASSOCIATION_RETAIN);
        [h release];
    }
    objc_storeWeak(&h->view, view);
}

@implementation CALayer (S32Geometry)
- (void)s32_guestSetGeometryFlipped:(BOOL)flipped
{
    S32HostedLayer *h = hosting(self);
    if (h && !h->flipped != !flipped) {
        h->flipped = flipped;
        set_flipped(self, @selector(setGeometryFlipped:), ![self isGeometryFlipped]);
    } else if (!h) {
        [self setGeometryFlipped:flipped];
    }
}

- (BOOL)s32_guestIsGeometryFlipped
{
    S32HostedLayer *h = hosting(self);
    return h ? h->flipped : [self isGeometryFlipped];
}

- (BOOL)s32_guestContentsAreFlipped
{
    BOOL flipped = NO;
    for (CALayer *l = self; l; l = [l superlayer]) {
        if ([l s32_guestIsGeometryFlipped]) flipped = !flipped;
        if (hosting(l)) return flipped;
    }
    return [self contentsAreFlipped];
}
@end

@interface NSView (S32Mode)
- (NSPoint)s32_modeConvertPoint:(NSPoint)p toView:(NSView *)view;
- (NSPoint)s32_modeConvertPoint:(NSPoint)p fromView:(NSView *)view;
- (NSSize)s32_modeConvertSize:(NSSize)s toView:(NSView *)view;
- (NSSize)s32_modeConvertSize:(NSSize)s fromView:(NSView *)view;
- (NSRect)s32_modeConvertRect:(NSRect)r toView:(NSView *)view;
- (NSRect)s32_modeConvertRect:(NSRect)r fromView:(NSView *)view;
@end

@implementation NSView (S32Base)
- (void)s32_guestSetLayer:(CALayer *)layer
{
    if (layer) host_layer(self, layer);
    [self setLayer:layer];
}

- (BOOL)s32_hasLayer
{
    for (NSView *v = self; v; v = [v superview])
        if ([v wantsLayer]) return YES;
    return NO;
}

/* in a switched display mode the content view's frame has the size of the screen */
- (NSSize)s32_baseSize { return s32_mode_placed && [[self window] contentView] == self ? [self bounds].size : [self frame].size; }

- (NSSize)s32_baseScale
{
    const NSSize frame = [self s32_baseSize], bounds = [self bounds].size;
    return NSMakeSize(bounds.width ? frame.width / bounds.width : 1, bounds.height ? frame.height / bounds.height : 1);
}

- (CGFloat)s32_baseTop { return 2 * [self bounds].origin.y + [self s32_baseSize].height; }

- (NSRect)s32_guestConvertRectToBase:(NSRect)r
{
    if (![self s32_hasLayer]) return [self s32_modeConvertRect:r toView:nil];
    const NSSize scale = [self s32_baseScale];
    NSRect out = NSMakeRect(r.origin.x * scale.width, r.origin.y * scale.height, r.size.width * scale.width, r.size.height * scale.height);
    if ([self isFlipped]) out.origin.y = [self s32_baseTop] - NSMaxY(out);
    return out;
}

- (NSRect)s32_guestConvertRectFromBase:(NSRect)r
{
    if (![self s32_hasLayer]) return [self s32_modeConvertRect:r fromView:nil];
    const NSSize scale = [self s32_baseScale];
    if ([self isFlipped]) r.origin.y = [self s32_baseTop] - NSMaxY(r);
    return NSMakeRect(r.origin.x / scale.width, r.origin.y / scale.height, r.size.width / scale.width, r.size.height / scale.height);
}

- (NSPoint)s32_guestConvertPointToBase:(NSPoint)p
{
    if (![self s32_hasLayer]) return [self s32_modeConvertPoint:p toView:nil];
    return [self s32_guestConvertRectToBase:NSMakeRect(p.x, p.y, 0, 0)].origin;
}

- (NSPoint)s32_guestConvertPointFromBase:(NSPoint)p
{
    if (![self s32_hasLayer]) return [self s32_modeConvertPoint:p fromView:nil];
    return [self s32_guestConvertRectFromBase:NSMakeRect(p.x, p.y, 0, 0)].origin;
}

- (NSSize)s32_guestConvertSizeToBase:(NSSize)s
{
    const NSSize scale = [self s32_baseScale];
    return [self s32_hasLayer] ? NSMakeSize(s.width * scale.width, s.height * scale.height) : [self s32_modeConvertSize:s toView:nil];
}

- (NSSize)s32_guestConvertSizeFromBase:(NSSize)s
{
    const NSSize scale = [self s32_baseScale];
    return [self s32_hasLayer] ? NSMakeSize(s.width / scale.width, s.height / scale.height) : [self s32_modeConvertSize:s fromView:nil];
}
@end
