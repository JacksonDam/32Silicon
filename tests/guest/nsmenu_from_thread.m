// sdk: 10.6
#import <Cocoa/Cocoa.h>
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

/* Garmin Training Center fills its Device menu from a thread while the main one shows an alert. Others do it while the main
   thread waits for them, or for a lock they hold. */
static NSMenu *bar, *devices;

@interface Item : NSMenuItem
@end
@implementation Item
@end

@interface Loader : NSObject
- (void)choose:(id)sender;
- (void)finish;
@end
@implementation Loader
- (void)choose:(id)sender {}
- (void)finish
{
    [NSApp stop:nil];
    [NSApp postEvent:[NSEvent otherEventWithType:NSApplicationDefined location:NSZeroPoint modifierFlags:0 timestamp:0 windowNumber:0
                                         context:nil subtype:0 data1:0 data2:0] atStart:NO];
}
@end
static Loader *loader;

static void show(const char *what)
{
    printf("%s:", what);
    for (NSMenuItem *item in [devices itemArray])
        printf(" %s%s%s%s", [item isSeparatorItem] ? "-" : [[item title] UTF8String], [item isEnabled] || [item isSeparatorItem] ? "" : "(off)", [item state] ? "(on)" : "",
               [item hasSubmenu] ? "(more)" : "");
    printf("\n");
}

static void fill(void)
{
    while ([devices numberOfItems]) [devices removeItemAtIndex:0];
    NSMenuItem *first = [devices addItemWithTitle:@"Edge" action:@selector(choose:) keyEquivalent:@"e"];
    [first setTarget:loader];
    [first setTag:5];
    [devices addItem:[NSMenuItem separatorItem]];
    Item *last = [[Item alloc] initWithTitle:@"Forerunner" action:@selector(choose:) keyEquivalent:@""];
    [devices addItem:last];
    [last release];
    NSMenuItem *middle = [devices insertItemWithTitle:@"Foretrex" action:NULL keyEquivalent:@"" atIndex:1];
    NSMenu *more = [[NSMenu alloc] initWithTitle:@"More"];
    [more addItemWithTitle:@"Old" action:NULL keyEquivalent:@""];
    [middle setSubmenu:more];
    [more addItemWithTitle:@"New" action:NULL keyEquivalent:@""];
    [more release];
    [last setState:NSOnState];
    [first setEnabled:NO];
    [first setTitle:@"Edge 305"];
    printf("  %d items, %d at 3, tag 5 at %d, %d more, last \"%s\" %d\n", (int)[devices numberOfItems], (int)[devices indexOfItem:last],
           (int)[devices indexOfItemWithTag:5], (int)[more numberOfItems], [[[[devices itemArray] lastObject] title] UTF8String],
           [[devices itemAtIndex:3] isKindOfClass:[Item class]]);
}

static void *work(void *finish)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    @try {
        fill();
    } @catch (NSException *e) {
        printf("  raised %s\n", [[e name] UTF8String]);
    }
    if (finish) ((void (*)(void))finish)();
    [pool drain];
    return NULL;
}

static void clear(void)
{
    while ([devices numberOfItems]) [devices removeItemAtIndex:0];
    [devices addItemWithTitle:@"No device" action:NULL keyEquivalent:@""];
}

static volatile int filled;
static void end_modal(void) { filled = 1; }
static void end_run(void) { [loader performSelectorOnMainThread:@selector(finish) withObject:nil waitUntilDone:NO]; }

static pthread_t start(void (*finish)(void))
{
    pthread_t thread;
    pthread_create(&thread, NULL, work, (void *)finish);
    return thread;
}

static void *other_bar(void *unused)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSMenu *other = [[NSMenu alloc] initWithTitle:@"Other"];
    [NSApp setMainMenu:other];
    [other addItemWithTitle:@"One" action:NULL keyEquivalent:@""];
    printf("other bar: %d, %d item\n", [NSApp mainMenu] == other, (int)[other numberOfItems]);
    [pool drain];
    return unused;
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    setvbuf(stdout, NULL, _IONBF, 0);
    [NSApplication sharedApplication];
    loader = [[Loader alloc] init];
    bar = [[NSMenu alloc] initWithTitle:@"Bar"];
    devices = [[NSMenu alloc] initWithTitle:@"Device"];
    [devices setAutoenablesItems:NO];
    [[bar addItemWithTitle:@"Device" action:NULL keyEquivalent:@""] setSubmenu:devices];
    [NSApp setMainMenu:bar];
    clear();
    show("before");

    pthread_t thread = start(end_run);
    [NSApp run];
    show("while it runs");
    pthread_join(thread, NULL);
    clear();

    NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(100, 100, 64, 48) styleMask:NSTitledWindowMask
                                                     backing:NSBackingStoreBuffered defer:NO];
    NSModalSession session = [NSApp beginModalSessionForWindow:window];
    thread = start(end_modal);
    while (!filled) [[NSRunLoop currentRunLoop] runMode:NSModalPanelRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.05]];
    [NSApp endModalSession:session];
    show("in a modal session");
    pthread_join(thread, NULL);
    [window orderOut:nil];
    clear();

    thread = start(NULL);
    pthread_join(thread, NULL);
    show("while the main thread joins it");

    pthread_create(&thread, NULL, other_bar, NULL);
    [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.2]];
    pthread_join(thread, NULL);
    [pool drain];
    return 0;
}
