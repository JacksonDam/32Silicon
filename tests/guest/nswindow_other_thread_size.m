// sdk: 10.6
// Another thread gives a window's content view another size. Where macOS answers with an exception, the program can read it.
#import <AppKit/AppKit.h>
#include <pthread.h>
#include <stdio.h>

static void *resize(void *view)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    for (int k = 0; k < 20; ++k) {
        @try {
            [(NSView *)view setFrameSize:NSMakeSize(300 + k, 200 + k)];
        } @catch (NSException *e) {
            if (![[e name] length] || ![[e reason] length]) printf("an exception without a name\n");
        }
    }
    [pool drain];
    return NULL;
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(50, 50, 200, 100) styleMask:NSTitledWindowMask backing:NSBackingStoreBuffered defer:NO];
    pthread_t thread;
    pthread_create(&thread, NULL, resize, [window contentView]);
    pthread_join(thread, NULL);
    printf("the program goes on\n");
    [pool drain];
    return 0;
}
