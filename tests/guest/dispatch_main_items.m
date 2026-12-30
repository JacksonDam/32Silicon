// sdk: 10.6
// framework: Carbon
// framework: Cocoa
// The program's main loop runs inside a work item of the main queue, given in each way there is. A second thread makes windows meanwhile.
#import <Cocoa/Cocoa.h>
#include <Carbon/Carbon.h>
#include <dispatch/dispatch.h>
#include <pthread.h>
#include <stdio.h>

extern dispatch_block_t dispatch_block_create(unsigned long flags, dispatch_block_t block);
extern void dispatch_block_notify(dispatch_block_t item, dispatch_queue_t queue, dispatch_block_t then);
extern void dispatch_barrier_async(dispatch_queue_t queue, dispatch_block_t block);
extern void dispatch_barrier_sync(dispatch_queue_t queue, dispatch_block_t block);

enum { WINDOWS = 2, ASYNC, AFTER, BARRIER_ASYNC, GROUP, GROUP_NOTIFY, NOTIFY, WITHIN, SYNC, BARRIER_SYNC, WAYS };
static const char *const names[] = {[ASYNC] = "async", [AFTER] = "after", [BARRIER_ASYNC] = "barrier async", [GROUP] = "group async",
                                    [GROUP_NOTIFY] = "group notify", [NOTIFY] = "after another item", [WITHIN] = "item in an item",
                                    [SYNC] = "sync of a thread", [BARRIER_SYNC] = "barrier sync of a thread"};
static volatile int made, other;
static int way;
static dispatch_block_t item;

static void *use_windows(void *unused)
{
    int count = 0;
    for (int k = 0; k < WINDOWS; ++k) {
        WindowRef w = NULL;
        Rect r = {100, 100, 200, 300}, now = {0, 0, 0, 0};
        CreateNewWindow(kDocumentWindowClass, kWindowStandardDocumentAttributes, &r, &w);
        SizeWindow(w, 50 + k, 40, 1);
        GetWindowBounds(w, kWindowContentRgn, &now);
        DisposeWindow(w);
        if (now.right - now.left == 50 + k) ++count;
    }
    made = count;
    return NULL;
}

static void main_loop(void)
{
    pthread_t t;
    double end = CFAbsoluteTimeGetCurrent() + 30;
    made = -1;
    other = 0;
    dispatch_async(dispatch_get_main_queue(), ^{ other = 1; });
    pthread_create(&t, NULL, use_windows, NULL);
    while (made < 0 && CFAbsoluteTimeGetCurrent() < end) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.2, false);
    printf("%s: windows %d, other work %d\n", names[way], made, other);
    fflush(stdout);
    if (made < 0) _exit(1);
    pthread_join(t, NULL);
}

static void *wait_for_it(void *unused)
{
    if (way == SYNC) dispatch_sync(dispatch_get_main_queue(), item);
    else dispatch_barrier_sync(dispatch_get_main_queue(), item);
    return NULL;
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    dispatch_queue_t queue = dispatch_get_main_queue();
    dispatch_group_t group = dispatch_group_create();
    for (way = ASYNC; way < WAYS; ++way) {
        pthread_t t = NULL;
        other = 0;
        item = dispatch_block_create(0, ^{ main_loop(); });
        if (way == ASYNC) dispatch_async(queue, item);
        else if (way == AFTER) dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 1000000), queue, item);
        else if (way == BARRIER_ASYNC) dispatch_barrier_async(queue, item);
        else if (way == GROUP) dispatch_group_async(group, queue, item);
        else if (way == GROUP_NOTIFY) dispatch_group_notify(group, queue, item);
        else if (way == WITHIN) dispatch_async(queue, dispatch_block_create(0, item));
        else if (way == NOTIFY) {
            dispatch_block_t first = dispatch_block_create(0, ^{ });
            dispatch_block_notify(first, queue, item);
            dispatch_async(queue, first);
        } else pthread_create(&t, NULL, wait_for_it, NULL);
        double end = CFAbsoluteTimeGetCurrent() + 30;
        while (!other && CFAbsoluteTimeGetCurrent() < end) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false);
        if (t) pthread_join(t, NULL);
    }
    printf("other work in the end %d\n", other);
    [pool drain];
    return 0;
}
