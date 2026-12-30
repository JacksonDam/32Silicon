// sdk: 10.6
// framework: Carbon
// framework: Cocoa
#import <Carbon/Carbon.h>
#import <Cocoa/Cocoa.h>
#include <stdio.h>

/* Movements that are merged while the program is busy still add up to the whole way. */

static void move(int x, int y, int dx, int dy)
{
    CGEventRef event = CGEventCreateMouseEvent(NULL, kCGEventMouseMoved, CGPointMake(x, y), kCGMouseButtonLeft);
    CGEventSetIntegerValueField(event, kCGMouseEventDeltaX, dx);
    CGEventSetIntegerValueField(event, kCGMouseEventDeltaY, dy);
    [NSApp postEvent:[NSEvent eventWithCGEvent:event] atStart:NO];
    CFRelease(event);
}

static void key(void)
{
    [NSApp postEvent:[NSEvent keyEventWithType:NSKeyDown location:NSZeroPoint modifierFlags:0 timestamp:0 windowNumber:0
                                       context:nil characters:@"a" charactersIgnoringModifiers:@"a" isARepeat:NO keyCode:0]
             atStart:NO];
}

static void take(const char *label)
{
    HIPoint way = {0, 0};
    EventRef event;
    int asked;
    for (asked = 0; asked < 200; ++asked) {
        int kind = 0;
        if (ReceiveNextEvent(0, NULL, 0.01, true, &event) != noErr) continue;
        if (GetEventClass(event) == kEventClassMouse && GetEventKind(event) == kEventMouseMoved) {
            HIPoint part = {0, 0};
            GetEventParameter(event, kEventParamMouseDelta, typeHIPoint, NULL, sizeof(part), NULL, &part);
            way.x += part.x;
            way.y += part.y;
        }
        if (GetEventClass(event) == kEventClassKeyboard) kind = 1;
        ReleaseEvent(event);
        if (kind) break;
    }
    printf("%s: %.0f %.0f\n", label, way.x, way.y);
}

int main(void)
{
    int k;
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    EventRef event;
    [NSApplication sharedApplication];
    while (ReceiveNextEvent(0, NULL, 0, true, &event) == noErr) ReleaseEvent(event);
    move(300, 300, 5, -7);
    key();
    take("one");
    for (k = 0; k < 20; ++k) move(300 + 3 * k, 300 - 2 * k, 3, -2);
    key();
    take("twenty");
    for (k = 0; k < 20; ++k) move(300, 300, k & 1 ? 4 : -4, 1);
    key();
    take("there and back");
    [pool release];
    return 0;
}
