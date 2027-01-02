// sdk: 10.6
/* Mouse look as games do it: the pointer goes back to the middle of the window for every picture, and the view turns by what the mouse
   did since. Each way to ask has to add up to the whole way of the mouse, in a window that is lower than the display. The log says
   which way a game took. */
#import <Carbon/Carbon.h>
#import <Cocoa/Cocoa.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

enum { FRAMES = 60 };
enum { GLOBAL, THREAD, EVENT, COCOA, DELTAS, LAST, DETACHED, WAYS };
static const char *const names[] = {"GetGlobalMouse", "GetGlobalMouse on a thread", "CGEventGetLocation", "mouseLocation", "deltaX", "CGGetLastMouseDelta", "detached"};

static void *ask(void *p)
{
    GetGlobalMouse(p);
    return NULL;
}

static void place(int way, double *x, double *y)
{
    Point p = {0, 0};
    if (way == GLOBAL) {
        ask(&p);
    } else if (way == THREAD) {
        pthread_t t;
        pthread_create(&t, NULL, ask, &p);
        pthread_join(t, NULL);
    } else if (way == EVENT) {
        CGEventRef e = CGEventCreate(NULL);
        CGPoint at = CGEventGetLocation(e);
        CFRelease(e);
        *x = at.x;
        *y = at.y;
        return;
    } else {
        NSPoint at = [NSEvent mouseLocation];
        *x = at.x;
        *y = -at.y;
        return;
    }
    *x = p.h;
    *y = p.v;
}

static void post(double x, double y, int dx, int dy)
{
    CGEventRef e = CGEventCreateMouseEvent(NULL, kCGEventMouseMoved, CGPointMake(x + dx, y + dy), kCGMouseButtonLeft);
    CGEventSetIntegerValueField(e, kCGMouseEventDeltaX, dx);
    CGEventSetIntegerValueField(e, kCGMouseEventDeltaY, dy);
    CGEventPost(kCGHIDEventTap, e);
    CFRelease(e);
}

static int look(void)
{
    [NSApplication sharedApplication];
    NSRect screen = [[NSScreen mainScreen] frame];
    NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, screen.size.width, screen.size.height) styleMask:NSBorderlessWindowMask
                                                backing:NSBackingStoreBuffered defer:NO];
    [w setAcceptsMouseMovedEvents:YES];
    [w makeKeyAndOrderFront:nil];
    [NSApp finishLaunching];
    double x = floor(screen.size.width / 2), y = floor(screen.size.height / 2);
    printf("display %.0f x %.0f\n", screen.size.width, screen.size.height);
    CGEventSourceRef source = CGEventSourceCreate(kCGEventSourceStateCombinedSessionState);
    CGEventSourceSetLocalEventsSuppressionInterval(source, 0);
    printf("pause %.2f\n", CGEventSourceGetLocalEventsSuppressionInterval(source));
    CFRelease(source);
    for (int way = 0; way < WAYS; ++way) {
        double sum[2] = {0, 0};
        int want[2] = {0, 0};
        int32_t dx, dy;
        if (way == DETACHED) CGAssociateMouseAndMouseCursorPosition(false);
        CGWarpMouseCursorPosition(CGPointMake(x, y));
        CGGetLastMouseDelta(&dx, &dy);
        double middle[2] = {x, y};
        if (way == COCOA) place(way, &middle[0], &middle[1]);
        for (int k = 0; k < FRAMES; ++k) {
            NSAutoreleasePool *pool = [NSAutoreleasePool new];
            int mx = (k * 37 + way) % 101 - 40, my = (k * 53 + way) % 61 - 30;
            want[0] += mx;
            want[1] += my;
            post(x, y, mx, my);
            NSDate *end = [NSDate dateWithTimeIntervalSinceNow:5];
            for (;;) {
                NSEvent *e = [NSApp nextEventMatchingMask:NSAnyEventMask untilDate:end inMode:NSDefaultRunLoopMode dequeue:YES];
                if (!e || [e type] == NSMouseMoved) {
                    if (e && way == DELTAS) sum[0] += [e deltaX], sum[1] += [e deltaY];
                    break;
                }
                [NSApp sendEvent:e];
            }
            if (way < DELTAS) {
                double at[2];
                place(way, &at[0], &at[1]);
                sum[0] += at[0] - middle[0];
                sum[1] += at[1] - middle[1];
            } else if (way != DELTAS) {
                CGGetLastMouseDelta(&dx, &dy);
                sum[0] += dx;
                sum[1] += dy;
            }
            CGWarpMouseCursorPosition(CGPointMake(x, y));
            [pool release];
        }
        int right = sum[0] == want[0] && sum[1] == want[1];
        printf("%s: %s", names[way], right ? "all of the way\n" : "");
        if (!right) printf("%g,%g of %d,%d\n", sum[0], sum[1], want[0], want[1]);
    }
    CGAssociateMouseAndMouseCursorPosition(true);
    return 0;
}

int main(int argc, char **argv)
{
    [NSAutoreleasePool new];
    if (argc == 2) return look();
    char runtime[1024] = "", command[4096], line[4096];
    FILE *f = popen("ps -o comm= -p $PPID", "r");
    if (!f || !fgets(runtime, sizeof(runtime), f)) return 1;
    pclose(f);
    runtime[strcspn(runtime, "\n")] = 0;
    snprintf(command, sizeof(command),
             "mkdir -p \"$TMPDIR/Mouse game/32Silicon\" && cp '%s' \"$TMPDIR/Mouse game/32Silicon/game\" && "
             "ln -s '%s' \"$TMPDIR/Mouse game/game\"", argv[0], runtime);
    if (system(command)) return 2;
    system("unset S32_NO_LOG_FILE S32_RECORD S32_RECORD_PID; \"$TMPDIR/Mouse game/game\" go 2>/dev/null");
    fflush(stdout);
    snprintf(command, sizeof(command), "%s/Library/Logs/32Silicon/Mouse game.log", getenv("HOME"));
    f = fopen(command, "r");
    if (!f) return 3;
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "32silicon", 9)) fputs(line, stdout);
        char *mouse = strstr(line, "mouse: ");
        for (; mouse && *mouse; ++mouse) {
            if (!strncmp(mouse, " (", 2) && strstr(mouse, " far)")) mouse = strchr(mouse, ')') + 1;
            putchar(*mouse);
        }
    }
    fclose(f);
    return 0;
}
