// sdk: 10.6
#import <Cocoa/Cocoa.h>
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

/* A thread loads nibs. One without a window is loaded right there, whatever the main thread waits for; a window needs the main
   thread, but the controller's methods still run on the thread that asked for it, with the locks it holds. */
static pthread_t worker;
static volatile int finished;
static int awoken, takes_lock;
static NSCondition *condition;

static const char *here(void) { return pthread_equal(pthread_self(), worker) ? "on the thread" : "elsewhere"; }

@interface NibPartner : NSObject
@end
@implementation NibPartner
@end
@interface NibController : NSObject {
    NibPartner *partner;
}
@end
@implementation NibController
- (void)awakeFromNib { printf("  awake %s, partner %d\n", here(), partner != nil); }
@end

@interface Waker : NSObject
@end
@implementation Waker
- (void)awakeFromNib { ++awoken; }
@end

@interface Panel : NSWindowController {
@public
    IBOutlet NSTextField *label;
}
@end
@implementation Panel
- (void)windowWillLoad { printf("  will load %s\n", here()); }
- (void)windowDidLoad { printf("  did load %s, window %d\n", here(), [self window] != nil); }
- (void)loadWindow
{
    if (takes_lock) @synchronized([Panel class]) { printf("  loads with the lock %s\n", here()); }
    [super loadWindow];
}
@end

@interface Made : NSWindowController
@end
@implementation Made
- (void)loadWindow
{
    if (![self document]) printf("  makes it %s\n", here());
    NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 90, 90) styleMask:NSTitledWindowMask backing:NSBackingStoreBuffered defer:NO];
    [self setWindow:w];
    [w release];
}
@end

@interface Paper : NSDocument
@end
@implementation Paper
- (NSString *)displayName { return @"Paper"; }
@end

static void step(const char *what, void (*f)(void))
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    printf("%s\n", what);
    @try {
        f();
    } @catch (NSException *e) {
        printf("  raised %s: %s\n", [[e name] UTF8String], [[e reason] UTF8String]);
    }
    [pool drain];
}

static NSDictionary *owned_by(id owner) { return [NSDictionary dictionaryWithObject:owner forKey:@"NSOwner"]; }

static void plain(void)
{
    printf("  loaded %d\n", [NSBundle loadNibFile:@"objc_nib.nib" externalNameTable:owned_by(NSApp) withZone:NULL]);
}

static void with_window(void)
{
    Panel *panel = [[[Panel alloc] initWithWindow:nil] autorelease];
    int before = awoken;
    BOOL loaded = [NSBundle loadNibFile:@"nib_from_thread.nib" externalNameTable:owned_by(panel) withZone:NULL];
    printf("  loaded %d, awake %d, \"%s\"\n", loaded, awoken - before, [[panel->label stringValue] UTF8String]);
}

static void by_nib(void)
{
    Panel *panel = [[[Panel alloc] initWithWindow:nil] autorelease];
    NSArray *objects = nil;
    NSNib *nib = [[NSNib alloc] initWithContentsOfURL:[NSURL fileURLWithPath:@"nib_from_thread.nib"]];
    BOOL loaded = [nib instantiateNibWithOwner:panel topLevelObjects:&objects];
    usleep(50000); /* the main thread's autorelease pools are gone */
    int windows = 0, wakers = 0;
    for (id object in objects) {
        windows += [object isKindOfClass:[NSWindow class]];
        wakers += [object isKindOfClass:[Waker class]];
    }
    printf("  loaded %d, %d window, %d waker\n", loaded, windows, wakers);
    [nib release];
}

static Panel *new_panel(void)
{
    Panel *panel = [Panel alloc];
    panel = [[panel initWithWindowNibPath:[[[NSFileManager defaultManager] currentDirectoryPath] stringByAppendingPathComponent:@"nib_from_thread.nib"]
                                    owner:panel] autorelease];
    return panel;
}

static void controller(void)
{
    Panel *panel = new_panel();
    @synchronized([Panel class]) {
        takes_lock = 1;
        NSWindow *window = [panel window];
        takes_lock = 0;
        printf("  \"%s\" \"%s\"\n", [[window title] UTF8String], [[panel->label stringValue] UTF8String]);
    }
    [panel showWindow:nil];
    printf("  visible %d\n", [[panel window] isVisible]);
    [panel close];
    printf("  visible %d\n", [[panel window] isVisible]);
}

static void made(void)
{
    Made *controller = [[[Made alloc] initWithWindowNibName:@"none"] autorelease];
    [controller showWindow:nil];
    printf("  visible %d\n", [[controller window] isVisible]);
    [controller close];
}

static void document(void)
{
    Paper *paper = [[[Paper alloc] init] autorelease];
    Made *controller = [[[Made alloc] initWithWindowNibName:@"none"] autorelease];
    [paper addWindowController:controller];
    [paper showWindows];
    [paper updateChangeCount:NSChangeDone];
    NSWindow *window = [controller window];
    printf("  \"%s\", visible %d, edited %d\n", [[window title] UTF8String], [window isVisible], [window isDocumentEdited]);
    [window retain];
    [paper close];
    printf("  visible %d\n", [window isVisible]);
    [window release];
}

static void *load(void *unused)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    step("a nib with a window", with_window);
    step("NSNib", by_nib);
    step("a controller's nib", controller);
    step("a controller that makes its window", made);
    step("a document", document);
    [pool drain];
    finished = 1;
    return unused;
}

static void *load_plain(void *unused)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    worker = pthread_self();
    step("a nib without a window", plain);
    [condition lock];
    finished = 1;
    [condition signal];
    [condition unlock];
    [pool drain];
    return unused;
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    setvbuf(stdout, NULL, _IONBF, 0);
    [NSApplication sharedApplication];
    pthread_t thread;
    condition = [[NSCondition alloc] init];
    [condition lock];
    pthread_create(&thread, NULL, load_plain, NULL);
    while (!finished) [condition wait];
    [condition unlock];
    pthread_join(thread, NULL);

    finished = 0;
    pthread_create(&worker, NULL, load, NULL);
    while (!finished) [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.01]];
    pthread_join(worker, NULL);
    [pool drain];
    return 0;
}
