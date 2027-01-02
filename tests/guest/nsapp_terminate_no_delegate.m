// sdk: 10.6
#import <Carbon/Carbon.h>
#import <Cocoa/Cocoa.h>
#include <stdio.h>
#include <stdlib.h>

/* A Cocoa program without a delegate quits at once, also when it has used Carbon */
@interface Controller : NSObject
@end

@implementation Controller
- (void)quit:(id)sender
{
    printf("quits\n");
    [NSApp terminate:sender];
    printf("still here\n");
    exit(1);
}
- (void)end:(NSNotification *)note
{
    printf("will terminate\n");
    exit(0);
}
@end

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    Controller *controller = [[Controller alloc] init];
    [[NSNotificationCenter defaultCenter] addObserver:controller selector:@selector(end:) name:NSApplicationWillTerminateNotification object:NSApp];
    ProcessSerialNumber psn = {0, 0};
    GetCurrentProcess(&psn);
    SetFrontProcess(&psn);
    Rect bounds = {100, 100, 200, 300};
    WindowRef window = NULL;
    printf("window %d\n", (int)CreateNewWindow(kDocumentWindowClass, kWindowNoAttributes, &bounds, &window));
    [controller performSelector:@selector(quit:) withObject:nil afterDelay:0.01];
    [NSApp run];
    printf("never here\n");
    [pool release];
    return 1;
}
