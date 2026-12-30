/* Mac OS X let any thread ask for a view to be drawn again. Today's AppKit leaves the request to that thread's transaction,
   which ends with a turn of its run loop: a thread without one, such as a display link's, is heard when it ends. The main
   thread makes such requests instead, those for one view together. A request made while an OpenGL view is drawn waits for the
   run loop's next turn too: AppKit would answer it before it gives the program any event. */
#import <AppKit/AppKit.h>
#import <objc/runtime.h>
#include <pthread.h>
#include <stdlib.h>

#include "window.h"
#include "window_surface.h"

IMP objc_native_imp(id self, SEL sel);
id objc_storeWeak(id *location, id object);
id objc_loadWeakRetained(id *location);
void objc_destroyWeak(id *location);

struct request {
    NSView *view; /* only to compare with */
    id weak;
    NSRect rect;
    int all;
    struct request *next;
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct request *requests;
static int asked;

static void make(struct request *r)
{
    NSView *view = objc_loadWeakRetained(&r->weak);
    SEL all = @selector(setNeedsDisplay:), part = @selector(setNeedsDisplayInRect:);
    if (view && r->all) ((void (*)(id, SEL, BOOL))objc_native_imp(view, all))(view, all, YES);
    else if (view) ((void (*)(id, SEL, NSRect))objc_native_imp(view, part))(view, part, r->rect);
    [view release];
    objc_destroyWeak(&r->weak);
    free(r);
}

static void make_all(void)
{
    pthread_mutex_lock(&lock);
    struct request *next = requests;
    requests = NULL;
    asked = 0;
    pthread_mutex_unlock(&lock);
    while (next) {
        struct request *r = next;
        next = r->next;
        make(r);
    }
}

void s32_redraw_wanted(id target)
{
    pthread_mutex_lock(&lock);
    int none = !requests;
    pthread_mutex_unlock(&lock);
    if (none) return;
    NSView *top = target;
    if ([target isKindOfClass:[NSWindow class]])
        for (top = [target contentView]; [top superview];) top = [top superview];
    if (![top isKindOfClass:[NSView class]]) return;
    struct request *mine = NULL;
    @autoreleasepool {
        pthread_mutex_lock(&lock);
        for (struct request **p = &requests; *p;) {
            struct request *r = *p;
            NSView *view = [objc_loadWeakRetained(&r->weak) autorelease];
            if (![view isDescendantOf:top] || s32_nsopengl_is_displaying(view)) {
                p = &r->next;
                continue;
            }
            *p = r->next;
            r->next = mine;
            mine = r;
        }
        pthread_mutex_unlock(&lock);
    }
    while (mine) {
        struct request *r = mine;
        mine = r->next;
        make(r);
    }
}

int s32_redraw_later(id view, const NSRect *rect)
{
    if ((pthread_main_np() && !s32_nsopengl_is_displaying(nil)) || ![view isKindOfClass:[NSView class]]) return 0;
    if (![view allowsWeakReference]) return 1;
    pthread_mutex_lock(&lock);
    struct request *r = requests;
    while (r && r->view != view) r = r->next;
    if (r) {
        if (!rect) r->all = 1;
        else r->rect = NSUnionRect(r->rect, *rect);
    } else {
        r = calloc(1, sizeof(*r));
        *r = (struct request){view, nil, rect ? *rect : NSZeroRect, !rect, requests};
        requests = r;
    }
    objc_storeWeak(&r->weak, view);
    int first = !asked;
    asked = 1;
    pthread_mutex_unlock(&lock);
    if (first) {
        CFRunLoopPerformBlock(CFRunLoopGetMain(), kCFRunLoopCommonModes, ^{ make_all(); });
        CFRunLoopWakeUp(CFRunLoopGetMain());
    }
    return 1;
}
