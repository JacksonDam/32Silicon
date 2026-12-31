// sdk: 10.6
#import <AppKit/AppKit.h>
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

static NSWindow *window;
static int ended, on_main, finished;

@interface Asker : NSObject
@end

@implementation Asker
- (void)sheetDidEnd:(NSWindow *)sheet returnCode:(NSInteger)code contextInfo:(void *)context
{
    on_main = pthread_main_np();
    printf("ended: sheet %d, code %ld, context %lx\n", sheet != nil, (long)code, (unsigned long)context);
    ended = 1;
}

- (void)ask:(id)unused
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSBeginAlertSheet(@"Quit?", @"Quit", nil, @"Cancel", window, self, @selector(sheetDidEnd:returnCode:contextInfo:), NULL,
                      (void *)0x1234, @"%d unsaved %@", 3, @"files");
    for (int k = 0; !ended && k < 500; ++k) usleep(10000);
    printf("on main %d\n", on_main);
    NSPanel *panel = NSGetAlertPanel(@"Working", @"%d of %d", @"Stop", nil, nil, 1, 2);
    printf("panel %d, visible %d\n", [panel isKindOfClass:[NSPanel class]], [panel isVisible]);
    NSReleaseAlertPanel(panel);
    finished = 1;
    [pool release];
}
@end

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 300, 200) styleMask:NSTitledWindowMask
                                           backing:NSBackingStoreBuffered defer:NO];
    Asker *asker = [[Asker alloc] init];
    [NSThread detachNewThreadSelector:@selector(ask:) toTarget:asker withObject:nil];
    for (int k = 0; !finished && k < 1000; ++k)
        [[NSRunLoop currentRunLoop] runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.01]];
    printf("finished %d\n", finished);
    [pool release];
    return 0;
}
