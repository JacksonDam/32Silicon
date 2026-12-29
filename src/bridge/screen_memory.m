/* The memory of the display, where programs could draw until Mac OS X 10.6 while the display was theirs. Nothing tells when they
   write to it, so once they have started to it is compared with what was shown last, 60 times a second. */
#import <Foundation/Foundation.h>

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "bridge.h"
#include "cgdisplay.h"
#include "screen_memory.h"
#include "../footprint.h"
#include "../gmem.h"
#include "../record.h"

struct screen {
    uint32_t base, width, height, depth, row;
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct screen now;
static uint32_t before; /* kept for a while: the program may still be writing to it */
static uint8_t *shown;
static int holders, written, on_screen;
static dispatch_source_t timer;

/* Until the program writes to it, looking now and then is enough. */
static void set_pace(void)
{
    if (timer) dispatch_source_set_timer(timer, DISPATCH_TIME_NOW, NSEC_PER_SEC / (written ? 60 : 15), NSEC_PER_MSEC);
}

static size_t bytes(void) { return (size_t)now.row * now.height; }

static size_t whole_pages(size_t size)
{
    size_t page = (size_t)getpagesize();
    return (size + page - 1) & ~(page - 1);
}

static void make_black(void)
{
    if (now.base) gmem_retag(now.base, (uint32_t)whole_pages(bytes()), S32_VM_GUEST);
    free(shown);
    shown = NULL;
    written = 0;
    set_pace();
}

static int any_page_used(void)
{
    char used[1024];
    size_t page = (size_t)getpagesize(), left = whole_pages(bytes()) / page;
    for (uint8_t *at = g2h(now.base); left;) {
        size_t n = left < sizeof(used) ? left : sizeof(used);
        if (mincore((caddr_t)at, n * page, used)) return 1;
        for (size_t k = 0; k < n; ++k)
            if (used[k] & (MINCORE_INCORE | MINCORE_PAGED_OUT)) return 1;
        at += n * page;
        left -= n;
    }
    return 0;
}

static void look(void)
{
    pthread_mutex_lock(&lock);
    if (holders && now.base && !written && (written = any_page_used())) set_pace();
    if (holders && now.base && written) {
        if (!shown) shown = calloc(1, bytes());
        if (shown && memcmp(shown, g2h(now.base), bytes())) {
            memcpy(shown, g2h(now.base), bytes());
            s32_display_port_present(shown, (int)now.width, (int)now.height, (int32_t)now.row, (int)now.depth);
            s32_record_frame();
            on_screen = 1;
        }
    }
    pthread_mutex_unlock(&lock);
}

static void watch(int on)
{
    if (on == (timer != NULL)) return;
    if (!on) {
        dispatch_source_cancel(timer);
        dispatch_release(timer);
        timer = NULL;
        return;
    }
    dispatch_queue_t queue = dispatch_queue_create_with_target("32Silicon.screen-memory", DISPATCH_QUEUE_SERIAL,
                                                               dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0));
    timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, queue);
    dispatch_release(queue);
    set_pace();
    dispatch_source_set_event_handler(timer, ^{ @autoreleasepool { look(); } });
    dispatch_resume(timer);
}

uint32_t s32_screen_memory(void)
{
    uint32_t width, height, depth;
    s32_display_mode(&width, &height, &depth);
    pthread_mutex_lock(&lock);
    if (holders && (!now.base || now.width != width || now.height != height || now.depth != depth)) {
        if (before) gfree(before);
        before = now.base;
        now = (struct screen){0, width, height, depth, width * depth / 8};
        now.base = gmemalign((size_t)getpagesize(), whole_pages(bytes()));
        make_black();
    }
    uint32_t base = holders ? now.base : 0;
    if (base) watch(1);
    pthread_mutex_unlock(&lock);
    return base;
}

void s32_screen_memory_hold(int on)
{
    pthread_mutex_lock(&lock);
    if (on && !holders++) make_black();
    else if (!on) --holders;
    int hide = !holders && on_screen;
    if (!holders) {
        watch(0);
        on_screen = 0;
    }
    pthread_mutex_unlock(&lock);
    if (hide) s32_display_port_hide();
    carbon_screen_memory_changed();
}
