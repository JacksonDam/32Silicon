// sdk: 10.6
#import <Cocoa/Cocoa.h>
#include <stdio.h>

@interface Note : NSObject
@end

@implementation Note
- (void)dealloc
{
    printf("note freed\n");
    [super dealloc];
}
@end

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    for (int k = 0; k < 3; ++k) {
        NSAutoreleasePool *inner = [[NSAutoreleasePool alloc] init];
        NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(100, 100, 200, 100) styleMask:NSTitledWindowMask backing:NSBackingStoreBuffered defer:k == 1];
        [window setTitle:@"Window"];
        if (k == 2) [window orderFront:nil];
        [window dealloc];
        [inner release];
        printf("window %d gone\n", k);
    }

    Note *note = [[Note alloc] init];
    NSMutableArray *array = [[NSMutableArray alloc] initWithObjects:note, nil];
    [note release];
    [array dealloc];
    printf("array gone\n");

    note = [[Note alloc] init];
    NSMutableDictionary *held = [[NSMutableDictionary alloc] initWithObjectsAndKeys:note, @"note", nil];
    [note release];
    [held dealloc];
    printf("dictionary gone\n");

    NSAutoreleasePool *last = [[NSAutoreleasePool alloc] init];
    [[[Note alloc] init] autorelease];
    [last dealloc];
    printf("pool gone\n");
    [pool release];
    return 0;
}
