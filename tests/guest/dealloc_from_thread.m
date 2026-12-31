// sdk: 10.6
#import <Cocoa/Cocoa.h>
#include <libkern/OSAtomic.h>
#include <pthread.h>
#include <stdio.h>

/* Objects that a thread lets go of, with the usual last words: a setter in dealloc. Nothing may keep such an object. */
enum { MENU, BAR, CONTROLLER, FIELD, WINDOW, OWNER, KINDS };
static const char *const names[] = {"menus", "toolbars", "controllers", "fields", "windows", "owners"};
static const int counts[] = {2000, 2000, 2000, 500, 5, 2000};
static volatile int gone[KINDS];
static NSWindow *shown;

static void is_gone(int kind) { OSAtomicIncrement32(&gone[kind]); }

@interface Menu : NSMenu {
    int filler[60];
}
@end
@implementation Menu
- (void)dealloc { [self setDelegate:nil]; [self setTitle:@"gone"]; is_gone(MENU); [super dealloc]; }
@end
@interface Bar : NSToolbar {
    int filler[60];
}
@end
@implementation Bar
- (void)dealloc { [self setDelegate:nil]; is_gone(BAR); [super dealloc]; }
@end
@interface Controller : NSWindowController {
    int filler[60];
}
@end
@implementation Controller
- (void)dealloc { [self setWindow:nil]; is_gone(CONTROLLER); [super dealloc]; }
@end
@interface Field : NSTextField {
    int filler[60];
}
@end
@implementation Field
- (void)dealloc { [self setDelegate:nil]; [self setStringValue:@""]; is_gone(FIELD); [super dealloc]; }
@end
@interface Window : NSWindow {
    int filler[60];
}
@end
@implementation Window
- (void)dealloc { [self setDelegate:nil]; [NSApp removeWindowsItem:self]; [self setTitle:@"gone"]; is_gone(WINDOW); [super dealloc]; }
@end
/* names itself in calls to objects that are in use */
@interface Owner : NSObject {
    int filler[60];
}
@end
@implementation Owner
- (void)dealloc { [NSApp removeWindowsItem:(NSWindow *)self]; [shown setDelegate:nil]; is_gone(OWNER); [super dealloc]; }
@end

static id make(int kind)
{
    switch (kind) {
    case MENU: return [[Menu alloc] initWithTitle:@"x"];
    case BAR: return [[Bar alloc] initWithIdentifier:@"x"];
    case CONTROLLER: return [[Controller alloc] initWithWindow:nil];
    case FIELD: return [[Field alloc] initWithFrame:NSMakeRect(0, 0, 9, 9)];
    case WINDOW: {
        Window *w = [[Window alloc] initWithContentRect:NSMakeRect(0, 0, 90, 90) styleMask:NSTitledWindowMask backing:NSBackingStoreBuffered defer:YES];
        [w setReleasedWhenClosed:NO];
        return w;
    }
    default: return [[Owner alloc] init];
    }
}

static void *work(void *unused)
{
    for (int kind = 0; kind < KINDS; ++kind)
        for (int k = 0; k < counts[kind]; ++k) {
            NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
            [make(kind) release];
            [pool drain];
        }
    return unused;
}

/* AppKit frees some of them on the main thread a little later, and keeps the last window. */
static int left(void)
{
    for (int kind = 0; kind < KINDS; ++kind)
        if (gone[kind] < counts[kind] - (kind == WINDOW)) return 1;
    return 0;
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    setvbuf(stdout, NULL, _IONBF, 0);
    [NSApplication sharedApplication];
    shown = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 90, 90) styleMask:NSTitledWindowMask backing:NSBackingStoreBuffered defer:NO];
    [shown orderFront:nil];
    pthread_t thread;
    pthread_create(&thread, NULL, work, NULL);
    for (int k = 0; k < 2000 && left(); ++k) {
        NSAutoreleasePool *inner = [[NSAutoreleasePool alloc] init];
        [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.01]];
        [inner drain];
    }
    pthread_join(thread, NULL);
    for (int kind = 0; kind < KINDS; ++kind)
        if (kind != WINDOW) printf("%s: %d of %d gone\n", names[kind], gone[kind], counts[kind]);
    printf("windows: %s\n", gone[WINDOW] >= counts[WINDOW] - 1 ? "gone" : "still there");
    [pool drain];
    return 0;
}
