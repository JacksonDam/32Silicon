// sdk: 10.6
#import <Cocoa/Cocoa.h>
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

/* performSelector: runs a method of the program on the thread that calls it and comes back when it is done, like the plain
   message, whatever the method is called and wherever the object is. */
static volatile int finished;

@interface Board : NSView {
@public
    volatile int ready;
}
@end
@implementation Board
- (void)setupLevel
{
    printf("setupLevel on the main thread %d\n", pthread_main_np());
    usleep(300000);
    ready = 1;
}
- (id)addPlayer:(id)name
{
    printf("addPlayer: on the main thread %d\n", pthread_main_np());
    return name;
}
- (void)setToolTip:(NSString *)text
{
    printf("setToolTip: on the main thread %d\n", pthread_main_np());
    [super setToolTip:text];
}
@end

@interface Loader : NSWindowController {
@public
    volatile int ready;
}
@end
@implementation Loader
- (void)setupEverything
{
    printf("setupEverything on the main thread %d\n", pthread_main_np());
    usleep(300000);
    ready = 1;
}
@end

@interface Shown : NSWindow
@end
@implementation Shown
- (void)setScore:(NSNumber *)score { printf("setScore: %d on the main thread %d\n", [score intValue], pthread_main_np()); }
@end

static Board *board;
static Loader *loader;
static Shown *window;

static void *work(void *unused)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    printf("%s\n", [[board performSelector:@selector(addPlayer:) withObject:@"player"] UTF8String]);
    [board performSelector:@selector(setupLevel)];
    printf("ready %d\n", board->ready);
    [board performSelector:@selector(setToolTip:) withObject:@"tip"];
    printf("%s\n", [[board toolTip] UTF8String]);
    [loader performSelector:@selector(setupEverything)];
    printf("ready %d\n", loader->ready);
    [window performSelector:@selector(setScore:) withObject:[NSNumber numberWithInt:7]];
    [window performSelector:@selector(setTitle:) withObject:@"by a thread"];
    printf("%s\n", [[window title] UTF8String]);
    [pool drain];
    finished = 1;
    return unused;
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    setvbuf(stdout, NULL, _IONBF, 0);
    [NSApplication sharedApplication];
    window = [[Shown alloc] initWithContentRect:NSMakeRect(0, 0, 100, 100) styleMask:NSTitledWindowMask backing:NSBackingStoreBuffered defer:NO];
    board = [[Board alloc] initWithFrame:NSMakeRect(0, 0, 50, 50)];
    [[window contentView] addSubview:board];
    [window orderFront:nil];
    loader = [[Loader alloc] initWithWindow:window];
    pthread_t thread;
    pthread_create(&thread, NULL, work, NULL);
    while (!finished) [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.01]];
    pthread_join(thread, NULL);
    [pool drain];
    return 0;
}
