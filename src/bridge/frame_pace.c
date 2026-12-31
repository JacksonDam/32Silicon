#include "frame_pace.h"

#include <stdlib.h>
#include <sys/event.h>
#include <time.h>
#include <unistd.h>

#include "bridge.h"
#include "saved_settings.h"
#include "../log.h"

/* The time a program has to wait is spent after a frame is shown, not before it: the program then reads the keyboard and the
   mouse as late as it can and still be in time with the next one. How long it takes for one is learnt from the last ones. What
   is left of the wait comes right before the frame is shown, so that the frames are evenly apart. */

double s32_frame_limit(void)
{
    static double limit = -1;
    if (limit < 0) {
        const char *text = getenv("S32_FRAME_LIMIT");
        double wanted = text && *text ? atof(text) : s32_saved_setting("FrameLimit", 0);
        if (!(wanted >= 1 && wanted <= 1000)) wanted = 0;
        if (wanted) s32_note("at most %g frames a second, as the settings say", wanted);
        limit = wanted;
    }
    return limit;
}

int s32_vsync(void)
{
    static int wanted = -2;
    if (wanted == -2) {
        const char *text = getenv("S32_SWAP_INTERVAL");
        int v = text && *text ? atoi(text) : s32_saved_setting("VSync", -1);
        v = v < 0 ? -1 : v > 0;
        if (v >= 0) s32_note("V-Sync is always %s, as the settings say", v ? "on" : "off");
        wanted = v;
    }
    return wanted;
}

static uint64_t uptime(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }

static int is_queue(int fd)
{
    struct kevent64_s none;
    struct timespec now = {0, 0};
    return kevent64(fd, NULL, 0, &none, 1, 0, &now) >= 0;
}

/* macOS wakes a sleeping thread milliseconds late, but not for a timer that is marked as critical. */
static void wait_until(struct s32_pace *p, uint64_t until)
{
    for (uint64_t now; (now = uptime()) < until;) {
        struct kevent64_s timer, fired;
        if (!p->queue) p->queue = kqueue() + 1;
        EV_SET64(&timer, 1, EVFILT_TIMER, EV_ADD | EV_ONESHOT, NOTE_NSECONDS | NOTE_CRITICAL, (int64_t)(until - now), 0, 0, 0);
        if (p->queue && kevent64(p->queue - 1, &timer, 1, &fired, 1, 0, NULL) == 1 && !(fired.flags & EV_ERROR)) continue;
        if (p->queue && is_queue(p->queue - 1)) continue; /* a signal */
        p->queue = 0;                                     /* the program closed it, or there is none left */
        s32_sleep(until - now, NULL);
    }
}

void s32_pace_turn(struct s32_pace *p, uint64_t period)
{
    uint64_t now = uptime(), next = p->due + period;
    if (p->back) {
        uint64_t took = now - p->back < period ? now - p->back : period;
        p->work = took > p->work ? took : p->work - (p->work - took) / 16;
    }
    if (!p->due || now > next + period) next = now; /* one that is only a little late doesn't move the later ones */
    p->due = next;
    if (now < next) wait_until(p, next);
}

void s32_pace_rest(struct s32_pace *p, uint64_t period)
{
    uint64_t before = p->work + p->work / 8 + 1000000;
    if (before < period) wait_until(p, p->due + period - before);
    p->back = uptime();
}

void s32_pace_end(struct s32_pace *p)
{
    if (p->queue && is_queue(p->queue - 1)) close(p->queue - 1);
    *p = (struct s32_pace){0};
}
