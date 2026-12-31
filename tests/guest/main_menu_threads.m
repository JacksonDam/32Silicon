// sdk: 10.6
#import <Cocoa/Cocoa.h>
#include <stdio.h>

extern BOOL NSKeepAllocationStatistics;

@interface Devices : NSObject
{
    NSMenu *menu;
    volatile BOOL done;
}
@end

@implementation Devices

- (void)show:(const char *)what
{
    printf("%s: %d items, first %s\n", what, (int)[menu numberOfItems], [menu numberOfItems] ? [[[menu itemAtIndex:0] title] UTF8String] : "none");
}

- (void)change
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    [menu addItemWithTitle:@"added" action:nil keyEquivalent:@""];
    [self show:"add"];
    NSMenuItem *item = [[NSMenuItem alloc] initWithTitle:@"inserted" action:nil keyEquivalent:@""];
    [menu insertItem:item atIndex:0];
    [self show:"insert"];
    NSMenu *below = [[NSMenu alloc] initWithTitle:@"below"];
    [item setSubmenu:below];
    [below addItemWithTitle:@"deep" action:nil keyEquivalent:@""];
    printf("submenu: %s\n", [[[[[menu itemAtIndex:0] submenu] itemAtIndex:0] title] UTF8String]);
    [menu removeItem:item];
    [self show:"remove"];
    while ([menu numberOfItems]) [menu removeItemAtIndex:0];
    [self show:"empty"];
    NSMenu *other = [NSMenu new];
    [NSApp setMainMenu:other];
    printf("main menu: %d\n", [NSApp mainMenu] == other);
    [pool release];
    done = YES;
}

- (void)run
{
    NSMenu *bar = [NSMenu new];
    NSMenuItem *top = [bar addItemWithTitle:@"Device" action:nil keyEquivalent:@""];
    menu = [[NSMenu alloc] initWithTitle:@"Device"];
    [top setSubmenu:menu];
    [menu addItemWithTitle:@"one" action:nil keyEquivalent:@""];
    [NSApp setMainMenu:bar];
    [NSThread detachNewThreadSelector:@selector(change) toTarget:self withObject:nil];
    NSDate *end = [NSDate dateWithTimeIntervalSinceNow:10];
    [[NSRunLoop currentRunLoop] addPort:[NSPort port] forMode:NSModalPanelRunLoopMode];
    while (!done && [end timeIntervalSinceNow] > 0)
        [[NSRunLoop currentRunLoop] runMode:NSModalPanelRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.05]];
    printf("done %d, statistics %d\n", done, NSKeepAllocationStatistics);
}

@end

int main(void)
{
    [NSAutoreleasePool new];
    [NSApplication sharedApplication];
    [[Devices new] run];
    return 0;
}
