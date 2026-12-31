/* The program has one thread, and one of the system's that never runs the program's code writes to its memory. */
#include <dispatch/dispatch.h>
#include <libkern/OSAtomic.h>
#include <stdint.h>
#include <stdio.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

enum { ROUNDS = 200, JOBS = 2000 };

static volatile int32_t data __attribute__((aligned(128))), ready __attribute__((aligned(128)));

__attribute__((noinline)) static uint32_t stale(int32_t last)
{
    uint32_t bad = 0;
    for (;;) {
        int32_t now = ready;
        int32_t value = data;
        if (value < now) ++bad;
        if (now == last) return bad;
    }
}

int main(void)
{
    uint32_t bad = 0;
    dispatch_queue_t queue = dispatch_queue_create("writes", NULL);
    for (int r = 1; r <= ROUNDS; ++r) {
        for (int k = 0; k < JOBS; ++k) {
            dispatch_async_f(queue, (void *)&data, (dispatch_function_t)(void *)OSAtomicIncrement32Barrier);
            dispatch_async_f(queue, (void *)&ready, (dispatch_function_t)(void *)OSAtomicIncrement32Barrier);
        }
        bad += stale(r * JOBS);
    }
    printf("%d of %d, wrong: %u\n", (int)ready, ROUNDS * JOBS, bad);
    return 0;
}
