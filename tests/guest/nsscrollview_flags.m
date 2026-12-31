// sdk: 10.6
// framework: Cocoa
#import <Cocoa/Cocoa.h>
#include <stdio.h>
#include <string.h>

/* what a subclass finds in the variables of NSScrollView */
@interface OpenScrollView : NSScrollView
- (void)show:(const char *)when;
@end

@implementation OpenScrollView
- (void)show:(const char *)when
{
    _SFlags f;
    memcpy(&f, (char *)self + 104, sizeof(f));
    printf("%s: required %d %d, status %d %d, border %d, rulers %d %d %d, no background %d, hides %d\n", when, f.vScrollerRequired,
           f.hScrollerRequired, f.vScrollerStatus, f.hScrollerStatus, (int)f.borderType, f.hasHorizontalRuler, f.hasVerticalRuler, f.showRulers,
           f.doesNotDrawBackground, f.autohidesScrollers);
}

- (void)others:(const char *)when
{
    id *at = (id *)((char *)self + 80);
    printf("%s: scrollers %d %d, contents %d, rulers %d %d\n", when, at[0] == [self verticalScroller], at[1] == [self horizontalScroller],
           at[2] == [self contentView], at[8] ? 1 : 0, at[9] ? 1 : 0);
}
@end

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    OpenScrollView *view = [[OpenScrollView alloc] initWithFrame:NSMakeRect(0, 0, 200, 150)];
    [view show:"new"];
    [view others:"new"];
    [view setHasVerticalScroller:YES];
    [view show:"vertical"];
    [view setHasHorizontalScroller:YES];
    [view show:"both"];
    [view others:"both"];
    NSView *document = [[[NSView alloc] initWithFrame:NSMakeRect(0, 0, 500, 500)] autorelease];
    [view setDocumentView:document];
    [view show:"large document"];
    [document setFrameSize:NSMakeSize(50, 50)];
    [view tile];
    [view show:"small document"];
    [view setAutohidesScrollers:YES];
    [view tile];
    [view show:"hidden when small"];
    [document setFrameSize:NSMakeSize(50, 500)];
    [view tile];
    [view show:"hidden when small, tall document"];
    [view setAutohidesScrollers:NO];
    [view setHasHorizontalScroller:NO];
    [view show:"no horizontal"];
    [view setBorderType:NSBezelBorder];
    [view setDrawsBackground:NO];
    [view show:"bezel without background"];
    [view setBorderType:NSGrooveBorder];
    [view show:"groove"];
    [view setHasHorizontalRuler:YES];
    [view show:"horizontal ruler"];
    [view others:"horizontal ruler"];
    [view setRulersVisible:YES];
    [view show:"rulers shown"];
    [view setHasVerticalRuler:YES];
    [view show:"vertical ruler"];
    [view others:"vertical ruler"];
    [view setHasHorizontalRuler:NO];
    [view show:"no horizontal ruler"];
    [pool release];
    return 0;
}
