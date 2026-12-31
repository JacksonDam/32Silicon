#include "bridge.h"

#include <sched.h>
#include <stdatomic.h>
#include <sys/param.h>
#include <time.h>

/* macOS lets a sleep go on for up to half as long again, so that fewer timers wake the processor. Mac OS X did not in these
   programs' time: one that rests until 16 ms are over would show 40 frames a second instead of 60. So each sleep asks for
   less, by what earlier ones of about its length were stretched, and sleeps again for the rest if it wakes too early. */

static _Atomic uint32_t stretch[40]; /* by the power of two of the length, in 1/1024 above 1; 0 while nothing is known */

static unsigned bucket(uint64_t ns) { return ns < 2 ? 0 : (unsigned)MIN(63 - __builtin_clzll(ns), 39); }

uint64_t s32_sleep_ask(uint64_t left)
{
    uint32_t known = atomic_load_explicit(&stretch[bucket(left)], memory_order_relaxed);
    uint64_t ask = left * 1024 / (1024 + (known ? known : 512));
    return ask ? ask : 1;
}

/* Noted for the length that was left, which is where the next sleep looks: 16.7 ms, a 60th of a second, is close to a power of two. */
void s32_sleep_took(uint64_t left, uint64_t asked, uint64_t took)
{
    if (asked < 50000 || took < asked) return;
    uint64_t seen = (took - asked) * 1024 / asked;
    if (seen > 512) seen = 512;
    _Atomic uint32_t *known = &stretch[bucket(left)];
    uint32_t was = atomic_load_explicit(known, memory_order_relaxed), less = was - was / 64;
    if (!seen) seen = 1;
    atomic_store_explicit(known, seen > less ? (uint32_t)seen : less ? less : 1, memory_order_relaxed);
}

void (*s32_picture_waits)(uint64_t rest);

/* Sleeps like nanosleep, and says how much is left when a signal ends it. */
int s32_sleep(uint64_t ns, uint64_t *left)
{
    s32_picture_due(ns);
    uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW), until = now + ns;
    if (s32_main_works()) now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (left) *left = 0;
    do {
        uint64_t rest = until > now ? until - now : 0;
        if (rest && rest < 5000 && ns > 50000) {
            while (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) < until) sched_yield();
            return 0;
        }
        uint64_t ask = rest < 50000 ? rest : s32_sleep_ask(rest);
        struct timespec t = {(time_t)(ask / 1000000000), (long)(ask % 1000000000)};
        int r = nanosleep(&t, NULL);
        uint64_t then = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        if (r) {
            if (left && until > then) *left = until - then;
            return r;
        }
        s32_sleep_took(rest, ask, then - now);
        now = then;
    } while (now < until);
    return 0;
}
