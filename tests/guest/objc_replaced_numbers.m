// sdk: 10.6
#import <AppKit/AppKit.h>
#include <stdio.h>

/* what programs for 10.4 brought along; the system passes it 64-bit numbers here */
@interface NSNumber (Older)
+ (NSNumber *)numberWithInteger:(NSInteger)value;
+ (NSNumber *)numberWithUnsignedInteger:(NSUInteger)value;
@end

static int asked;

@implementation NSNumber (Older)
+ (NSNumber *)numberWithInteger:(NSInteger)value
{
    ++asked;
    return [NSNumber numberWithInt:value];
}
+ (NSNumber *)numberWithUnsignedInteger:(NSUInteger)value
{
    ++asked;
    return [NSNumber numberWithUnsignedInt:value];
}
@end

@interface Rolls : NSImageView {
    NSTrackingRectTag tag;
}
@end

@implementation Rolls
- (void)viewWillMoveToWindow:(NSWindow *)window
{
    if (tag) [self removeTrackingRect:tag];
    tag = 0;
    [super viewWillMoveToWindow:window];
}
- (void)viewDidMoveToWindow
{
    if ([self window]) tag = [self addTrackingRect:[self bounds] owner:self userData:NULL assumeInside:NO];
    printf("tracks: %s\n", tag ? "yes" : "no");
}
@end

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    asked = 0;
    NSNumber *a = [NSNumber numberWithInteger:-5], *b = [NSNumber numberWithUnsignedInteger:4000000000u];
    printf("%s %s, asked %d times\n", [[a description] UTF8String], [[b description] UTF8String], asked);
    NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 200, 100) styleMask:NSTitledWindowMask
                                                backing:NSBackingStoreBuffered defer:YES];
    @try {
        for (int round = 0; round < 3; ++round) {
            Rolls *view = [[Rolls alloc] initWithFrame:NSMakeRect(0, 0, 50, 50)];
            [[w contentView] addSubview:view];
            [view removeFromSuperview];
            [view release];
        }
        NSView *plain = [w contentView];
        NSTrackingRectTag one = [plain addTrackingRect:NSMakeRect(0, 0, 10, 10) owner:plain userData:NULL assumeInside:NO];
        NSTrackingRectTag two = [plain addTrackingRect:NSMakeRect(20, 0, 10, 10) owner:plain userData:NULL assumeInside:NO];
        NSToolTipTag tip = [plain addToolTipRect:NSMakeRect(0, 0, 10, 10) owner:@"tip" userData:NULL];
        printf("tags differ: %s\n", one != two ? "yes" : "no");
        [plain removeTrackingRect:one];
        [plain removeTrackingRect:two];
        [plain removeToolTip:tip];
        printf("removed\n");
    } @catch (NSException *e) {
        printf("%s\n", [[e name] UTF8String]);
    }
    [pool release];
    return 0;
}
