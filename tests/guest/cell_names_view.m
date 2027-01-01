// sdk: 10.6
// A cell whose controlView (NSCell.h) names its control to the end, while the control is released.
#import <Cocoa/Cocoa.h>

@interface NamingSliderCell : NSSliderCell { @public NSView *view; }
@end
@implementation NamingSliderCell
- (NSView *)controlView { return view; }
@end

@interface NamingButtonCell : NSButtonCell { @public NSView *view; }
@end
@implementation NamingButtonCell
- (NSView *)controlView { return view; }
@end

static int gone;
@interface Slider : NSSlider
@end
@implementation Slider
- (void)dealloc { ++gone; [super dealloc]; }
@end
@interface Button : NSButton
@end
@implementation Button
- (void)dealloc { ++gone; [super dealloc]; }
@end

static void draw(NSView *view)
{
    NSBitmapImageRep *rep = [view bitmapImageRepForCachingDisplayInRect:[view bounds]];
    [view cacheDisplayInRect:[view bounds] toBitmapImageRep:rep];
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    Slider *slider = [[Slider alloc] initWithFrame:NSMakeRect(0, 0, 100, 20)];
    NamingSliderCell *cell = [[[NamingSliderCell alloc] init] autorelease];
    cell->view = slider;
    [slider setCell:cell];
    [slider setMaxValue:5];
    [slider setFloatValue:2];
    draw(slider);
    printf("the cell names its slider %d, value %g\n", [cell controlView] == slider, [slider floatValue]);

    Button *button = [[Button alloc] initWithFrame:NSMakeRect(0, 0, 100, 20)];
    NamingButtonCell *other = [[[NamingButtonCell alloc] initTextCell:@"x"] autorelease];
    other->view = button;
    [button setCell:other];
    draw(button);
    printf("the cell names its button %d\n", [other controlView] == button);
    [slider release];
    [button release];
    [pool release];
    printf("released %d\n", gone);
    return 0;
}
