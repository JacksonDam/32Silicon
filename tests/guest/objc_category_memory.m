#import <Foundation/Foundation.h>
#if !__OBJC2__
@class NSExtensionContext;
@interface NSItemProvider : NSObject
@end
#endif
#import <AppKit/AppKit.h>
#include <objc/runtime.h>
#include <stdio.h>

/* A category may write to the instance variables of the class. NSScreen's first one is its frame. */
@interface NSScreen (OldFrame)
- (void)setOldFrame:(NSRect)frame;
@end

@implementation NSScreen (OldFrame)
- (void)setOldFrame:(NSRect)frame { memcpy((char *)self + 4, &frame, sizeof(frame)); }
@end

static int apart(Class cls)
{
    enum { COUNT = 6 };
    id made[COUNT];
    size_t size = class_getInstanceSize(cls);
    int right = 1;
    for (int k = 0; k < COUNT; ++k) made[k] = [[cls alloc] init];
    for (int k = 0; k < COUNT; ++k)
        for (int n = 0; n < COUNT; ++n)
            if (made[n] > made[k] && (size_t)((char *)made[n] - (char *)made[k]) < size) right = 0;
    for (int k = 0; k < COUNT; ++k) [made[k] release];
    return right;
}

int main(void)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    [NSApplication sharedApplication];
    NSScreen *screen = [NSScreen mainScreen];
    NSView *next = [[NSView alloc] initWithFrame:NSMakeRect(1, 2, 3, 4)];
    NSRect before = [screen frame];
    [screen setOldFrame:before];
    printf("the screen answers %d, is the same %d\n", NSEqualRects([screen frame], before), [NSScreen mainScreen] == screen);
    printf("the view beside it answers %d\n", NSEqualRects([next frame], NSMakeRect(1, 2, 3, 4)));
    [next release];
    for (int k = 0; k < 2; ++k)
        printf("apart: %d %d %d %d\n", apart([NSView class]), apart([NSBezierPath class]), apart([NSMenuItem class]), apart([NSObject class]));
    [pool release];
    return 0;
}
