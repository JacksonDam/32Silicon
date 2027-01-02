// sdk: 10.6
// NSControl.h, NSCell.h: a cell set after the control was shown with its first one gets the clicks in its trackMouse: method.
#import <Cocoa/Cocoa.h>
#include <stdio.h>

static int tracked, changed;

@interface TrackingSliderCell : NSSliderCell
@end

@implementation TrackingSliderCell
- (BOOL)trackMouse:(NSEvent *)event inRect:(NSRect)rect ofView:(NSView *)view untilMouseUp:(BOOL)up
{
    ++tracked;
    return YES;
}
@end

@interface TrackingStepperCell : NSStepperCell
@end

@implementation TrackingStepperCell
- (BOOL)trackMouse:(NSEvent *)event inRect:(NSRect)rect ofView:(NSView *)view untilMouseUp:(BOOL)up
{
    ++tracked;
    return YES;
}
@end

@interface OtherSlider : NSSlider
@end

@implementation OtherSlider
- (void)setCell:(NSCell *)cell
{
    ++changed;
    [super setCell:cell];
}
@end

static NSWindow *window;

static void lay_out(void)
{
    [window display];
    [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.05]];
    [window display];
}

static void click(const char *what, NSControl *control)
{
    NSRect r = [control frame];
    tracked = 0;
    [control mouseDown:[NSEvent mouseEventWithType:NSLeftMouseDown location:NSMakePoint(NSMidX(r), NSMidY(r)) modifierFlags:0 timestamp:1
                                      windowNumber:[window windowNumber] context:nil eventNumber:1 clickCount:1 pressure:1]];
    printf("%s: %s\n", what, tracked == 1 ? "tracks" : "no click");
}

static void try(const char *what, Class kind, Class cell, BOOL first)
{
    NSControl *control = [[kind alloc] initWithFrame:NSMakeRect(10, 10, 80, 27)];
    NSCell *mine = [[cell alloc] init];
    [[window contentView] addSubview:control];
    if (!first) lay_out();
    changed = 0;
    [control setCell:mine];
    printf("%s: cell %d, controlView %d, setCell: %d\n", what, [control cell] == mine, [mine controlView] == control, changed);
    lay_out();
    click(what, control);
    [(id)control setMaxValue:10];
    [control setDoubleValue:4];
    printf("%s: value %g of %g\n", what, [mine doubleValue], [(id)mine maxValue]);

    NSCell *next = [[cell alloc] init];
    [control setCell:next];
    lay_out();
    click("another", control);
    [next release];
    [mine release];
    [control removeFromSuperview];
    [control release];
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 200, 60) styleMask:NSBorderlessWindowMask backing:NSBackingStoreBuffered defer:NO];
    try("slider, cell first", [NSSlider class], [TrackingSliderCell class], YES);
    try("slider, cell later", [NSSlider class], [TrackingSliderCell class], NO);
    try("subclass, cell later", [OtherSlider class], [TrackingSliderCell class], NO);
    try("stepper, cell first", [NSStepper class], [TrackingStepperCell class], YES);
    try("stepper, cell later", [NSStepper class], [TrackingStepperCell class], NO);
    [window release];
    [pool drain];
    return 0;
}
