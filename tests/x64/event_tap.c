// link: -framework ApplicationServices
// inserted: event_tap_refused.c
/* A program that macOS gives no event tap gets one that stays quiet, but none for the keyboard alone, as before macOS 10.14. */
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>

static CGEventRef seen(CGEventTapProxy proxy, CGEventType type, CGEventRef event, void *info)
{
    (void)proxy, (void)type, (void)info;
    return event;
}

static void try_it(const char *title, CGEventMask mask)
{
    CFMachPortRef tap = CGEventTapCreate(kCGSessionEventTap, kCGHeadInsertEventTap, kCGEventTapOptionDefault, mask, seen, NULL);
    printf("%s: %s\n", title, tap ? "a tap" : "none");
    if (!tap) return;
    CFRunLoopSourceRef source = CFMachPortCreateRunLoopSource(NULL, tap, 0);
    CFRunLoopAddSource(CFRunLoopGetCurrent(), source, kCFRunLoopCommonModes);
    CGEventTapEnable(tap, true);
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false);
    CGEventTapEnable(tap, false);
    printf("source %d valid %d\n", source != NULL, CFMachPortIsValid(tap));
    CFMachPortInvalidate(tap);
    printf("valid %d\n", CFMachPortIsValid(tap));
    CFRelease(source);
    CFRelease(tap);
}

int main(void)
{
    try_it("media keys", CGEventMaskBit(14));
    try_it("mouse and keyboard", CGEventMaskBit(kCGEventLeftMouseDown) | CGEventMaskBit(kCGEventKeyDown));
    try_it("keyboard", CGEventMaskBit(kCGEventKeyDown) | CGEventMaskBit(kCGEventKeyUp));
    return 0;
}
