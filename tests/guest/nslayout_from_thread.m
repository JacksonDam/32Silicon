// sdk: 10.6
#import <AppKit/AppKit.h>
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

@interface NSObject (Layout)
+ (id)constraintWithItem:(id)a attribute:(NSInteger)b relatedBy:(NSInteger)c toItem:(id)d attribute:(NSInteger)e multiplier:(CGFloat)m constant:(CGFloat)k;
- (void)setConstant:(CGFloat)constant;
- (void)setTranslatesAutoresizingMaskIntoConstraints:(BOOL)flag;
- (void)addConstraint:(id)constraint;
- (void)addConstraints:(NSArray *)constraints;
- (void)removeConstraint:(id)constraint;
- (void)layoutIfNeeded;
- (void)layoutSubtreeIfNeeded;
- (void)setNeedsLayout:(BOOL)flag;
- (void)setNeedsUpdateConstraints:(BOOL)flag;
- (void)updateConstraintsForSubtreeIfNeeded;
- (void)invalidateIntrinsicContentSize;
- (void)setContentHuggingPriority:(float)priority forOrientation:(NSInteger)orientation;
- (NSSize)fittingSize;
@end

static NSWindow *window;
static NSButton *button;
static NSView *box;
static id left, width;
static NSSize fits;
static int finished, drawn;

@interface Box : NSView
@end

@implementation Box
- (void)drawRect:(NSRect)rect { ++drawn; }
@end

static void step(const char *name, void (^block)(void))
{
    @try {
        block();
        printf("%s: button %g %g, box %g\n", name, [button frame].origin.x, [button frame].size.width, [box frame].size.width);
    } @catch (NSException *e) {
        printf("%s raised %s\n", name, [[e name] UTF8String]);
    }
}

static id at(id view, NSInteger attribute, id other, NSInteger of, CGFloat constant)
{
    return [NSClassFromString(@"NSLayoutConstraint") constraintWithItem:view attribute:attribute relatedBy:0 toItem:other
                                                              attribute:of multiplier:other ? 1 : 0 constant:constant];
}

@interface Worker : NSObject
@end

@implementation Worker
- (void)work:(id)unused
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSView *content = [window contentView];
    step("constant", ^{ [left setConstant:40]; [window layoutIfNeeded]; });
    step("view layout", ^{ [width setConstant:90]; [content setNeedsLayout:YES]; [content layoutSubtreeIfNeeded]; });
    step("removed", ^{ [button removeConstraint:width]; [button addConstraint:width = [at(button, 7, nil, 0, 120) retain]]; [window layoutIfNeeded]; });
    step("size", ^{ [button invalidateIntrinsicContentSize]; [button setContentHuggingPriority:700 forOrientation:0];
                    [content setNeedsUpdateConstraints:YES]; [content updateConstraintsForSubtreeIfNeeded]; });
    step("fitting", ^{ printf("fits the same %d\n", NSEqualSizes([content fittingSize], fits)); });
    step("subview", ^{
        NSView *more = [[[NSView alloc] initWithFrame:NSMakeRect(0, 0, 5, 5)] autorelease];
        [content addSubview:more];
        [more removeFromSuperview];
    });
    int before = drawn;
    step("display", ^{ [box display]; [box setNeedsDisplay:YES]; [box displayIfNeeded]; [window display]; });
    step("drawn", ^{ [width setConstant:130]; [window display]; [window displayIfNeeded]; });
    printf("drawn again %d\n", drawn > before);
    finished = 1;
    [pool release];
}
@end

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 300, 200) styleMask:NSTitledWindowMask
                                           backing:NSBackingStoreBuffered defer:NO];
    NSView *content = [window contentView];
    button = [[NSButton alloc] initWithFrame:NSMakeRect(0, 0, 50, 20)];
    box = [[Box alloc] initWithFrame:NSMakeRect(0, 0, 50, 20)];
    [button setTranslatesAutoresizingMaskIntoConstraints:NO];
    [box setTranslatesAutoresizingMaskIntoConstraints:NO];
    [button setBordered:NO];
    [content addSubview:button];
    [content addSubview:box];
    left = [at(button, 1, content, 1, 20) retain];
    width = [at(button, 7, nil, 0, 80) retain];
    [button addConstraint:width];
    [content addConstraints:[NSArray arrayWithObjects:left, at(button, 3, content, 3, 10), at(box, 7, button, 7, 5),
                             at(box, 1, content, 1, 0), at(box, 4, content, 4, 0), at(box, 8, nil, 0, 30), nil]];
    [window layoutIfNeeded];
    step("before", ^{});
    fits = [content fittingSize];
    [NSThread detachNewThreadSelector:@selector(work:) toTarget:[[Worker alloc] init] withObject:nil];
    for (int k = 0; !finished && k < 1000; ++k)
        [[NSRunLoop currentRunLoop] runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.01]];
    printf("finished %d\n", finished);
    [pool release];
    return 0;
}
