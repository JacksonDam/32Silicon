// stdlib: libc++
// target: 10.8
// C++ objects held by blocks are copied and destroyed as often as they are made, on whichever thread the last block goes.
#include <Block.h>
#include <dispatch/dispatch.h>
#include <libkern/OSAtomic.h>
#include <stdio.h>
#include <string>
#include <unistd.h>
#include <vector>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

static volatile int32_t alive, used, wrong;

struct Thing {
    std::string text;
    double wide;
    int n;
    explicit Thing(int k) : text("a text that is too long for the string itself " + std::to_string(k)), wide(k + 0.25), n(k) { OSAtomicIncrement32(&alive); }
    Thing(const Thing &o) : text(o.text), wide(o.wide), n(o.n) { OSAtomicIncrement32(&alive); }
    ~Thing()
    {
        if (n < 0) OSAtomicIncrement32(&wrong);
        n = -1;
        OSAtomicDecrement32(&alive);
    }
    void use(int k) const
    {
        OSAtomicIncrement32(&used);
        if (n != k || wide != k + 0.25 || text != "a text that is too long for the string itself " + std::to_string(k)) OSAtomicIncrement32(&wrong);
    }
};

typedef void (^Work)(void);

static Work work(int k)
{
    Thing plain(k);
    __block Thing shared(k + 1);
    __block int count = 0;
    std::vector<int> numbers(100, k);
    Work inner = ^{ plain.use(k); shared.use(k + 1); ++count; };
    Work outer = ^{
        inner();
        plain.use(k);
        if (numbers.size() != 100 || numbers[99] != k || !count) OSAtomicIncrement32(&wrong);
    };
    return Block_copy(outer);
}

static void report(const char *what)
{
    for (int k = 0; k < 500 && alive; ++k) usleep(10000);
    printf("%-10s used %d, wrong %d, left %d\n", what, used, wrong, alive);
    used = wrong = 0;
}

int main(void)
{
    for (int k = 0; k < 20; ++k) {
        Work w = work(k), same = Block_copy(w);
        w();
        Block_release(w);
        same();
        Block_release(same);
    }
    report("called");

    dispatch_queue_t all = dispatch_get_global_queue(0, 0), one = dispatch_queue_create("one", NULL);
    dispatch_group_t group = dispatch_group_create();
    for (int k = 0; k < 200; ++k) {
        Work w = work(k);
        dispatch_group_async(group, k & 1 ? all : one, w);
        if (k % 10 == 0) dispatch_after(dispatch_time(DISPATCH_TIME_NOW, k * 100000), all, w);
        if (k % 10 == 1) dispatch_sync(one, w);
        if (k % 10 == 2) dispatch_async(all, w), dispatch_async(one, w);
        Block_release(w);
    }
    dispatch_group_wait(group, DISPATCH_TIME_FOREVER);
    usleep(100000);
    report("queues");

    Thing outside(5);
    {
        Thing kept(9);
        dispatch_apply(100, all, ^(size_t k) {
          kept.use(9);
          outside.use(5);
          Work w = work((int)k);
          w();
          Block_release(w);
        });
        dispatch_semaphore_t done = dispatch_semaphore_create(0);
        dispatch_group_notify(group, all, ^{ kept.use(9); dispatch_semaphore_signal(done); });
        dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
        dispatch_source_t timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, one);
        __block int fired = 0;
        dispatch_source_set_timer(timer, DISPATCH_TIME_NOW, NSEC_PER_MSEC, 0);
        dispatch_source_set_event_handler(timer, ^{ if (++fired == 3) { kept.use(9); dispatch_semaphore_signal(done); } });
        dispatch_source_set_cancel_handler(timer, ^{ kept.use(9); dispatch_semaphore_signal(done); });
        dispatch_resume(timer);
        dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
        dispatch_source_cancel(timer);
        dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
        dispatch_release(timer);
        dispatch_release(done);
    }
    OSAtomicDecrement32(&alive);
    report("others");
    OSAtomicIncrement32(&alive);
    dispatch_release(group);
    dispatch_release(one);
    return 0;
}
