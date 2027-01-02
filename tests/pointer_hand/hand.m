/* A pretended pointer and a hand that moves it to the right, for the path that only programs on the screen take. Nothing here reaches
   the real pointer, and nothing is shown. As macOS does, it keeps the hand still for a quarter of a second after the pointer was put
   somewhere, until the mouse is attached again. */
#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>
#include <objc/runtime.h>
#include <pthread.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static double x = 500, y = 500, still_until;
static int attached = 1, moved, steps;

static void *hand(void *unused)
{
    for (;;) {
        usleep(2000);
        pthread_mutex_lock(&lock);
        ++steps;
        if (attached && CACurrentMediaTime() >= still_until) x += 1, ++moved;
        pthread_mutex_unlock(&lock);
    }
    return unused;
}

static CGError put(CGPoint p)
{
    pthread_mutex_lock(&lock);
    x = p.x;
    y = p.y;
    still_until = CACurrentMediaTime() + 0.25;
    pthread_mutex_unlock(&lock);
    return kCGErrorSuccess;
}

static CGError attach(boolean_t on)
{
    pthread_mutex_lock(&lock);
    attached = (int)on;
    if (on) still_until = 0;
    pthread_mutex_unlock(&lock);
    return kCGErrorSuccess;
}

static CGEventRef create(CGEventSourceRef source)
{
    CGEventRef event = CGEventCreate(source);
    pthread_mutex_lock(&lock);
    if (event) CGEventSetLocation(event, CGPointMake(x, y));
    pthread_mutex_unlock(&lock);
    return event;
}

static CGError pause_for(CFTimeInterval seconds) { return seconds < 0 ? kCGErrorIllegalArgument : kCGErrorSuccess; }
static CGError cursor(CGDirectDisplayID display) { return display ? kCGErrorSuccess : kCGErrorFailure; }
static void post(CGEventTapLocation tap, CGEventRef event) { (void)tap, (void)event; }

#define INSTEAD(mine, theirs) \
    __attribute__((used, section("__DATA,__interpose"))) static const void *const instead_##theirs[2] = {(const void *)mine, (const void *)theirs}
INSTEAD(put, CGWarpMouseCursorPosition);
INSTEAD(attach, CGAssociateMouseAndMouseCursorPosition);
INSTEAD(create, CGEventCreate);
INSTEAD(pause_for, CGSetLocalEventsSuppressionInterval);
INSTEAD(cursor, CGDisplayHideCursor);
INSTEAD(cursor, CGDisplayShowCursor);
INSTEAD(post, CGEventPost);

static NSPoint location(id self, SEL _cmd)
{
    (void)self, (void)_cmd;
    pthread_mutex_lock(&lock);
    NSPoint p = NSMakePoint(x, NSMaxY([[[NSScreen screens] firstObject] frame]) - y);
    pthread_mutex_unlock(&lock);
    return p;
}

static BOOL active(id self, SEL _cmd) { return self && _cmd; }
static BOOL policy(id self, SEL _cmd, NSInteger to) { return self && _cmd && to >= 0; }
static void activate(id self, SEL _cmd, BOOL others) { (void)self, (void)_cmd, (void)others; }

static void report(void) { fprintf(stderr, "hand %d %d\n", moved, steps); }

__attribute__((constructor)) static void start(void)
{
    Class app = [NSApplication class];
    method_setImplementation(class_getClassMethod([NSEvent class], @selector(mouseLocation)), (IMP)location);
    method_setImplementation(class_getInstanceMethod(app, @selector(isActive)), (IMP)active);
    method_setImplementation(class_getInstanceMethod(app, @selector(setActivationPolicy:)), (IMP)policy);
    method_setImplementation(class_getInstanceMethod(app, @selector(activateIgnoringOtherApps:)), (IMP)activate);
    setenv("POINTER_HAND", "1", 1);
    atexit(report);
    pthread_t thread;
    pthread_create(&thread, NULL, hand, NULL);
}
