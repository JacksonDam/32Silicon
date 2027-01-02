// sdk: 10.6
/* Puts the pointer back sixty times and adds up how far it was each time. Arguments: how it asks, from which thread, and which call
   ends the pause after a warp. */
#import <Carbon/Carbon.h>
#import <Cocoa/Cocoa.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { MIDDLE = 900 };
static const char *how;
static double sum;

static double place(void)
{
    if (!strcmp(how, "event")) {
        CGEventRef e = CGEventCreate(NULL);
        double x = CGEventGetLocation(e).x;
        CFRelease(e);
        return x;
    }
    if (!strcmp(how, "hi")) {
        HIPoint p;
        HIGetMousePosition(kHICoordSpaceScreenPixel, NULL, &p);
        return p.x;
    }
    Point p;
    GetGlobalMouse(&p);
    return p.h;
}

static void *play(void *other)
{
    CGWarpMouseCursorPosition(CGPointMake(MIDDLE, 500));
    for (int k = 0; k < 60; ++k) {
        usleep(10000);
        sum += place() - MIDDLE;
        CGWarpMouseCursorPosition(CGPointMake(MIDDLE, 500));
    }
    if (other) CFRunLoopStop(CFRunLoopGetMain());
    return NULL;
}

int main(int argc, char **argv)
{
    if (argc < 4 || !getenv("POINTER_HAND")) return 9;
    [NSAutoreleasePool new];
    [NSApplication sharedApplication];
    how = argv[1];
    if (!strcmp(argv[3], "old")) CGSetLocalEventsSuppressionInterval(0);
    if (!strcmp(argv[3], "new")) CGEventSourceSetLocalEventsSuppressionInterval(CGEventSourceCreate(kCGEventSourceStateCombinedSessionState), 0);
    if (!strcmp(argv[3], "private")) CGEventSourceSetLocalEventsSuppressionInterval(CGEventSourceCreate(kCGEventSourceStatePrivate), 0);
    place();
    if (!strcmp(argv[2], "thread")) {
        pthread_t t;
        pthread_create(&t, NULL, play, &t);
        while (CFRunLoopRunInMode(kCFRunLoopDefaultMode, 10, false) != kCFRunLoopRunStopped) {}
    } else {
        play(NULL);
    }
    printf("%.0f\n", sum);
    return 0;
}
