// sdk: 10.6
#import <Cocoa/Cocoa.h>

@interface Keys : NSObject {
@public
    int asked, done;
    BOOL knows;
}
@end

@implementation Keys
- (void)run:(id)sender { ++done; }
- (BOOL)menuHasKeyEquivalent:(NSMenu *)menu forEvent:(NSEvent *)event target:(id *)target action:(SEL *)action
{
    ++asked;
    if (!knows) return NO;
    *target = self;
    *action = @selector(run:);
    return YES;
}
- (NSInteger)numberOfItemsInMenu:(NSMenu *)menu { return 1; }
@end

static NSEvent *key(NSString *character, unsigned short code)
{
    return [NSEvent keyEventWithType:NSKeyDown location:NSZeroPoint modifierFlags:NSCommandKeyMask timestamp:1 windowNumber:0
                             context:nil characters:character charactersIgnoringModifiers:character isARepeat:NO keyCode:code];
}

static __attribute__((noinline)) void fill(void)
{
    volatile unsigned junk[4096];
    for (int i = 0; i < 4096; ++i) junk[i] = 0xffffffff;
}

int main(void)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    [NSApplication sharedApplication];
    Keys *keys = [Keys new];
    NSMenu *bar = [[NSMenu alloc] initWithTitle:@"bar"], *menu = [[NSMenu alloc] initWithTitle:@"menu"];
    NSMenuItem *item = [bar addItemWithTitle:@"menu" action:NULL keyEquivalent:@""];
    [bar setSubmenu:menu forItem:item];
    [menu setDelegate:(id)keys];
    for (int round = 0; round < 50; ++round) {
        fill();
        keys->knows = round & 1;
        BOOL taken = [bar performKeyEquivalent:key(@"j", 38)];
        if (round < 2) printf("round %d: asked %d taken %d done %d\n", round, keys->asked > 0, taken, keys->done);
    }
    printf("asked every time %d, done %d\n", keys->asked >= 50, keys->done);
    [pool release];
    return 0;
}
