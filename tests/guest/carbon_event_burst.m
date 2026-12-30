// sdk: 10.6
// framework: Carbon
// framework: Cocoa
#import <Carbon/Carbon.h>
#import <Cocoa/Cocoa.h>
#include <stdio.h>

static void post(int type, int x, int subtype)
{
    NSEvent *event = type == NSMouseMoved
        ? [NSEvent mouseEventWithType:type location:NSMakePoint(x, 100) modifierFlags:0 timestamp:0 windowNumber:0
                              context:nil eventNumber:0 clickCount:0 pressure:0]
        : [NSEvent otherEventWithType:type location:NSZeroPoint modifierFlags:0 timestamp:0 windowNumber:0
                              context:nil subtype:subtype data1:0 data2:0];
    [NSApp postEvent:event atStart:NO];
}

static void key(void)
{
    [NSApp postEvent:[NSEvent keyEventWithType:NSKeyDown location:NSZeroPoint modifierFlags:0 timestamp:0 windowNumber:0
                                       context:nil characters:@"a" charactersIgnoringModifiers:@"a" isARepeat:NO keyCode:0]
             atStart:NO];
}

static void burst(void)
{
    int k;
    for (k = 1; k <= 40; ++k) {
        post(NSApplicationDefined, 0, 7);
        post(NSMouseMoved, 100 + k, 0);
    }
    key();
}

int main(void)
{
    int asked, moved = 0, last = 0;
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    EventRef event;
    EventRecord record;
    [NSApplication sharedApplication];
    while (ReceiveNextEvent(0, NULL, 0, true, &event) == noErr) ReleaseEvent(event);

    burst();
    for (asked = 1; asked <= 200; ++asked) {
        if (ReceiveNextEvent(0, NULL, 0, true, &event) != noErr) continue;
        if (GetEventClass(event) == kEventClassMouse && GetEventKind(event) == kEventMouseMoved) {
            HIPoint at;
            GetEventParameter(event, kEventParamMouseLocation, typeHIPoint, NULL, sizeof(at), NULL, &at);
            last = (int)at.x;
            ++moved;
        }
        if (GetEventClass(event) == kEventClassKeyboard) break;
        ReleaseEvent(event);
    }
    printf("ReceiveNextEvent: the key after %s calls, movements %s, last at %d\n", asked <= 4 ? "a few" : "many",
           moved <= 2 ? "merged" : "apart", last);

    burst();
    for (asked = 1; asked <= 200; ++asked) {
        if (WaitNextEvent(everyEvent, &record, 0, NULL) && record.what == keyDown) break;
    }
    printf("WaitNextEvent: the key after %s calls\n", asked <= 4 ? "a few" : "many");
    [pool release];
    return 0;
}
