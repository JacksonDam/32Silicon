#include "x64.h"

#include <ApplicationServices/ApplicationServices.h>
#include <string.h>

/* Before macOS 10.14 a program got its tap for everything but the keyboard without asking, and some count on that: VLC 2 listens for
   the media keys and ends without one. Where macOS gives none now, the program gets one that stays quiet. */

static typeof(&CGEventTapCreate) system_tap;

static void quiet(CFMachPortRef port, void *message, CFIndex size, void *info)
{
    (void)port, (void)message, (void)size, (void)info;
}

static CFMachPortRef tap(CGEventTapLocation where, CGEventTapPlacement place, CGEventTapOptions options, CGEventMask mask, CGEventTapCallBack callback, void *info)
{
    const CGEventMask keyboard = CGEventMaskBit(kCGEventKeyDown) | CGEventMaskBit(kCGEventKeyUp);
    CFMachPortRef port = system_tap(where, place, options, mask, callback, info);
    return port || !(mask & ~keyboard) ? port : CFMachPortCreate(NULL, quiet, NULL, NULL);
}

uint64_t x64_event_tap(const char *name, uint64_t function)
{
    if (strcmp(name, "_CGEventTapCreate")) return function;
    system_tap = (typeof(system_tap))function;
    return (uint64_t)tap;
}
